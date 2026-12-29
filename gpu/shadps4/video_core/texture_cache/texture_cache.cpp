// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <atomic>
#include <bit>
#include <cstdio>
#include <cstring>
#include <boost/container/small_vector.hpp>
#include <chrono>
#include <deque>
#include <filesystem>
#include <format>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <tuple>
#include <vector>
#include <xxhash.h>
#include "common/alignment.h"
#include "video_core/amdgpu/liverpool.h"

#include "bbport_overlay.h"
#include "bbport_process_memory.h"
#include "bbport_toggles.h"
#include "bbport_vram_warning.h"
#include "common/assert.h"
#include "common/debug.h"
#include "common/div_ceil.h"
#include "common/hash.h"
#include "common/scope_exit.h"
#include "core/emulator_settings.h"
#include "core/memory.h"
#include "video_core/buffer_cache/buffer_cache.h"
#include "video_core/page_manager.h"
#include "video_core/texture_cache/key_prompts.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/lbppc_async_downloads.h"
#include "video_core/renderer_vulkan/lbppc_fluid_cpu.h"
#include "video_core/renderer_vulkan/vk_wait_diagnostics.h"
#include "video_core/texture_cache/aliasing.h"
#include "video_core/texture_cache/host_compatibility.h"
#include "video_core/texture_cache/texture_cache.h"
#include "video_core/renderer_vulkan/vk_frame_capture.h"
namespace Vulkan { extern std::atomic<u64> g_f111_wait_until_frame; }
#include "video_core/texture_cache/tile_manager.h"

#include <vk_mem_alloc.h> // bbport: BB_VMA_DUMP (ReportMemory)

extern "C" void lbppc_watch_set(uint64_t address); // src/probe.c (diagnostics, #43)
extern "C" void lbppc_read_trap_set(uint64_t address, uint64_t size);

namespace VideoCore {

static constexpr u32 MAX_IMAGES = std::numeric_limits<u16>::max();
static constexpr u32 MAX_IMAGE_VIEWS = std::numeric_limits<u16>::max();

TextureCache::TextureCache(const Vulkan::Instance& instance_, Vulkan::Scheduler& scheduler_,
                           Vulkan::Runtime& runtime_, AmdGpu::Liverpool* liverpool_,
                           BufferCache& buffer_cache_, PageManager& tracker_)
    : instance{instance_}, scheduler{scheduler_}, runtime{runtime_}, liverpool{liverpool_},
      buffer_cache{buffer_cache_}, tracker{tracker_}, slot_images{MAX_IMAGES},
      slot_image_views{MAX_IMAGE_VIEWS}, blit_helper{instance, scheduler},
      tile_manager{instance, scheduler, runtime, buffer_cache.GetStreamBuffer()},
      readback_linear_images{EmulatorSettings.IsReadbackLinearImagesEnabled()},
      readback_linear_max_pixels{EmulatorSettings.ReadbackLinearMaxPixels()},
      defer_rt_refresh{EmulatorSettings.IsDeferRtRefreshEnabled()} {

    std::printf("GPU: deferred image readback %s (64 copies, 64 MiB pending limit)%s\n",
                deferred_readbacks ? "enabled" : "disabled",
                stale_readbacks ? "; CPU reads use the previous frame's copy" : "");
    std::printf("GPU: F111 photo/thumbnail capture readback %s (LBP3_F111_CAPTURE)\n",
                capture_readbacks && !readback_linear_images ? "on" : "off");

    u32 max_samplers = instance.GetMaxSamplerAllocationCount();
    trigger_gc_samplers = max_samplers * 3 / 4;
    pressure_gc_samplers = max_samplers * 7 / 8;
    critical_gc_samplers = max_samplers * 15 / 16;

    // Set up garbage collection parameters.
    if (!instance.CanReportMemoryUsage()) {
        trigger_gc_memory = 0;
        pressure_gc_memory = DEFAULT_PRESSURE_GC_MEMORY;
        critical_gc_memory = DEFAULT_CRITICAL_GC_MEMORY;
        return;
    }

    const s64 device_local_memory = static_cast<s64>(instance.GetTotalMemoryBudget());
    const s64 min_spacing_expected = device_local_memory - 1_GB;
    const s64 min_spacing_critical = device_local_memory - 512_MB;
    const s64 mem_threshold = std::min<s64>(device_local_memory, TARGET_GC_THRESHOLD);
    const s64 min_vacancy_expected = (6 * mem_threshold) / 10;
    const s64 min_vacancy_critical = (2 * mem_threshold) / 10;
    const s64 min_pressure_floor =
        std::clamp<s64>(device_local_memory / 4, 256_MB, DEFAULT_PRESSURE_GC_MEMORY);
    const s64 min_critical_floor =
        std::clamp<s64>(device_local_memory / 2, 512_MB, DEFAULT_CRITICAL_GC_MEMORY);
    pressure_gc_memory = static_cast<u64>(
        std::max<s64>(std::min(device_local_memory - min_vacancy_expected, min_spacing_expected),
                      min_pressure_floor));
    critical_gc_memory = static_cast<u64>(
        std::max<s64>(std::min(device_local_memory - min_vacancy_critical, min_spacing_critical),
                      min_critical_floor));
    // bbport: below 8 GB the pressure mark was 40% of the budget (1.9 GB on a 6 GB card), under
    // what the game holds outside textures (~2.2 GB: its memory's backing, upscaler, swapchain):
    // such cards were under pressure all session, evicting textures unused for 5 s and uploading
    // them again. 60% (BB_GC_PRESSURE_PERCENT) leaves the textures of an area room first.
    // (lbppc: with upstream's small-card floors above; the larger mark wins.)
    if (device_local_memory < TARGET_GC_THRESHOLD) {
        static const s64 percent = [] {
            const char* env = std::getenv("BB_GC_PRESSURE_PERCENT");
            return std::clamp<s64>(env ? std::strtoll(env, nullptr, 10) : 60, 10, 75);
        }();
        pressure_gc_memory = std::max<u64>(pressure_gc_memory,
                                           static_cast<u64>(device_local_memory / 100 * percent));
    }
    trigger_gc_memory = static_cast<u64>((device_local_memory - mem_threshold) / 2);
    // bbport: the marks in the log, so a player's log tells where eviction starts on that card.
    std::printf("Texture cache: VRAM budget %lld MiB; marks: collect %llu, pressure %llu, critical %llu MiB\n",
                static_cast<long long>(device_local_memory >> 20),
                static_cast<unsigned long long>(trigger_gc_memory >> 20),
                static_cast<unsigned long long>(pressure_gc_memory >> 20),
                static_cast<unsigned long long>(critical_gc_memory >> 20));
}

TextureCache::~TextureCache() {
    scheduler.WaitGuestWrites(); // lbppc: queued download jobs use this cache (LBPPC_ASYNC_DOWNLOADS)
    if (deferred_readbacks) {
        scheduler.Finish();
        std::scoped_lock lock{readback_mutex};
        RetireReadbacks();
    }
}

template <bool track>
void TextureCache::WatchReadback(VAddr address, u64 size) {
    const auto op = track ? PageOp::Track : PageOp::Untrack;
    if (stale_readbacks) {
        tracker.UpdatePageWatchers(address, size, op);
    } else {
        tracker.UpdatePageWatchers(address, size, PageOp::None, op);
    }
}

void TextureCache::RetireReadbacks() {
    pending_readbacks.Retire([this](u64 tick) { return scheduler.IsFree(tick); },
        [this](auto& entry) {
            if (entry.valid) {
                entry.payload.Invalidate();
                Core::Memory::Instance()->TryWriteBacking(std::bit_cast<u8*>(entry.address),
                    entry.payload.mapped, entry.size);
                if (entry.watched) WatchReadback<false>(entry.address, entry.size);
                ++readbacks_completed;
            }
            runtime.GetStagingPool().FreeDeferred(entry.payload);
        });
    has_pending_readbacks.store(pending_readbacks.Bytes() != 0, std::memory_order_release);
}

bool TextureCache::ResolveReadbacks(VAddr address, u64 size, bool assume_locks,
                                    ReadbackSource source) {
    if (!deferred_readbacks || !has_pending_readbacks.load(std::memory_order_acquire)) return false;
    {
        std::scoped_lock lock{readback_mutex};
        // Stale mode, byte rule: God of War III writes every frame to the page that holds a
        // 1x1 exposure copy, but not to its bytes. That write need not wait for the GPU: the
        // copy only stops protecting its page and is still published when the GPU is done.
        if (stale_readbacks && source == ReadbackSource::CpuWrite) {
            readbacks_released += pending_readbacks.ReleaseOutside(address, size, 64_KB,
                [this](auto& entry) { WatchReadback<false>(entry.address, entry.size); });
        }
        if (!pending_readbacks.RequiredTick(address, size)) return false;
    }
    const auto resolve = [this, address, size, source] {
        const bool diag = Vulkan::WaitDiagnostics::Enabled();
        std::scoped_lock lock{readback_mutex};
        bool waited = false;
        u64 wait_ns = 0;
        if (diag && (source == ReadbackSource::CpuRead || source == ReadbackSource::CpuWrite)) {
            // Which copied image the CPU touched while its copy was pending.
            for (auto& image : readback_images) {
                if (image.copies && address < image.address + image.Bytes() && image.address < address + size) {
                    ++image.cpu_accesses;
                }
            }
        }
        Lbp3Stats::Timer readback_timer{Lbp3Stats::t_readback_wait};
        if (const u64 tick = pending_readbacks.RequiredTick(address, size)) {
            ++readbacks_waited;
            waited = !scheduler.IsFree(tick);
            const auto start = diag ? std::chrono::steady_clock::now()
                                    : std::chrono::steady_clock::time_point{};
            scheduler.Wait(tick);
            if (diag) {
                wait_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                              std::chrono::steady_clock::now() - start).count();
            }
            RetireReadbacks();
        }
        if (diag) readback_sources.Record(source, waited, wait_ns, size);
    };
    if (assume_locks) resolve();
    else liverpool->SendCommand<true>(resolve);
    return true;
}

bool TextureCache::ReadbackBusy(VAddr address, u64 size) {
    if (!deferred_readbacks || !has_pending_readbacks.load(std::memory_order_acquire)) return false;
    std::scoped_lock lock{readback_mutex};
    const u64 tick = pending_readbacks.RequiredTick(address, size);
    return tick != 0 && !scheduler.IsFree(tick);
}

void TextureCache::CancelReadbacks(VAddr address, u64 size) {
    if (!deferred_readbacks) return;
    std::scoped_lock lock{readback_mutex};
    pending_readbacks.Cancel(address, size, [this](auto& entry) {
        if (entry.watched) WatchReadback<false>(entry.address, entry.size);
        ++readbacks_canceled;
    });
}

// lbp3 F111: linear picture-size colour targets reach guest memory before the fence that ends
// the work which drew them, so the CPU that waits for that fence reads the picture (the
// Popit photo and the Pod save thumbnail were black: F07 turned linear image readbacks off).
// Synchronous: these targets are drawn only when the game takes a picture.
void TextureCache::ProcessCaptureImages() {
    boost::container::small_vector<PendingDownload, 4> pending;
    {
        std::unique_lock lk{download_images_mutex};
        if (capture_images.empty()) return;
        for (const ImageId image_id : capture_images) {
            if (auto download = RecordImageDownload(image_id)) pending.push_back(*download);
        }
        capture_images.clear();
        for (const ImageId image_id : capture_dump_sources) { // F111 diagnostics: dump only
            if (auto download = RecordImageDownload(image_id)) {
                download->guest_address |= 1ull << 63; // marks "do not write back"
                pending.push_back(*download);
            }
        }
        capture_dump_sources.clear();
    }
    if (pending.empty()) return;
    WaitAsyncDownloads(); // lbppc: older download bytes land first (LBPPC_ASYNC_DOWNLOADS)
    const auto capture_start = std::chrono::steady_clock::now();
    scheduler.WaitHostCopies();
    scheduler.Finish();
    const double capture_wait_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - capture_start)
            .count();
    for (const PendingDownload& download : pending) {
        download.staging.Invalidate();
        if (download.guest_address >> 63) {
            if (const char* dir = std::getenv("LBP3_F111_DUMP")) {
                char path[512];
                std::snprintf(path, sizeof(path), "%s/src_%03llu_%llx_%llu.raw", dir,
                              static_cast<unsigned long long>(capture_downloads++),
                              static_cast<unsigned long long>(download.guest_address & ~(1ull << 63)),
                              static_cast<unsigned long long>(download.size));
                if (std::FILE* f = std::fopen(path, "wb")) {
                    std::fwrite(download.staging.mapped, 1, download.size, f);
                    std::fclose(f);
                }
                std::printf("F111 source dump %s\n", path);
            }
            runtime.GetStagingPool().FreeDeferred(download.staging);
            continue;
        }
        const auto copy_start = std::chrono::steady_clock::now();
        // lbppc (0.2.0-beta2): a capture at 4K is 30-66 MB; one memcpy of it held the GPU thread
        // ~13 ms (4090 PC) twice per capture, and guest writes waiting on that thread with it.
        // Split over up to 4 threads (LBPPC_CAPTURE_COPY_THREADS, 1 = one copy as before).
        static const u32 copy_threads = [] {
            const char* env = std::getenv("LBPPC_CAPTURE_COPY_THREADS");
            const u32 n = env ? u32(std::strtoul(env, nullptr, 10)) : 4u;
            std::printf("F111 capture copy threads: %u (LBPPC_CAPTURE_COPY_THREADS)\n",
                        std::clamp(n, 1u, 8u));
            return std::clamp(n, 1u, 8u);
        }();
        const u32 parts = download.size >= (8u << 20) ? copy_threads : 1u;
        if (parts > 1) {
            const u64 chunk = Common::AlignUp(download.size / parts, 4096);
            std::vector<std::thread> helpers;
            helpers.reserve(parts - 1);
            for (u32 p = 1; p < parts; ++p) {
                const u64 begin = chunk * p;
                if (begin >= download.size) {
                    break;
                }
                const u64 bytes = std::min<u64>(chunk, download.size - begin);
                helpers.emplace_back([&download, begin, bytes] {
                    Core::Memory::Instance()->TryWriteBacking(
                        std::bit_cast<u8*>(download.guest_address + begin),
                        static_cast<const u8*>(download.staging.mapped) + begin, bytes);
                });
            }
            Core::Memory::Instance()->TryWriteBacking(std::bit_cast<u8*>(download.guest_address),
                                                      download.staging.mapped,
                                                      std::min<u64>(chunk, download.size));
            for (auto& helper : helpers) {
                helper.join();
            }
        } else {
            Core::Memory::Instance()->TryWriteBacking(std::bit_cast<u8*>(download.guest_address),
                                                      download.staging.mapped, download.size);
        }
        const double copy_ms = std::chrono::duration<double, std::milli>(
                                   std::chrono::steady_clock::now() - copy_start)
                                   .count();
        if (capture_downloads++ < 64) {
            std::printf("F111 capture readback %#llx (%llu bytes; GPU wait %.1f ms, copy %.1f ms)\n",
                        static_cast<unsigned long long>(download.guest_address),
                        static_cast<unsigned long long>(download.size), capture_wait_ms, copy_ms);
            std::fflush(stdout);
            // LBP3_F111_DUMP=<dir>: each read-back picture as <dir>/cap_<n>_<address>.raw (BGRA).
            if (const char* dir = std::getenv("LBP3_F111_DUMP")) {
                char path[512];
                std::snprintf(path, sizeof(path), "%s/cap_%03llu_%llx.raw", dir,
                              static_cast<unsigned long long>(capture_downloads),
                              static_cast<unsigned long long>(download.guest_address));
                if (std::FILE* f = std::fopen(path, "wb")) {
                    std::fwrite(download.staging.mapped, 1, download.size, f);
                    std::fclose(f);
                }
            }
        }
        runtime.GetStagingPool().FreeDeferred(download.staging);
    }
}

// lbp3: every copy is recorded first and the GPU is waited for once. A wait per image (as
// before) left the GPU mostly idle in God of War III's gameplay, at about 2 FPS.
void TextureCache::ProcessDownloadImages() {
    ProcessCaptureImages();
    if (deferred_readbacks) {
        // Upload workers must finish reading RAM before these pages become inaccessible.
        scheduler.WaitHostCopies();
        std::scoped_lock readback_lock{readback_mutex};
        RetireReadbacks();
        std::unique_lock lock{download_images_mutex};
        for (const ImageId image_id : download_images) {
            const auto& image = slot_images[image_id];
            if (False(image.flags & ImageFlagBits::GpuModified)) continue;
            const u64 size = u64{image.info.pitch} * image.info.size.height *
                image.info.size.depth * image.info.resources.layers * (image.info.num_bits / 8);
            if (!pending_readbacks.CanFit(size)) {
                ++readbacks_waited;
                scheduler.Finish();
                RetireReadbacks();
            }
            if (auto copy = RecordImageDownload(image_id)) {
                if (!pending_readbacks.CanFit(copy->size)) {
                    scheduler.Finish();
                    copy->staging.Invalidate();
                    Core::Memory::Instance()->TryWriteBacking(
                        std::bit_cast<u8*>(copy->guest_address), copy->staging.mapped, copy->size);
                    runtime.GetStagingPool().FreeDeferred(copy->staging);
                } else {
                    WatchReadback<true>(copy->guest_address, copy->size);
                    if (Vulkan::WaitDiagnostics::Enabled()) {
                        // Which images go back to RAM each frame (the report lists the busiest).
                        auto* slot = std::ranges::find(readback_images, image.info.guest_address,
                                                       &ReadbackImageStat::address);
                        if (slot == readback_images.end()) {
                            slot = std::ranges::find(readback_images, VAddr{0}, &ReadbackImageStat::address);
                        }
                        if (slot != readback_images.end()) {
                            *slot = {image.info.guest_address, image.info.size.width,
                                     image.info.size.height, image.info.num_bits, slot->copies + 1,
                                     slot->cpu_accesses, image.info.pixel_format};
                        }
                    }
                    pending_readbacks.Push(copy->guest_address, copy->size,
                        scheduler.CurrentTick(), copy->staging);
                    has_pending_readbacks.store(true, std::memory_order_release);
                    ++readbacks_queued;
                    readbacks_peak_bytes = std::max(readbacks_peak_bytes, pending_readbacks.Bytes());
                }
            }
        }
        download_images.clear();
        if (Vulkan::WaitDiagnostics::Enabled()) {
            const auto now = std::chrono::steady_clock::now();
            if (now - readback_report >= std::chrono::seconds(5)) {
                std::printf("Readback profile: queued %llu, completed %llu, demand/budget waits %llu, canceled %llu, pending %.2f MiB, peak %.2f MiB\n",
                    static_cast<unsigned long long>(readbacks_queued),
                    static_cast<unsigned long long>(readbacks_completed),
                    static_cast<unsigned long long>(readbacks_waited),
                    static_cast<unsigned long long>(readbacks_canceled),
                    pending_readbacks.Bytes() / 1048576.0, readbacks_peak_bytes / 1048576.0);
                readbacks_queued = readbacks_completed = readbacks_waited = readbacks_canceled = 0;
                readbacks_peak_bytes = pending_readbacks.Bytes();
                readback_sources.Report(stdout);
                if (stale_readbacks) {
                    std::printf("Readback byte rule: %llu CPU writes went on without waiting\n",
                                static_cast<unsigned long long>(readbacks_released));
                    readbacks_released = 0;
                }
                std::ranges::sort(readback_images, std::greater{}, &ReadbackImageStat::copies);
                for (u32 i = 0; i < 4 && readback_images[i].copies; ++i) {
                    const auto& r = readback_images[i];
                    std::printf("Readback image %#llx: %ux%u, %u bits, %s, %u copies, %u CPU accesses "
                                "while pending\n",
                                static_cast<unsigned long long>(r.address), r.width, r.height, r.bits,
                                vk::to_string(r.format).c_str(), r.copies, r.cpu_accesses);
                }
                readback_images = {};
                readback_report = now;
            }
        }
        return;
    }
    std::unique_lock lk{download_images_mutex};
    if (LbppcAsyncDownloads::Enabled()) {
        // lbppc: staging of the async downloads already written goes back to the pool here.
        std::vector<Vulkan::StagingBufferRef> done;
        {
            std::scoped_lock done_lock{async_done_mutex};
            done.swap(async_done_staging);
        }
        for (const auto& staging : done) {
            runtime.GetStagingPool().FreeDeferred(staging);
        }
    }
    LbppcAsyncDownloads::Report();
    boost::container::small_vector<PendingDownload, 16> pending;
    for (const ImageId image_id : download_images) {
        if (auto download = RecordImageDownload(image_id)) {
            pending.push_back(*download);
        }
    }
    download_images.clear();
    if (pending.empty()) {
        return;
    }
    // lbppc (LBPPC_ASYNC_DOWNLOADS / _CHECK, lbppc_async_downloads.h): this batch's number, in order
    // with the labels issued after it.
    auto& async_state = LbppcAsyncDownloads::Get();
    const bool async_track = LbppcAsyncDownloads::Enabled() || LbppcAsyncDownloads::Check();
    const u64 job_seq = async_track ? async_state.jobs_issued.fetch_add(1, std::memory_order_relaxed) + 1 : 0;
    if (LbppcAsyncDownloads::Enabled()) {
        // The copies go to the GPU now; the guest-write thread waits for them, writes the bytes, and
        // the labels issued after this point are written after that (Scheduler::QueueGuestWrite).
        const u64 tick = scheduler.CurrentTick();
        scheduler.Flush();
        async_state.jobs.fetch_add(1, std::memory_order_relaxed);
        scheduler.QueueGuestWrite(
            tick, [this, downloads = std::vector<PendingDownload>(pending.begin(), pending.end()), job_seq] {
                std::vector<LbppcAsyncDownloads::Range> ranges;
                for (const PendingDownload& download : downloads) {
                    download.staging.Invalidate();
                    WriteDownload(download);
                    if (LbppcAsyncDownloads::Check()) {
                        ranges.push_back({download.guest_address, download.size,
                                          LbppcAsyncDownloads::Hash(download.staging.mapped, download.size)});
                    }
                }
                if (LbppcAsyncDownloads::Check()) {
                    LbppcAsyncDownloads::NoteJob(job_seq, std::move(ranges));
                }
                LbppcAsyncDownloads::Get().jobs_done.store(job_seq, std::memory_order_release);
                std::scoped_lock done_lock{async_done_mutex};
                for (const PendingDownload& download : downloads) {
                    async_done_staging.push_back(download.staging);
                }
            });
        return;
    }
    const auto sync_start = std::chrono::steady_clock::now();
    scheduler.Finish();
    // lbppc (diagnostics, LBPPC_PROFILE=1): the synchronous CPU-read downloads: which images, how
    // often, and how long the GPU thread waited for the GPU each time (every 5 s).
    static const bool profile = [] {
        const char* env = std::getenv("LBPPC_PROFILE");
        return env && env[0] == '1';
    }();
    if (profile) {
        static std::map<std::pair<VAddr, u32>, u64> images;
        static u64 waits = 0, wait_ns = 0;
        static auto window = std::chrono::steady_clock::now();
        const auto now = std::chrono::steady_clock::now();
        ++waits;
        wait_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(now - sync_start).count();
        for (const PendingDownload& download : pending) {
            ++images[{download.guest_address, download.size}];
        }
        if (now - window >= std::chrono::seconds(5)) {
            std::string line = fmt::format("Sync downloads: {} waits in 5 s, {:.1f} ms waiting for the GPU:",
                                           waits, wait_ns / 1e6);
            int shown = 0;
            for (const auto& [key, n] : images) {
                if (shown++ < 8) {
                    line += fmt::format(" {:#x} ({} bytes) x{}", key.first, key.second, n);
                }
            }
            std::puts(line.c_str());
            images.clear();
            waits = wait_ns = 0;
            window = now;
        }
    }
    std::vector<LbppcAsyncDownloads::Range> ranges;
    for (const PendingDownload& download : pending) {
        download.staging.Invalidate();
        WriteDownload(download);
        if (LbppcAsyncDownloads::Check()) {
            ranges.push_back({download.guest_address, download.size,
                              LbppcAsyncDownloads::Hash(download.staging.mapped, download.size)});
        }
        runtime.GetStagingPool().FreeDeferred(download.staging);
    }
    if (async_track) {
        if (LbppcAsyncDownloads::Check()) {
            LbppcAsyncDownloads::NoteJob(job_seq, std::move(ranges));
        }
        async_state.jobs_done.store(job_seq, std::memory_order_release);
    }
}

void TextureCache::WriteDownload(const PendingDownload& download) {
    // lbppc diagnostics (#43, merge M-R5): LBPPC_DISPATCH_LOG: a downloaded volume's bytes (zero count, channel
    // means), as DownloadImageMemory prints for its sync downloads; with their batched downloads (this path, the
    // one CPU reads take) the line was missing, so the wind volume's download could not be seen in a log.
    static const bool dispatch_log = std::getenv("LBPPC_DISPATCH_LOG") != nullptr;
    static u32 volume_downloads = 0;
    if (dispatch_log && download.is_volume && volume_downloads++ % 150 == 0) {
        const u8* p = static_cast<const u8*>(download.staging.mapped);
        u64 zeros = 0, sum[4] = {};
        for (u32 k = 0; k < download.size; ++k) {
            zeros += p[k] == 0;
            sum[k & 3] += p[k];
        }
        const double n = double(std::max<u32>(download.size / 4, 1));
        std::printf("Dispatch log: volume download %#llx bytes %u (batched) zero %llu means %.1f %.1f %.1f "
                    "%.1f pitch %u\n",
                    (unsigned long long)download.guest_address, download.size, (unsigned long long)zeros,
                    sum[0] / n, sum[1] / n, sum[2] / n, sum[3] / n, download.pitch);
    }
    Core::Memory::Instance()->TryWriteBacking(std::bit_cast<u8*>(download.guest_address),
                                              download.staging.mapped, download.size);
}

void TextureCache::WaitAsyncDownloads() {
    if (!LbppcAsyncDownloads::Enabled()) {
        return;
    }
    auto& s = LbppcAsyncDownloads::Get();
    if (s.jobs_done.load(std::memory_order_acquire) < s.jobs_issued.load(std::memory_order_relaxed)) {
        s.overlap_waits.fetch_add(1, std::memory_order_relaxed);
        scheduler.WaitGuestWrites();
    }
}

u64 TextureCache::StagingSize(const Image& image, const vk::BufferImageCopy& copy,
                              u64 guest_bytes) {
    // lbp3 (cf. shadPS4 #4816): the GPU writes the copy in the host format, which can need more
    // bytes than the guest image (e.g. D16S8 created as D24S8/D32S8). The staging buffer is
    // sized for the host copy so it cannot be overrun; only guest_bytes are written back.
    const u64 host_bytes = runtime.DownloadSize(image, std::span{&copy, 1});
    if (host_bytes > guest_bytes) {
        static std::atomic<u32> warnings{0};
        if (warnings.fetch_add(1, std::memory_order_relaxed) < 8) {
            std::printf("GPU: WARNING download of %#llx (%ux%u, %u bits, host %s) writes %llu "
                        "bytes for %llu guest bytes; staging enlarged\n",
                        static_cast<unsigned long long>(image.info.guest_address),
                        image.info.size.width, image.info.size.height, image.info.num_bits,
                        vk::to_string(runtime.HostFormat(image)).c_str(),
                        static_cast<unsigned long long>(host_bytes),
                        static_cast<unsigned long long>(guest_bytes));
        }
    }
    return std::max(host_bytes, guest_bytes);
}

std::optional<TextureCache::PendingDownload> TextureCache::RecordImageDownload(ImageId image_id) {
    Image& image = slot_images[image_id];
    if (False(image.flags & ImageFlagBits::GpuModified)) {
        return std::nullopt;
    }
    const u32 download_size = image.info.pitch * image.info.size.height * image.info.size.depth *
                              image.info.resources.layers * (image.info.num_bits / 8);
    ASSERT(download_size <= image.info.guest_size);
    vk::BufferImageCopy image_download = {
        .bufferOffset = 0,
        .bufferRowLength = image.info.pitch,
        .bufferImageHeight = image.info.size.height,
        .imageSubresource =
            {
                .aspectMask = image.info.props.is_depth ? vk::ImageAspectFlagBits::eDepth
                                                        : vk::ImageAspectFlagBits::eColor,
                .mipLevel = 0,
                .baseArrayLayer = 0,
                .layerCount = image.info.resources.layers,
            },
        .imageOffset = {0, 0, 0},
        .imageExtent = {image.info.size.width, image.info.size.height, image.info.size.depth},
    };
    const auto download = runtime.GetStagingPool().Request(
        StagingSize(image, image_download, download_size), MemoryType::HostCached, 16, true);
    image_download.bufferOffset = download.offset;
    if (!runtime.DownloadImage(&image, download.buffer, std::span{&image_download, 1})) {
        runtime.GetStagingPool().FreeDeferred(download);
        return std::nullopt;
    }
    return PendingDownload{image.info.guest_address, download_size, download, bool(image.info.props.is_volume),
                           image.info.pitch};
}

void TextureCache::DownloadImageMemory(ImageId image_id, bool sync) {
    Image& image = slot_images[image_id];
    ResolveReadbacks(image.info.guest_address, image.info.guest_size, true,
                     ReadbackSource::ImageDownload);
    if (False(image.flags & ImageFlagBits::GpuModified)) {
        return;
    }
    WaitAsyncDownloads(); // lbppc: older download bytes land first (LBPPC_ASYNC_DOWNLOADS)
    const u32 download_size = image.info.pitch * image.info.size.height * image.info.size.depth *
                              image.info.resources.layers * (image.info.num_bits / 8);
    ASSERT(download_size <= image.info.guest_size);
    vk::BufferImageCopy image_download = {
        .bufferOffset = 0,
        .bufferRowLength = image.info.pitch,
        .bufferImageHeight = image.info.size.height,
        .imageSubresource =
            {
                .aspectMask = image.info.props.is_depth ? vk::ImageAspectFlagBits::eDepth
                                                        : vk::ImageAspectFlagBits::eColor,
                .mipLevel = 0,
                .baseArrayLayer = 0,
                .layerCount = image.info.resources.layers,
            },
        .imageOffset = {0, 0, 0},
        .imageExtent = {image.info.size.width, image.info.size.height, image.info.size.depth},
    };
    const auto download = runtime.GetStagingPool().Request(
        StagingSize(image, image_download, download_size), MemoryType::HostCached, 16, !sync);
    image_download.bufferOffset = download.offset;
    if (!runtime.DownloadImage(&image, download.buffer, std::span{&image_download, 1})) {
        if (!sync) {
            runtime.GetStagingPool().FreeDeferred(download);
        }
        return;
    }
    if (sync) {
        scheduler.Finish();
        download.Invalidate();
        // lbppc diagnostics (#43): LBPPC_DISPATCH_LOG: a downloaded volume's bytes (zero count, channel means).
        static const bool dispatch_log = std::getenv("LBPPC_DISPATCH_LOG") != nullptr;
        static u32 volume_downloads = 0;
        if (dispatch_log && image.info.props.is_volume && volume_downloads++ % 150 == 0) {
            const u8* p = static_cast<const u8*>(download.mapped);
            u64 zeros = 0, sum[4] = {};
            for (u32 k = 0; k < download_size; ++k) {
                zeros += p[k] == 0;
                sum[k & 3] += p[k];
            }
            const double n = double(std::max<u32>(download_size / 4, 1));
            std::printf("Dispatch log: volume download %#llx bytes %u (guest %#llx) zero %llu means %.1f %.1f %.1f "
                        "%.1f pitch %u\n",
                        (unsigned long long)image.info.guest_address, download_size,
                        (unsigned long long)image.info.guest_size, (unsigned long long)zeros, sum[0] / n,
                        sum[1] / n, sum[2] / n, sum[3] / n, image.info.pitch);
            // The other images over the same memory (a volume drawn as slices may be a separate image).
            ForEachImageInRegion(image.info.guest_address, image.info.guest_size, [&](ImageId other_id, Image& other) {
                std::printf("Dispatch log:   image %u at %#llx size %#llx %ux%ux%u layers %u volume %d tiled %d fmt %d "
                            "gpu-modified %d%s\n",
                            u32(other_id.index), (unsigned long long)other.info.guest_address,
                            (unsigned long long)other.info.guest_size, other.info.size.width, other.info.size.height,
                            other.info.size.depth, other.info.resources.layers, int(other.info.props.is_volume),
                            int(other.info.props.is_tiled), int(other.info.pixel_format),
                            int(True(other.flags & ImageFlagBits::GpuModified)),
                            other_id == image_id ? " (this one)" : "");
            });
        }
        // lbppc test (#43): LBPPC_WIND_TEST=<hex byte>: a downloaded volume reaches guest memory as that byte.
        // LBPPC_WIND_FILL (#43 E5, vk_rasterizer.cpp) fills it the same way.
        static const int wind_test = [] {
            const char* env = std::getenv("LBPPC_WIND_TEST");
            if (!env || !*env) env = std::getenv("LBPPC_WIND_FILL");
            return env && *env ? int(std::strtol(env, nullptr, 16)) : -1;
        }();
        if (wind_test >= 0 && image.info.props.is_volume) {
            std::memset(download.mapped, wind_test, download_size);
        }
        // lbppc diagnostics (#43): LBPPC_VOLUME_WATCH=<byte offset> (with BB_WATCH_ADDR=0 BB_WATCH_RW=1): the CPU
        // watchpoints move to that offset in a downloaded volume, so the code reading it is named.
        static const char* volume_watch = std::getenv("LBPPC_VOLUME_WATCH");
        if (volume_watch && image.info.props.is_volume) {
            lbppc_watch_set(image.info.guest_address + std::strtoull(volume_watch, nullptr, 0));
        }
        // lbppc diagnostics (#43): LBPPC_VOLUME_TRAP=1: after every 30th download of a volume, the next CPU access
        // to it is named (src/probe.c, "Read trap").
        static const bool volume_trap = std::getenv("LBPPC_VOLUME_TRAP") != nullptr;
        static u32 trap_downloads = 0;
        if (volume_trap && image.info.props.is_volume && trap_downloads++ % 30 == 0) {
            Core::Memory::Instance()->TryWriteBacking(std::bit_cast<u8*>(image.info.guest_address),
                                                      download.mapped, download_size);
            lbppc_read_trap_set(image.info.guest_address, download_size);
        }
        Core::Memory::Instance()->TryWriteBacking(std::bit_cast<u8*>(image.info.guest_address),
                                                  download.mapped, download_size);
    } else {
        static const int wind_fill = [] {
            const char* env = std::getenv("LBPPC_WIND_FILL");
            return env && *env ? int(std::strtol(env, nullptr, 16)) : -1;
        }();
        const int fill = image.info.props.is_volume ? wind_fill : -1;
        scheduler.DeferPriorityOperation(
            [this, device_addr = image.info.guest_address, download, download_size, fill] {
                download.Invalidate();
                if (fill >= 0) {
                    std::memset(download.mapped, fill, download_size);
                }
                Core::Memory::Instance()->TryWriteBacking(std::bit_cast<u8*>(device_addr),
                                                          download.mapped, download_size);
                runtime.GetStagingPool().FreeDeferred(download);
            });
    }
}

// lbp3: images sharing guest memory (aliases), ported from cuesta4/shadPS4 (eltutz) commit
// 189ca3b6. A write to one is copied into the others before they are read, as on the PS4,
// where they are the same memory.
static bool Covers(const Extent3D& extent, const ImageInfo& info) {
    return extent.width == info.size.width && extent.height == info.size.height &&
           extent.depth == info.size.depth;
}

static bool CanAlias(const Image& lhs, const Image& rhs) {
    return GetAliasCopyExtent(lhs.info, rhs.info) || GetAliasCopyExtent(rhs.info, lhs.info);
}

template <typename Func>
void TextureCache::ForEachAlias(const Image& image, Func&& func) {
    const auto page = page_table.find(image.info.guest_address >> Traits::PAGE_BITS);
    if (page == nullptr) {
        return;
    }
    for (const ImageId candidate_id : *page) {
        Image& candidate = slot_images[candidate_id];
        if (&candidate != &image && candidate.info.guest_address == image.info.guest_address &&
            CanAlias(candidate, image)) {
            func(candidate_id, candidate);
        }
    }
}

void TextureCache::SynchronizeAlias(ImageId image_id) {
    Image& dst = slot_images[image_id];
    if (False(dst.flags & ImageFlagBits::Aliased)) {
        return;
    }
    const auto state_it = alias_states.find(dst.info.guest_address);
    if (state_it == alias_states.end()) {
        return;
    }
    AliasState& state = state_it.value();
    if (!IsLiveImage(state.backing, state.backing_uid)) {
        if (!IsLiveImage(state.writer, state.writer_uid)) {
            state.ResetAuthority();
            return;
        }
        state.backing = state.writer, state.backing_uid = state.writer_uid;
        state.writer = {}, state.writer_uid = 0;
    }
    if (state.writer == image_id && state.writer_uid == dst.image_uid) {
        return;
    }
    if (!CommitAliasWriter(state)) {
        state.ResetAuthority();
        return;
    }
    Image& current = slot_images[state.backing];
    const std::optional extent = GetAliasCopyExtent(current.info, dst.info);
    if (state.backing == image_id || current.alias_generation <= dst.alias_generation || !extent) {
        return;
    }
    CopyAlias(state.backing, image_id, *extent);
    dst.alias_generation = current.alias_generation;
    const std::optional reverse = GetAliasCopyExtent(dst.info, current.info);
    if (reverse && Covers(*reverse, current.info) && !Covers(*extent, dst.info)) {
        state.backing = image_id, state.backing_uid = dst.image_uid;
    }
}

bool TextureCache::CommitAliasWriter(AliasState& state) {
    if (!state.writer) {
        return true;
    }
    if (!IsLiveImage(state.writer, state.writer_uid) ||
        !IsLiveImage(state.backing, state.backing_uid)) {
        return false;
    }
    Image& writer = slot_images[state.writer];
    Image& backing = slot_images[state.backing];
    if (state.writer != state.backing && writer.alias_generation > backing.alias_generation) {
        const std::optional extent = GetAliasCopyExtent(writer.info, backing.info);
        if (!extent) {
            return false;
        }
        CopyAlias(state.writer, state.backing, *extent);
        backing.alias_generation = writer.alias_generation;
    }
    state.writer = {}, state.writer_uid = 0;
    return true;
}

void TextureCache::CopyAlias(ImageId src_id, ImageId dst_id, const Extent3D& extent) {
    Image& dst = slot_images[dst_id];
    runtime.CopyAliasImage(&slot_images[src_id], &dst, {extent.width, extent.height, extent.depth});
    dst.flags |= ImageFlagBits::GpuModified;
    dst.flags &= ~ImageFlagBits::Dirty;
}

void TextureCache::PublishAliasWrite(ImageId image_id) {
    Image& image = slot_images[image_id];
    image.alias_generation = ++alias_generation;
    if (False(image.flags & ImageFlagBits::Aliased)) {
        return;
    }
    std::scoped_lock lock{mutex};
    AliasState& state = alias_states[image.info.guest_address];
    if (IsLiveImage(state.backing, state.backing_uid) &&
        !CanAlias(image, slot_images[state.backing])) {
        state.ResetAuthority();
    }
    state.members = std::max(state.members, 2u);
    if (state.writer == image_id && state.writer_uid == image.image_uid) {
        return;
    }
    if (IsLiveImage(state.backing, state.backing_uid)) {
        const ImageInfo& backing = slot_images[state.backing].info;
        const std::optional extent = GetAliasCopyExtent(image.info, backing);
        if (extent && Covers(*extent, backing)) {
            state.backing = image_id, state.backing_uid = image.image_uid;
        } else {
            state.writer = image_id, state.writer_uid = image.image_uid;
        }
    } else {
        state.backing = image_id, state.backing_uid = image.image_uid;
    }
}

void TextureCache::InvalidateAlias(Image& image) {
    image.alias_generation = 0;
    if (True(image.flags & ImageFlagBits::Aliased)) {
        if (const auto it = alias_states.find(image.info.guest_address); it != alias_states.end()) {
            it.value().ResetAuthority();
        }
    }
}

/// bbport: the guest memory a MaybeCpuDirty check compares, the same at marking and at
/// refresh (they hashed different ranges, the whole image and its first 8x8 pixels, so the
/// first check never matched). Such an image lies within the faulting page: cheap to hash
/// whole, and a CPU write past its first pixels still counts.
u64 TextureCache::MaybeDirtyHash(const Image& image) {
    return XXH3_64bits(std::bit_cast<const u8*>(image.info.guest_address), image.info.guest_size);
}

void TextureCache::MarkAsMaybeDirty(ImageId image_id, Image& image) {
    if (image.hash == 0) {
        // Initialize hash
        image.hash = MaybeDirtyHash(image);
    }
    image.flags |= ImageFlagBits::MaybeCpuDirty;
    UntrackImage(image_id);
}

void TextureCache::InvalidateMemory(VAddr addr, size_t size) {
    std::scoped_lock lock{mutex};
    const auto pages_start = PageManager::GetPageAddr(addr);
    const auto pages_end = PageManager::GetNextPageAddr(addr + size - 1);
    ForEachImageInRegion(pages_start, pages_end - pages_start, [&](ImageId image_id, Image& image) {
        const auto image_begin = image.info.guest_address;
        const auto image_end = image.info.guest_address + image.info.guest_size;
        if (image.Overlaps(addr, size)) {
            // Modified region overlaps image, so the image was definitely accessed by this fault.
            // Untrack the image, so that the range is unprotected and the guest can write freely.
            InvalidateAlias(image);
            image.flags |= ImageFlagBits::CpuDirty;
            UntrackImage(image_id);
        } else if (pages_end < image_end) {
            // This page access may or may not modify the image.
            // We should not mark it as dirty now. If it really was modified
            // it will receive more invalidations on its other pages.
            // Remove tracking from this page only.
            UntrackImageHead(image_id);
        } else if (image_begin < pages_start) {
            // This page access does not modify the image but the page should be untracked.
            // We should not mark this image as dirty now. If it really was modified
            // it will receive more invalidations on its other pages.
            UntrackImageTail(image_id);
        } else {
            // Image begins and ends on this page so it can not receive any more invalidations.
            // We will check it's hash later to see if it really was modified.
            MarkAsMaybeDirty(image_id, image);
        }
    });
}

void TextureCache::RefreshFillAlias(VAddr address, u64 size) {
    std::scoped_lock lock{mutex};
    const ImageId image_id = FindImageFromRange(address, size, false);
    if (!image_id) {
        return;
    }
    Image& image = slot_images[image_id];
    if (image.info.guest_size != size || image.info.props.is_depth || image.info.num_samples > 1) {
        return;
    }
    // The guest-memory hash shortcut would veto this GPU-side refresh; drop the bit.
    image.flags &= ~ImageFlagBits::MaybeCpuDirty;
    image.flags |= ImageFlagBits::GpuDirty;
    force_refresh_once = true;
    RefreshImage(image);
    force_refresh_once = false;
}

bool TextureCache::FillNowEnabled() {
    static const bool on = [] {
        const char* env = std::getenv("LBP3_F85"); // lbp3 F85: default on (Seth OK), =0 off
        const bool enabled = !env || env[0] != '0';
        std::printf("F85 FILLNOW: %s (LBP3_F85)\n", enabled ? "on" : "off");
        return enabled;
    }();
    return on;
}

void TextureCache::ApplyFullFill(VAddr address, u64 size, bool on_gfx) {
    // lbp3: lbp3 F85. LBP3 clears its UI panel layer (0x109e7e0000 at 4K, the SMAA target of
    // the same frame) with a zero fill, draws the moving menu panels into it and composites it
    // blurred over the scene target (ps 4d3d6de4, premultiplied over, alpha added). The
    // mid-frame deferral (RefreshImage: written this frame) kept the clear for the next frame,
    // so the panels were drawn over the SMAA'd scene with alpha ~1 and the composite laid that
    // over the whole frame: the post (bloom, 1.3x, vignette) switched off while menus move.
    //
    // lbp3: lbp3 F85b. Only a fill of exactly one image's memory (same start, same size) on the
    // graphics queue: that is a clear of that render target, in stream order, as on the PS4.
    // The first rule (any image wholly inside the range) also cleared what the game keeps in
    // the same memory at other times: LBP3 draws 16 512x256 "reveal" tiles into the first
    // 8 MiB of 0x109e7e0000 (MRT, main vs 8af210a5, read back as one 512x4096 texture) and a
    // 256x8192 volume target over it. The resolution patch makes the region's fills 4K-sized
    // (0x1fe0000) while those images keep their 1080p-era sizes, so the tiles were cleared
    // twice per present mid-frame (~600 / 5 s each) and the Introduction's expanding reveal
    // circles glitched or vanished. LBP3_F85=2: the old any-image-inside rule (A/B).
    static const bool any_inside = [] {
        const char* env = std::getenv("LBP3_F85");
        return env && env[0] == '2';
    }();
    if (!on_gfx && !any_inside) {
        return;
    }
    static std::atomic<u64> applied{0}, gfx{0};
    static std::atomic<s64> last_report{0};
    std::scoped_lock lock{mutex};
    const u64 epoch = frame_epoch.load(std::memory_order_relaxed);
    boost::container::small_vector<ImageId, 4> ids;
    ForEachImageInRegion(address, size, [&](ImageId id, Image& image) {
        const bool exact = image.info.guest_address == address && image.info.guest_size == size;
        if ((exact || any_inside) && image.info.guest_address >= address &&
            image.info.guest_address + image.info.guest_size <= address + size &&
            image.fill_pending && image.info.num_samples == 1 &&
            False(image.flags & ImageFlagBits::Aliased) &&
            (image.flags & ImageFlagBits::Dirty) == ImageFlagBits::GpuDirty &&
            True(image.flags & ImageFlagBits::GpuModified) &&
            image.last_gpu_write_epoch == epoch) {
            ids.push_back(id);
        }
    });
    // lbp3 F85b diagnostics (LBP3_F85_LOG=1): which images FILLNOW clears, per 5 s.
    static const bool log = [] {
        const char* env = std::getenv("LBP3_F85_LOG");
        return env && env[0] == '1';
    }();
    if (log) {
        static std::mutex log_mutex;
        static std::map<std::tuple<VAddr, u32, u32, u32, VAddr, u64, u32, bool, u64>, u64> seen;
        static auto last = std::chrono::steady_clock::now();
        std::scoped_lock lk{log_mutex};
        for (const ImageId id : ids) {
            const Image& image = slot_images[id];
            ++seen[{image.info.guest_address, image.info.size.width, image.info.size.height,
                    u32(image.info.pixel_format), address, size, image.fill_value, on_gfx,
                    image.info.guest_size}];
        }
        if (std::chrono::steady_clock::now() - last >= std::chrono::seconds(5)) {
            last = std::chrono::steady_clock::now();
            for (const auto& [k, n] : seen) {
                const auto& [ia, w, h, fmt, fa, fs, v, g, ib] = k;
                std::printf("F85 FILLNOW img %#llx %ux%u fmt %u bytes %#llx | fill %#llx+%#llx "
                            "value %#x %s%s | %llu\n",
                            (unsigned long long)ia, w, h, fmt, (unsigned long long)ib, (unsigned long long)fa,
                            (unsigned long long)fs, v, g ? "gfx" : "compute",
                            ia == fa ? " same-start" : "", (unsigned long long)n);
            }
            seen.clear();
        }
    }
    for (const ImageId id : ids) {
        Image& image = slot_images[id];
        force_refresh_once = true;
        RefreshImage(image); // F36: a clear to the fill value (or the arena, which holds it)
        force_refresh_once = false;
        image.last_gpu_write_epoch = epoch;
        F85Op(image, 'N');
        applied.fetch_add(1, std::memory_order_relaxed);
        if (on_gfx) {
            gfx.fetch_add(1, std::memory_order_relaxed);
        }
    }
    const s64 now = std::chrono::duration_cast<std::chrono::seconds>(
                        std::chrono::steady_clock::now().time_since_epoch())
                        .count();
    if (!ids.empty() && now - last_report.load(std::memory_order_relaxed) >= 5) {
        last_report.store(now, std::memory_order_relaxed);
        std::printf("F85 FILLNOW: %llu fills applied in stream so far (%llu on the gfx queue)\n",
                    (unsigned long long)applied.load(), (unsigned long long)gfx.load());
    }
}

namespace {
/// lbp3 (F36 diagnostics): LBP3_REFRESH_TRACE=1 logs why large images (>= 4 MiB) are refreshed
/// from guest memory: the GPU writes that marked them GpuDirty (source shader hash, 0xc0b7 = a
/// buffer copy) and every upload, summed per image every ~5 s.
bool RefreshTrace() {
    static const bool on = [] {
        const char* env = std::getenv("LBP3_REFRESH_TRACE");
        return env && env[0] == '1';
    }();
    return on;
}
struct RefreshTraceStats {
    std::mutex m;
    std::map<std::tuple<u64, u64, u64, u64>, u64> invalidations; // image, source, write addr, write size
    std::map<std::pair<u64, u32>, u64> uploads;                  // image, flags
    std::map<u64, u64> deferred; // lbp3 F81: image, refreshes put off to the next frame
    std::chrono::steady_clock::time_point last = std::chrono::steady_clock::now();
};
RefreshTraceStats& TraceStats() {
    static RefreshTraceStats s;
    return s;
}
void RefreshTraceReport() {
    auto& s = TraceStats();
    const auto now = std::chrono::steady_clock::now();
    if (now - s.last < std::chrono::seconds(5)) {
        return;
    }
    s.last = now;
    std::printf("RefreshTrace: %zu invalidation keys, %zu upload keys\n", s.invalidations.size(),
                s.uploads.size());
    for (const auto& [k, n] : s.invalidations) {
        std::printf("RefreshTrace:  inval image %#llx by %#llx write %#llx+%#llx x%llu\n",
                    (unsigned long long)std::get<0>(k), (unsigned long long)std::get<1>(k),
                    (unsigned long long)std::get<2>(k), (unsigned long long)std::get<3>(k),
                    (unsigned long long)n);
    }
    for (const auto& [k, n] : s.uploads) {
        std::printf("RefreshTrace:  upload image %#llx flags %#x x%llu\n",
                    (unsigned long long)k.first, k.second, (unsigned long long)n);
    }
    for (const auto& [k, n] : s.deferred) {
        std::printf("RefreshTrace:  deferred image %#llx x%llu\n", (unsigned long long)k,
                    (unsigned long long)n);
    }
    s.invalidations.clear();
    s.uploads.clear();
    s.deferred.clear();
}

/// lbppc (diagnostics, LBPPC_IMAGE_SYNC_TRACE=1): which buffer writes reach which images under
/// BufferWriteImageSync ('W' written back before the write, 'M' marked to reload after it) and
/// which images then reload ('R', with the shader that last marked them), summed and printed
/// every 30 s, largest first.
struct ImageSyncTraceStats {
    std::mutex m;
    // kind, shader, write address, write size, image address, image bytes, w | h << 16, format
    std::map<std::tuple<char, u64, u64, u64, u64, u64, u32, u32>, u64> counts;
    std::unordered_map<u64, std::pair<u64, std::pair<u64, u64>>> last_marker; // image -> shader, write
    std::chrono::steady_clock::time_point last = std::chrono::steady_clock::now();
};
ImageSyncTraceStats& SyncTrace() {
    static ImageSyncTraceStats s;
    return s;
}
} // namespace

bool TextureCache::ImageSyncTraceOn() {
    static const bool on = [] {
        const char* env = std::getenv("LBPPC_IMAGE_SYNC_TRACE");
        return env && env[0] == '1';
    }();
    return on;
}

void TextureCache::ImageSyncTraceNote(char kind, u64 shader, VAddr write_address, u64 write_size,
                                      const Image& image) {
    auto& s = SyncTrace();
    std::scoped_lock lk{s.m};
    if (kind == 'M') {
        s.last_marker[image.info.guest_address] = {shader, {write_address, write_size}};
    } else if (kind == 'R') {
        const auto it = s.last_marker.find(image.info.guest_address);
        if (it != s.last_marker.end()) {
            shader = it->second.first;
            write_address = it->second.second.first;
            write_size = it->second.second.second;
        }
    }
    ++s.counts[{kind, shader, write_address, write_size, image.info.guest_address,
                image.info.guest_size, image.info.size.width | (image.info.size.height << 16),
                u32(image.info.pixel_format)}];
}

void TextureCache::ImageSyncTraceReport() {
    auto& s = SyncTrace();
    std::scoped_lock lk{s.m};
    const auto now = std::chrono::steady_clock::now();
    if (now - s.last < std::chrono::seconds(30)) {
        return;
    }
    s.last = now;
    std::vector<std::pair<u64, decltype(s.counts)::key_type>> rows; // bytes, key
    for (const auto& [k, n] : s.counts) {
        rows.push_back({n * std::get<5>(k), k});
    }
    std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::printf("ImageSyncTrace: %zu keys in 30 s (largest 40 by bytes)\n", rows.size());
    for (size_t i = 0; i < rows.size() && i < 40; ++i) {
        const auto& k = rows[i].second;
        const u32 wh = std::get<6>(k);
        std::printf("ImageSyncTrace:  %c cs %016llx write %#llx+%#llx image %#llx %ux%u fmt %u "
                    "%llu KB x%llu = %llu MB\n",
                    std::get<0>(k), (unsigned long long)std::get<1>(k),
                    (unsigned long long)std::get<2>(k), (unsigned long long)std::get<3>(k),
                    (unsigned long long)std::get<4>(k), wh & 0xffff, wh >> 16, std::get<7>(k),
                    (unsigned long long)(std::get<5>(k) >> 10),
                    (unsigned long long)(rows[i].first / std::max<u64>(std::get<5>(k), 1)),
                    (unsigned long long)(rows[i].first >> 20));
    }
    s.counts.clear();
}

void TextureCache::InvalidateMemoryFromGPU(VAddr address, size_t max_size, u64 source) {
    // Partial buffer writes still need the image's untouched bytes in guest memory.
    ResolveReadbacks(address, max_size, true, ReadbackSource::GpuPartialWrite);
    std::scoped_lock lock{mutex};
    ForEachImageInRegion(address, max_size, [&](ImageId image_id, Image& image) {
        // Every image the write covers is stale, not only one starting at the same address: a
        // title can regenerate a region and sample views that begin further into it.
        if (image.info.guest_address + image.info.guest_size <= address ||
            image.info.guest_address >= address + max_size) {
            return;
        }
        // Ensure image is reuploaded when accessed again.
        if (RefreshTrace() && image.info.guest_size >= (4u << 20)) {
            auto& s = TraceStats();
            std::scoped_lock lk{s.m};
            ++s.invalidations[{image.info.guest_address, source, address, max_size}];
        }
        InvalidateAlias(image);
        image.flags |= ImageFlagBits::GpuDirty;
        image.fill_pending = false;
    });
}

namespace {
/// LBP3_FILL_CLEAR=0 (or toggle bit FillClear) refreshes filled images by a buffer copy again.
bool FillClearEnabled() {
    static const bool on = [] {
        const char* env = std::getenv("LBP3_FILL_CLEAR");
        return !(env && env[0] == '0');
    }();
    return on && TextureCache::TheirFillMatch() && !Lbp3Toggle::Disabled(Lbp3Toggle::FillClear);
}

/// The clear colour that writes the raw dword `value` into every texel of `format`, for the
/// formats where that is exact; zero works for every colour format.
bool FillClearColor(vk::Format format, u32 num_bits, u32 value, vk::ClearColorValue& out) {
    out = vk::ClearColorValue{std::array<float, 4>{0.0f, 0.0f, 0.0f, 0.0f}};
    if (value == 0) {
        return true;
    }
    if (num_bits != 32) {
        return false;
    }
    const auto byte = [value](u32 i) { return float((value >> (8 * i)) & 0xff) / 255.0f; };
    switch (format) {
    case vk::Format::eR8G8B8A8Unorm:
        out.float32 = std::array<float, 4>{byte(0), byte(1), byte(2), byte(3)};
        return true;
    case vk::Format::eB8G8R8A8Unorm:
        out.float32 = std::array<float, 4>{byte(2), byte(1), byte(0), byte(3)};
        return true;
    case vk::Format::eR32Uint:
        out.uint32 = std::array<u32, 4>{value, 0, 0, 0};
        return true;
    case vk::Format::eR32Sint:
        out.int32 = std::array<s32, 4>{s32(value), 0, 0, 0};
        return true;
    case vk::Format::eR32Sfloat:
        out.float32 = std::array<float, 4>{std::bit_cast<float>(value), 0.0f, 0.0f, 0.0f};
        return true;
    default:
        return false;
    }
}
} // namespace

void TextureCache::NoteSurfaceFill(VAddr address, u64 size, u32 value) {
    if (F85Trace()) { // lbp3 F85 trace: a full-mask fill wrote this image's memory
        std::scoped_lock lock{mutex};
        ForEachImageInRegion(address, size, [&](ImageId, Image& image) {
            if (image.info.guest_address < address + size &&
                address < image.info.guest_address + image.info.guest_size) {
                F85Op(image, 'f');
            }
        });
    }
    if (!FillClearEnabled()) {
        return;
    }
    std::scoped_lock lock{mutex};
    ForEachImageInRegion(address, size, [&](ImageId, Image& image) {
        // Every dword of an image inside the filled range holds the value (one fill may cover
        // several targets: LBP3 also fills a 64 MiB range holding three of them).
        if (image.info.guest_address >= address &&
            image.info.guest_address + image.info.guest_size <= address + size) {
            image.fill_pending = true;
            image.fill_value = value;
        }
    });
}

// lbp3: lbp3 F80 FILLKEEP. F36 clears an image only when a full-mask fill covered all of it
// since its last refresh. Two 4K targets per present missed that and were re-uploaded from
// the arena (~1 ms GPU at 4K): one is reset by an alpha-only fill (mask 0xff000000) and
// never fully filled, one is larger than its fill (the guest's fill size for it was not
// raised by the 4K patch). The upload copies the arena, so what the image gets is decided by
// the arena alone. This tracks arena ranges known to hold one dword value: seeded from guest
// memory when the range is synchronized into the arena for the first time, rewritten by
// each fill ((mask & value) | (~mask & old), the shader's own formula), dropped by any other
// arena write. RefreshImage then clears to that value, the same bytes as the upload.
bool TextureCache::FillKeepEnabled() {
    static const bool on = [] {
        const char* env = std::getenv("LBP3_FILL_KEEP"); // lbp3 F80: default on (Seth OK), =0 off
        return !env || env[0] != '0';
    }();
    return on && TheirFillMatch();
}

namespace {
std::atomic<u64> g_fill_keep_clears{0};
constexpr size_t MaxUniformRanges = 64;
} // namespace

bool TextureCache::UniformCoverLocked(VAddr begin, VAddr end, u32& value,
                                      std::vector<std::pair<VAddr, VAddr>>* gaps) {
    // The known ranges overlapping [begin, end) must agree on one value; `gaps` gets the parts
    // none of them covers (without `gaps`, there must be none).
    boost::container::small_vector<std::pair<VAddr, VAddr>, 8> parts;
    bool have_value = false;
    for (const auto& r : uniform_ranges) {
        if (r.end <= begin || r.begin >= end) {
            continue;
        }
        if (have_value && r.value != value) {
            return false;
        }
        value = r.value;
        have_value = true;
        parts.emplace_back(std::max(r.begin, begin), std::min(r.end, end));
    }
    std::sort(parts.begin(), parts.end());
    VAddr at = begin;
    for (const auto& [b, e] : parts) {
        if (b > at) {
            if (!gaps) {
                return false;
            }
            gaps->emplace_back(at, b);
        }
        at = std::max(at, e);
    }
    if (at < end) {
        if (!gaps) {
            return false;
        }
        gaps->emplace_back(at, end);
    }
    return have_value || gaps;
}

void TextureCache::BeginSurfaceFill(VAddr address, u64 size, u32 mask, u32 value) {
    if (!FillKeepEnabled() || !FillClearEnabled()) {
        return;
    }
    // Seeding: an image the fill touches whose arena contents are not all known. Its parts no
    // known range covers qualify when the GPU never wrote them: the arena gets guest memory
    // there (copied in now, the copy a later use would make), so the scanned words are what
    // it holds. Up to 16 tries per image address.
    boost::container::small_vector<std::pair<VAddr, u64>, 4> seeds;
    {
        std::scoped_lock lock{mutex};
        ForEachImageInRegion(address, size, [&](ImageId, Image& image) {
            const VAddr begin = image.info.guest_address;
            const u64 bytes = image.info.guest_size;
            if (begin + bytes <= address || begin >= address + size || bytes == 0 ||
                bytes > 0x40000000ull || (begin | bytes) % 4 != 0) {
                return;
            }
            seeds.emplace_back(begin, bytes);
        });
    }
    auto* memory = Core::Memory::Instance();
    for (const auto& [begin, bytes] : seeds) {
        const VAddr end = begin + bytes;
        std::vector<std::pair<VAddr, VAddr>> gaps;
        u32 known = 0;
        {
            std::scoped_lock lk{arena_mutex};
            if (!UniformCoverLocked(begin, end, known, &gaps) || gaps.empty()) {
                continue; // mixed known values, or nothing to seed
            }
            auto it = std::find_if(fill_seeded.begin(), fill_seeded.end(),
                                   [&](const auto& e) { return e.first == begin; });
            if (it == fill_seeded.end()) {
                if (fill_seeded.size() >= 1024) {
                    continue;
                }
                fill_seeded.emplace_back(begin, 0);
                it = fill_seeded.end() - 1;
            }
            if (it->second >= 16) {
                continue;
            }
            ++it->second;
        }
        bool ok = true;
        for (const auto& [gb, ge] : gaps) {
            ok = ok && memory->IsValidMapping(gb, ge - gb) &&
                 !buffer_cache.IsRegionGpuModified(gb, ge - gb);
        }
        if (!ok) {
            continue;
        }
        for (const auto& [gb, ge] : gaps) {
            buffer_cache.SynchronizeArenaRange(gb, static_cast<u32>(ge - gb));
        }
        const bool have_known = gaps.size() != 1 || gaps[0] != std::pair<VAddr, VAddr>{begin, end};
        const u32 first = have_known ? known : *reinterpret_cast<const u32*>(gaps[0].first);
        for (const auto& [gb, ge] : gaps) {
            const u32* words = reinterpret_cast<const u32*>(gb);
            for (u64 i = 0, n = (ge - gb) / 4; i < n && ok; ++i) {
                ok = words[i] == first;
            }
        }
        std::printf("FillKeep: seed %#llx+%#llx (%zu parts from guest memory) %s %#x\n",
                    (unsigned long long)begin, (unsigned long long)bytes, gaps.size(),
                    ok ? "uniform" : "mixed", first);
        if (!ok) {
            continue;
        }
        std::scoped_lock lk{arena_mutex};
        // The copies above leave the known parts alone; check they are still there.
        u32 still = 0;
        std::vector<std::pair<VAddr, VAddr>> gaps2;
        if (!UniformCoverLocked(begin, end, still, &gaps2) || gaps2 != gaps ||
            (have_known && still != known)) {
            continue;
        }
        for (const auto& [gb, ge] : gaps) {
            if (uniform_ranges.size() < MaxUniformRanges) {
                uniform_ranges.push_back({gb, ge, first});
            }
        }
        uniform_range_count.store(u32(uniform_ranges.size()), std::memory_order_relaxed);
    }
    std::scoped_lock lk{arena_mutex};
    active_fill = {address, size, mask, value, true};
}

void TextureCache::EndSurfaceFill(bool applied) {
    std::scoped_lock lk{arena_mutex};
    if (!active_fill.active) {
        return;
    }
    const ActiveFill fill = active_fill;
    active_fill.active = false;
    const VAddr begin = fill.address;
    const VAddr end = fill.address + fill.size;
    bool have_exact = false;
    for (auto it = uniform_ranges.begin(); it != uniform_ranges.end();) {
        if (it->end <= begin || it->begin >= end) {
            ++it;
            continue;
        }
        const u32 next = (fill.mask & fill.value) | (~fill.mask & it->value);
        if (applied && it->begin >= begin && it->end <= end) {
            it->value = next; // every dword of the range went through the fill
            have_exact |= it->begin == begin && it->end == end;
            ++it;
        } else if (applied && next == it->value) {
            ++it; // partly covered, but the fill wrote the value the range already had
        } else {
            it = uniform_ranges.erase(it);
        }
    }
    if (applied && fill.mask == 0xffffffffU && !have_exact &&
        uniform_ranges.size() < MaxUniformRanges) {
        uniform_ranges.push_back({begin, end, fill.value});
    }
    uniform_range_count.store(u32(uniform_ranges.size()), std::memory_order_relaxed);
    if (RefreshTrace()) {
        static auto last = std::chrono::steady_clock::now();
        const auto now = std::chrono::steady_clock::now();
        if (now - last >= std::chrono::seconds(5)) {
            last = now;
            std::printf("FillKeep: %llu clears, %zu known ranges\n",
                        (unsigned long long)g_fill_keep_clears.exchange(0),
                        uniform_ranges.size());
            for (const auto& r : uniform_ranges) {
                std::printf("FillKeep:  %#llx-%#llx = %#x\n", (unsigned long long)r.begin,
                            (unsigned long long)r.end, r.value);
            }
        }
    }
}

void TextureCache::NoteArenaWrite(VAddr address, u64 size) {
    if (masked_record_count.load(std::memory_order_relaxed) != 0 && size != 0) {
        std::scoped_lock lk{arena_mutex}; // lbp3 F113 MASKSKIP
        std::erase_if(masked_records, [&](const MaskedArenaRecord& r) {
            return r.begin < address + size && address < r.end;
        });
        masked_record_count.store(u32(masked_records.size()), std::memory_order_relaxed);
    }
    if (uniform_range_count.load(std::memory_order_relaxed) == 0 || size == 0) {
        return;
    }
    std::scoped_lock lk{arena_mutex};
    std::erase_if(uniform_ranges, [&](const UniformArenaRange& r) {
        return r.begin < address + size && address < r.end;
    });
    uniform_range_count.store(u32(uniform_ranges.size()), std::memory_order_relaxed);
}

void TextureCache::NoteArenaShaderWrite(VAddr address, u64 size) {
    if ((uniform_range_count.load(std::memory_order_relaxed) == 0 &&
         masked_record_count.load(std::memory_order_relaxed) == 0) ||
        size == 0) {
        return;
    }
    {
        std::scoped_lock lk{arena_mutex};
        // The fill's own destination: EndSurfaceFill applies it.
        if (active_fill.active && active_fill.address == address && active_fill.size == size) {
            return;
        }
    }
    NoteArenaWrite(address, size);
}

// lbppc: on by default, as LittleBigPlanet 3 PC 0.1.1's runner set it (LBP3_F113_MASKSKIP=1; LBPPC's run.py never
// did). LBPPC_F113_MASKSKIP=0 off, =2 verify only.
u32 TextureCache::MaskSkipMode() {
    static const u32 mode = [] {
        const char* env = std::getenv("LBPPC_F113_MASKSKIP");
        const u32 v = !env || !env[0] ? 1u : env[0] == '1' || env[0] == '2' ? u32(env[0] - '0') : 0u;
        std::printf("F113 MASKSKIP: %s (LBPPC_F113_MASKSKIP)\n",
                    v == 1 ? "on" : v == 2 ? "verify only" : "off");
        return v;
    }();
    return mode;
}

bool TextureCache::MaskedArenaHolds(VAddr address, u64 size, u32 mask, u32 value) {
    if (masked_record_count.load(std::memory_order_relaxed) == 0) {
        return false;
    }
    std::scoped_lock lk{arena_mutex};
    for (const auto& r : masked_records) {
        if (r.begin == address && r.end == address + size && (r.mask & mask) == mask &&
            (r.value & mask) == (value & mask)) {
            return true;
        }
    }
    return false;
}

void TextureCache::NoteMaskedArenaFill(VAddr address, u64 size, u32 mask, u32 value,
                                       bool written) {
    if (!MaskSkipMode() || size == 0) {
        return;
    }
    std::scoped_lock lk{arena_mutex};
    const VAddr end = address + size;
    if (written) {
        // Bits under `mask` now hold `value` in the whole range: an overlapping record stays true
        // only where the fill wrote what it claims.
        std::erase_if(masked_records, [&](const MaskedArenaRecord& r) {
            if (r.end <= address || r.begin >= end) return false;
            const u32 both = r.mask & mask;
            const bool covered = r.begin >= address && r.end <= end;
            return !covered || (r.value & both) != (value & both);
        });
    }
    if (mask != 0xffffffffU) {
        bool have = false;
        for (auto& r : masked_records) {
            if (r.begin == address && r.end == end) {
                if (written) {
                    r.value = (r.value & ~mask) | (value & mask);
                    r.mask |= mask;
                }
                have = true;
            }
        }
        if (!have && written && masked_records.size() < 64) {
            masked_records.push_back({address, end, mask, value & mask});
        }
    }
    masked_record_count.store(u32(masked_records.size()), std::memory_order_relaxed);
}

bool TextureCache::ArenaUniform(VAddr begin, VAddr end, u32& value) {
    if (uniform_range_count.load(std::memory_order_relaxed) == 0) {
        return false;
    }
    std::scoped_lock lk{arena_mutex};
    return UniformCoverLocked(begin, end, value, nullptr);
}

bool TextureCache::FillMaskedEnabled() {
    static const bool on = [] {
        const char* env = std::getenv("LBP3_FILL_MASKED"); // lbp3 F81: default on (Seth OK), =0 off
        const bool enabled = !env || env[0] != '0';
        std::printf("FillMasked: %s (LBP3_FILL_MASKED)\n", enabled ? "on" : "off");
        return enabled;
    }();
    return on;
}

namespace {
// lbp3 F81: what happened to the masked fills (printed every ~5 s while FILLMASKED is on).
struct MaskedFillStats {
    std::atomic<u64> seen{0}, applied{0}, no_image{0}, partial{0}, several{0}, dirty{0},
        aliased{0}, layout{0}, lost{0};
    std::atomic<u64> total_applied{0};
    std::chrono::steady_clock::time_point last = std::chrono::steady_clock::now();
};
MaskedFillStats& MaskedStats() {
    static MaskedFillStats s;
    return s;
}
void MaskedFillReport() {
    auto& s = MaskedStats();
    const auto now = std::chrono::steady_clock::now();
    if (now - s.last < std::chrono::seconds(5)) {
        return;
    }
    s.last = now;
    std::printf("FillMasked: %llu masked fills, %llu applied to the image (total %llu); kept as "
                "buffer writes: %llu no image, %llu image not inside, %llu several images, "
                "%llu image to refresh, %llu aliased, %llu format/layout, %llu lost\n",
                (unsigned long long)s.seen.exchange(0), (unsigned long long)s.applied.exchange(0),
                (unsigned long long)s.total_applied.load(),
                (unsigned long long)s.no_image.exchange(0), (unsigned long long)s.partial.exchange(0),
                (unsigned long long)s.several.exchange(0), (unsigned long long)s.dirty.exchange(0),
                (unsigned long long)s.aliased.exchange(0), (unsigned long long)s.layout.exchange(0),
                (unsigned long long)s.lost.exchange(0));
}
/// 32-bit colour formats whose texel is the guest dword (an R32 uint view reads the same bits).
bool MaskedFillFormat(vk::Format format) {
    switch (format) {
    case vk::Format::eR8G8B8A8Unorm:
    case vk::Format::eR8G8B8A8Srgb:
    case vk::Format::eR8G8B8A8Snorm:
    case vk::Format::eR8G8B8A8Uint:
    case vk::Format::eR8G8B8A8Sint:
    case vk::Format::eB8G8R8A8Unorm:
    case vk::Format::eB8G8R8A8Srgb:
    case vk::Format::eR32Uint:
    case vk::Format::eR32Sint:
    case vk::Format::eR32Sfloat:
    case vk::Format::eR16G16Unorm:
    case vk::Format::eR16G16Snorm:
    case vk::Format::eR16G16Uint:
    case vk::Format::eR16G16Sint:
    case vk::Format::eR16G16Sfloat:
    case vk::Format::eA2B10G10R10UnormPack32:
    case vk::Format::eA2R10G10B10UnormPack32:
    case vk::Format::eB10G11R11UfloatPack32:
        return true;
    default:
        return false;
    }
}
} // namespace

// lbp3: lbp3 F85 trace (LBP3_F85_TRACE=1). Per guest present (OnGuestFlip, in stream order
// with the draws): the masked fills and what happened to them, the 60 fps present kind, the
// image the final composite (ps 5ed16706) sampled and the operations on its contents.
namespace {
struct F85Comp {
    u64 ps;
    u32 id;
    VAddr addr;
    u32 w, h;
    bool redirected;
    char op;
    u64 op_ps;
    u64 op_present;
    u64 fill_present;
    std::string since;
};
struct F85State {
    std::mutex m;
    std::deque<int> kinds;
    u32 fills = 0, applied = 0;
    std::string why;
    u32 fill_id = 0;
    VAddr fill_addr = 0;
    std::vector<F85Comp> comps;
};
F85State& F85S() {
    static F85State s;
    return s;
}
} // namespace

bool TextureCache::F85Trace() {
    static const bool on = [] {
        const char* env = std::getenv("LBP3_F85_TRACE");
        return env && env[0] == '1';
    }();
    return on;
}

void TextureCache::F85Op(Image& image, char op, u64 ps) {
    if (!F85Trace()) {
        return;
    }
    const u64 present = frame_epoch.load(std::memory_order_relaxed);
    const bool same_render = op == 'R' && image.f85_op == 'R' && image.f85_ps == ps;
    image.f85_op = op;
    image.f85_ps = ps;
    image.f85_present = present;
    if (op == 'F' || op == 'f') {
        image.f85_fill_present = present;
        image.f85_since_len = 0;
        if (op == 'f') {
            image.f85_since_fill[image.f85_since_len++] = 'f';
            image.f85_since_fill[image.f85_since_len++] = ' ';
        }
    } else if (image.f85_fill_present != ~0ull && !same_render &&
               image.f85_since_len + 11u < sizeof(image.f85_since_fill)) {
        // a run of one shader counts once; renders name their pixel shader (high dword)
        image.f85_since_len += u8(std::snprintf(
            image.f85_since_fill + image.f85_since_len, 11, op == 'R' ? "R%08x " : "%c ",
            op == 'R' ? u32(ps >> 32) : u32(op)));
    }
    image.f85_since_fill[image.f85_since_len] = 0;
}

void TextureCache::F85MaskedFill(VAddr address, u64 size, char result, ImageId target) {
    if (!F85Trace()) {
        return;
    }
    auto& s = F85S();
    std::scoped_lock lk{s.m};
    if (result != 'A') {
        ++s.fills;
        s.why.push_back(result);
        return;
    }
    ++s.applied;
    s.fill_id = target.index;
    s.fill_addr = address;
}

void TextureCache::F85Composite(u64 ps, ImageId image_id, bool redirected) {
    if (!F85Trace() || !slot_images.IsAllocated(image_id)) {
        return;
    }
    const Image& image = slot_images[image_id];
    auto& s = F85S();
    std::scoped_lock lk{s.m};
    for (const auto& c : s.comps) {
        if (c.ps == ps && c.id == image_id.index) {
            return;
        }
    }
    if (s.comps.size() >= 6) {
        return;
    }
    s.comps.push_back({ps, image_id.index, image.info.guest_address, image.info.size.width,
                       image.info.size.height, redirected, image.f85_op, image.f85_ps,
                       image.f85_present, image.f85_fill_present,
                       std::string(image.f85_since_fill, image.f85_since_len)});
}

void TextureCache::F85PushKind(int kind) {
    if (!F85Trace()) {
        return;
    }
    auto& s = F85S();
    std::scoped_lock lk{s.m};
    s.kinds.push_back(kind);
    if (s.kinds.size() > 64) {
        s.kinds.pop_front();
    }
}

void TextureCache::F85Present() {
    auto& s = F85S();
    std::scoped_lock lk{s.m};
    const u64 present = frame_epoch.load(std::memory_order_relaxed);
    char kind = '?';
    if (!s.kinds.empty()) {
        kind = char(s.kinds.front() & 0xff);
        if (!kind) {
            kind = '0';
        }
        s.kinds.pop_front();
    }
    std::string line = fmt::format("F85 p{} {} fill {}/{}{}{}", present, kind, s.applied,
                                   s.fills + s.applied, s.why.empty() ? "" : " why=", s.why);
    if (s.applied) {
        line += fmt::format(" img{}@{:x}", s.fill_id, s.fill_addr);
    }
    if (s.comps.empty()) {
        line += " | no composite";
    }
    for (const auto& c : s.comps) {
        const char* state = c.fill_present == present ? "zeroed"
                            : c.fill_present == ~0ull  ? "never-filled"
                                                       : "old-fill";
        line += fmt::format(" | ps{:08x} img{}@{:x} {}x{}{} {} last={}", c.ps >> 32, c.id, c.addr,
                            c.w, c.h, c.redirected ? " REDIRECTED" : "", state, c.op);
        if (c.op == 'R') {
            line += fmt::format(":{:x}", c.op_ps);
        }
        if (c.op_present != present) {
            line += fmt::format("@p{}", c.op_present);
        }
        if (c.fill_present != ~0ull) {
            line += fmt::format(" fill@p{} since=[{}]", c.fill_present, c.since);
        }
    }
    std::printf("%s\n", line.c_str());
    s.fills = s.applied = 0;
    s.why.clear();
    s.comps.clear();
}

ImageId TextureCache::MaskedFillTarget(VAddr address, u64 size) {
    auto& stats = MaskedStats();
    stats.seen.fetch_add(1, std::memory_order_relaxed);
    MaskedFillReport();
    ImageId target{};
    u32 count = 0;
    bool inside = true;
    {
        std::scoped_lock lock{mutex};
        ForEachImageInRegion(address, size, [&](ImageId image_id, Image& image) {
            if (image.info.guest_address + image.info.guest_size <= address ||
                image.info.guest_address >= address + size) {
                return;
            }
            ++count;
            inside &= image.info.guest_address >= address &&
                      image.info.guest_address + image.info.guest_size <= address + size;
            target = image_id;
        });
    }
    if (count == 0) {
        stats.no_image.fetch_add(1, std::memory_order_relaxed);
        F85MaskedFill(address, size, 'n', {});
        return {};
    }
    if (!inside) {
        stats.partial.fetch_add(1, std::memory_order_relaxed);
        F85MaskedFill(address, size, 'p', {});
        return {};
    }
    if (count != 1) {
        stats.several.fetch_add(1, std::memory_order_relaxed);
        F85MaskedFill(address, size, 's', {});
        return {};
    }
    const Image& image = slot_images[target];
    // The rendered contents must be in the image: nothing waiting to come from memory.
    if (True(image.flags & (ImageFlagBits::Dirty | ImageFlagBits::MaybeCpuDirty)) ||
        False(image.flags & ImageFlagBits::GpuModified) || image.fill_pending) {
        stats.dirty.fetch_add(1, std::memory_order_relaxed);
        F85MaskedFill(address, size, 'd', {});
        return {};
    }
    if (True(image.flags & ImageFlagBits::Aliased)) {
        stats.aliased.fetch_add(1, std::memory_order_relaxed);
        F85MaskedFill(address, size, 'a', {});
        return {};
    }
    if (image.info.props.is_depth || image.info.props.is_block || image.info.num_bits != 32 ||
        image.info.num_samples != 1 || image.info.resources.levels != 1 ||
        image.info.resources.layers != 1 || image.info.type != AmdGpu::ImageType::Color2D ||
        !MaskedFillFormat(image.info.pixel_format) ||
        runtime.HostFormat(image) != image.info.pixel_format ||
        !(image.usage_flags & vk::ImageUsageFlagBits::eStorage) || !image.backing ||
        image.backing->num_samples != 1) {
        stats.layout.fetch_add(1, std::memory_order_relaxed);
        F85MaskedFill(address, size, 'l', {});
        return {};
    }
    return target;
}

bool TextureCache::ApplyMaskedFill(ImageId image_id, VAddr address, u64 size, u32 mask,
                                   u32 value) {
    auto& stats = MaskedStats();
    if (!slot_images.IsAllocated(image_id)) {
        stats.lost.fetch_add(1, std::memory_order_relaxed);
        F85MaskedFill(address, size, 'x', {});
        return true; // gone: nothing to reload
    }
    Image& image = slot_images[image_id];
    // The bindings invalidated it (GpuDirty from the fill's arena write); anything else that
    // turned up since the check above keeps the refresh.
    if (image.info.guest_address < address ||
        image.info.guest_address + image.info.guest_size > address + size ||
        True(image.flags & (ImageFlagBits::CpuDirty | ImageFlagBits::MaybeCpuDirty)) ||
        True(image.flags & ImageFlagBits::Aliased)) {
        stats.lost.fetch_add(1, std::memory_order_relaxed);
        F85MaskedFill(address, size, 'x', {});
        return false;
    }
    image.flags &= ~ImageFlagBits::GpuDirty;
    image.fill_pending = false;
    runtime.MaskFillImage(&image, mask, value);
    PublishAliasWrite(image_id);
    image.last_gpu_write_epoch = frame_epoch.load(std::memory_order_relaxed);
    // FILLKEEP models the arena; the image now differs from it, so nothing here is a known
    // value any more (a later refresh uploads instead of clearing).
    NoteArenaWrite(address, size);
    last_masked_image = image_id;
    F85Op(image, 'F');
    F85MaskedFill(address, size, 'A', image_id);
    stats.applied.fetch_add(1, std::memory_order_relaxed);
    stats.total_applied.fetch_add(1, std::memory_order_relaxed);
    return true;
}

void TextureCache::DiagMaskImage(ImageId image_id, u32 mask, u32 value) {
    if (!slot_images.IsAllocated(image_id)) {
        return;
    }
    runtime.MaskFillImage(&slot_images[image_id], mask, value); // lbp3 F82 diagnostics only
}

void TextureCache::BloomHold(ImageId image_id, bool store) { // lbp3: F96 BLOOMTICK
    if (slot_images.IsAllocated(image_id)) {
        runtime.BloomHold(&slot_images[image_id], store);
    }
}

bool TextureCache::FillSyncSkipEnabled() {
    static const bool on = [] {
        const char* env = std::getenv("LBPPC_FILL_SYNC_SKIP");
        const bool enabled = !(env && env[0] == '0');
        std::printf("Image sync: fill skip %s (LBPPC_FILL_SYNC_SKIP)\n", enabled ? "on" : "off");
        return enabled;
    }();
    return on;
}

void TextureCache::ImagesUnderBufferWrite(VAddr address, size_t size, bool not_in_buffer_only,
                                          boost::container::small_vector<ImageId, 16>& out,
                                          const SyncSkip& skip) {
    std::scoped_lock lock{mutex};
    ForEachImageInRegion(address, size, [&](ImageId image_id, Image& image) {
        if (!BufferCanHoldImage(image)) {
            return;
        }
        if (not_in_buffer_only && (False(image.flags & ImageFlagBits::NotInBuffer) ||
                                   True(image.flags & ImageFlagBits::Dirty))) {
            return;
        }
        if (ImageSyncSkipLeavesOut(skip, not_in_buffer_only, image_id, image.info.guest_address,
                                   image.info.guest_size)) {
            (not_in_buffer_only ? sync_skipped_writebacks : sync_skipped_reloads)
                .fetch_add(1, std::memory_order_relaxed);
            return;
        }
        if (ImageSyncTraceOn()) {
            ImageSyncTraceNote(not_in_buffer_only ? 'W' : 'M', image_sync_shader, address, size,
                               image);
        }
        out.push_back(image_id);
    });
    if (not_in_buffer_only) {
        std::sort(out.begin(), out.end(), [&](ImageId a, ImageId b) {
            return slot_images[a].gpu_write_seq < slot_images[b].gpu_write_seq;
        });
    }
}

void TextureCache::MarkImagesGpuDirty(std::span<const ImageId> ids) {
    std::scoped_lock lock{mutex};
    for (const ImageId id : ids) {
        Image& image = slot_images[id];
        if (True(image.flags & ImageFlagBits::Registered)) {
            image.flags |= ImageFlagBits::GpuDirty;
        }
    }
}

void TextureCache::UnmapMemory(VAddr cpu_addr, size_t size) {
    NoteArenaWrite(cpu_addr, size); // lbp3: lbp3 F80, a remapped range starts unknown
    CancelReadbacks(cpu_addr, size);
    std::scoped_lock lk{mutex};

    ImageIds deleted_images;
    ForEachImageInRegion(cpu_addr, size, [&](ImageId id, Image&) { deleted_images.push_back(id); });
    for (const ImageId id : deleted_images) {
        // TODO: Download image data back to host.
        FreeImage(id);
    }
}

ImageId TextureCache::ResolveDepthOverlap(const ImageInfo& requested_info, BindingType binding,
                                          ImageId cache_image_id) {
    auto& cache_image = slot_images[cache_image_id];

    if (!cache_image.info.props.is_depth && !requested_info.props.is_depth) {
        return {};
    }

    const bool stencil_match =
        requested_info.props.has_stencil == cache_image.info.props.has_stencil;
    const bool bpp_match = requested_info.num_bits == cache_image.info.num_bits;

    // If an image in the cache has less slices we need to expand it
    bool recreate = !cache_image.info.resources.Contains(requested_info.resources);

    switch (binding) {
    case BindingType::Texture:
        // The guest requires a depth sampled texture, but cache can offer only Rxf. Need to
        // recreate the image.
        recreate |= requested_info.props.is_depth && !cache_image.info.props.is_depth;
        // lbppc: a colour texture over a depth image in a format no depth or stencil view can take
        // (LBP3 samples its D32S8 buffer as R8G8B8A8): a view would be invalid (the GPU was lost
        // writing through it), so the depth bits are copied into a colour image of that format.
        recreate |= !requested_info.props.is_depth && cache_image.info.props.is_depth &&
                    !Vulkan::LiverpoolToVK::IsFormatDepthCompatible(requested_info.pixel_format) &&
                    !Vulkan::LiverpoolToVK::IsFormatStencilCompatible(requested_info.pixel_format);
        break;
    case BindingType::Storage:
        // If the guest is going to use previously created depth as storage, the image needs to be
        // recreated. (TODO: Probably a case with linear rgba8 aliasing is legit)
        recreate |= cache_image.info.props.is_depth;
        break;
    case BindingType::RenderTarget:
        // Render target can have only Rxf format. If the cache contains only Dx[S8] we need to
        // re-create the image.
        ASSERT(!requested_info.props.is_depth);
        recreate |= cache_image.info.props.is_depth;
        break;
    case BindingType::DepthTarget:
        // The guest has requested previously allocated texture to be bound as a depth target.
        // In this case we need to convert Rx float to a Dx[S8] as requested
        recreate |= !cache_image.info.props.is_depth;

        // The guest is trying to bind a depth target and cache has it. Need to be sure that aspects
        // and bpp match
        recreate |= cache_image.info.props.is_depth && !(stencil_match && bpp_match);
        break;
    default:
        break;
    }

    if (recreate) {
        static const bool alias_trace = [] {
            const char* env = std::getenv("LBP3_ALIAS_TRACE");
            return env && env[0] == '1';
        }();
        static std::atomic<u32> alias_trace_lines{0};
        if (alias_trace && alias_trace_lines.fetch_add(1) < 400) {
            std::printf("AliasTrace: recreate %#llx %s (depth %d) -> %s (depth %d) for binding %d, "
                        "frame epoch %llu\n",
                        (unsigned long long)requested_info.guest_address,
                        vk::to_string(cache_image.info.pixel_format).c_str(),
                        int(cache_image.info.props.is_depth),
                        vk::to_string(requested_info.pixel_format).c_str(),
                        int(requested_info.props.is_depth), int(binding),
                        (unsigned long long)frame_epoch.load(std::memory_order_relaxed));
        }
        auto new_info = requested_info;
        new_info.resources = std::max(requested_info.resources, cache_image.info.resources);
        new_info.UpdateSize();
        const auto new_image_id = InsertImage(new_info);
        RegisterImage(new_image_id);

        // Inherit image usage
        auto& new_image = slot_images[new_image_id];
        new_image.usage = cache_image.usage;
        if (new_info.num_samples == 1 &&
            (new_info.resources.layers > cache_image.info.resources.layers ||
             new_info.resources.levels > cache_image.info.resources.levels)) {
            RefreshImage(new_image);
        }
        new_image.flags &= ~ImageFlagBits::Dirty;
        // When creating a depth buffer through overlap resolution don't clear it on first use.
        new_image.info.meta_info.htile_clear_mask = 0;
        runtime.CopyColorAndDepth(&cache_image, &new_image);

        // Free the cache image.
        FreeImage(cache_image_id);
        return new_image_id;
    }

    // Will be handled by view
    return cache_image_id;
}

std::tuple<ImageId, int, int> TextureCache::ResolveOverlap(const ImageInfo& image_info,
                                                           BindingType binding,
                                                           ImageId cache_image_id,
                                                           ImageId merged_image_id) {
    static constexpr u64 NUM_FRAMES_BEFORE_REMOVAL = 32;

    auto& cache_image = slot_images[cache_image_id];
    const bool safe_to_delete =
        scheduler.CurrentTick() - cache_image.tick_accessed_last > NUM_FRAMES_BEFORE_REMOVAL;

    // Equal address
    if (image_info.guest_address == cache_image.info.guest_address) {
        const u32 lhs_block_size = image_info.num_bits * image_info.num_samples;
        const u32 rhs_block_size = cache_image.info.num_bits * cache_image.info.num_samples;
        if (image_info.BlockDim() != cache_image.info.BlockDim() ||
            lhs_block_size != rhs_block_size) {
            // Very likely this kind of overlap is caused by allocation from a pool.
            if (safe_to_delete) {
                FreeImage(cache_image_id);
            }
            return {merged_image_id, -1, -1};
        }

        if (const auto depth_image_id = ResolveDepthOverlap(image_info, binding, cache_image_id)) {
            return {depth_image_id, -1, -1};
        }

        // lbppc: a 2D colour target at a volume's address renders into its depth slices (LBP3's
        // lighting volumes): the volume is used through a 2D array view of those slices. Replacing it
        // each time lost what was drawn and cost every frame a new image and a copy.
        if (cache_image.info.type == AmdGpu::ImageType::Color3D &&
            image_info.type != AmdGpu::ImageType::Color3D &&
            image_info.size.width == cache_image.info.size.width &&
            image_info.size.height == cache_image.info.size.height &&
            image_info.resources.levels <= cache_image.info.resources.levels &&
            image_info.resources.layers <= cache_image.info.size.depth &&
            IsVulkanFormatCompatible(cache_image.info.pixel_format, image_info.pixel_format)) {
            return {cache_image_id, -1, -1};
        }
        // ...and a volume requested where its slices were drawn as a 2D target first grows from it.
        if (image_info.type == AmdGpu::ImageType::Color3D &&
            cache_image.info.type != AmdGpu::ImageType::Color3D &&
            image_info.size.width == cache_image.info.size.width &&
            image_info.size.height == cache_image.info.size.height &&
            cache_image.info.resources.layers <= image_info.size.depth &&
            image_info.guest_size >= cache_image.info.guest_size) {
            return {ExpandImage(image_info, cache_image_id), -1, -1};
        }

        // Compressed view of uncompressed image with same block size.
        if (image_info.props.is_block && !cache_image.info.props.is_block) {
            return {ExpandImage(image_info, cache_image_id), -1, -1};
        }

        if (VolumeServesSliceTargets(cache_image.info, image_info, binding, nullptr)) {
            ++volume_slice_targets; // lbp3 F44: 2D array target view of the volume
            return {merged_image_id ? merged_image_id : cache_image_id, -1, -1};
        }
        if (image_info.guest_size == cache_image.info.guest_size &&
            (image_info.type == AmdGpu::ImageType::Color3D ||
             cache_image.info.type == AmdGpu::ImageType::Color3D)) {
            if (TraceRegistrations()) {
                std::printf("REGEXPAND3D %llx want type %u layers %u depth %u binding %u; have type %u layers %u depth %u\n",
                            (unsigned long long)image_info.guest_address, u32(image_info.type),
                            image_info.resources.layers, image_info.size.depth, u32(binding),
                            u32(cache_image.info.type), cache_image.info.resources.layers,
                            cache_image.info.size.depth);
            }
            return {ExpandImage(image_info, cache_image_id), -1, -1};
        }

        const bool pow2_padding_only =
            image_info.props.is_pow2 != cache_image.info.props.is_pow2 &&
            image_info.tile_mode == cache_image.info.tile_mode &&
            image_info.size == cache_image.info.size &&
            image_info.pitch == cache_image.info.pitch && image_info.resources.levels == 1 &&
            cache_image.info.resources.levels == 1 && image_info.resources.layers == 1 &&
            cache_image.info.resources.layers == 1;

        // Size and resources are less than or equal, use image view.
        if (image_info.pixel_format != cache_image.info.pixel_format ||
            image_info.guest_size <= cache_image.info.guest_size || pow2_padding_only) {
            auto result_id = merged_image_id ? merged_image_id : cache_image_id;
            const auto& result_image = slot_images[result_id];
            const bool is_compatible =
                IsVulkanFormatCompatible(result_image.info.pixel_format, image_info.pixel_format);
            return {is_compatible ? result_id : ImageId{}, -1, -1};
        }

        // Size and resources are greater, expand the image.
        if (image_info.type == cache_image.info.type &&
            !cache_image.info.resources.Contains(image_info.resources)) {
            // Arrays built one layer per draw would expand and copy on every added layer, O(N^2)
            // per frame. Grow to the next power of two instead: intermediate counts are served by
            // a view of the allocated image, and views use the requested layer range, so the
            // headroom is never sampled.
            const bool pure_layer_growth =
                image_info.resources.levels == 1 && cache_image.info.resources.levels == 1 &&
                image_info.size == cache_image.info.size &&
                image_info.pixel_format == cache_image.info.pixel_format &&
                image_info.resources.layers > 0 &&
                (image_info.guest_size % image_info.resources.layers) == 0;
            if (pure_layer_growth) {
                const u32 per_layer = image_info.guest_size / image_info.resources.layers;
                const u32 cap = std::bit_ceil(image_info.resources.layers);
                // The whole allocation is tracked and uploaded, so the headroom must stay in mapped
                // memory.
                if (cap > image_info.resources.layers &&
                    Core::Memory::Instance()->IsValidMapping(image_info.guest_address,
                                                             u64(per_layer) * cap)) {
                    ImageInfo grown = image_info;
                    grown.resources.layers = cap;
                    grown.guest_size = per_layer * cap;
                    return {ExpandImage(grown, cache_image_id), -1, -1};
                }
            }
            return {ExpandImage(image_info, cache_image_id), -1, -1};
        }

        // Size is greater but resources are not, because the tiling mode is different.
        // Likely the address is reused for a image with a different tiling mode.
        if (image_info.tile_mode != cache_image.info.tile_mode) {
            if (safe_to_delete) {
                FreeImage(cache_image_id);
            }
            return {merged_image_id, -1, -1};
        }

        // Enhanced debug logging for unreachable case
        // Calculate expected size based on format and dimensions
        u64 expected_size =
            (static_cast<u64>(image_info.size.width) * static_cast<u64>(image_info.size.height) *
             static_cast<u64>(image_info.size.depth) * static_cast<u64>(image_info.num_bits) / 8);
        LOG_ERROR(Render_Vulkan,
                  "Unresolvable image overlap with equal memory address:\n"
                  "=== OLD IMAGE (cached) ===\n"
                  "  Address:        {:#x}\n"
                  "  Size:           {:#x} bytes\n"
                  "  Format:         {}\n"
                  "  Type:           {}\n"
                  "  Width:          {}\n"
                  "  Height:         {}\n"
                  "  Depth:          {}\n"
                  "  Pitch:          {}\n"
                  "  Mip levels:     {}\n"
                  "  Array layers:   {}\n"
                  "  Samples:        {}\n"
                  "  Tile mode:      {:#x}\n"
                  "  Block size:     {} bits\n"
                  "  Is block-comp:  {}\n"
                  "  Guest size:     {:#x}\n"
                  "  Last accessed:  tick {}\n"
                  "  Safe to delete: {}\n"
                  "  isPow2:         {}\n"
                  "  Alt tile:       {}\n"
                  "\n"
                  "=== NEW IMAGE (requested) ===\n"
                  "  Address:        {:#x}\n"
                  "  Size:           {:#x} bytes\n"
                  "  Format:         {}\n"
                  "  Type:           {}\n"
                  "  Width:          {}\n"
                  "  Height:         {}\n"
                  "  Depth:          {}\n"
                  "  Pitch:          {}\n"
                  "  Mip levels:     {}\n"
                  "  Array layers:   {}\n"
                  "  Samples:        {}\n"
                  "  Tile mode:      {:#x}\n"
                  "  Block size:     {} bits\n"
                  "  Is block-comp:  {}\n"
                  "  Guest size:     {:#x}\n"
                  "  isPow2:         {}\n"
                  "  Alt tile:       {}\n"
                  "\n"
                  "=== COMPARISON ===\n"
                  "  Same format:           {}\n"
                  "  Same type:             {}\n"
                  "  Same tile mode:        {}\n"
                  "  Same block size:       {}\n"
                  "  Same BlockDim:         {}\n"
                  "  Same pitch:            {}\n"
                  "  Same pow2:             {}\n"
                  "  Same alt tile:         {}\n"
                  "  Old resources <= new:  {} (old: {}, new: {})\n"
                  "  Old size <= new size:  {}\n"
                  "  Expected size (calc):  {} bytes\n"
                  "  Size ratio (new/expected): {:.2f}x\n"
                  "  Size ratio (new/old):  {:.2f}x\n"
                  "  Old vs expected diff:  {} bytes ({:+.2f}%)\n"
                  "  New vs expected diff:  {} bytes ({:+.2f}%)\n"
                  "  Merged image ID:       {}\n"
                  "  Binding type:          {}\n"
                  "  Current tick:          {}\n"
                  "  Age (ticks since last access): {}",

                  // Old image details
                  cache_image.info.guest_address, cache_image.info.guest_size,
                  vk::to_string(cache_image.info.pixel_format),
                  static_cast<int>(cache_image.info.type), cache_image.info.size.width,
                  cache_image.info.size.height, cache_image.info.size.depth, cache_image.info.pitch,
                  cache_image.info.resources.levels, cache_image.info.resources.layers,
                  cache_image.info.num_samples, static_cast<u32>(cache_image.info.tile_mode),
                  cache_image.info.num_bits, +cache_image.info.props.is_block,
                  cache_image.info.guest_size, cache_image.tick_accessed_last, safe_to_delete,
                  bool(cache_image.info.props.is_pow2), cache_image.info.alt_tile,

                  // New image details
                  image_info.guest_address, image_info.guest_size,
                  vk::to_string(image_info.pixel_format), static_cast<int>(image_info.type),
                  image_info.size.width, image_info.size.height, image_info.size.depth,
                  image_info.pitch, image_info.resources.levels, image_info.resources.layers,
                  image_info.num_samples, static_cast<u32>(image_info.tile_mode),
                  image_info.num_bits, image_info.props.is_block, image_info.guest_size,
                  bool(image_info.props.is_pow2), image_info.alt_tile,

                  // Comparison
                  (image_info.pixel_format == cache_image.info.pixel_format),
                  (image_info.type == cache_image.info.type),
                  (image_info.tile_mode == cache_image.info.tile_mode),
                  (image_info.num_bits == cache_image.info.num_bits),
                  (image_info.BlockDim() == cache_image.info.BlockDim()),
                  (image_info.pitch == cache_image.info.pitch),
                  (image_info.props.is_pow2 == cache_image.info.props.is_pow2),
                  (image_info.alt_tile == cache_image.info.alt_tile),
                  (cache_image.info.resources <= image_info.resources),
                  cache_image.info.resources.levels, image_info.resources.levels,
                  (cache_image.info.guest_size <= image_info.guest_size), expected_size,

                  // Size ratios
                  static_cast<double>(image_info.guest_size) / expected_size,
                  static_cast<double>(image_info.guest_size) / cache_image.info.guest_size,

                  // Difference between actual and expected sizes with percentages
                  static_cast<s64>(cache_image.info.guest_size) - static_cast<s64>(expected_size),
                  (static_cast<double>(cache_image.info.guest_size) / expected_size - 1.0) * 100.0,

                  static_cast<s64>(image_info.guest_size) - static_cast<s64>(expected_size),
                  (static_cast<double>(image_info.guest_size) / expected_size - 1.0) * 100.0,

                  merged_image_id.index, static_cast<int>(binding), scheduler.CurrentTick(),
                  scheduler.CurrentTick() - cache_image.tick_accessed_last);

        UNREACHABLE_MSG("Encountered unresolvable image overlap with equal memory address.");
    }

    // Right overlap, the image requested is a possible subresource of the image from cache.
    if (image_info.guest_address > cache_image.info.guest_address) {
        if (auto mip = image_info.MipOf(cache_image.info); mip >= 0) {
            if (auto slice = image_info.SliceOf(cache_image.info, mip); slice >= 0) {
                return {cache_image_id, mip, slice};
            }
        }

        // Image isn't a subresource but a chance overlap.
        if (safe_to_delete) {
            FreeImage(cache_image_id);
        }

        return {{}, -1, -1};
    } else {
        // Left overlap, the image from cache is a possible subresource of the image requested
        if (auto mip = cache_image.info.MipOf(image_info); mip >= 0) {
            if (auto slice = cache_image.info.SliceOf(image_info, mip); slice >= 0) {
                // We have a larger image created and a separate one, representing a subres of it
                // bound as render target. In this case we need to rebind render target.
                if (cache_image.binding.is_target) {
                    cache_image.binding.needs_rebind = 1u;
                    if (merged_image_id) {
                        GetImage(merged_image_id).binding.is_target = 1u;
                    }

                    FreeImage(cache_image_id);
                    return {merged_image_id, -1, -1};
                }

                // We need to have a larger, already allocated image to copy this one into
                if (merged_image_id) {
                    auto& merged_image = slot_images[merged_image_id];
                    runtime.CopyMip(&cache_image, &merged_image, mip, slice);
                    FreeImage(cache_image_id);
                }
            }
        }
    }

    return {merged_image_id, -1, -1};
}

// lbppc (debug, lights #9/#32): LBPPC_WATCH_ADDR=<hex>: each distinct use of an image at that address (by image
// uid and kind of use), so a draw target and a sampled texture that are different images show up.
static void WatchImage(const char* what, const Image& image, u32 slice, ImageId id) {
    static const VAddr watch = [] {
        const char* env = std::getenv("LBPPC_WATCH_ADDR");
        return env ? VAddr(std::strtoull(env, nullptr, 16)) : VAddr(0);
    }();
    if (!watch || image.info.guest_address != watch) {
        return;
    }
    static std::set<std::tuple<std::string, u64, u32>> seen;
    static u64 lines = 0;
    if (!seen.insert({what, image.image_uid, std::string(what) == "target" ? slice : 0u}).second || ++lines > 600) {
        return;
    }
    std::printf("Watch %#llx: %s uid %llu id %u type %d %ux%ux%u layers %u fmt %d tile %d size %#llx slice %u\n",
                (unsigned long long)watch, what, (unsigned long long)image.image_uid, id.index, int(image.info.type),
                image.info.size.width, image.info.size.height, image.info.size.depth, image.info.resources.layers,
                int(image.info.pixel_format), int(image.info.tile_mode), (unsigned long long)image.info.guest_size, slice);
}

ImageId TextureCache::ExpandImage(const ImageInfo& info, ImageId image_id) {
    const auto new_image_id = InsertImage(info);
    RegisterImage(new_image_id);

    auto& src_image = slot_images[image_id];
    auto& new_image = slot_images[new_image_id];

    RefreshImage(new_image);
    runtime.CopyImage(&src_image, &new_image);

    if (src_image.binding.is_bound || src_image.binding.is_target) {
        src_image.binding.needs_rebind = 1u;
    }

    FreeImage(image_id);
    TrackImage(new_image_id);
    return new_image_id;
}

/// bbport: a view never reaches past the image it resolved to. An overlap resolved to an
/// existing image with fewer mips or layers (same address, another format or a smaller size),
/// or a shader's constant mip index, left the descriptor's range beyond it: the barriers for
/// the range asserted (image.cpp GetBarriers, after travelling to another area) and the Vulkan
/// view was invalid. The first clamps are reported.
static void ClampViewRange(TextureCache::ImageDesc& desc, const Image& image) {
    // lbppc (merge G1, A3): LBPPC_VIEW_CLAMP=0 leaves views as their F44 volume path makes them.
    static const bool enabled = [] {
        const char* env = std::getenv("LBPPC_VIEW_CLAMP");
        return !(env && env[0] == '0');
    }();
    if (!enabled) {
        return;
    }
    auto& range = desc.view_info.range;
    // In u32 throughout: the counts are u16 since 1.9 (u32 before).
    const u32 levels = std::max<u32>(image.info.resources.levels, 1u);
    // lbppc (lights #9/#32): a 2D view of a volume (a render target drawn into one depth slice, as LBP3's
    // lighting volumes are) names a depth slice as its layer: a volume has as many as its depth at that
    // mip, not its one array layer. Clamping to that layer sent every slice's draw into slice 0.
    const bool volume_slices =
        image.info.props.is_volume && desc.view_info.type != AmdGpu::ImageType::Color3D;
    const u32 layers =
        volume_slices
            ? std::max<u32>(image.info.size.depth >> std::min<u32>(range.base.level, levels - 1), 1u)
            : std::max<u32>(image.info.resources.layers, 1u);
    if (u32(range.base.level) + range.extent.levels <= levels &&
        u32(range.base.layer) + range.extent.layers <= layers) {
        return;
    }
    static std::atomic<u32> reported{0};
    if (reported.fetch_add(1, std::memory_order_relaxed) < 8) {
        std::printf("Texture cache: view mips %u+%u layers %u+%u clamped to image %#llx "
                    "(%u mips, %u layers, %s; requested %s)\n",
                    range.base.level, range.extent.levels, range.base.layer, range.extent.layers,
                    (unsigned long long)image.info.guest_address, levels, layers,
                    vk::to_string(image.info.pixel_format).c_str(),
                    vk::to_string(desc.info.pixel_format).c_str());
    }
    const u32 level = std::min<u32>(range.base.level, levels - 1);
    const u32 layer = std::min<u32>(range.base.layer, layers - 1);
    range.base.level = static_cast<decltype(range.base.level)>(level);
    range.base.layer = static_cast<decltype(range.base.layer)>(layer);
    range.extent.levels = static_cast<decltype(range.extent.levels)>(
        std::clamp<u32>(range.extent.levels, 1u, levels - level));
    range.extent.layers = static_cast<decltype(range.extent.layers)>(
        std::clamp<u32>(range.extent.layers, 1u, layers - layer));
}

ImageId TextureCache::FindImage(ImageDesc& desc, bool exact_fmt) {
    const auto& info = desc.info;
    ASSERT(info.guest_address != 0);

    std::scoped_lock lock{mutex};

    u64 key_hash = info.guest_address ^ info.guest_size << 17 ^ u64(info.pixel_format) << 40 ^
                   u64(info.size.width) << 24 ^ info.size.height ^ u64(desc.type) << 58 ^
                   u64(exact_fmt) << 63;
    key_hash = (key_hash ^ key_hash >> 33) * 0xFF51AFD7ED558CCDull;
    key_hash = (key_hash ^ key_hash >> 33) * 0xC4CEB9FE1A85EC53ull;
    key_hash ^= key_hash >> 33;
    auto& cached = find_image_cache[key_hash % find_image_cache.size()];
    // An exact match stays valid while that image is registered with the same description;
    // resolved overlaps (views into other images) only until any image registration changes.
    const auto still_exact = [&] {
        if (cached.view_mip >= 0 || cached.view_slice >= 0 || !cached.image_id) {
            return false;
        }
        const Image& image = slot_images[cached.image_id];
        return True(image.flags & ImageFlagBits::Registered) &&
               image.info.guest_address == info.guest_address &&
               image.info.guest_size == info.guest_size && image.info.size == info.size &&
               image.info.pixel_format == info.pixel_format;
    };
    if ((cached.generation == registry_generation.load(std::memory_order_relaxed) || still_exact()) &&
        cached.address == info.guest_address &&
        cached.size == info.guest_size && cached.extent == info.size &&
        cached.format == info.pixel_format && cached.type == info.type &&
        cached.exact_fmt == exact_fmt && cached.binding == desc.type &&
        cached.levels == info.resources.levels && cached.layers == info.resources.layers &&
        !Lbp3Toggle::Disabled(Lbp3Toggle::FindImageCache)) {
        Image& image = slot_images[cached.image_id];
        if (image.info.props.is_depth && !info.props.is_depth && info.pixel_format == vk::Format::eR8G8B8A8Unorm) {
            std::printf("lbppc: FindImage cache hit gives depth for RGBA8\n");
        }
        image.tick_accessed_last = scheduler.CurrentTick();
        TouchImage(image);
        if (cached.view_mip > 0) {
            desc.view_info.range.base.level = cached.view_mip;
        }
        if (cached.view_slice > 0) {
            desc.view_info.range.base.layer = cached.view_slice;
        }
        ClampViewRange(desc, image);
        return cached.image_id;
    }

    ImageIds image_ids;
    ForEachImageInRegion(info.guest_address, info.guest_size,
                         [&](ImageId image_id, Image& image) { image_ids.push_back(image_id); });

    ImageId image_id{};

    // Check for a perfect match first
    for (const auto& cache_id : image_ids) {
        auto& cache_image = slot_images[cache_id];
        if (cache_image.info.guest_address != info.guest_address) {
            continue;
        }
        if (cache_image.info.guest_size != info.guest_size) {
            continue;
        }
        if (cache_image.info.size != info.size) {
            continue;
        }
        if (!IsVulkanFormatCompatible(cache_image.info.pixel_format, info.pixel_format) ||
            (cache_image.info.type != info.type && info.size != Extent3D{1, 1, 1})) {
            continue;
        }
        if (exact_fmt && info.pixel_format != cache_image.info.pixel_format) {
            continue;
        }
        // lbppc: a depth image is no match for a colour format that no depth or stencil view can
        // take: the overlap path converts it (ResolveDepthOverlap) instead of an invalid view.
        if (cache_image.info.props.is_depth && !info.props.is_depth &&
            !Vulkan::LiverpoolToVK::IsFormatDepthCompatible(info.pixel_format) &&
            !Vulkan::LiverpoolToVK::IsFormatStencilCompatible(info.pixel_format)) {
            continue;
        }
        image_id = cache_id;
    }

    // Try to resolve overlaps (if any)
    int view_mip{-1};
    int view_slice{-1};
    if (!image_id) {
        for (const auto& cache_id : image_ids) {
            view_mip = -1;
            view_slice = -1;

            const auto& merged_info = image_id ? slot_images[image_id].info : info;
            auto [overlap_image_id, overlap_view_mip, overlap_view_slice] =
                ResolveOverlap(merged_info, desc.type, cache_id, image_id);
            if (overlap_image_id) {
                image_id = overlap_image_id;
                view_mip = overlap_view_mip;
                view_slice = overlap_view_slice;
            }
        }
    }

    if (image_id) {
        Image& image_resolved = slot_images[image_id];
        if (exact_fmt && info.pixel_format != image_resolved.info.pixel_format) {
            // Cannot reuse this image as we need the exact requested format.
            image_id = {};
        } else if (!image_resolved.info.resources.Contains(info.resources) &&
                   VolumeServesSliceTargets(image_resolved.info, info, desc.type,
                                            &desc.view_info.range)) {
            // lbp3 F44 (LBP3): a volume (3D, created 2D-array compatible) is rendered slice by
            // slice as a 2D array target and sampled as 3D every frame. Dropping and re-creating
            // it on each switch cost 8 image creations + 8 full copies per present and reset
            // every binding memo (registry generation). Render through a 2D array view instead.
            ++volume_slice_targets;
        } else if (!image_resolved.info.resources.Contains(info.resources)) {
            const auto& resolved_info = image_resolved.info;
            // A volume rebuilt slice by slice alternates between a growing array view and a 3D view
            // of the same memory. When the array build restarts, the stale 3D image cannot satisfy
            // it: dropping it is the expected hand-off, so start the new array with capacity for
            // every slice.
            const bool stale_volume_rebuild =
                resolved_info.type == AmdGpu::ImageType::Color3D &&
                info.type != AmdGpu::ImageType::Color3D &&
                resolved_info.guest_address == info.guest_address &&
                resolved_info.pixel_format == info.pixel_format && info.resources.levels == 1 &&
                info.resources.layers > 0 && (info.guest_size % info.resources.layers) == 0 &&
                resolved_info.size.depth >= info.resources.layers;
            if (stale_volume_rebuild) {
                const u32 per_layer = info.guest_size / info.resources.layers;
                u32 cap = std::max(std::bit_ceil(u32{info.resources.layers}),
                                   std::bit_ceil(resolved_info.size.depth));
                // The whole allocation is tracked and uploaded, so it must stay in mapped memory.
                if (!Core::Memory::Instance()->IsValidMapping(info.guest_address,
                                                              u64(per_layer) * cap)) {
                    cap = info.resources.layers;
                }
                LOG_DEBUG(Render_Vulkan,
                          "Dropping stale volume image at {:#x} for restarted slice build "
                          "(depth={}, requested layers={})",
                          info.guest_address, resolved_info.size.depth, info.resources.layers);
                desc.info.resources.layers = cap;
                desc.info.guest_size = per_layer * cap;
            } else {
                // The image was clearly picked up wrong.
                LOG_WARNING(Render_Vulkan,
                            "Image overlap resolve failed: addr={:#x} requested res={{{},{}}} "
                            "type={} fmt={} but resolved res={{{},{}}} type={} fmt={}",
                            info.guest_address, info.resources.levels, info.resources.layers,
                            static_cast<u32>(info.type), static_cast<u32>(info.pixel_format),
                            resolved_info.resources.levels, resolved_info.resources.layers,
                            static_cast<u32>(resolved_info.type),
                            static_cast<u32>(resolved_info.pixel_format));
            }
            if (TraceRegistrations()) {
                std::printf("REGNOTCONTAIN %llx want type %u layers %u depth %u binding %u; have type %u layers %u depth %u\n",
                            (unsigned long long)info.guest_address, u32(info.type),
                            info.resources.layers, info.size.depth, u32(desc.type),
                            u32(resolved_info.type), resolved_info.resources.layers,
                            resolved_info.size.depth);
            }
            FreeImage(image_id);
            image_id = {};
        }
    }
    // Create and register a new image
    if (!image_id) {
        image_id = InsertImage(info);
        WatchImage("created", slot_images[image_id], 0, image_id); // lbppc: LBPPC_WATCH_ADDR
        RegisterImage(image_id);
    }

    Image& image = slot_images[image_id];
    if (image.info.props.is_depth && !info.props.is_depth && info.pixel_format == vk::Format::eR8G8B8A8Unorm) {
        std::printf("lbppc: FindImage resolved depth for RGBA8 (view mip %d slice %d, %zu candidates)\n",
                    view_mip, view_slice, image_ids.size());
    }
    image.tick_accessed_last = scheduler.CurrentTick();
    TouchImage(image);

    // If the image requested is a subresource of the image from cache record its location.
    if (view_mip > 0) {
        desc.view_info.range.base.level = view_mip;
    }
    if (view_slice > 0) {
        desc.view_info.range.base.layer = view_slice;
    }
    ClampViewRange(desc, image);

    cached = FindImageCacheEntry{
        .address = info.guest_address,
        .size = info.guest_size,
        .extent = info.size,
        .format = info.pixel_format,
        .type = info.type,
        .exact_fmt = exact_fmt,
        .binding = desc.type,
        .levels = info.resources.levels,
        .layers = info.resources.layers,
        .generation = registry_generation.load(std::memory_order_relaxed),
        .image_id = image_id,
        .view_mip = view_mip,
        .view_slice = view_slice,
    };
    return image_id;
}

ImageId TextureCache::FindImageFromRange(VAddr address, size_t size, bool ensure_valid) {
    ImageIds image_ids;
    ForEachImageWithAddress(address, [&](ImageId image_id, Image& image) {
        if (ensure_valid && !image.SafeToDownload()) {
            return;
        }
        image_ids.push_back(image_id);
    });
    if (image_ids.size() == 1) {
        // Sometimes image size might not exactly match with requested buffer size
        // If we only found 1 candidate image use it without too many questions.
        return image_ids.back();
    }
    if (!image_ids.empty()) {
        for (s32 i = 0; i < image_ids.size(); ++i) {
            Image& image = slot_images[image_ids[i]];
            if (image.info.guest_size == size) {
                return image_ids[i];
            }
        }
        LOG_WARNING(Render_Vulkan,
                    "Failed to find exact image match for copy addr={:#x}, size={:#x}", address,
                    size);
    }
    return {};
}

// lbppc: LBP3 draws its lights into 16 colour targets of 512x256, back to back in memory, and then samples that
// memory as one 512x4096 texture (#9, #32: lights lit nothing). On the PS4 it is one block of memory; here each
// target is its own image, so the tall texture was filled from memory the GPU never wrote. Each target that lies
// whole rows into a taller sampled image of the same width, pitch and format, holding what the GPU drew, is copied
// into those rows before the texture is read. BbToggle::StackedTargets set: not copied (as before).
void TextureCache::GatherStackedTargets(ImageId image_id) {
    if (BbToggle::Disabled(BbToggle::StackedTargets)) {
        return;
    }
    Image& image = slot_images[image_id];
    const ImageInfo& info = image.info;
    if (info.props.is_depth || info.props.is_block || info.type != AmdGpu::ImageType::Color2D ||
        info.resources.levels != 1 || info.resources.layers != 1 || info.num_samples != 1 ||
        info.guest_address == 0) {
        return;
    }
    const u64 row_bytes = u64(info.pitch) * info.num_bits / 8;
    if (row_bytes == 0) {
        return;
    }
    boost::container::small_vector<std::pair<ImageId, u32>, 16> parts;
    ForEachImageInRegion(info.guest_address, info.guest_size, [&](ImageId part_id, Image& part) {
        const ImageInfo& p = part.info;
        if (part_id == image_id || p.guest_address < info.guest_address ||
            p.size.width != info.size.width || p.pitch != info.pitch ||
            p.size.height >= info.size.height || p.pixel_format != info.pixel_format ||
            p.type != info.type || p.resources.levels != 1 || p.resources.layers != 1 ||
            p.num_samples != 1 || p.props.is_depth || !part.SafeToDownload()) {
            return;
        }
        const u64 offset = p.guest_address - info.guest_address;
        if (offset % row_bytes != 0) {
            return;
        }
        const u64 y = offset / row_bytes;
        if (y + p.size.height > info.size.height || ((info.props.is_tiled || p.props.is_tiled) && y % 8 != 0)) {
            return;
        }
        parts.emplace_back(part_id, static_cast<u32>(y));
    });
    if (parts.size() < 2) {
        return; // one target at the image's own address is the usual overlap, handled when the image was found
    }
    static int logged;
    if (logged < 8) {
        ++logged;
        std::printf("Stacked targets: %zu targets of %ux%u gathered into the %ux%u texture at %#llx\n",
                    parts.size(), slot_images[parts[0].first].info.size.width,
                    slot_images[parts[0].first].info.size.height, info.size.width, info.size.height,
                    static_cast<unsigned long long>(info.guest_address));
    }
    runtime.BeforeImageAccess();
    for (const auto& [part_id, y] : parts) {
        runtime.CopyIntoRows(&slot_images[part_id], &image, y);
    }
}

// lbp3 F111 diagnostics (LBP3_F111_LOG=1): each linear image the GPU writes (render target 'R'
// or storage 'S'), once per address and size: the photo/thumbnail captures are such images.
static void F111NoteLinear(const VideoCore::Image& image, char kind) {
    static const bool on = [] { const char* e = std::getenv("LBP3_F111_LOG"); return e && e[0] == '1'; }();
    if (!on || image.info.props.is_tiled) return;
    struct Seen { VAddr address; u64 size; std::chrono::steady_clock::time_point last; u64 writes; };
    static std::mutex m; static std::vector<Seen> seen;
    std::scoped_lock lk{m};
    const u64 size = (u64{image.info.size.width} << 32) | image.info.size.height;
    const auto now = std::chrono::steady_clock::now();
    auto it = std::ranges::find_if(seen, [&](const Seen& e) { return e.address == image.info.guest_address && e.size == size; });
    if (it == seen.end()) {
        if (seen.size() > 512) return;
        seen.push_back({image.info.guest_address, size, now, 0});
        it = seen.end() - 1;
    } else if (now - it->last < std::chrono::seconds(1)) {
        it->last = now; ++it->writes; return;
    }
    // First write, or the first after a pause of 1 s or more (one-shot captures show up again).
    std::printf("F111 linear %c %#llx %ux%u pitch %u bits %u fmt %u guest_size %u (previous burst %llu writes)\n", kind,
                static_cast<unsigned long long>(image.info.guest_address), image.info.size.width,
                image.info.size.height, image.info.pitch, image.info.num_bits,
                static_cast<unsigned>(image.info.pixel_format), image.info.guest_size,
                static_cast<unsigned long long>(it->writes));
    it->last = now; it->writes = 1;
    std::fflush(stdout);
}

// lbp3 F111 diagnostics: the textures the draws into a capture target sample (LBP3_F111_LOG=1).
static std::atomic<int> f111_trace_textures{0};
static bool F111NoteTexture(const VideoCore::Image& image) {
    if (f111_trace_textures.load(std::memory_order_relaxed) <= 0) return false;
    if (f111_trace_textures.fetch_sub(1, std::memory_order_relaxed) <= 0) return false;
    static const bool log = [] { const char* e = std::getenv("LBP3_F111_LOG"); return e && e[0] == '1'; }();
    if (!log) return true;
    std::printf("F111 capture source %#llx %ux%u tiled %d bits %u fmt %u mips %u gpu_modified %d\n",
                static_cast<unsigned long long>(image.info.guest_address), image.info.size.width,
                image.info.size.height, int(image.info.props.is_tiled), image.info.num_bits,
                static_cast<unsigned>(image.info.pixel_format), image.info.resources.levels,
                int(True(image.flags & ImageFlagBits::GpuModified)));
    std::fflush(stdout);
    return true;
}

/// lbppc: the 64x32x16 grids LBP3's fire and gas simulation reads on the CPU every step: the velocity volume it adds
/// to the fluid (spu.prx +0xc7c0) and two 8-bit grids drawn as 64x512. Copied back also with BB_READBACK_LINEAR=0:
/// without it the simulation reads old bytes there and the fire and gas blow about at random. Only while it runs
/// (FluidCpu::Active): the game also draws and rewrites them in levels without it, and each write waits for the copy.
static bool IsLiveFluidGrid(const ImageInfo& info) {
    if (info.props.is_tiled || info.size.width != 64) {
        return false;
    }
    const bool grid = info.props.is_volume
                          ? info.size.height == 32 && info.size.depth == 16 && info.num_bits == 32
                          : info.size.height == 512 && info.num_bits == 8;
    return grid && Vulkan::FluidCpu::Active();
}

ImageView& TextureCache::FindTexture(ImageId image_id, const ImageDesc& desc, ViewMemo* memo,
                                     bool refresh) {
    Image& image = slot_images[image_id];
    WatchImage(desc.type == BindingType::Storage ? "storage" : "texture", image, 0, image_id);
    if (image.info.props.is_depth && !desc.info.props.is_depth) {
        static int logged;
        if (logged++ < 6) {
            std::printf("lbppc: %s of depth image at %#llx as format %d\n",
                        desc.type == BindingType::Storage ? "storage" : "texture",
                        (unsigned long long)image.info.guest_address, int(desc.info.pixel_format));
        }
    }
    if (desc.type != BindingType::Storage && F111NoteTexture(image)) {
        if (image.info.props.is_tiled && image.info.size.width >= 640 &&
            capture_source.exchange(image.info.guest_address) != image.info.guest_address) {
            std::printf("F111 THUMBWAIT: capture source %#llx (%ux%u)\n",
                        static_cast<unsigned long long>(image.info.guest_address),
                        image.info.size.width, image.info.size.height);
            std::fflush(stdout);
        }
        // Every cached image overlapping the sampled one: an alias (other size/format/view at
        // the same address) holding the pod render would show up here.
        const u64 epoch = frame_epoch.load(std::memory_order_relaxed);
        ForEachImageInRegion(image.info.guest_address, image.info.guest_size,
                             [&](ImageId id, Image& other) {
            std::printf("F111   overlap id %u %s %#llx %ux%u tiled %d fmt %u size %u gpu_modified %d "
                        "cpu_modified %d last_write_epoch %llu (now %llu) rt %d\n",
                        id.index, id == image_id ? "SAMPLED" : "other",
                        static_cast<unsigned long long>(other.info.guest_address),
                        other.info.size.width, other.info.size.height,
                        int(other.info.props.is_tiled), static_cast<unsigned>(other.info.pixel_format),
                        other.info.guest_size, int(True(other.flags & ImageFlagBits::GpuModified)),
                        int(True(other.flags & ImageFlagBits::CpuDirty)),
                        static_cast<unsigned long long>(other.last_gpu_write_epoch),
                        static_cast<unsigned long long>(epoch), int(other.usage.render_target));
        });
        std::fflush(stdout);
        if (std::getenv("LBP3_F111_DUMP")) {
            std::unique_lock lk{download_images_mutex};
            if (std::ranges::find(capture_dump_sources, image_id) == capture_dump_sources.end())
                capture_dump_sources.push_back(image_id);
        }
    }
    if (desc.type == BindingType::Storage) {
        static const bool st_log = std::getenv("LBPPC_TEX_LOG") != nullptr;
        if (st_log && !image.usage.storage) {
            std::printf("lbppc: storage image %#llx %ux%u fmt %d tiled %d size %#llx\n",
                        (unsigned long long)image.info.guest_address, image.info.size.width,
                        image.info.size.height, int(image.info.pixel_format), int(image.info.props.is_tiled),
                        (unsigned long long)image.info.guest_size);
        }
        image.flags |= ImageFlagBits::GpuModified;
        image.MarkGpuWritten();
        F111NoteLinear(image, 'S');
        if ((IsLiveFluidGrid(image.info) ||
             (readback_linear_images && (!image.info.props.is_tiled || image.info.size.width <= 8) &&
              ReadbackSizeOk(image.info))) &&
            image.info.guest_address != 0) {
            std::unique_lock lk{download_images_mutex};
            download_images.emplace(image_id);
        }
    }
    if (refresh) {
        UpdateImage(image_id);
        if (desc.type != BindingType::Storage) {
            GatherStackedTargets(image_id);
        }
        // lbppc (debug): the file LBPPC_TEX_DUMP_TRIGGER names what to dump: hex addresses (comma or space separated),
        // or "all" for each texture sampled from then on (up to 120, compressed formats left out). Each one is written,
        // as the draw sampling it reads it, to BB_DUMP_DIR as tex_<addr>_<W>x<H>_<bits>.raw; the file goes when done.
        static const char* dump_trigger = std::getenv("LBPPC_TEX_DUMP_TRIGGER");
        if (dump_trigger) {
            static std::set<VAddr> pending, done;
            static bool armed = false, all = false;
            static u64 next_check = 0;
            const u64 now = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now().time_since_epoch()).count();
            if (!armed && now >= next_check) {
                next_check = now + 250;
                std::error_code ec;
                if (std::filesystem::exists(dump_trigger, ec)) {
                    std::string text;
                    if (FILE* f = std::fopen(dump_trigger, "rb")) {
                        char buf[4096];
                        text.assign(buf, std::fread(buf, 1, sizeof(buf), f));
                        std::fclose(f);
                    }
                    armed = true;
                    all = text.find("all") != std::string::npos;
                    pending.clear();
                    done.clear();
                    for (const char* c = text.c_str(); *c;) {
                        char* e = nullptr;
                        const unsigned long long v = std::strtoull(c, &e, 16);
                        if (e == c) { ++c; continue; }
                        if (v) pending.insert(v);
                        c = e;
                    }
                    std::printf("Texture dump: armed (%s)\n", all ? "all" : std::format("{} addresses", pending.size()).c_str());
                }
            }
            Image& dumped = slot_images[image_id];
            const VAddr a = dumped.info.guest_address;
            // LBPPC_TEX_DUMP_SKIP=<n>: a listed address is dumped at its (n+1)-th use, not its first (#43: the wind
            // volume of a later frame).
            static const u32 dump_skip = [] {
                const char* env = std::getenv("LBPPC_TEX_DUMP_SKIP");
                return env ? u32(std::strtoul(env, nullptr, 0)) : 0u;
            }();
            static std::map<VAddr, u32> uses;
            const bool skipped = armed && !all && pending.contains(a) && uses[a]++ < dump_skip;
            if (armed && !skipped &&
                (all ? (!dumped.info.props.is_block && done.insert(a).second) : pending.erase(a) > 0)) {
                const char* dir = std::getenv("BB_DUMP_DIR");
                runtime.DumpImage(&dumped, std::format("{}/tex_{:x}_{}x{}_{}.raw", dir && *dir ? dir : "out/dump", a,
                                                       dumped.info.size.width, dumped.info.size.height,
                                                       dumped.info.num_bits));
                std::printf("Texture dump: %#llx %ux%u, %u bits, format %d\n", (unsigned long long)a,
                            dumped.info.size.width, dumped.info.size.height, dumped.info.num_bits,
                            int(dumped.info.pixel_format));
                if ((all && done.size() >= 120) || (!all && pending.empty())) {
                    armed = false;
                    std::error_code ec;
                    std::filesystem::remove(dump_trigger, ec);
                }
            }
        }
    }
    if (desc.type != BindingType::Storage) {
        SyncAtlasTiles(image_id); // lbp3 B1-RENDER ATLAS
    }
    if (desc.type == BindingType::Storage) {
        F85Op(image, 'W');
        PublishAliasWrite(image_id);
        // sgdc3 6f4b3cd: stamp after the refresh: RefreshImage skips an image already stamped
        // for this frame, and the next frame's first use must still refresh.
        image.last_gpu_write_epoch = frame_epoch.load(std::memory_order_relaxed);
    }
    if (memo && !Lbp3Toggle::Disabled(Lbp3Toggle::TextureViewMemo)) {
        if (memo->image_id == image_id && memo->backing == image.backing && memo->view_id) {
            return slot_image_views[memo->view_id];
        }
        ImageView& view = image.FindView(desc.view_info);
        const auto& ids = image.backing->image_view_ids;
        const u32 last = image.backing->last_view;
        memo->image_id = image_id;
        memo->backing = image.backing;
        memo->view_id = last < ids.size() && &slot_image_views[ids[last]] == &view ? ids[last]
                                                                                    : ids.back();
        return view;
    }
    return image.FindView(desc.view_info);
}

// lbp3 B1-RENDER ATLAS (LBP3_B1RENDER_ATLAS, default 0 since B5-BLOOM; 1 = on): LBP3 voxelises the
// scene for its volumetric light/fog every frame: two MRT passes (main vs 8af210a5) draw 16
// 512x256 RGBA8 render targets 0x80000 bytes apart (4 channels x 16 = 64 depth slices); the next
// pass (ps ad826447) samples the same memory as ONE 512x4096 texture, blurs it and ps 8a148bb0
// unpacks it into the 512x256x64 R8 volume that the light splat, the scene and the particles
// sample. On the PS4 that is just memory. Here each tile is its own image; only the first one
// (same address) reached the big texture through the alias copies, so the volume held the first
// 4 of its 64 slices (the rest stale), and the lit fog/smoke ended up at one end of the volume.
// Before such a texture is sampled, every render target that lies inside it as a whole block of
// rows (same pitch, width, tiling and texel size) and was drawn since the last sync is copied in.
bool TextureCache::AtlasEnabled() {
    static const bool enabled = [] {
        const char* env = std::getenv("LBP3_B1RENDER_ATLAS");
        // Default OFF since B5-BLOOM (2026-11-14): filling the volume removed the neon/lamp/orb glow
        // on walls (Manglewood 21-26% darker) and did not fix the Create smoke; =1 turns it on.
        const bool on = env && env[0] == '1';
        std::printf("B1-RENDER ATLAS: %s (LBP3_B1RENDER_ATLAS): render targets drawn as row "
                    "blocks of a sampled texture are copied into it\n",
                    on ? "on" : "off");
        return on;
    }();
    return enabled;
}

void TextureCache::NoteAtlasTileWrite(const Image& target) {
    // Only small single-layer colour targets can be such tiles (keeps this off the big scene
    // targets, which are bound for every pass).
    if (target.info.props.is_depth || target.info.size.height >= 512 ||
        target.info.resources.layers != 1 || target.info.size.depth != 1 || !AtlasEnabled()) {
        return;
    }
    const VAddr begin = target.info.guest_address;
    const VAddr end = begin + target.info.guest_size;
    ForEachImageInRegion(begin, target.info.guest_size, [&](ImageId, Image& other) {
        if (&other != &target && other.info.guest_address < begin &&
            other.info.guest_address + other.info.guest_size >= end) {
            other.atlas_dirty = true;
        }
    });
}

void TextureCache::SyncAtlasTiles(ImageId image_id) {
    static const u32 log_max = [] {
        const char* env = std::getenv("LBP3_B1RENDER_ATLAS_LOG");
        return env ? u32(std::strtoul(env, nullptr, 10)) : 0u;
    }();
    Image& big = slot_images[image_id];
    if (!big.atlas_dirty || !AtlasEnabled()) {
        return;
    }
    big.atlas_dirty = false;
    const ImageInfo& bi = big.info;
    if (bi.props.is_depth || bi.props.is_block || bi.num_samples != 1 ||
        bi.resources.levels != 1 || bi.resources.layers != 1 || bi.size.depth != 1 ||
        bi.size.height < 512 || bi.num_bits < 8) {
        return;
    }
    const u64 row_bytes = u64(bi.pitch) * (bi.num_bits / 8);
    if (row_bytes == 0 || u64(bi.guest_size) != row_bytes * bi.size.height) {
        return;
    }
    const u64 since = std::max(big.alias_generation, big.atlas_synced_generation);
    boost::container::small_vector<std::pair<ImageId, u32>, 16> tiles;
    ForEachImageInRegion(bi.guest_address, bi.guest_size, [&](ImageId id, Image& other) {
        const ImageInfo& oi = other.info;
        if (id == image_id || oi.guest_address <= bi.guest_address ||
            oi.guest_address + oi.guest_size > bi.guest_address + bi.guest_size ||
            other.alias_generation <= since || False(other.flags & ImageFlagBits::GpuModified) ||
            True(other.flags & ImageFlagBits::Dirty) || oi.props.is_depth || oi.props.is_block ||
            oi.num_samples != 1 || oi.resources.levels != 1 || oi.resources.layers != 1 ||
            oi.size.depth != 1 || oi.pitch != bi.pitch || oi.size.width != bi.size.width ||
            oi.num_bits != bi.num_bits || oi.tile_mode != bi.tile_mode ||
            oi.array_mode != bi.array_mode || oi.alt_tile != bi.alt_tile ||
            u64(oi.guest_size) != row_bytes * oi.size.height ||
            !IsVulkanFormatCompatible(oi.pixel_format, bi.pixel_format)) {
            return;
        }
        const u64 offset = oi.guest_address - bi.guest_address;
        if (offset % row_bytes != 0) {
            return;
        }
        const u64 y = offset / row_bytes;
        if (y % 64 != 0 || y + oi.size.height > bi.size.height) {
            return;
        }
        tiles.emplace_back(id, u32(y));
    });
    big.atlas_synced_generation = alias_generation;
    if (tiles.empty()) {
        return;
    }
    static u32 logged = 0;
    static std::atomic<u64> copies{0}, syncs{0};
    syncs.fetch_add(1, std::memory_order_relaxed);
    for (const auto& [id, y] : tiles) {
        Image& tile = slot_images[id];
        runtime.CopyImageRows(&tile, &big, y, {tile.info.size.width, tile.info.size.height, 1});
        copies.fetch_add(1, std::memory_order_relaxed);
        if (logged < log_max) {
            ++logged;
            std::printf("B1-RENDER ATLAS: %#llx %ux%u <- %#llx %ux%u at row %u\n",
                        static_cast<unsigned long long>(bi.guest_address), bi.size.width,
                        bi.size.height, static_cast<unsigned long long>(tile.info.guest_address),
                        tile.info.size.width, tile.info.size.height, y);
        }
    }
    big.flags |= ImageFlagBits::GpuModified;
    if (log_max) {
        static auto last = std::chrono::steady_clock::now();
        const auto now = std::chrono::steady_clock::now();
        if (now - last >= std::chrono::seconds(5)) {
            last = now;
            std::printf("B1-RENDER ATLAS: %llu syncs, %llu tile copies so far\n",
                        static_cast<unsigned long long>(syncs.load()),
                        static_cast<unsigned long long>(copies.load()));
        }
    }
}

ImageView& TextureCache::FindRenderTarget(ImageId image_id, const ImageDesc& desc) {
    Image& image = slot_images[image_id];
    WatchImage("target", image, desc.view_info.range.base.layer, image_id);
    // lbppc test: LBPPC_TEX_LOG: each render target the first time it is bound.
    static const bool rt_log = std::getenv("LBPPC_TEX_LOG") != nullptr;
    if (rt_log && !image.usage.render_target) {
        std::printf("lbppc: render target %#llx %ux%u fmt %d tiled %d size %#llx (view fmt %d)\n",
                    (unsigned long long)image.info.guest_address, image.info.size.width,
                    image.info.size.height, int(image.info.pixel_format), int(image.info.props.is_tiled),
                    (unsigned long long)image.info.guest_size, int(desc.info.pixel_format));
    }
    if (image.info.props.is_depth) {
        static int logged;
        if (logged++ < 6) {
            std::printf("lbppc: render target on depth image at %#llx as format %d\n",
                        (unsigned long long)image.info.guest_address, int(desc.info.pixel_format));
        }
    }
    image.flags |= ImageFlagBits::GpuModified;
    image.MarkGpuWritten();
    F111NoteLinear(image, 'R');
    {
        // lbp3 F111: the textures the next draws sample are the capture's source (THUMBWAIT).
        const bool capture = !image.info.props.is_tiled && image.info.size.width >= 128 && image.info.size.height >= 64;
        f111_trace_textures.store(capture ? 4 : 0, std::memory_order_relaxed);
    }
    if (IsLiveFluidGrid(image.info) ||
        (readback_linear_images && (!image.info.props.is_tiled || image.info.size.width <= 8) &&
         ReadbackSizeOk(image.info))) {
        std::unique_lock lk{download_images_mutex};
        download_images.emplace(image_id);
    } else if (capture_readbacks && !image.info.props.is_tiled && !image.info.props.is_depth &&
               image.info.size.width >= 128 && image.info.size.height >= 64 &&
               image.info.guest_address != 0) {
        // lbp3 F111: the CPU reads these (photo JPEG, Pod save thumbnail): see capture_images.
        std::unique_lock lk{download_images_mutex};
        capture_images.emplace(image_id);
        Vulkan::FrameCapture::F111Mark(); // LBP3_F111_RING diagnostics
        if (Vulkan::g_f111_wait_until_frame.exchange(0, std::memory_order_relaxed)) { // THUMBWAIT done
            std::printf("F111 THUMBWAIT: capture target bound, wait released\n");
            std::fflush(stdout);
        }
    }
    image.usage.render_target = 1u;
    UpdateImage(image_id);
    PublishAliasWrite(image_id);
    NoteAtlasTileWrite(image); // lbp3 B1-RENDER ATLAS
    // sgdc3 6f4b3cd: stamp after the refresh (see FindTexture).
    image.last_gpu_write_epoch = frame_epoch.load(std::memory_order_relaxed);

    // Register meta data for this color buffer
    if (desc.info.meta_info.cmask_addr) {
        surface_metas.emplace(desc.info.meta_info.cmask_addr,
                              MetaDataInfo{.type = MetaType::CMask});
        image.info.meta_info.cmask_addr = desc.info.meta_info.cmask_addr;
    }

    if (desc.info.meta_info.fmask_addr) {
        surface_metas.emplace(desc.info.meta_info.fmask_addr,
                              MetaDataInfo{.type = MetaType::FMask});
        image.info.meta_info.fmask_addr = desc.info.meta_info.fmask_addr;
    }

    return image.FindView(desc.view_info, false);
}

ImageView& TextureCache::FindDepthTarget(ImageId image_id, const ImageDesc& desc) {
    Image& image = slot_images[image_id];
    image.flags |= ImageFlagBits::GpuModified;
    image.MarkGpuWritten();
    image.usage.depth_target = 1u;
    // Any depth-target bind may write depth/stencil; stale staged copies compare against
    // this.
    ++image.ds_write_stamp;
    UpdateImage(image_id);
    // Stamp after the refresh: RefreshImage skips an image already stamped for this frame,
    // and the next frame's first use must still refresh.
    image.last_gpu_write_epoch = frame_epoch.load(std::memory_order_relaxed);

    // Register meta data for this depth buffer
    if (desc.info.meta_info.htile_addr) {
        surface_metas.emplace(desc.info.meta_info.htile_addr,
                              MetaDataInfo{.type = MetaType::HTile,
                                           .clear_mask = image.info.meta_info.htile_clear_mask});
        image.info.meta_info.htile_addr = desc.info.meta_info.htile_addr;
    }

    AssociateStencil(image_id, desc.info);

    return image.FindView(desc.view_info, false);
}

void TextureCache::AssociateStencil(ImageId depth_id, const ImageInfo& depth_info) {
    if (depth_info.stencil_addr == 0) {
        return;
    }
    ImageId stencil_id{};
    ForEachImageInRegion(
        depth_info.stencil_addr, depth_info.stencil_size, [&](ImageId image_id, Image& image) {
            if (image.info.guest_address != depth_info.stencil_addr) {
                return;
            }
            if (image.info.pixel_format == vk::Format::eUndefined ||
                Vulkan::LiverpoolToVK::IsFormatStencilCompatible(image.info.pixel_format)) {
                stencil_id = image_id;
            }
        });
    if (!stencil_id) {
        ImageInfo info{};
        info.guest_address = depth_info.stencil_addr;
        info.guest_size = depth_info.stencil_size;
        info.size = depth_info.size;
        stencil_id = InsertImage(info);
        RegisterImage(stencil_id);
    }
    Image& stencil_image = slot_images[stencil_id];
    TouchImage(stencil_image);
    stencil_image.AssociateDepth(depth_id, slot_images[depth_id].image_uid);
}

// Packing factor and UINT staging format for a color view that byte-aliases S8 stencil data;
// the game-facing view reinterprets the staging image, so the copy stays byte-exact.
static std::pair<u32, vk::Format> StencilAliasPacking(vk::Format format) {
    switch (format) {
    case vk::Format::eR8G8Unorm:
    case vk::Format::eR8G8Uint:
        return {2, vk::Format::eR8G8Uint};
    case vk::Format::eR8G8B8A8Unorm:
    case vk::Format::eR8G8B8A8Uint:
    case vk::Format::eR8G8B8A8Srgb:
        return {4, vk::Format::eR8G8B8A8Uint};
    default:
        // Single-8-bit formats (R8Unorm/R8Uint) already sample the stencil aspect natively.
        return {0, vk::Format::eUndefined};
    }
}

ImageId TextureCache::FindStencilAliasColorCopy(ImageId depth_image_id, const ImageDesc& desc) {
    Image& depth_image = slot_images[depth_image_id];
    const auto& depth_info = depth_image.info;
    if (!depth_info.props.is_depth || !depth_info.props.has_stencil || depth_info.num_samples > 1) {
        return {};
    }
    if (desc.type != BindingType::Texture) {
        LOG_DEBUG(Render_Vulkan, "Not staging stencil alias {:#x}: non-texture binding",
                  depth_info.guest_address);
        return {};
    }
    const auto [channel_bytes, staging_format] = StencilAliasPacking(desc.view_info.format);
    if (channel_bytes == 0) {
        if (!Vulkan::LiverpoolToVK::IsFormatDepthCompatible(desc.view_info.format) &&
            !Vulkan::LiverpoolToVK::IsFormatStencilCompatible(desc.view_info.format)) {
            LOG_DEBUG(Render_Vulkan, "Not staging stencil alias of {:#x} at {:#x}: view format {}",
                      depth_info.guest_address, desc.info.guest_address,
                      vk::to_string(desc.view_info.format));
        }
        return {};
    }
    const auto& size = desc.info.size;
    u32 pack = 0;
    if (size.width == depth_info.size.width && size.height == depth_info.size.height) {
        // One texel per stencil texel.
        pack = 1;
    } else if (size.width * channel_bytes == depth_info.size.width &&
               size.height == depth_info.size.height) {
        // Byte alias: each texel packs channel_bytes adjacent stencil bytes.
        pack = channel_bytes;
    } else {
        LOG_DEBUG(Render_Vulkan,
                  "Not staging stencil alias of {:#x} at {:#x}: {}x{} view does not cover {}x{}",
                  depth_info.guest_address, desc.info.guest_address, size.width, size.height,
                  depth_info.size.width, depth_info.size.height);
        return {};
    }
    if (desc.info.resources != SubresourceExtent{} || desc.view_info.range != SubresourceRange{}) {
        LOG_DEBUG(Render_Vulkan, "Not staging stencil alias {:#x}: non-trivial subresources",
                  depth_info.guest_address);
        return {};
    }

    bool valid_copy = false;
    if (depth_image.stencil_copy_id && slot_images.IsAllocated(depth_image.stencil_copy_id)) {
        const Image& existing = slot_images[depth_image.stencil_copy_id];
        valid_copy = existing.image_uid == depth_image.stencil_copy_uid &&
                     existing.info.pixel_format == staging_format &&
                     existing.info.size.width == size.width &&
                     existing.info.size.height == size.height;
    }
    if (!valid_copy) {
        if (depth_image.stencil_copy_id) {
            // A previous copy with a different shape; it is never tracked or registered.
            if (slot_images.IsAllocated(depth_image.stencil_copy_id) &&
                slot_images[depth_image.stencil_copy_id].image_uid ==
                    depth_image.stencil_copy_uid) {
                DeleteImage(depth_image.stencil_copy_id);
            }
            depth_image.DisassociateStencilCopy();
        }
        ImageInfo staging_info{};
        staging_info.pixel_format = staging_format;
        staging_info.type = AmdGpu::ImageType::Color2D;
        staging_info.size = {size.width, size.height, 1};
        // Bits per texel of the staging format, not of the stencil source.
        staging_info.num_bits = channel_bytes * 8;
        staging_info.num_samples = 1;
        staging_info.tile_mode = AmdGpu::TileMode::DisplayLinearAligned;
        staging_info.array_mode = AmdGpu::ArrayMode::ArrayLinearAligned;
        // No guest address: the copy lives host-side only, outside registration/tracking.
        const ImageId staging_id =
            InsertImage(staging_info);
        Image& staging = slot_images[staging_id];
        Image& depth = slot_images[depth_image_id];
        staging.flags = ImageFlagBits::Empty; // content comes only from the GPU-side copy
        depth.AssociateStencilCopy(staging_id, staging.image_uid);
        LOG_INFO(Render_Vulkan,
                 "Serving {} view of depth image {:#x} stencil from a staged {}x{} copy (pack {})",
                 vk::to_string(desc.view_info.format), depth.info.guest_address, size.width,
                 size.height, pack);
    }

    Image& depth = slot_images[depth_image_id];
    Image& staging = slot_images[depth.stencil_copy_id];
    if (depth.stencil_copy_stamp != depth.ds_write_stamp) {
        runtime.CopyStencilToColor(&depth, &staging, pack);
        depth.stencil_copy_stamp = depth.ds_write_stamp;
    }
    staging.tick_accessed_last = scheduler.CurrentTick();
    return depth.stencil_copy_id;
}

void TextureCache::RefreshImage(Image& image) {
    if (False(image.flags & ImageFlagBits::Dirty) || image.info.num_samples > 1) {
        return;
    }
    ResolveReadbacks(image.info.guest_address, image.info.guest_size, true,
                     ReadbackSource::ImageRefresh);
    Lbp3Stats::Timer timer{Lbp3Stats::t_refresh};

    // A pipelined title may CPU-initialize a render target for the next frame while this batch
    // still draws into and samples it. Applying that write now would clobber the rendered
    // content, so keep the dirty flags (CpuDirty, or GpuDirty via an aliasing buffer) and refresh
    // at the first use of the next frame. frame_epoch only advances on flips patched into the
    // command stream; titles that flip from the CPU never pass the epoch > 1 check.
    const u64 epoch = frame_epoch.load(std::memory_order_relaxed);
    if (defer_rt_refresh && !force_refresh_once && epoch > 1 &&
        True(image.flags & ImageFlagBits::GpuModified) && image.last_gpu_write_epoch == epoch) {
        F85Op(image, 'D'); // lbp3 F85 trace: refresh deferred to the next frame
        if (RefreshTrace() && image.info.guest_size >= (4u << 20)) { // lbp3 F81
            auto& s = TraceStats();
            std::scoped_lock lk{s.m};
            ++s.deferred[image.info.guest_address];
            RefreshTraceReport();
        }
        return;
    }

    RENDERER_TRACE;
    TRACE_HINT(fmt::format("{:x}:{:x}", image.info.guest_address, image.info.guest_size));

    // lbp3 (F36): LBP3 fills its full-resolution targets with a compute dword fill (shader
    // 5c5e1be6, ~7 per present at 1.5x) and the next use refreshed each from the buffer copy
    // of guest memory: ~4.4 ms of GPU per present at 2880x1620. When nothing but that fill
    // wrote the image since, the same contents come from a clear.
    // The clear that gives every texel the dword `value`, when one exists for the format.
    const auto clear_filled = [&](u32 value) {
        vk::ClearColorValue color{std::array<float, 4>{0.0f, 0.0f, 0.0f, 0.0f}};
        const SubresourceRange range = {.base = {.level = 0, .layer = 0},
                                        .extent = image.info.resources};
        const float depth = std::bit_cast<float>(value);
        if (image.info.props.is_depth) {
            // D32 depth planes (the upload copies the depth aspect only): a depth clear of the
            // dword as a float, when it is a valid depth.
            if ((image.info.pixel_format == vk::Format::eD32Sfloat ||
                 image.info.pixel_format == vk::Format::eD32SfloatS8Uint) &&
                depth >= 0.0f && depth <= 1.0f) {
                runtime.ClearImage(&image, range,
                                   vk::ClearValue{.depthStencil = vk::ClearDepthStencilValue{
                                                      .depth = depth, .stencil = 0}});
                return true;
            }
        } else if (FillClearColor(image.info.pixel_format, image.info.num_bits, value, color)) {
            runtime.ClearImage(&image, range, vk::ClearValue{.color = color});
            return true;
        }
        return false;
    };
    const bool clean = (image.flags & ImageFlagBits::Dirty) == ImageFlagBits::GpuDirty &&
                       !image.info.props.is_block && FillClearEnabled();
    if (image.fill_pending) {
        image.fill_pending = false;
        if (clean && clear_filled(image.fill_value)) {
            F85Op(image, 'C');
            return;
        }
    }
    // lbp3: lbp3 F80 FILLKEEP: the upload below would read the arena (GPU-modified, no guest
    // data waiting to be copied in) and the arena holds one value over the whole image.
    if (clean && FillKeepEnabled()) {
        u32 value{};
        const VAddr begin = image.info.guest_address;
        const u64 bytes = image.info.guest_size;
        if (ArenaUniform(begin, begin + bytes, value) &&
            buffer_cache.IsRegionGpuModified(begin, bytes) &&
            !buffer_cache.IsRegionCpuModified(begin, bytes) && clear_filled(value)) {
            g_fill_keep_clears.fetch_add(1, std::memory_order_relaxed);
            F85Op(image, 'K');
            return;
        }
    }

    if (True(image.flags & ImageFlagBits::MaybeCpuDirty) &&
        False(image.flags & ImageFlagBits::CpuDirty)) {
        // The image size should be less than page size to be considered MaybeCpuDirty
        // So this calculation should be very uncommon and reasonably fast
        const u64 hash = MaybeDirtyHash(image); // bbport: the same range as at marking
        if (image.hash == hash) {
            image.flags &= ~ImageFlagBits::MaybeCpuDirty;
            return;
        }
        image.hash = hash;
    }

    const u32 num_layers = image.info.resources.layers;
    const u32 num_mips = image.info.resources.levels;
    const bool is_gpu_modified = True(image.flags & ImageFlagBits::GpuModified);
    const bool is_gpu_dirty = True(image.flags & ImageFlagBits::GpuDirty);

    BbStats::image_upload_bytes.fetch_add(image.info.guest_size, std::memory_order_relaxed);
    if (is_gpu_dirty) {
        gpu_dirty_uploads.fetch_add(1, std::memory_order_relaxed);
        gpu_dirty_upload_bytes.fetch_add(image.info.guest_size, std::memory_order_relaxed);
        if (ImageSyncTraceOn()) {
            ImageSyncTraceNote('R', 0, 0, 0, image);
        }
    }
    boost::container::small_vector<vk::BufferImageCopy, 14> image_copies;
    for (u32 m = 0; m < num_mips; m++) {
        const u32 width = std::max(image.info.size.width >> m, 1u);
        const u32 height = std::max(image.info.size.height >> m, 1u);
        const u32 depth =
            image.info.props.is_volume ? std::max(image.info.size.depth >> m, 1u) : 1u;
        const auto [mip_size, mip_pitch, mip_height, mip_offset] = image.info.mips_layout[m];

        // Protect GPU modified resources from accidental CPU reuploads.
        // bbport: every upload records the guest memory it saw, not only uploads of images
        // the GPU had already written. An image the GPU writes after an upload from the buffer
        // cache (GpuDirty: a storage image's first binding) or from a plain texture otherwise
        // had no reference, and the first CPU write anywhere in its page replaced the GPU's
        // contents with stale guest memory (a 1x1 exposure texture computed once: the
        // character creation preview went black after one frame).
        // Only for images the GPU writes or may write (small ones, targets, storage images): a
        // streamed texture hashed here cost the GPU thread its whole size again on every upload.
        // Only guest memory that is mapped: the upload reads unmapped pages as zeros
        // (CopySparseMemory), a hash of them faulted (a texture in unmapped memory right after
        // Continue loaded the save).
        const u8* mip_addr = std::bit_cast<u8*>(image.info.guest_address) + mip_offset;
        const bool track = ((is_gpu_modified && !is_gpu_dirty) || mip_size <= 64_KB ||
                            image.usage.storage || image.usage.render_target ||
                            image.usage.depth_target) &&
                           Core::Memory::Instance()->ClampRangeSize(VAddr(mip_addr), mip_size) ==
                               mip_size;
        // lbppc: not for a reload from the buffer cache (GpuDirty): the GPU's write left guest
        // memory as it was, so the hash of the last upload still describes it. Hashing here cost
        // the GPU thread ~4 ms a frame once buffer writes reached images (BufferWriteImageSync).
        if (track && !is_gpu_dirty) {
            const u64 mip_hash = XXH3_64bits(mip_addr, mip_size);
            if (is_gpu_modified && !is_gpu_dirty && image.mip_hashes[m] == mip_hash) {
                continue;
            }
            image.mip_hashes[m] = mip_hash;
        }

        const u32 extent_width = mip_pitch ? std::min<u32>(mip_pitch, width) : width;
        const u32 extent_height = mip_height ? std::min<u32>(mip_height, height) : height;
        image_copies.push_back({
            .bufferOffset = mip_offset,
            .bufferRowLength = mip_pitch,
            .bufferImageHeight = mip_height,
            .imageSubresource{
                .aspectMask = image.aspect_mask & ~vk::ImageAspectFlagBits::eStencil,
                .mipLevel = m,
                .baseArrayLayer = 0,
                .layerCount = num_layers,
            },
            .imageOffset = {0, 0, 0},
            .imageExtent = {extent_width, extent_height, depth},
        });
    }

    if (image_copies.empty()) {
        image.flags &= ~ImageFlagBits::Dirty;
        F85Op(image, 'H');
        return;
    }

    // lbppc test: LBPPC_TEX_SKIP=WxH:format: textures of that size and format are not uploaded (they stay
    // empty), to find which texture something on screen comes from.
    static const char* tex_skip = std::getenv("LBPPC_TEX_SKIP");
    if (tex_skip && !image.usage.render_target && !image.usage.depth_target) {
        u32 w = 0, h = 0;
        int fmt = -1;
        if (std::sscanf(tex_skip, "%ux%u:%d", &w, &h, &fmt) == 3 && image.info.size.width == w &&
            image.info.size.height == h && int(image.info.pixel_format) == fmt) {
            image.flags &= ~ImageFlagBits::Dirty;
            return;
        }
    }

    // lbppc: keyboard button prompts (key_prompts.h): a button icon texture (128x128 BC3) gets a keycap
    // with the bound key instead of its guest data.
    if (KeyPrompts::Enabled() && !image.usage.render_target && !image.usage.depth_target &&
        image.info.pixel_format == vk::Format::eBc3UnormBlock && image.info.size.width == 128 &&
        image.info.size.height == 128 && num_layers == 1 &&
        Core::Memory::Instance()->ClampRangeSize(VAddr(image.info.guest_address), image.info.guest_size) ==
            image.info.guest_size) {
        std::vector<u32> mip_offsets;
        const auto data = KeyPrompts::Replacement(
            XXH3_64bits(std::bit_cast<const u8*>(image.info.guest_address), image.info.guest_size),
            image.info.size.width, image.info.size.height, num_mips, mip_offsets);
        if (!data.empty()) {
            scheduler.EndRendering();
            auto& stream = buffer_cache.GetStreamBuffer();
            const auto [mapped, base] = stream.Map(data.size(), 16);
            std::memcpy(mapped, data.data(), data.size());
            stream.Commit();
            boost::container::small_vector<vk::BufferImageCopy, 14> copies;
            for (u32 m = 0; m < num_mips; ++m) {
                const u32 size = std::max(image.info.size.width >> m, 1u);
                copies.push_back({
                    .bufferOffset = base + mip_offsets[m],
                    .bufferRowLength = 0,
                    .bufferImageHeight = 0,
                    .imageSubresource{
                        .aspectMask = image.aspect_mask & ~vk::ImageAspectFlagBits::eStencil,
                        .mipLevel = m,
                        .baseArrayLayer = 0,
                        .layerCount = 1,
                    },
                    .imageOffset = {0, 0, 0},
                    .imageExtent = {size, size, 1},
                });
            }
            runtime.UploadImage(&image, &stream, copies);
            return;
        }
    }

    // lbppc test: LBPPC_TEX_LOG: each texture upload (not targets), and whether its guest memory is all zeros.
    static const bool tex_log = std::getenv("LBPPC_TEX_LOG") != nullptr;
    if (tex_log && !image.usage.render_target && !image.usage.depth_target &&
        Core::Memory::Instance()->ClampRangeSize(VAddr(image.info.guest_address), image.info.guest_size) ==
            image.info.guest_size) {
        const u8* p = std::bit_cast<u8*>(image.info.guest_address);
        u64 nonzero = 0;
        for (u64 i = 0; i < image.info.guest_size; i += 64) {
            nonzero += p[i] != 0;
        }
        std::printf("lbppc: upload %#llx %ux%u mips %u fmt %d tiled %d size %#llx nonzero-samples %llu/%llu flags %#x\n",
                    (unsigned long long)image.info.guest_address, image.info.size.width, image.info.size.height,
                    num_mips, int(image.info.pixel_format), int(image.info.props.is_tiled),
                    (unsigned long long)image.info.guest_size, (unsigned long long)nonzero,
                    (unsigned long long)((image.info.guest_size + 63) / 64), unsigned(image.flags));
    }

    scheduler.EndRendering();

    if (RefreshTrace() && image.info.guest_size >= (4u << 20)) {
        auto& s = TraceStats();
        std::scoped_lock lk{s.m};
        ++s.uploads[{image.info.guest_address, u32(image.flags) |
                                                   (is_gpu_modified ? 0x10000u : 0u)}];
        RefreshTraceReport();
    }

    const auto [in_buffer, in_offset] =
        buffer_cache.ObtainBufferForImage(image.info.guest_address, image.info.guest_size);
    const auto [buffer, offset] = tile_manager.DetileImage(in_buffer, in_offset, image.info);
    for (auto& copy : image_copies) {
        copy.bufferOffset += offset;
    }

    runtime.UploadImage(&image, buffer, image_copies);

    // lbppc test: LBPPC_KEY_DUMP_DIR=dir: each icon sheet's first mip as uploaded (untiled BC3), to
    // <hash>.bc3 there, once, to see which quarter is which button (key_prompts.cpp's table).
    static const char* key_dump = std::getenv("LBPPC_KEY_DUMP_DIR");
    if (key_dump && !image.usage.render_target && image.info.pixel_format == vk::Format::eBc3UnormBlock &&
        image.info.size.width == 128 && image.info.size.height == 128 &&
        Core::Memory::Instance()->ClampRangeSize(VAddr(image.info.guest_address), image.info.guest_size) ==
            image.info.guest_size) {
        const u64 hash =
            XXH3_64bits(std::bit_cast<const u8*>(image.info.guest_address), image.info.guest_size);
        static std::mutex dumped_mutex;
        static std::unordered_set<u64> dumped;
        std::scoped_lock lock{dumped_mutex};
        if (dumped.insert(hash).second) {
            constexpr u32 bytes = 128 * 128; // BC3: 16 bytes a 4x4 block
            const auto download = runtime.GetStagingPool().Request(bytes, MemoryType::HostCached, 16, false);
            const vk::BufferImageCopy copy = {
                .bufferOffset = download.offset,
                .bufferRowLength = 0,
                .bufferImageHeight = 0,
                .imageSubresource = {.aspectMask = vk::ImageAspectFlagBits::eColor,
                                     .mipLevel = 0, .baseArrayLayer = 0, .layerCount = 1},
                .imageOffset = {0, 0, 0},
                .imageExtent = {128, 128, 1},
            };
            runtime.DownloadImage(&image, download.buffer, std::span{&copy, 1});
            scheduler.Finish();
            download.Invalidate();
            const std::string path = fmt::format("{}/{:016x}.bc3", key_dump, hash);
            if (FILE* f = std::fopen(path.c_str(), "wb")) {
                std::fwrite(download.mapped, 1, bytes, f);
                std::fclose(f);
            }
        }
    }
    F85Op(image, 'U');
}

vk::Sampler TextureCache::GetSampler(const AmdGpu::Sampler& sampler,
                                     AmdGpu::BorderColorBuffer border_color_base,
                                     const bool is_depth, float extra_lod_bias) {
    // Compare and plain uses of one S# need separate samplers; so do extra LOD biases.
    const u64 hash = HashCombine(HashCombine(XXH3_64bits(&sampler, sizeof(sampler)), is_depth),
                                 u64(std::bit_cast<u32>(extra_lod_bias)));

    std::scoped_lock lock{samplers_mutex};
    const auto [it, new_sampler] = samplers.try_emplace(hash, instance, sampler, border_color_base,
                                                        is_depth, extra_lod_bias);
    if (new_sampler) {
        samplers.at(hash).lru_id = sampler_lru_cache.Insert(hash, gc_tick);
    } else {
        sampler_lru_cache.Touch(it->second.lru_id, gc_tick);
    }

    return it->second.Handle();
}

static const char* const NL = "\n";
bool TextureCache::VolumeServesSliceTargets(const ImageInfo& volume, const ImageInfo& info,
                                            BindingType binding, const SubresourceRange* range) {
    static const bool enabled = [] {
        const char* env = std::getenv("LBP3_VOLUME_RT");
        return !(env && env[0] == '0');
    }();
    if (!enabled || binding != BindingType::RenderTarget ||
        volume.type != AmdGpu::ImageType::Color3D || !volume.props.is_volume ||
        (info.type != AmdGpu::ImageType::Color2D && info.type != AmdGpu::ImageType::Color2DArray)) {
        return false;
    }
    return volume.guest_address == info.guest_address && volume.pixel_format == info.pixel_format &&
           volume.tile_mode == info.tile_mode && volume.size.width == info.size.width &&
           volume.size.height == info.size.height && volume.resources.levels == 1 &&
           info.resources.levels == 1 && info.resources.layers <= volume.size.depth &&
           (!range || (range->extent.levels <= 1 && range->base.level == 0 &&
                       range->base.layer + range->extent.layers <= volume.size.depth));
}

bool TextureCache::TraceRegistrations() {
    static const bool on = std::getenv("LBP3_REG_TRACE") != nullptr;
    return on;
}

void TextureCache::RegisterImage(ImageId image_id) {
    Lbp3Stats::images_registered.fetch_add(1, std::memory_order_relaxed);
    Image& image = slot_images[image_id];
    ASSERT_MSG(False(image.flags & ImageFlagBits::Registered),
               "Trying to register an already registered image");
    image.flags |= ImageFlagBits::Registered;
    ++registry_generation;
    { // lbp3 F43: LBP3_REG_TRACE=<n>: the first n registrations (what churns the registry)
        static const long trace = [] {
            const char* env = std::getenv("LBP3_REG_TRACE");
            return env ? std::atol(env) : 0L;
        }();
        static long traced = 0;
        if (trace && traced < trace) {
            ++traced;
            std::printf("REGTRACE %llx size %llx %ux%u fmt %d mips %u layers %u flags %x type %u depth %u tile %u volume %d\n",
                        (unsigned long long)image.info.guest_address,
                        (unsigned long long)image.info.guest_size, image.info.size.width,
                        image.info.size.height, int(image.info.pixel_format), image.info.resources.levels,
                        image.info.resources.layers, u32(image.flags), u32(image.info.type),
                        image.info.size.depth, u32(image.info.tile_mode), int(image.info.props.is_volume));
        }
    }
    total_used_memory += Common::AlignUp(image.info.guest_size, 1024);
    image_bytes += Common::AlignUp(image.info.guest_size, 1024);
    ++image_count;
    image.lru_id = lru_cache.Insert(image_id, gc_tick);
    image.lru_touched_tick = gc_tick;

    AliasState* state{};
    u32 aliases{};
    bool inserted{};
    ForEachAlias(image, [&](ImageId candidate_id, Image& candidate) {
        if (!state) {
            auto result = alias_states.try_emplace(image.info.guest_address);
            state = std::addressof(result.first.value());
            inserted = result.second;
        }
        ++aliases;
        candidate.flags |= ImageFlagBits::Aliased;
        if (!IsLiveImage(state->backing, state->backing_uid) ||
            slot_images[state->backing].alias_generation < candidate.alias_generation) {
            state->backing = candidate_id, state->backing_uid = candidate.image_uid;
        }
    });
    if (state) {
        image.flags |= ImageFlagBits::Aliased;
        state->members = inserted ? aliases + 1 : state->members + 1;
    }

    ForEachPage(image.info.guest_address, image.info.guest_size,
                [this, image_id](u64 page) { page_table[page].push_back(image_id); });
}

void TextureCache::UnregisterImage(ImageId image_id) {
    Image& image = slot_images[image_id];
    ASSERT_MSG(True(image.flags & ImageFlagBits::Registered),
               "Trying to unregister an already unregistered image");
    image.flags &= ~ImageFlagBits::Registered;
    ++registry_generation;
    lru_cache.Free(image.lru_id);
    total_used_memory -= Common::AlignUp(image.info.guest_size, 1024);
    image_bytes -= Common::AlignUp(image.info.guest_size, 1024);
    --image_count;
    ForEachPage(image.info.guest_address, image.info.guest_size, [this, image_id](u64 page) {
        const auto page_it = page_table.find(page);
        ASSERT_MSG(page_it, "Unregistering unregistered page={:#x}", page << Traits::PAGE_BITS);
        auto& image_ids = *page_it;
        const auto vector_it = std::ranges::find(image_ids, image_id);
        ASSERT_MSG(vector_it != image_ids.end(), "Unregistering unregistered image in page={:#x}",
                   page << Traits::PAGE_BITS);
        image_ids.erase(vector_it);
    });
}

void TextureCache::TrackImage(ImageId image_id) {
    auto& image = slot_images[image_id];
    if (!(image.flags & ImageFlagBits::Registered)) {
        return;
    }
    const auto image_begin = image.info.guest_address;
    const auto image_end = image.info.guest_address + image.info.guest_size;
    if (image_begin == image.track_addr && image_end == image.track_addr_end) {
        return;
    }

    if (!image.IsTracked()) {
        // Re-track the whole image
        image.track_addr = image_begin;
        image.track_addr_end = image_end;
        tracker.UpdatePageWatchers(image_begin, image.info.guest_size, PageOp::Track);
    } else {
        if (image_begin < image.track_addr) {
            TrackImageHead(image_id);
        }
        if (image.track_addr_end < image_end) {
            TrackImageTail(image_id);
        }
    }
}

void TextureCache::TrackImageHead(ImageId image_id) {
    auto& image = slot_images[image_id];
    if (!(image.flags & ImageFlagBits::Registered)) {
        return;
    }
    const auto image_begin = image.info.guest_address;
    if (image_begin == image.track_addr) {
        return;
    }
    ASSERT(image.track_addr != 0 && image_begin < image.track_addr);
    const auto size = image.track_addr - image_begin;
    image.track_addr = image_begin;
    tracker.UpdatePageWatchers(image_begin, size, PageOp::Track);
}

void TextureCache::TrackImageTail(ImageId image_id) {
    auto& image = slot_images[image_id];
    if (!(image.flags & ImageFlagBits::Registered)) {
        return;
    }
    const auto image_end = image.info.guest_address + image.info.guest_size;
    if (image_end == image.track_addr_end) {
        return;
    }
    ASSERT(image.track_addr_end != 0 && image.track_addr_end < image_end);
    const auto addr = image.track_addr_end;
    const auto size = image_end - image.track_addr_end;
    image.track_addr_end = image_end;
    tracker.UpdatePageWatchers(addr, size, PageOp::Track);
}

void TextureCache::UntrackImage(ImageId image_id) {
    auto& image = slot_images[image_id];
    if (!image.IsTracked()) {
        return;
    }
    const auto addr = image.track_addr;
    const auto size = image.track_addr_end - image.track_addr;
    image.track_addr = 0;
    image.track_addr_end = 0;
    if (size != 0) {
        tracker.UpdatePageWatchers(addr, size, PageOp::Untrack);
    }
}

void TextureCache::UntrackImageHead(ImageId image_id) {
    auto& image = slot_images[image_id];
    const auto image_begin = image.info.guest_address;
    if (!image.IsTracked() || image_begin < image.track_addr) {
        return;
    }
    const auto addr = tracker.GetNextPageAddr(image_begin);
    const auto size = addr - image_begin;
    image.track_addr = addr;
    if (image.track_addr == image.track_addr_end) {
        // This image spans only 2 pages and both are modified,
        // but the image itself was not directly affected.
        // Cehck its hash later.
        MarkAsMaybeDirty(image_id, image);
    }
    tracker.UpdatePageWatchers(image_begin, size, PageOp::Untrack);
}

void TextureCache::UntrackImageTail(ImageId image_id) {
    auto& image = slot_images[image_id];
    const auto image_end = image.info.guest_address + image.info.guest_size;
    if (!image.IsTracked() || image.track_addr_end < image_end) {
        return;
    }
    ASSERT(image.track_addr_end != 0);
    const auto addr = tracker.GetPageAddr(image_end);
    const auto size = image_end - addr;
    image.track_addr_end = addr;
    if (image.track_addr == image.track_addr_end) {
        // This image spans only 2 pages and both are modified,
        // but the image itself was not directly affected.
        // Cehck its hash later.
        MarkAsMaybeDirty(image_id, image);
    }
    tracker.UpdatePageWatchers(addr, size, PageOp::Untrack);
}

extern std::atomic<u64> g_arena_resident_bytes;

// bbport: once a minute, what the game holds: VRAM, the texture cache, the old GPU-written
// tiled images the collector cannot free, and the process's own memory. A log ending in a
// crash after hours of play then shows what was growing.
void TextureCache::ReportMemory() {
    const auto now = std::chrono::steady_clock::now();
    if (now - memory_report_time < std::chrono::seconds(60)) {
        return;
    }
    const bool first = memory_report_time == std::chrono::steady_clock::time_point{};
    memory_report_time = now;
    if (first) {
        return; // a minute after the first submission, not at once
    }
    // Unused for a minute: the tick at the start of the second a minute ago.
    const u64 minute_tick = gc_tick_at_second[(gc_second - 60) % gc_tick_at_second.size()];
    u64 idle = 0, idle_bytes = 0, kept = 0, kept_bytes = 0;
    {
        std::scoped_lock lock{mutex};
        lru_cache.ForEachItemBelow(minute_tick, [&](ImageId image_id) {
            const auto& image = slot_images[image_id];
            ++idle;
            idle_bytes += image.info.guest_size;
            if (image.info.IsTiled() && image.SafeToDownload()) {
                ++kept;
                kept_bytes += image.info.guest_size;
            }
        });
    }
    const u64 vram = instance.CanReportMemoryUsage() ? instance.GetDeviceMemoryUsage() : 0;
    const auto process = BbProcessMemory::Get();
    std::printf("Memory: VRAM %llu MiB; textures %llu (%llu MiB), game memory backing %llu MiB "
                "(reserve %llu of %llu MiB used), unused for a minute %llu (%llu MiB), of them "
                "GPU-written tiled %llu (%llu MiB); process %llu MiB committed, %llu MiB in RAM\n",
                (unsigned long long)(vram >> 20), (unsigned long long)image_count,
                (unsigned long long)(image_bytes >> 20),
                (unsigned long long)(buffer_cache.ArenaBackedBytes() >> 20),
                (unsigned long long)(buffer_cache.ArenaReserveUsedBytes() >> 20),
                (unsigned long long)(buffer_cache.ArenaReserveBytes() >> 20),
                (unsigned long long)idle,
                (unsigned long long)(idle_bytes >> 20), (unsigned long long)kept,
                (unsigned long long)(kept_bytes >> 20),
                (unsigned long long)(process.private_bytes >> 20),
                (unsigned long long)(process.working_set >> 20));
    std::fflush(stdout);
    // bbport: BB_VMA_DUMP=<file> (the benchmark's vram.json): the allocator's detailed statistics
    // (every allocation, its type, size and usage) written there with each memory line.
    static const char* vma_dump = std::getenv("BB_VMA_DUMP");
    if (vma_dump && vma_dump[0]) {
        char* stats = nullptr;
        vmaBuildStatsString(instance.GetAllocator(), &stats, VK_TRUE);
        if (FILE* file = std::fopen(vma_dump, "wb")) {
            std::fputs(stats, file);
            std::fclose(file);
        }
        vmaFreeStatsString(instance.GetAllocator(), stats);
    }
}

void TextureCache::GarbageCollectImages() {
    Lbp3Stats::Timer gc_timer{Lbp3Stats::t_gc};
    // bbport: BB_GC_BUDGET_MB=N forces a fixed budget on any GPU (tests on a desktop, the
    // low-VRAM profile); the marks and the VRAM warning below follow it.
    static const u64 forced_budget = [] {
        const char* env = std::getenv("BB_GC_BUDGET_MB");
        return env ? std::strtoull(env, nullptr, 10) << 20 : 0;
    }();
    if (instance.CanReportMemoryUsage()) {
        u64 mem_budget_now = 0;
        instance.GetDeviceMemoryStats(total_used_memory, mem_budget_now);
        // bbport: the buffer cache's reserve (512 MiB of VRAM allocated at start for the game's
        // memory once VRAM is full) is not in use until then: counted, it put 6 GB cards half a
        // gigabyte closer to the marks than textures make them.
        const u64 reserve_free =
            buffer_cache.ArenaReserveBytes() - buffer_cache.ArenaReserveUsedBytes();
        total_used_memory -= std::min(total_used_memory, reserve_free);
        // bbport: what the card can still give this process, beyond the port's own budget. The
        // driver's budget already has other applications and its own reserve subtracted, so this
        // is the honest "is the card full" number: the budget the marks use is deliberately
        // conservative. Also after the reserve correction, so an untouched reserve does not read
        // as taken.
        const u64 card_free =
            mem_budget_now > total_used_memory ? mem_budget_now - total_used_memory : 0;
        // bbport: on integrated GPUs (Steam Deck) the usage covers system-memory heaps holding
        // much more than images (buffers backing guest memory), and the startup budget left
        // ~1 GB after its 8 GB system reserve: usage stayed above the critical mark, so the
        // collector evicted images used two or three frames ago on every submission and wrote
        // GPU-written ones back. Compare with the driver's current budget instead.
        if (instance.IsIntegrated() || forced_budget) {
            const u64 budget = forced_budget ? forced_budget : instance.GetDeviceMemoryBudgetNow();
            if (budget != 0) {
                trigger_gc_memory = budget / 10 * 7;
                pressure_gc_memory = budget / 100 * 85;
                critical_gc_memory = budget / 100 * 95;
            }
        }
        // bbport: tell the player before the card is full, 1.5 GB ahead by default
        // (BB_VRAM_WARN_MB, 0 turns it off) but not before the critical mark, again each 256 MiB
        // closer (bbport_vram_warning.h). Nothing is blocked: the game still closes when it runs
        // out, but the player has time to save. Discrete cards only - an integrated GPU's limit
        // is the system's memory, which is not this crash.
        static const u64 warn_mb = [] {
            const char* env = std::getenv("BB_VRAM_WARN_MB");
            return env ? std::strtoull(env, nullptr, 10) : 1536;
        }();
        // bbport: the FPS counter's readout: in use, and the limit the collector holds itself
        // to. The same numbers the warning below is based on. On an integrated GPU the limit is
        // the system-memory heap the GPU allocates from, which is the right number there too.
        const u64 limit = forced_budget ? forced_budget : instance.GetTotalMemoryBudget();
        BbOverlay::SetVramUsage(total_used_memory, limit, pressure_gc_memory,
                                critical_gc_memory, card_free);
        if (warn_mb != 0 && !instance.IsIntegrated()) {
            const u64 free = limit > total_used_memory ? limit - total_used_memory : 0;
            static BbVramWarning::State warning;
            if (warning.Check(free,
                              BbVramWarning::Margin(limit, critical_gc_memory, warn_mb << 20))) {
                // MB below a gigabyte: "780 MB" is more use near the end than "0.8 GB".
                const auto size = [](u64 bytes) {
                    return bytes >= 1_GB ? fmt::format("{:.1f} GB", double(bytes) / double(1_GB))
                                         : fmt::format("{} MB", bytes >> 20);
                };
                BbOverlay::Warn(
                    "Video memory is running low",
                    fmt::format("{} left of {} (card: {} free).\nSave now: the game can still "
                                "close. Lower resolution or upscaler frees the most.",
                                size(free), size(limit), size(card_free)),
                    limit != 0 ? float(double(total_used_memory) / double(limit)) : -1.0f);
                std::printf("VRAM: %llu MiB free of %llu MiB (%llu MiB in use), warned the player "
                            "to save\n",
                            static_cast<unsigned long long>(free >> 20),
                            static_cast<unsigned long long>(limit >> 20),
                            static_cast<unsigned long long>(total_used_memory >> 20));
            }
        }
    }
    // lbp3 F68: device memory vs the driver's budget every 5 s (LBP3_FRAME_STATS). Over the
    // budget, WDDM moves allocations to system memory and every frame crawls (water level at
    // render scale 2: 0.7-2 fps with the GPU "busy").
    static const bool vram_stats = std::getenv("LBP3_FRAME_STATS") != nullptr;
    if (vram_stats && instance.CanReportMemoryUsage()) {
        static auto vram_time = std::chrono::steady_clock::now();
        const auto now = std::chrono::steady_clock::now();
        if (now - vram_time >= std::chrono::seconds(5)) {
            vram_time = now;
            std::printf("VRAM: used %llu MiB, budget now %llu MiB (GC trigger %llu, pressure %llu, "
                        "critical %llu); images %llu, %llu MiB; buffer arenas %llu MiB\n",
                        (unsigned long long)(instance.GetDeviceMemoryUsage() >> 20),
                        (unsigned long long)(instance.GetDeviceMemoryBudgetNow() >> 20),
                        (unsigned long long)(trigger_gc_memory >> 20),
                        (unsigned long long)(pressure_gc_memory >> 20),
                        (unsigned long long)(critical_gc_memory >> 20),
                        (unsigned long long)image_count, (unsigned long long)(image_bytes >> 20),
                        (unsigned long long)(g_arena_resident_bytes.load() >> 20));
        }
    }
    // bbport: gc_tick (one per guest submission, hundreds a second) at each of the last 64
    // seconds, for ages in seconds. The usage compared is all of our VRAM, not only images: on a
    // discrete GPU it stays over the trigger, where an age of 16 ticks (~3 frames) would evict
    // every texture briefly off screen and upload it again. Below the pressure mark an image goes
    // once unused for BB_GC_IDLE_SECONDS (20): the textures of an area left behind.
    // (From bbport 0.3, deadinside28/bloodborne_pc 4d4d208.)
    const u64 second = u64(std::chrono::duration_cast<std::chrono::seconds>(
                               std::chrono::steady_clock::now().time_since_epoch())
                               .count());
    if (second != gc_second) {
        gc_second = second;
        gc_tick_at_second[second % gc_tick_at_second.size()] = gc_tick;
    }
    ReportMemory();
    if (total_used_memory < trigger_gc_memory) {
        return;
    }
    static const u64 idle_seconds = [] {
        const char* env = std::getenv("BB_GC_IDLE_SECONDS");
        return std::clamp<u64>(env ? std::strtoull(env, nullptr, 10) : 20, 1, 63);
    }();
    // Under pressure an image goes once unused for BB_GC_PRESSURE_IDLE_SECONDS (5), over the
    // critical mark for 1 s first, and only then by submissions (a fraction of a second). On
    // smaller cards the usage stayed over the pressure mark, so textures off screen for a moment
    // were evicted and uploaded again over the bus: the frame rate fell the longer the game
    // ran. (bbport 0.5, deadinside28/bloodborne_pc c7e3e55, via parsifal295's PR #63.)
    static const u64 pressure_idle_seconds = [] {
        const char* env = std::getenv("BB_GC_PRESSURE_IDLE_SECONDS");
        return std::clamp<u64>(env ? std::strtoull(env, nullptr, 10) : 5, 0, 63);
    }();
    // The tick at the start of that second (an older one where no submission came then).
    const auto tick_seconds_ago = [&](u64 seconds) {
        return gc_tick_at_second[(second - seconds) % gc_tick_at_second.size()];
    };
    const u64 idle_tick = tick_seconds_ago(idle_seconds);
    // Last used a minute ago or more (lru_touched_tick: real use, not the collector's Touch).
    const u64 minute_tick = gc_tick_at_second[(second - 60) % gc_tick_at_second.size()];
    std::scoped_lock lock{mutex};
    bool pressured = false;
    bool aggresive = false;
    u64 below_tick = 0;
    size_t num_deletions = 0;
    u32 visited = 0;

    // bbport: a mark counts only where evicting textures can bring the usage under it, at most half
    // of them. On 8 GB cards the game's other memory alone (~4 GB at 1440p: its memory's backing,
    // the upscaler) sat over the pressure mark, the usage hardly fell with what was evicted, and
    // every texture unused for 5 s went and was uploaded again all session: 1200-3000 a minute in
    // the players' logs. There the idle rule goes on (unused for BB_GC_IDLE_SECONDS).
    // BbToggle::GcRelievable set: every mark counts, as before.
    const auto relievable = [&](u64 mark) {
        return Lbp3Toggle::Disabled(Lbp3Toggle::GcRelievable) ||
               total_used_memory - mark < image_bytes / 2;
    };
    // emergency: still over the critical mark after evicting what was unused for a second.
    const auto configure = [&](bool allow_aggressive, bool emergency = false) {
        pressured = total_used_memory >= pressure_gc_memory && relievable(pressure_gc_memory);
        aggresive = allow_aggressive && total_used_memory >= critical_gc_memory &&
                    relievable(critical_gc_memory);
        const u64 ticks_to_destroy = std::min<u64>(aggresive ? 160 : pressured ? 80 : 16, gc_tick);
        below_tick = gc_tick - ticks_to_destroy;
        if (!pressured && !aggresive) {
            below_tick = std::min(below_tick, idle_tick);
        } else if (!emergency) {
            below_tick = std::min(below_tick, tick_seconds_ago(aggresive ? 1 : pressure_idle_seconds));
        }
        num_deletions = aggresive ? 40 : pressured ? 20 : 10;
        visited = 0;
    };
    const auto clean_up = [&](ImageId image_id) {
        if (num_deletions == 0 || ++visited > 256) {
            return true;
        }
        auto& image = slot_images[image_id];
        // lbp3: an old image overlapping a readback still on the GPU stays for a later pass.
        // LBP3 reads back two 64x512 images every frame inside memory where it also creates
        // other images; waiting here (~11 ms each, 15 per second in level 1) stalled the GPU
        // thread for 17% of its time.
        if (ReadbackBusy(image.info.guest_address, image.info.guest_size)) {
            return false;
        }
        bool download = image.SafeToDownload();
        const bool tiled = image.info.IsTiled();
        // bbport: images that cannot go now (GPU-written: their contents exist only here, and
        // tiled ones cannot be written back at all) neither use up the deletions nor stay first
        // in line. The oldest ten being such render targets stopped the collector for good, and
        // VRAM grew with every area visited up to the pressure mark (~10 GB on 16 GB; a 6 GB
        // card stayed over its critical mark with 0 evictions until ErrorOutOfDeviceMemory).
        // Past the critical mark, one unused for a minute went all the same, unwritten (render
        // targets of an area left behind).
        // bbport: not by default any more (BB_GC_DROP_OLD=1): dropped, a render target the game
        // still read lost its contents (black screen with sound on entering the Hunter's Dream,
        // 6 GB cards). Kept, an image past the VRAM budget goes to system memory (UniqueImage).
        static const bool drop_old = [] {
            const char* env = std::getenv("BB_GC_DROP_OLD");
            return env && env[0] == '1';
        }();
        const bool drop = drop_old && tiled && download && aggresive &&
                          image.lru_touched_tick < minute_tick;
        if (!drop && ((tiled && download) || (download && !pressured))) {
            if (tiled && download) {
                ++gc_kept;
                gc_kept_bytes += image.info.guest_size;
            }
            lru_cache.Touch(image.lru_id, gc_tick);
            return false;
        }
        --num_deletions;
        ResolveReadbacks(image.info.guest_address, image.info.guest_size, true,
                         ReadbackSource::CacheCleanup);
        download = image.SafeToDownload();
        if (drop) {
            ++gc_dropped;
        } else if (download) {
            // lbp3: synchronously, while the image still protects its pages. A deferred
            // write-back landed after FreeImage had unprotected them, over whatever the game
            // had meanwhile stored there (e.g. its heap after unloading an area).
            DownloadImageMemory(image_id, true);
            ++gc_downloads;
        }
        ++gc_evictions;
        FreeImage(image_id);
        if (total_used_memory < critical_gc_memory) {
            if (aggresive) {
                num_deletions >>= 2;
                aggresive = false;
                return false;
            }
            if (pressured && total_used_memory < pressure_gc_memory) {
                num_deletions >>= 1;
                pressured = false;
            }
        }
        return false;
    };

    // Try to remove anything old enough and not high priority.
    configure(false);
    gc_kept = gc_kept_bytes = 0;
    lru_cache.ForEachItemBelow(below_tick, clean_up);

    if (total_used_memory >= critical_gc_memory) {
        // If we are still over the critical limit, run an aggressive GC
        configure(true);
        gc_kept = gc_kept_bytes = 0;
        lru_cache.ForEachItemBelow(below_tick, clean_up);
    }
    if (total_used_memory >= critical_gc_memory) {
        // Still over it: what was used a moment ago goes too (out of memory otherwise).
        configure(true, true);
        lru_cache.ForEachItemBelow(below_tick, clean_up);
    }
    // lbp3: evictions under memory pressure, at most every 5 s (LBP3_FRAME_STATS or not).
    if (pressured || gc_downloads != 0) {
        const auto now = std::chrono::steady_clock::now();
        if (now - gc_report_time >= std::chrono::seconds(5)) {
            std::printf("Texture cache: memory pressure, %llu of %llu MiB (critical %llu): "
                        "%llu images evicted, %llu written back since the last report; "
                        "%llu old GPU-written tiled images kept (%llu MiB), %llu dropped\n",
                        (unsigned long long)(total_used_memory >> 20),
                        (unsigned long long)(pressure_gc_memory >> 20),
                        (unsigned long long)(critical_gc_memory >> 20),
                        (unsigned long long)gc_evictions, (unsigned long long)gc_downloads,
                        (unsigned long long)gc_kept, (unsigned long long)(gc_kept_bytes >> 20),
                        (unsigned long long)gc_dropped);
            gc_report_time = now;
            gc_evictions = gc_downloads = gc_dropped = 0;
        }
    } else if (gc_evictions != 0) {
        // bbport: evictions by the idle rule too (at most every 5 s), so two runs compare.
        const auto now = std::chrono::steady_clock::now();
        if (now - gc_report_time >= std::chrono::seconds(5)) {
            std::printf("Texture cache: %llu of %llu MiB: %llu idle images evicted since the last report "
                        "(textures %llu MiB)\n",
                        (unsigned long long)(total_used_memory >> 20),
                        (unsigned long long)(pressure_gc_memory >> 20),
                        (unsigned long long)gc_evictions, (unsigned long long)(image_bytes >> 20));
            gc_report_time = now;
            gc_evictions = 0;
        }
    }
}

void TextureCache::GarbageCollectSamplers() {
    total_used_samplers = samplers.size();
    if (total_used_samplers < trigger_gc_samplers) {
        return;
    }
    std::scoped_lock lock{samplers_mutex};
    bool pressured = false;
    bool aggresive = false;
    u64 ticks_to_destroy = 0;
    size_t num_deletions = 0;

    const auto configure = [&](bool allow_aggressive) {
        pressured = total_used_samplers >= pressure_gc_samplers;
        aggresive = allow_aggressive && total_used_samplers >= critical_gc_samplers;
        ticks_to_destroy = aggresive ? 160 : pressured ? 80 : 16;
        ticks_to_destroy = std::min(ticks_to_destroy, gc_tick);
        num_deletions = aggresive ? 40 : pressured ? 20 : 10;
    };
    const auto clean_up = [&](u64 hash) {
        if (num_deletions == 0) {
            return true;
        }
        --num_deletions;
        const size_t lru_id = samplers.at(hash).lru_id;
        samplers.erase(hash);
        sampler_lru_cache.Free(lru_id);
        return false;
    };

    // Try to remove anything old enough and not high priority.
    configure(false);
    sampler_lru_cache.ForEachItemBelow(gc_tick - ticks_to_destroy, clean_up);

    if (total_used_samplers >= critical_gc_samplers) {
        // If we are still over the critical limit, run an aggressive GC
        configure(true);
        sampler_lru_cache.ForEachItemBelow(gc_tick - ticks_to_destroy, clean_up);
    }
}

void TextureCache::RunGarbageCollector() {
    SCOPE_EXIT {
        ++gc_tick;
    };

    GarbageCollectImages();
    GarbageCollectSamplers();
}

void TextureCache::TouchImage(const Image& image) {
    // Unregistered images (staged stencil copies, sgdc3 553bcf9) have no LRU entry.
    if (False(image.flags & ImageFlagBits::Registered)) {
        return;
    }
    if (image.lru_touched_tick == gc_tick) {
        return;
    }
    image.lru_touched_tick = gc_tick;
    lru_cache.Touch(image.lru_id, gc_tick);
}

ImageId TextureCache::InsertImage(const ImageInfo& info) {
    const ImageId image_id = slot_images.Insert(instance, runtime, slot_image_views, info);
    if (!slot_images[image_id].allocation_failed) [[likely]] {
        return image_id;
    }
    // bbport: the GPU has no memory left for it, past the driver's budget too (4 GB cards, on
    // entering a big area or the Hunter's Dream). Unused textures go at once, more each round,
    // before the image is given up on: a moment's stutter instead of the game ending.
    u64 freed = 0;
    for (u64 want : {u64(64) << 20, u64(256) << 20, u64(1024) << 20}) {
        want = std::max<u64>(want, u64(info.guest_size) * 2);
        freed += ReclaimMemoryFor(info.guest_address, info.guest_size, want);
        if (slot_images[image_id].RetryAllocation()) {
            static int reported = 0;
            if (reported < 8) {
                ++reported;
                std::printf("GPU: video memory full: %llu MiB of unused textures freed for a "
                            "new %ux%u image\n",
                            (unsigned long long)(freed >> 20), info.size.width, info.size.height);
                std::fflush(stdout);
            }
            return image_id;
        }
    }
    std::printf("GPU: video memory full: no memory for a %ux%u image after freeing %llu MiB of "
                "unused textures\n",
                info.size.width, info.size.height, (unsigned long long)(freed >> 20));
    std::fflush(stdout);
    UNREACHABLE_MSG("Failed allocating image with error {}",
                    vk::to_string(vk::Result::eErrorOutOfDeviceMemory));
    return image_id;
}

u64 TextureCache::ReclaimMemoryFor(VAddr addr, size_t size, u64 bytes) {
    // Unused for 2 s: in no command buffer still being recorded, and with WaitSubmitted in
    // none the GPU is still running, so destroying it at once is safe. Images holding GPU
    // results (render targets) stay: writing them back here would stall in the middle of a
    // draw; textures are uploaded again from guest memory when next used.
    const u64 second = u64(std::chrono::duration_cast<std::chrono::seconds>(
                               std::chrono::steady_clock::now().time_since_epoch())
                               .count());
    const u64 unused_tick =
        std::min(gc_tick, gc_tick_at_second[(second - 2) % gc_tick_at_second.size()]);
    boost::container::small_vector<ImageId, 64> victims;
    u64 freed = 0;
    lru_cache.ForEachItemBelow(unused_tick, [&](ImageId image_id) {
        if (freed >= bytes) {
            return true;
        }
        const Image& image = slot_images[image_id];
        // No backing (an undefined format): it holds no memory. lbp3: nor one a readback
        // still reads.
        if (!image.backing || image.lru_touched_tick >= unused_tick ||
            True(image.flags & ImageFlagBits::GpuModified) ||
            True(image.flags & ImageFlagBits::NotInBuffer) || image.scene_proxy ||
            image.usage.vo_surface || image.binding.is_bound || image.binding.is_target ||
            image.allocation_failed || image.Overlaps(addr, size) ||
            ReadbackBusy(image.info.guest_address, image.info.guest_size)) {
            return false;
        }
        victims.push_back(image_id);
        freed += Common::AlignUp(image.GetHostImageSize(), 1024);
        return false;
    });
    if (victims.empty()) {
        return 0;
    }
    scheduler.WaitSubmitted();
    for (const ImageId image_id : victims) {
        UntrackImage(image_id);
        UnregisterImage(image_id);
        DeleteImage(image_id, true);
        ++gc_evictions;
    }
    return freed;
}

void TextureCache::DeleteImage(ImageId image_id, bool now) {
    Image& image = slot_images[image_id];
    WatchImage("deleted", image, 0, image_id); // lbppc: LBPPC_WATCH_ADDR
    CancelReadbacks(image.info.guest_address, image.info.guest_size);
    ASSERT_MSG(!image.IsTracked(), "Image was not untracked");
    ASSERT_MSG(False(image.flags & ImageFlagBits::Registered), "Image was not unregistered");

    // Free the staged stencil copy with its source; it is never tracked or registered.
    if (image.stencil_copy_id && slot_images.IsAllocated(image.stencil_copy_id) &&
        slot_images[image.stencil_copy_id].image_uid == image.stencil_copy_uid) {
        const ImageId copy_id = image.stencil_copy_id;
        image.DisassociateStencilCopy();
        DeleteImage(copy_id, now);
    }

    const auto alias_it = True(image.flags & ImageFlagBits::Aliased)
                              ? alias_states.find(image.info.guest_address)
                              : alias_states.end();
    if (alias_it != alias_states.end()) {
        AliasState& state = alias_it.value();
        // ponytail: no copy here (DeleteImage also runs on guest threads through UnmapMemory,
        // which must not record commands); the aliases then re-read guest memory.
        if ((state.writer == image_id && state.writer_uid == image.image_uid) ||
            (state.backing == image_id && state.backing_uid == image.image_uid)) {
            state.ResetAuthority();
        }
        if (state.members <= 2) {
            ForEachAlias(image, [](ImageId, Image& candidate) {
                candidate.flags &= ~ImageFlagBits::Aliased;
            });
            alias_states.erase(alias_it);
        } else {
            --state.members;
        }
    }

    // Remove any registered meta areas.
    const auto& meta_info = image.info.meta_info;
    if (meta_info.cmask_addr) {
        surface_metas.erase(meta_info.cmask_addr);
    }
    if (meta_info.fmask_addr) {
        surface_metas.erase(meta_info.fmask_addr);
    }
    if (meta_info.htile_addr) {
        surface_metas.erase(meta_info.htile_addr);
    }

    {
        std::unique_lock lk{download_images_mutex};
        if (download_images.contains(image_id)) {
            download_images.erase(image_id);
        }
    }

    // Reclaim image and any image views it references.
    // lbppc (merge M-R1): not const, and moved into DeferOperation below. UniqueFunction(Functor&&)
    // with a named (lvalue) lambda deduces Functor as a reference and kept a pointer to this stack
    // frame: the deferred erase later ran with this == nullptr (boot crash at +0x32b54b, m-r1c).
    auto erase = [this, image_id] {
        Image& image = slot_images[image_id];
        for (auto& backing : image.backing_images) {
            for (const ImageViewId image_view_id : backing.image_view_ids) {
                slot_image_views.Erase(image_view_id);
            }
        }
        slot_images.Erase(image_id);
    };
    if (now) {
        erase(); // bbport: ReclaimMemoryFor, after WaitSubmitted
        return;
    }
    scheduler.DeferOperation(std::move(erase));
}

} // namespace VideoCore
