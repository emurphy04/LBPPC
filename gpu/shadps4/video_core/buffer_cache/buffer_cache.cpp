// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <chrono>
#include <array>
#include <map>
#include <unordered_map>
#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <magic_enum/magic_enum.hpp>
#include "lbp3_copy.h"
#include "lbp3_toggles.h"
#include "common/alignment.h"
#include "core/debug_state.h"
#include "core/memory.h"
#include "video_core/amdgpu/liverpool.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/buffer_cache/buffer_cache.h"
#include "video_core/buffer_cache/lbppc_drawpos.h"
#include "video_core/buffer_cache/memory_tracker.h"
#include "video_core/buffer_cache/region_definitions.h"
#include "video_core/renderer_vulkan/vk_graphics_pipeline.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_wait_diagnostics.h"
#include "video_core/texture_cache/texture_cache.h"

#include <vk_mem_alloc.h>

namespace VideoCore {

static constexpr size_t GDS_BUFFER_SIZE = 64_KB;
static constexpr size_t STREAM_BUFFER_SIZE = 128_MB;
// bbport: game memory backing comes from slabs of this size; its use is tracked per 2 MiB chunk.
static constexpr u64 SLAB_SIZE = 32_MB;
static constexpr u64 CHUNK_BITS = 21;
static constexpr u64 CHUNK_SIZE = u64{1} << CHUNK_BITS;
// BB_ARENA_DEBUG=1: every release, unbind and freed slab in the log.
static const bool arena_debug = [] {
    const char* env = std::getenv("BB_ARENA_DEBUG");
    return env && env[0] == '1';
}();

static constexpr auto ARENA_USAGE =
    vk::BufferUsageFlagBits::eTransferSrc | vk::BufferUsageFlagBits::eTransferDst |
    vk::BufferUsageFlagBits::eUniformBuffer | vk::BufferUsageFlagBits::eStorageBuffer |
    vk::BufferUsageFlagBits::eIndexBuffer | vk::BufferUsageFlagBits::eVertexBuffer |
    vk::BufferUsageFlagBits::eIndirectBuffer | vk::BufferUsageFlagBits::eShaderDeviceAddress;

std::optional<u32> FindMemoryType(const vk::PhysicalDeviceMemoryProperties& properties,
                                  vk::MemoryPropertyFlags wanted, u32 memory_type_bits) {
    for (u32 i = 0; i < properties.memoryTypeCount; ++i) {
        if (((memory_type_bits >> i) & 1) == 0) {
            continue;
        }
        const auto flags = properties.memoryTypes[i].propertyFlags;
        if ((flags & wanted) == wanted) {
            return i;
        }
    }
    return std::nullopt;
}

BufferCache::BufferCache(const Vulkan::Instance& instance_, Vulkan::Scheduler& scheduler_,
                         Vulkan::Runtime& runtime_, AmdGpu::Liverpool* liverpool_,
                         TextureCache& texture_cache_, PageManager& tracker)
    : instance{instance_}, scheduler{scheduler_}, runtime{runtime_},
      staging_pool{runtime_.GetStagingPool()}, liverpool{liverpool_},
      memory{Core::Memory::Instance()}, texture_cache{texture_cache_},
      memory_tracker{std::make_unique<MemoryTracker>(tracker)},
      stream_buffer{instance, scheduler, MemoryType::Stream, STREAM_BUFFER_SIZE},
      gds_buffer{instance, 0, GDS_BUFFER_SIZE, MemoryType::Stream, "GDS Buffer"},
      memory_semaphore{instance} {
    while (arena_page_bits > MIN_ARENA_PAGE_BITS &&
           (u64{2} << arena_page_bits) > instance.GetMaxBufferSize()) {
        --arena_page_bits;
    }
    arena_page_size = u64{1} << arena_page_bits;
    num_arena_pages = u64{1} << (ADDRESS_SPACE_BITS - arena_page_bits);
    if (arena_page_bits != MAX_ARENA_PAGE_BITS) {
        LOG_INFO(Render_Vulkan, "Buffer arenas of {} MiB (driver buffer limit {} MiB)",
                 arena_page_size >> 20, instance.GetMaxBufferSize() >> 20);
    }
    const vk::BufferCreateInfo probe_ci = {
        .flags =
            vk::BufferCreateFlagBits::eSparseBinding | vk::BufferCreateFlagBits::eSparseResidency,
        .size = arena_page_size,
        .usage = ARENA_USAGE,
        .sharingMode = vk::SharingMode::eExclusive,
    };
    const vk::DeviceBufferMemoryRequirements req_info = {
        .pCreateInfo = &probe_ci,
    };
    const auto device = instance.GetDevice();
    const auto reqs = device.getBufferMemoryRequirements(req_info).memoryRequirements;
    block_size = Common::AlignUp(std::max<u64>(reqs.alignment, MIN_BLOCK_SIZE), reqs.alignment);
    ASSERT_MSG(std::popcount(block_size) == 1, "Sparse block size {} is not a power of 2",
               block_size);
    block_shift = std::bit_width(block_size) - 1;
    blocks_per_arena_page = arena_page_size / block_size;
    blocks_per_arena_page_shift = arena_page_bits - block_shift;
    arena_memory_type_index =
        FindMemoryType(instance.GetMemoryProperties(), vk::MemoryPropertyFlagBits::eDeviceLocal,
                       reqs.memoryTypeBits)
            .value();
    arena_memory_type_bits = reqs.memoryTypeBits;
    // bbport: discrete GPUs keep a reserve of VRAM for the guest memory backing (EnsureResident).
    // It only grows as areas load and, on NVIDIA, cannot be outside VRAM (sparse buffers accept
    // VRAM types only): on 4 GB cards textures filled VRAM and the next area stopped the game
    // with ErrorOutOfDeviceMemory. Textures keep their own placement (a reserve made by moving
    // them to system memory cost FPS after every area load in 1.9).
    // bbport: only where the arena has no memory type outside VRAM. AMD and Intel accept system
    // memory for it (EnsureResident falls back to that first): there the reserve held ~480 MiB
    // of a 4 GB card for good and was never used (RX 6500 XT: "reserve 0 of 478 MiB used").
    const auto& arena_props = instance.GetMemoryProperties();
    const u32 arena_heap = arena_props.memoryTypes[arena_memory_type_index].heapIndex;
    bool system_fallback = false;
    for (u32 i = 0; i < arena_props.memoryTypeCount; ++i) {
        system_fallback |= ((arena_memory_type_bits >> i) & 1) != 0 &&
                           arena_props.memoryTypes[i].heapIndex != arena_heap;
    }
    if (!instance.IsIntegrated() && !system_fallback) {
        const auto& props = instance.GetMemoryProperties();
        const u64 heap = props.memoryHeaps[props.memoryTypes[arena_memory_type_index].heapIndex].size;
        const u64 size = Common::AlignDown(std::min<u64>(512_MB, heap / 8), block_size);
        const vk::MemoryAllocateFlagsInfo reserve_flags = {
            .flags = vk::MemoryAllocateFlagBits::eDeviceAddress,
        };
        const auto [result, memory] = device.allocateMemory({
            .pNext = &reserve_flags,
            .allocationSize = size,
            .memoryTypeIndex = arena_memory_type_index,
        });
        if (result == vk::Result::eSuccess) {
            reserve_memory = memory;
            reserve_size = size;
            Slab slab{.memory = memory, .vram = true, .reserve = true,
                      .pieces = static_cast<u32>(size >> block_shift)};
            for (u32 piece = slab.pieces; piece-- > 0;) {
                slab.free.push_back(piece);
            }
            slab_of[static_cast<VkDeviceMemory>(memory)] = static_cast<u32>(slabs.size());
            slabs.push_back(std::move(slab));
        }
    }
    ASSERT_MSG(block_shift <= CHUNK_BITS, "Sparse block size {} is over 2 MiB", block_size);
    chunk_used.assign(u64{1} << (ADDRESS_SPACE_BITS - CHUNK_BITS), 0);
    chunk_flags.assign(chunk_used.size(), 0);
    arena_start_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                         std::chrono::steady_clock::now().time_since_epoch())
                         .count();

    const u64 bda_pagetable_size =
        (blocks_per_arena_page * num_arena_pages) * sizeof(vk::DeviceAddress);
    fault_manager = std::make_unique<FaultManager>(instance, scheduler, *this, block_shift,
                                                   blocks_per_arena_page * num_arena_pages);
    bda_pagetable_buffer = std::make_unique<Buffer>(
        instance, 0, bda_pagetable_size, MemoryType::DeviceLocal, "BDA Page Table Buffer");
    runtime.FillBuffer(bda_pagetable_buffer.get(), 0u, bda_pagetable_size, 0u);
}

BufferCache::~BufferCache() = default;

void BufferCache::TickFrame() {
    if (std::exchange(fault_process_pending, false)) {
        fault_manager->ProcessFaultBuffer();
    }
}

namespace {
// LBP3_PERF_DIAG: CPU write faults and GPU-written bindings per 1 MiB region, every 5 s.
struct WriteDiag {
    struct Row { u64 faults, faults_gpu, gpu_binds, gpu_bytes; };
    std::mutex mutex;
    std::map<u64, Row> rows;
    std::chrono::steady_clock::time_point window = std::chrono::steady_clock::now();
    void Add(VAddr address, bool gpu_write, bool gpu_modified, u64 size) {
        std::scoped_lock lock{mutex};
        auto& row = rows[address >> 20];
        if (gpu_write) {
            ++row.gpu_binds;
            row.gpu_bytes += size;
        } else {
            ++row.faults;
            row.faults_gpu += gpu_modified;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now - window < std::chrono::seconds(5)) {
            return;
        }
        std::vector<std::pair<u64, Row>> sorted(rows.begin(), rows.end());
        std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) {
            return a.second.faults + a.second.gpu_binds > b.second.faults + b.second.gpu_binds;
        });
        std::printf("Write tracking (5 s): region, CPU write faults (on GPU-written pages), GPU-written bindings, MiB\n");
        for (size_t i = 0; i < sorted.size() && i < 10; ++i) {
            const auto& r = sorted[i].second;
            std::printf("  %#012llx: %6llu faults (%llu), %6llu bindings %.1f MiB\n",
                        (unsigned long long)(sorted[i].first << 20), (unsigned long long)r.faults,
                        (unsigned long long)r.faults_gpu, (unsigned long long)r.gpu_binds,
                        r.gpu_bytes / 1048576.0);
        }
        rows.clear();
        window = now;
    }
    static WriteDiag& Get() {
        static WriteDiag diag;
        return diag;
    }
};
} // namespace

void BufferCache::InvalidateMemory(VAddr device_addr, u64 size, bool assume_locks) {
    if (Vulkan::WaitDiagnostics::Enabled()) {
        WriteDiag::Get().Add(device_addr, false, IsRegionGpuModified(device_addr, size), size);
    }
    memory_tracker->InvalidateRegion(device_addr, size, [this, device_addr, size, assume_locks] {
        ReadMemory(device_addr, size, true, assume_locks);
    });
}

// lbp3: the game fills its per-frame buffers (constants, skinning output) sequentially and
// every 4 KiB page cost a protection fault (~110k/s in the test scene, a fifth of each
// render worker's time in the kernel). A fault unprotects the aligned window around it instead;
// pages marked CPU-modified without being written only cost an upload when bound.
// Item: context = BufferCache, source = guest address, destination = host pointer, size,
// extra = the Buffer whose mapping holds the destination (flushed after the copy).
void BufferCache::RunGuestCopy(const Lbp3Copy::Item& item) {
    auto* cache = static_cast<BufferCache*>(item.context);
    auto* dst = reinterpret_cast<u8*>(item.destination);
    cache->memory->CopySparseMemory(item.source, dst, item.size);
    if (LbppcDrawPos::Enabled()) {
        LbppcDrawPos::ScanC(item.source, dst, item.size);
    }
    auto* buffer = reinterpret_cast<Buffer*>(item.extra);
    buffer->Flush(dst - buffer->mapped_data.data(), item.size);
}

// Small guest copies run on the recording thread (it spins for work: no wakeup, and it is
// idle most of the time); PoolSmallCopies (toggle 524288) batches them for the copy threads.
void BufferCache::SmallGuestCopy(const Lbp3Copy::Item& item) {
    if (scheduler.IsRecordingDeferred() && !Lbp3Toggle::Disabled(Lbp3Toggle::PoolSmallCopies)) {
        scheduler.RecordHostCopy([item] { item.run(item); });
        return;
    }
    Lbp3Copy::QueueCopy(item);
}

void BufferCache::ExtendWriteFault(VAddr device_addr) {
    static const u64 window = [] {
        const char* env = std::getenv("LBP3_FAULT_WINDOW");
        const u64 kib = env ? std::strtoull(env, nullptr, 10) : 256;
        return std::bit_ceil(std::clamp<u64>(kib, 4, 1024)) * 1024;
    }();
    if (window <= BYTES_PER_PAGE || Lbp3Toggle::Disabled(Lbp3Toggle::FaultWindow)) {
        return;
    }
    memory_tracker->ExtendWriteFault(Common::AlignDown(device_addr, window), window);
}

namespace {
// lbppc (LBPPC_PROFILE=1): every 5 s, the guest writes and reads that had to wait for GPU-written data to be
// copied back ("Readback:"), by 1 MiB region, with the time each waited: the GPU thread finishes all queued
// GPU work for each one.
void NoteReadback(VAddr address, u64 size, bool is_write, u64 ns, u64 downloaded) {
    static const bool enabled = [] {
        const char* env = std::getenv("LBPPC_PROFILE");
        return env && env[0] == '1';
    }();
    if (!enabled) {
        return;
    }
    // lbppc: how many of them found GPU data to copy back at all (the rest were GPU-marked pages
    // with no GPU-written bytes in the window).
    static std::atomic<u64> with_data{0}, data_bytes{0};
    with_data += downloaded != 0;
    data_bytes += downloaded;
    struct Region {
        u64 count{}, ns{}, bytes{}, writes{};
    };
    static std::mutex mutex;
    static std::map<u64, Region> regions;
    static auto window = std::chrono::steady_clock::now();
    std::scoped_lock lock{mutex};
    auto& region = regions[address >> 20];
    ++region.count;
    region.ns += ns;
    region.bytes += size;
    region.writes += is_write;
    const auto now = std::chrono::steady_clock::now();
    if (now - window < std::chrono::seconds(5)) {
        return;
    }
    window = now;
    u64 count = 0, total_ns = 0;
    for (const auto& [key, r] : regions) {
        count += r.count;
        total_ns += r.ns;
    }
    std::vector<std::pair<u64, Region>> sorted(regions.begin(), regions.end());
    std::sort(sorted.begin(), sorted.end(),
              [](const auto& a, const auto& b) { return a.second.ns > b.second.ns; });
    char line[1024];
    int len = std::snprintf(line, sizeof(line), "Readback: %llu in 5 s (%llu with GPU data, %.1f KB), %.1f ms waited:",
                            static_cast<unsigned long long>(count),
                            static_cast<unsigned long long>(with_data.exchange(0)),
                            data_bytes.exchange(0) / 1024.0, total_ns / 1e6);
    for (size_t i = 0; i < sorted.size() && i < 6 && len > 0 && len < int(sizeof(line)) - 96; ++i) {
        const auto& [key, r] = sorted[i];
        len += std::snprintf(line + len, sizeof(line) - len, "%s %#llx: %llu (%llu writes), %.1f ms, %.1f KB",
                             i ? "," : "", static_cast<unsigned long long>(key << 20),
                             static_cast<unsigned long long>(r.count),
                             static_cast<unsigned long long>(r.writes), r.ns / 1e6, r.bytes / 1024.0);
    }
    std::puts(line);
    regions.clear();
}
} // namespace

void BufferCache::ReadMemory(VAddr device_addr, u64 size, bool is_write, bool assume_locks) {
    const auto flush_request = [this, device_addr, size, is_write] {
        const auto started = std::chrono::steady_clock::now();
        const u32 first_block = device_addr >> block_shift;
        const u32 last_block = (device_addr + size - 1) >> block_shift;
        const auto* arena = GetArena(first_block, last_block);

        // GPU-modified ranges come as many small scattered islands,
        // so the download is widened to a window around the request
        constexpr u64 WindowSize = 512_KB;
        const VAddr arena_end = arena->cpu_addr + arena->size_bytes;
        const VAddr window_start =
            std::max<VAddr>(Common::AlignDown(device_addr, WindowSize), arena->cpu_addr);
        const VAddr window_end = std::min<VAddr>(
            std::max<VAddr>(window_start + WindowSize, device_addr + size), arena_end);
        // lbppc: LBPPC_WRITE_FAULT_NO_READBACK=1 (test): a guest write into GPU-written memory takes the
        // guest's bytes as the newest instead of first copying the GPU's back, which finishes all queued GPU
        // work (LBP3's second level: about 13 a frame, 12% of the time). The GPU's data in that window is
        // dropped, so a later guest read of it sees the old bytes.
        static const bool no_write_readback = [] {
            const char* env = std::getenv("LBPPC_WRITE_FAULT_NO_READBACK");
            return env && env[0] == '1';
        }();
        last_download_bytes = 0;
        if (is_write && no_write_readback) {
            gpu_modified_ranges.Subtract(window_start, window_end - window_start);
            memory_tracker->UnmarkRegionAsGpuModified(window_start, window_end - window_start, true);
        } else {
            DownloadMemory(arena, window_start, window_end - window_start);
        }
        if (is_write) {
            memory_tracker->MarkRegionAsCpuModified(device_addr, size);
        }
        NoteReadback(device_addr, size, is_write,
                     std::chrono::duration_cast<std::chrono::nanoseconds>(
                         std::chrono::steady_clock::now() - started)
                         .count(),
                     last_download_bytes);
    };
    // lbppc: LBPPC_WRITE_FAULT_NO_WAIT=1 (default off; only with LBPPC_WRITE_FAULT_NO_READBACK=1): a guest
    // thread's write fault on GPU-written memory no longer waits for the command thread. With no readback,
    // flush_request above only changes page state: the tracker part (GPU bits off, CPU bits on, protection
    // lifted, for the same window) runs here, on the faulting thread, under the region locks, as
    // MemoryTracker::InvalidateRegion and ExtendWriteFault already do on this thread. What needs the command
    // thread is gpu_modified_ranges (not thread-safe): its window is cleared there later, without waiting, and
    // only for pages the GPU has not written again by then (the command thread drains the draw pipe before a
    // command, so every GPU write recorded before it is marked); pages written again keep their entries, a
    // superset that downloads intersect with the tracker's GPU pages. The result is the blocking path's with the
    // command thread a few draws further behind when the fault came, which the blocking path allows anyway.
    static const bool no_wait = [] {
        const char* readback = std::getenv("LBPPC_WRITE_FAULT_NO_READBACK");
        const char* env = std::getenv("LBPPC_WRITE_FAULT_NO_WAIT");
        const bool on = env && env[0] == '1' && readback && readback[0] == '1';
        if (env && env[0] == '1') {
            std::printf("Write faults: %s (LBPPC_WRITE_FAULT_NO_WAIT)\n",
                        on ? "GPU-written pages are taken without waiting for the GPU thread"
                           : "ignored, it needs LBPPC_WRITE_FAULT_NO_READBACK=1");
        }
        return on;
    }();
    if (no_wait && is_write && !assume_locks) {
        const u64 arena_page = device_addr >> arena_page_bits;
        if (arena_page < address_space.size() && address_space[arena_page]) {
            constexpr u64 WindowSize = 512_KB;
            const VAddr page_start = arena_page << arena_page_bits;
            const VAddr page_end = page_start + arena_page_size;
            const VAddr window_start =
                std::max<VAddr>(Common::AlignDown(device_addr, WindowSize), page_start);
            const VAddr window_end = std::min<VAddr>(
                std::max<VAddr>(window_start + WindowSize, device_addr + size), page_end);
            memory_tracker->UnmarkRegionAsGpuModified(window_start, window_end - window_start, true);
            memory_tracker->MarkRegionAsCpuModified(device_addr, size);
            BbStats::fault_readbacks.fetch_add(1, std::memory_order_relaxed);
            liverpool->SendCommand([this, window_start, window_end] {
                for (VAddr page = window_start; page < window_end; page += BYTES_PER_PAGE) {
                    const u64 length = std::min<u64>(BYTES_PER_PAGE, window_end - page);
                    if (!memory_tracker->IsRegionGpuModified(page, length)) {
                        gpu_modified_ranges.Subtract(page, length);
                    }
                }
            });
            return;
        }
        // No arena there (not expected for a GPU-written page): the blocking path below.
    }
    if (assume_locks) {
        flush_request();
    } else {
        BbStats::fault_readbacks.fetch_add(1, std::memory_order_relaxed);
        BbStats::Timer timer{BbStats::t_fault_readbacks};
        liverpool->SendCommand<true>(std::move(flush_request));
    }
}

void BufferCache::DownloadMemory(const Buffer* arena, VAddr device_addr, u64 size) {
    boost::container::small_vector<vk::BufferCopy, 1> copies;
    u64 total_size_bytes = 0;
    const VAddr arena_base = arena->cpu_addr;
    memory_tracker->ForEachDownloadRange<false>(device_addr, size, [&](u64 address, u64 size) {
        const auto add_download = [&](VAddr start, VAddr end) {
            const u64 new_offset = start - arena_base;
            const u64 new_size = end - start;
            copies.push_back(vk::BufferCopy{
                .srcOffset = new_offset,
                .dstOffset = total_size_bytes,
                .size = new_size,
            });
            // Align up to avoid cache conflicts
            constexpr u64 align = 64ULL;
            constexpr u64 mask = ~(align - 1ULL);
            total_size_bytes += (new_size + align - 1) & mask;
        };
        gpu_modified_ranges.ForEachInRange(address, size, add_download);
        gpu_modified_ranges.Subtract(address, size);
    });
    if (Vulkan::WaitDiagnostics::Enabled()) {
        // LBP3_PERF_DIAG: synchronous buffer downloads by 1 MiB region, every 5 s.
        struct Row { u64 calls, bytes, copies; };
        static std::map<u64, Row> rows;
        static auto window = std::chrono::steady_clock::now();
        auto& row = rows[device_addr >> 20];
        ++row.calls;
        row.bytes += total_size_bytes;
        row.copies += copies.size();
        const auto now = std::chrono::steady_clock::now();
        if (now - window >= std::chrono::seconds(5)) {
            std::vector<std::pair<u64, Row>> sorted(rows.begin(), rows.end());
            std::sort(sorted.begin(), sorted.end(),
                      [](const auto& a, const auto& b) { return a.second.calls > b.second.calls; });
            std::printf("Buffer downloads (5 s): %zu regions\n", sorted.size());
            for (size_t i = 0; i < sorted.size() && i < 8; ++i) {
                std::printf("  %#012llx: %llu calls, %llu copies, %.1f KiB\n",
                            (unsigned long long)(sorted[i].first << 20),
                            (unsigned long long)sorted[i].second.calls,
                            (unsigned long long)sorted[i].second.copies,
                            sorted[i].second.bytes / 1024.0);
            }
            rows.clear();
            window = now;
        }
    }
    last_download_bytes = total_size_bytes;
    if (total_size_bytes == 0) {
        return;
    }
    const auto download = staging_pool.Request(total_size_bytes, VideoCore::MemoryType::HostCached);
    for (auto& copy : copies) {
        copy.dstOffset += download.offset;
    }
    runtime.CopyBuffer(arena, download.buffer, copies);
    scheduler.Finish();

    download.buffer->Invalidate(download.offset, download.size);
    // lbppc diagnostics: LBPPC_NO_DOWNLOAD=1 keeps GPU-written data out of guest memory.
    static const bool no_download = std::getenv("LBPPC_NO_DOWNLOAD") != nullptr;
    if (no_download) {
        static int logged;
        if (logged++ < 5) {
            std::printf("lbppc: download of %zu ranges at %#llx skipped\n", copies.size(),
                        (unsigned long long)device_addr);
        }
        copies.clear();
    }
    for (const auto& copy : copies) {
        auto* dst_addr = std::bit_cast<u8*>(arena_base + copy.srcOffset);
        memory->TryWriteBacking(dst_addr, download.mapped + (copy.dstOffset - download.offset),
                                copy.size);
    }
    memory_tracker->UnmarkRegionAsGpuModified(device_addr, size, false);
}

namespace {
// lbp3: LBP3_BUFFER_STATS=1 — how buffer bindings reach the GPU, by guest region (256 MiB),
// printed every 5 s: small read-only copies into the stream buffer, arena bindings, and the
// bytes those re-upload after CPU writes. Input for engine-level short paths.
struct BufferStats {
    struct Region {
        u64 stream_count{}, stream_bytes{}, arena_count{}, arena_bytes{}, upload_bytes{};
    };
    std::map<u64, Region> regions;
    /// Hot window: frame of the last binding per 64 KiB block, and the distribution of the
    /// frames between uses (1, 2, 3, 4, 5-8, 9-16, 17+): the ring's reuse distance.
    std::unordered_map<u64, u64> last_use;
    std::array<u64, 7> reuse{};
    std::chrono::steady_clock::time_point window = std::chrono::steady_clock::now();
    u64 calls = 0;
};
/// 256 MiB regions; 1 MiB inside the hot 0x104xxxxxxx window (the engine's frame data).
BufferStats& Stats();
void NoteHotUse(VAddr address, u32 size) {
    if ((address >> 28) != 0x104) {
        return;
    }
    auto& st = Stats();
    const u64 frame = Lbp3Stats::gpu_frames.load(std::memory_order_relaxed);
    for (u64 block = address >> 16; block <= (address + size - 1) >> 16; ++block) {
        auto [it, inserted] = st.last_use.try_emplace(block, frame);
        if (!inserted && it->second != frame) {
            const u64 d = frame - it->second;
            ++st.reuse[d <= 4 ? d - 1 : d <= 8 ? 4 : d <= 16 ? 5 : 6];
            it->second = frame;
        }
    }
}
u64 RegionKey(VAddr address) {
    return (address >> 28) == 0x104 ? (address >> 20) | (1ull << 40) : address >> 28;
}
bool BufferStatsEnabled() {
    static const bool enabled = [] {
        const char* value = std::getenv("LBP3_BUFFER_STATS");
        return value && value[0] == '1';
    }();
    return enabled;
}
BufferStats& Stats() {
    static BufferStats stats;
    return stats;
}
void PrintBufferStats() {
    auto& st = Stats();
    if ((++st.calls & 4095) != 0) {
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    const double seconds = std::chrono::duration<double>(now - st.window).count();
    if (seconds < 5.0) {
        return;
    }
    std::printf("Buffer stats (%.1f s, per second): region, stream copies/bytes, arena bindings, "
                "re-uploaded bytes\n", seconds);
    std::printf("  hot window reuse distance in frames (1,2,3,4,5-8,9-16,17+): %llu %llu %llu %llu "
                "%llu %llu %llu\n",
                (unsigned long long)st.reuse[0], (unsigned long long)st.reuse[1],
                (unsigned long long)st.reuse[2], (unsigned long long)st.reuse[3],
                (unsigned long long)st.reuse[4], (unsigned long long)st.reuse[5],
                (unsigned long long)st.reuse[6]);
    st.reuse = {};
    for (const auto& [region, r] : st.regions) {
        const u64 base = (region >> 40) ? (region & ((1ull << 40) - 1)) << 20 : region << 28;
        if ((region >> 40) && r.stream_bytes + r.upload_bytes < 1e6 * seconds) {
            continue; // quiet MiB of the hot window
        }
        std::printf("  %#012llx: %8.0f copies %8.2f MB, %8.0f arena %8.2f MB bound, %8.2f MB uploads\n",
                    static_cast<unsigned long long>(base), r.stream_count / seconds,
                    r.stream_bytes / seconds / 1e6, r.arena_count / seconds,
                    r.arena_bytes / seconds / 1e6,
                    r.upload_bytes / seconds / 1e6);
    }
    st.regions.clear();
    st.window = now;
}
} // namespace

std::pair<const Buffer*, u64> BufferCache::ObtainBuffer(VAddr device_addr, u32 size,
                                                        bool is_written, bool is_texel_buffer) {
    texture_cache.ResolveReadbacks(device_addr, size, true, ReadbackSource::BufferObtain);
    const bool stats = BufferStatsEnabled();
    if (stats) {
        PrintBufferStats();
        NoteHotUse(device_addr, size);
    }
    // lbppc (#71, LBPPC_DRAWPOS=1): guest memory at bind time, before any upload below.
    if (LbppcDrawPos::Enabled() && !is_written && size <= 64_MB && !IsRegionGpuModified(device_addr, size)) {
        const bool stream = size <= STREAM_THRESHOLD;
        LbppcDrawPos::ScanB(
            device_addr, size,
            [](void* cache, u64 addr, void* out, size_t bytes) {
                static_cast<BufferCache*>(cache)->memory->CopySparseMemory(addr, static_cast<u8*>(out), bytes);
            },
            stream ? nullptr
                   : +[](void* cache, u64 addr, u64 bytes) {
                         return !static_cast<BufferCache*>(cache)->IsRegionCpuModified(addr, bytes);
                     },
            this);
    }
    // For read-only buffers use device local stream buffer to reduce renderpass breaks.
    if (!is_written && size <= STREAM_THRESHOLD && !IsRegionGpuModified(device_addr, size)) {
        if (stats) {
            auto& region = Stats().regions[RegionKey(device_addr)];
            ++region.stream_count;
            region.stream_bytes += size;
        }
        // lbp3: the guest data is copied on a copy thread, started now; submission and
        // guest-visible fences wait for it (Scheduler::WaitHostCopies).
        if (!stream_buffer.mapped_data.empty() &&
            !Lbp3Toggle::Disabled(Lbp3Toggle::DeferredStreamCopies)) {
            if (const auto offset = stream_buffer.Reserve(size, instance.UniformMinAlignment())) {
                SmallGuestCopy({
                    .run = &RunGuestCopy,
                    .context = this,
                    .source = device_addr,
                    .destination = reinterpret_cast<u64>(stream_buffer.mapped_data.data() + *offset),
                    .size = size,
                    .extra = reinterpret_cast<u64>(static_cast<Buffer*>(&stream_buffer)),
                });
                return {&stream_buffer, *offset};
            }
        }
        const auto [data, offset] = stream_buffer.Map(size, instance.UniformMinAlignment());
        memory->CopySparseMemory(device_addr, data, size);
        stream_buffer.Commit();
        return {&stream_buffer, offset};
    }
    const u64 first_block = device_addr >> block_shift;
    const u64 last_block = (device_addr + size - 1) >> block_shift;
    const auto* arena = GetArena(first_block, last_block);
    NoteChunkUse(device_addr, size); // first: a release making room for it leaves it alone
    EnsureResident(arena, first_block, last_block);
    const u64 uploaded_before = Lbp3Stats::buffer_upload_bytes.load(std::memory_order_relaxed);
    SynchronizeMemory(arena, device_addr, size, is_written, is_texel_buffer);
    if (stats) {
        auto& region = Stats().regions[RegionKey(device_addr)];
        ++region.arena_count;
        region.arena_bytes += size;
        region.upload_bytes +=
            Lbp3Stats::buffer_upload_bytes.load(std::memory_order_relaxed) - uploaded_before;
    }
    if (is_written) {
        texture_cache.NoteArenaShaderWrite(device_addr, size); // lbp3: lbp3 F80 FILLKEEP
        gpu_modified_ranges.Add(device_addr, size);
        if (Vulkan::WaitDiagnostics::Enabled()) {
            WriteDiag::Get().Add(device_addr, true, true, size);
        }
    }
    return {arena, arena->Offset(device_addr)};
}

void BufferCache::SynchronizeArenaRange(VAddr device_addr, u32 size) {
    texture_cache.ResolveReadbacks(device_addr, size, true, ReadbackSource::BufferObtain);
    const u64 first_block = device_addr >> block_shift;
    const u64 last_block = (device_addr + size - 1) >> block_shift;
    const auto* arena = GetArena(first_block, last_block);
    NoteChunkUse(device_addr, size); // bbport: as ObtainBuffer
    EnsureResident(arena, first_block, last_block);
    SynchronizeMemory(arena, device_addr, size, false, false);
}

std::pair<const Buffer*, u64> BufferCache::ObtainBufferForImage(VAddr device_addr, u32 size) {
    texture_cache.ResolveReadbacks(device_addr, size, true, ReadbackSource::BufferForImage);
    if (IsRegionGpuModified(device_addr, size)) {
        return ObtainBuffer(device_addr, size, false);
    }
    const auto staging = staging_pool.Request(size, VideoCore::MemoryType::HostUncached,
                                              instance.StorageMinAlignment());
    if (!Lbp3Toggle::Disabled(Lbp3Toggle::DeferredUploads)) {
        // lbp3: texture data is copied on the copy threads (streaming: 100+ MB per frame);
        // the upload reads the staging only after submission, which waits for the copies.
        constexpr u64 Chunk = 1_MB;
        for (u64 offset = 0; offset < staging.size; offset += Chunk) {
            const Lbp3Copy::Item item{
                .run = &RunGuestCopy,
                .context = this,
                .source = device_addr + offset,
                .destination = reinterpret_cast<u64>(staging.mapped + offset),
                .size = std::min(Chunk, staging.size - offset),
                .extra = reinterpret_cast<u64>(staging.buffer),
            };
            if (staging.size < Chunk) {
                SmallGuestCopy(item);
            } else {
                Lbp3Copy::Async([item] { item.run(item); });
            }
        }
        return {staging.buffer, staging.offset};
    }
    memory->CopySparseMemory(device_addr, staging.mapped, staging.size);
    staging.Flush();
    return {staging.buffer, staging.offset};
}

bool BufferCache::IsRegionCpuModified(VAddr addr, size_t size) {
    return memory_tracker->IsRegionCpuModified(addr, size);
}

bool BufferCache::IsRegionGpuModified(VAddr addr, size_t size) {
    return memory_tracker->IsRegionGpuModified(addr, size);
}

void BufferCache::SynchronizeDmaBuffers() {
    fault_process_pending = true;
    for (const auto& range : resident_ranges) {
        const u64 page = range.start >> (arena_page_bits - block_shift);
        const VAddr device_addr = range.start << block_shift;
        const u64 size = (range.end - range.start) << block_shift;
        SynchronizeMemory(address_space[page], device_addr, size, false, false);
    }
}

const Buffer* BufferCache::GetArena(u64 first_block, u64 last_block) {
    const u64 first_page = first_block >> blocks_per_arena_page_shift;
    const u64 last_page = last_block >> blocks_per_arena_page_shift;
    ASSERT_MSG(last_page - first_page <= 1,
               "Buffer request cannot span more than two VA arena pages");

    const auto* first_arena = address_space[first_page];
    const auto* last_arena = address_space[last_page];
    if (first_arena == last_arena) {
        if (!first_arena) {
            const u64 base_block = Common::AlignDownPow2<u64>(first_block, blocks_per_arena_page);
            const u64 num_pages = last_page - first_page + 1;
            const auto* new_arena =
                &arenas.emplace_back(instance, base_block << block_shift,
                                     num_pages << arena_page_bits, MemoryType::Sparse);
            address_space[first_page] = new_arena;
            address_space[last_page] = new_arena;
        }
        return address_space[first_page];
    }

    LOG_WARNING(Render, "Migrating arena");
    const std::size_t binds_before = pending_binds.size();

    const u64 first_addr = first_arena ? first_arena->cpu_addr : (first_page << arena_page_bits);
    const u64 first_size = first_arena ? first_arena->size_bytes : arena_page_size;
    const u64 last_size = last_arena ? last_arena->size_bytes : arena_page_size;

    const u64 base_block = first_addr >> block_shift;
    const u64 total_size = first_size + last_size;
    const u64 end_block = (first_addr + total_size) >> block_shift;
    auto* new_arena = &arenas.emplace_back(instance, first_addr, total_size, MemoryType::Sparse);
    auto* bind = BindsForArena(new_arena);
    resident_ranges.ForEachInRange(base_block, end_block, [&](const Backing& backing) {
        const u64 start = std::max(base_block, backing.start);
        const u64 end = std::min(end_block, backing.end);
        bind->binds.push_back(vk::SparseMemoryBind{
            .resourceOffset = (start - base_block) << block_shift,
            .size = (end - start) << block_shift,
            .memory = backing.memory,
            .memoryOffset = (backing.offset + (start - backing.start)) << block_shift,
        });
    });

    // bbport: the old arena keeps its binds (the shaders' page table still points into it): the
    // slabs behind them are never freed, a released piece is only taken again.
    for (auto& slab : slabs) {
        if (slab.memory) {
            slab.pinned = true;
        }
    }
    std::printf("Game memory: arena at %#llx migrated (%llu MiB): %zu ranges bound again; %zu releases "
                "not unbound yet, %zu pending bind lists before\n",
                static_cast<unsigned long long>(first_addr), static_cast<unsigned long long>(total_size >> 20),
                bind->binds.size(), unbinds.size(), binds_before);
    std::fflush(stdout);
    u64 base_page = first_addr >> arena_page_bits;
    for (u32 page = 0; page < (first_size >> arena_page_bits); ++page) {
        address_space[base_page + page] = new_arena;
    }
    base_page = last_page;
    for (u32 page = 0; page < (last_size >> arena_page_bits); ++page) {
        address_space[base_page + page] = new_arena;
    }
    return new_arena;
}

// lbp3 F68: device memory bound to the sparse guest-memory arenas (lbppc: the bbport arena
// collector releases idle parts again; this counts what is bound now).
std::atomic<u64> g_arena_resident_bytes{0};

void BufferCache::EnsureResident(const Buffer* arena, u64 first_block, u64 last_block) {
    u32 resident_blocks{};
    IntervalList bind_ranges;
    resident_ranges.ForEachGap(first_block, last_block + 1, [&](u64 start, u64 end) {
        resident_blocks += end - start;
        bind_ranges.Add({start, end});
    });

    if (bind_ranges.Empty()) {
        return;
    }
    Lbp3Stats::Timer timer{Lbp3Stats::t_resident};

    boost::container::small_vector<vk::BufferCopy, 8> copies;
    const auto staging =
        staging_pool.Request(resident_blocks * sizeof(vk::DeviceAddress), MemoryType::HostUncached);

    ArenaBinds* binds = BindsForArena(arena);
    auto* bda_addrs = reinterpret_cast<vk::DeviceAddress*>(staging.mapped);
    u64 offset = staging.offset;
    for (const auto& range : bind_ranges) {
        // bbport: pieces of the slabs, in runs as long as they lie next to each other
        for (u64 block = range.start; block < range.end;) {
            const auto run = TakeRun(range.end - block);
            if (!run) {
                std::printf("GPU: video memory full: no room for %llu MiB of game memory (only VRAM "
                            "can hold it on this GPU). A lower output resolution or upscaler preset "
                            "needs less.\n",
                            static_cast<unsigned long long>((range.end - block) << block_shift >> 20));
                std::fflush(stdout);
                Vulkan::Check(vk::Result::eErrorOutOfDeviceMemory);
                return;
            }
            const Slab& slab = slabs[run->slab];
            Backing backing;
            backing.start = block;
            backing.end = block + run->count;
            backing.memory = slab.memory;
            backing.offset = run->index;
            resident_ranges.Add(backing);
            CancelUnbinds(arena, block, block + run->count);
            binds->binds.emplace_back(vk::SparseMemoryBind{
                .resourceOffset = (block << block_shift) - arena->cpu_addr,
                .size = u64{run->count} << block_shift,
                .memory = slab.memory,
                .memoryOffset = backing.offset << block_shift,
            });
            arena_backed += u64{run->count} << block_shift;
            g_arena_resident_bytes += u64{run->count} << block_shift;
            block += run->count;
        }
        LOG_INFO(Render, "Making range start={}, end={} resident", range.start, range.end);

        for (u64 block = range.start; block < range.end; ++block) {
            *(bda_addrs++) = arena->BufferDeviceAddress() + (block << block_shift) - arena->cpu_addr;
        }
        const u64 copy_size = (range.end - range.start) * sizeof(vk::DeviceAddress);
        copies.emplace_back(offset, range.start * sizeof(vk::DeviceAddress), copy_size);
        offset += copy_size;
    }

    staging.Flush();
    runtime.CopyBuffer(staging.buffer, bda_pagetable_buffer.get(), copies);
}

bool BufferCache::SynchronizeMemory(const Buffer* arena, VAddr device_addr, u32 size,
                                    bool is_written, bool is_texel_buffer) {
    boost::container::small_vector<vk::BufferCopy, 4> copies;
    size_t total_size_bytes{};
    memory_tracker->ForEachUploadRange(device_addr, size, is_written, [&](u64 addr, u64 size) {
        copies.emplace_back(total_size_bytes, addr, size);
        total_size_bytes += size;
    });
    for (const auto& copy : copies) {
        texture_cache.NoteArenaWrite(copy.dstOffset, copy.size); // lbp3: lbp3 F80, guest data
    }
    // lbp3: the guest copies run on the copy threads (UploadCopies). Since upstream #5100 the
    // tracker state is updated before the copies start, outside the region lock.
    if (const Buffer* src_buffer = UploadCopies(arena, copies, total_size_bytes)) {
        runtime.CopyBuffer(src_buffer, arena, copies);
    }
    if (is_texel_buffer && !is_written) {
        return SynchronizeMemoryFromImage(arena, device_addr, size);
    }
    return false;
}

const Buffer* BufferCache::UploadCopies(const Buffer* arena, std::span<vk::BufferCopy> copies,
                                        size_t total_size_bytes) {
    if (copies.empty()) {
        return nullptr;
    }
    // Resolve before launching host copies: a copy-thread fault could deadlock submission.
    for (const auto& copy : copies) {
        texture_cache.ResolveReadbacks(copy.dstOffset, copy.size, true, ReadbackSource::BufferUpload);
    }
    Lbp3Stats::buffer_upload_bytes.fetch_add(total_size_bytes, std::memory_order_relaxed);
    const auto staging = staging_pool.Request(total_size_bytes, MemoryType::HostUncached);
    // lbp3: the guest memory is copied into staging on the copy threads, started now in
    // groups of about 1 MiB; submission and guest-visible fences wait for them
    // (Scheduler::WaitHostCopies).
    if (!Lbp3Toggle::Disabled(Lbp3Toggle::DeferredUploads) && total_size_bytes < 1_MB) {
        // Small uploads join the calling thread's batch.
        for (auto& copy : copies) {
            SmallGuestCopy({
                .run = &RunGuestCopy,
                .context = this,
                .source = copy.dstOffset,
                .destination = reinterpret_cast<u64>(staging.mapped + copy.srcOffset),
                .size = copy.size,
                .extra = reinterpret_cast<u64>(staging.buffer),
            });
            copy.srcOffset += staging.offset;
            copy.dstOffset -= arena->cpu_addr;
        }
        return staging.buffer;
    }
    if (!Lbp3Toggle::Disabled(Lbp3Toggle::DeferredUploads)) {
        struct HostCopy {
            VAddr source;
            u8* destination;
            u64 size;
        };
        using Group = boost::container::small_vector<HostCopy, 8>;
        auto group = std::make_shared<Group>();
        u64 group_bytes = 0;
        const auto launch = [&] {
            Lbp3Copy::Async([group, memory = memory, staging] {
                for (const auto& copy : *group) {
                    memory->CopySparseMemory(copy.source, copy.destination, copy.size);
                    if (LbppcDrawPos::Enabled()) {
                        LbppcDrawPos::ScanC(copy.source, copy.destination, copy.size);
                    }
                }
                staging.Flush();
            });
        };
        for (auto& copy : copies) {
            group->push_back({copy.dstOffset, staging.mapped + copy.srcOffset, copy.size});
            group_bytes += copy.size;
            copy.srcOffset += staging.offset;
            copy.dstOffset -= arena->cpu_addr;
            if (group_bytes >= 1_MB) {
                launch();
                group = std::make_shared<Group>();
                group_bytes = 0;
            }
        }
        if (!group->empty()) {
            launch();
        }
        return staging.buffer;
    }
    const auto copy = [&](std::size_t i) {
        memory->CopySparseMemory(copies[i].dstOffset, staging.mapped + copies[i].srcOffset,
                                 copies[i].size);
    };
    if (total_size_bytes >= 2_MB && copies.size() > 1) {
        Lbp3Copy::ParallelFor(copies.size(), copy);
    } else {
        for (std::size_t i = 0; i < copies.size(); ++i) {
            copy(i);
        }
    }
    for (auto& copy : copies) {
        copy.srcOffset += staging.offset;
        copy.dstOffset -= arena->cpu_addr;
    }
    staging.Flush();
    return staging.buffer;
}

bool BufferCache::SynchronizeMemoryFromImage(const Buffer* arena, VAddr device_addr, u32 size) {
    if (auto type = texture_cache.IsMeta(device_addr)) {
        if (*type == TextureCache::MetaType::HTile) {
            static constexpr u32 ZmaskUncompressed = 0xf;
            texture_cache.NoteArenaWrite(device_addr, size); // lbp3: lbp3 F80
            runtime.FillBuffer(arena, arena->Offset(device_addr), size, ZmaskUncompressed);
            return true;
        } else {
            LOG_WARNING(Render_Vulkan, "Unhandled metadata type {}", magic_enum::enum_name(*type));
        }
    }
    // lbp3: most texel buffers alias no image; remember misses until images change.
    const u64 generation = texture_cache.RegistryGeneration();
    auto& miss = image_miss_cache[((device_addr >> 6) ^ size * 0x9E3779B1u) % image_miss_cache.size()];
    if (miss.address == device_addr && miss.size == size && miss.generation == generation &&
        !Lbp3Toggle::Disabled(Lbp3Toggle::TextureBindingMemo)) {
        return false;
    }
    const ImageId image_id = texture_cache.FindImageFromRange(device_addr, size);
    if (!image_id) {
        miss = {device_addr, size, generation};
        return false;
    }
    // lbp3: the lookups above only read what the texture binding helper leaves alone; the
    // copy below changes image state, so the helper finishes first.
    runtime.BeforeImageAccess();
    Image& image = texture_cache.GetImage(image_id);
    ASSERT_MSG(device_addr == image.info.guest_address,
               "Texel buffer aliases image subresources {:x} : {:x}", device_addr,
               image.info.guest_address);
    const u64 arena_offset = arena->Offset(device_addr);
    auto buffer_copies = ImageToBufferCopies(image, arena->size_bytes - arena_offset);
    if (buffer_copies.empty()) {
        return false;
    }
    auto& tile_manager = texture_cache.GetTileManager();
    // lbp3 F80: the image contents go into the arena.
    texture_cache.NoteArenaWrite(device_addr, std::max<u64>(size, image.info.guest_size));
    tile_manager.TileImage(image, buffer_copies, arena, arena_offset);
    image.flags &= ~ImageFlagBits::NotInBuffer;
    return true;
}

boost::container::small_vector<vk::BufferImageCopy, 8> BufferCache::ImageToBufferCopies(
    const Image& image, u64 limit) {
    boost::container::small_vector<vk::BufferImageCopy, 8> buffer_copies;
    for (u32 mip = 0; mip < image.info.resources.levels; mip++) {
        const auto& mip_info = image.info.mips_layout[mip];
        const u32 width = std::max(image.info.size.width >> mip, 1u);
        const u32 height = std::max(image.info.size.height >> mip, 1u);
        const u32 depth = std::max(image.info.size.depth >> mip, 1u);
        if (mip_info.offset + mip_info.size > limit) {
            break;
        }
        buffer_copies.push_back(vk::BufferImageCopy{
            .bufferOffset = mip_info.offset,
            .bufferRowLength = mip_info.pitch,
            .bufferImageHeight = mip_info.height,
            .imageSubresource{
                .aspectMask = image.aspect_mask & ~vk::ImageAspectFlagBits::eStencil,
                .mipLevel = mip,
                .baseArrayLayer = 0,
                .layerCount = image.info.resources.layers,
            },
            .imageOffset = {0, 0, 0},
            .imageExtent = {width, height, depth},
        });
    }
    return buffer_copies;
}

u32 BufferCache::WriteBackImages(VAddr device_addr, u64 size, const ImageSyncSkip* skip) {
    boost::container::small_vector<ImageId, 16> images;
    texture_cache.ImagesUnderBufferWrite(device_addr, size, true, images,
                                         skip ? *skip : ImageSyncSkip{});
    if (images.empty()) {
        return 0;
    }
    // The copies below change image state: the texture binding helper finishes first.
    runtime.BeforeImageAccess();
    auto& tile_manager = texture_cache.GetTileManager();
    u32 written = 0;
    for (const ImageId id : images) {
        Image& image = texture_cache.GetImage(id);
        const VAddr address = image.info.guest_address;
        const u64 image_size = image.info.guest_size;
        if (image_size == 0 || image_size > u64{UINT32_MAX} ||
            memory->ClampRangeSize(address, image_size) != image_size) {
            continue;
        }
        // Resident, guest writes taken in, and marked as the GPU's: later reads of this memory (an
        // image reloading, a CPU read) take what is written here.
        const auto [arena, offset] = ObtainBuffer(address, static_cast<u32>(image_size), true);
        auto copies = ImageToBufferCopies(image, arena->size_bytes - offset);
        if (copies.empty()) {
            continue;
        }
        // lbp3 F80: the image contents go into the arena.
        texture_cache.NoteArenaWrite(address, image_size);
        tile_manager.TileImage(image, copies, arena, offset);
        image.flags &= ~ImageFlagBits::NotInBuffer;
        ++written;
    }
    return written;
}

void BufferCache::NoteChunkUse(VAddr device_addr, u64 size) {
    const u64 last = std::min<u64>((device_addr + size - 1) >> CHUNK_BITS, chunk_used.size() - 1);
    for (u64 chunk = device_addr >> CHUNK_BITS; chunk <= last; ++chunk) {
        chunk_used[chunk] = arena_now;
        if (chunk_flags[chunk] & CHUNK_RELEASED) {
            chunk_flags[chunk] &= ~CHUNK_RELEASED;
            ++refetched_chunks;
        }
    }
}

void BufferCache::KeepFaultedRange(VAddr device_addr, u64 size) {
    const u64 last = std::min<u64>((device_addr + size - 1) >> CHUNK_BITS, chunk_used.size() - 1);
    for (u64 chunk = device_addr >> CHUNK_BITS; chunk <= last; ++chunk) {
        if (!(chunk_flags[chunk] & CHUNK_FAULTED)) {
            chunk_flags[chunk] |= CHUNK_FAULTED;
            ++faulted_chunks;
        }
    }
}

std::optional<u32> BufferCache::NewSlab(u32 type_index, bool vram) {
    const auto [result, memory] = instance.GetDevice().allocateMemory(vk::MemoryAllocateInfo{
        .allocationSize = SLAB_SIZE,
        .memoryTypeIndex = type_index,
    });
    if (result != vk::Result::eSuccess) {
        return std::nullopt;
    }
    Slab slab{.memory = memory, .vram = vram, .pieces = static_cast<u32>(SLAB_SIZE >> block_shift)};
    for (u32 piece = slab.pieces; piece-- > 0;) {
        slab.free.push_back(piece);
    }
    u32 index = static_cast<u32>(slabs.size());
    for (u32 i = 0; i < slabs.size(); ++i) {
        if (!slabs[i].memory) {
            index = i;
            break;
        }
    }
    if (index == slabs.size()) {
        slabs.push_back(std::move(slab));
    } else {
        slabs[index] = std::move(slab);
    }
    slab_of[static_cast<VkDeviceMemory>(memory)] = index;
    (vram ? vram_slab_bytes : system_slab_bytes) += SLAB_SIZE;
    return index;
}

std::optional<BufferCache::Run> BufferCache::TakeRun(u64 count) {
    if (!released.empty()) {
        PutBackReleased();
    }
    const auto take = [&](u32 index) {
        Slab& slab = slabs[index];
        const u32 first = slab.free.back();
        slab.free.pop_back();
        u32 n = 1;
        while (n < count && !slab.free.empty() && slab.free.back() == first + n) {
            slab.free.pop_back();
            ++n;
        }
        slab.used += n;
        if (slab.reserve) {
            reserve_used += u64{n} << block_shift;
        }
        return Run{index, first, n};
    };
    const auto find = [&](bool vram, bool reserve) -> std::optional<u32> {
        for (u32 i = 0; i < slabs.size(); ++i) {
            const Slab& slab = slabs[i];
            if (slab.memory && slab.vram == vram && slab.reserve == reserve && !slab.free.empty()) {
                return i;
            }
        }
        return std::nullopt;
    };
    if (const auto slab = find(true, false)) {
        return take(*slab);
    }
    // BB_ARENA_LIMIT_MB=N: VRAM counts as full once N MiB of slabs are in it (tests the fallbacks).
    static const u64 arena_limit = [] {
        const char* env = std::getenv("BB_ARENA_LIMIT_MB");
        return env ? std::strtoull(env, nullptr, 10) << 20 : 0;
    }();
    if (arena_now >= vram_full_until && (!arena_limit || vram_slab_bytes + SLAB_SIZE <= arena_limit)) {
        if (const auto slab = NewSlab(arena_memory_type_index, true)) {
            return take(*slab);
        }
        // VRAM full: game memory no binding used for a while makes room for the next requests.
        vram_full_until = arena_now + 5;
        ReleaseIdleChunks(2 * SLAB_SIZE, 10);
    }
    // bbport: VRAM full. The guest memory the GPU uses is backed here; on 4-8 GB cards it ran
    // out ("ErrorOutOfDeviceMemory" stopped the game). Another memory type the arena accepts,
    // outside VRAM (system memory the GPU reaches), is slower but keeps the game going.
    if (const auto slab = find(false, false)) {
        return take(*slab);
    }
    const auto& props = instance.GetMemoryProperties();
    const u32 vram_heap = props.memoryTypes[arena_memory_type_index].heapIndex;
    for (u32 type = 0; type < props.memoryTypeCount; ++type) {
        if (((arena_memory_type_bits >> type) & 1) == 0 || props.memoryTypes[type].heapIndex == vram_heap) {
            continue;
        }
        if (const auto slab = NewSlab(type, false)) {
            Vulkan::NoteOverBudget("buffer");
            return take(*slab);
        }
    }
    // The reserve kept at start for this (no other memory type on NVIDIA).
    if (const auto slab = find(true, true)) {
        const u64 quarter_before = reserve_used * 4 / reserve_size;
        const bool first_use = reserve_used == 0;
        const Run run = take(*slab);
        if (first_use || reserve_used * 4 / reserve_size != quarter_before) {
            std::printf("GPU: video memory full: game memory from its reserve (%llu of %llu MiB used)\n",
                        static_cast<unsigned long long>(reserve_used >> 20),
                        static_cast<unsigned long long>(reserve_size >> 20));
            std::fflush(stdout);
        }
        return run;
    }
    return std::nullopt;
}

void BufferCache::PutBackReleased() {
    bool returned = false;
    while (!released.empty() && scheduler.IsFree(released.front().tick)) {
        const Released& item = released.front();
        Slab& slab = slabs[item.slab];
        for (u32 i = 0; i < item.count; ++i) {
            slab.free.push_back(item.piece + i);
        }
        slab.used -= item.count;
        if (slab.reserve) {
            reserve_used -= u64{item.count} << block_shift;
        }
        released.pop_front();
        returned = true;
    }
    if (!returned) {
        return;
    }
    // Slabs without pieces in use go back to the driver; one in VRAM stays for the next area.
    bool spare_vram_slab = false;
    for (Slab& slab : slabs) {
        if (!slab.memory) {
            continue;
        }
        std::ranges::sort(slab.free, std::greater<>{}); // the lowest is taken first
        if (slab.reserve || slab.pinned || slab.used != 0) {
            continue;
        }
        if (slab.vram && !spare_vram_slab) {
            spare_vram_slab = true;
            continue;
        }
        if (arena_debug) {
            std::printf("Game memory: slab %zu freed (%s)\n", static_cast<std::size_t>(&slab - slabs.data()),
                        slab.vram ? "VRAM" : "system memory");
            std::fflush(stdout);
        }
        instance.GetDevice().freeMemory(slab.memory);
        slab_of.erase(static_cast<VkDeviceMemory>(slab.memory));
        (slab.vram ? vram_slab_bytes : system_slab_bytes) -= SLAB_SIZE;
        slab.memory = vk::DeviceMemory{};
        slab.free.clear();
        slab.free.shrink_to_fit();
    }
}

u64 BufferCache::ReleaseChunk(u64 chunk) {
    const u64 chunk_blocks = CHUNK_SIZE >> block_shift;
    const u64 first = chunk * chunk_blocks;
    const u64 end = first + chunk_blocks;
    boost::container::small_vector<Backing, 8> parts;
    resident_ranges.ForEachInRange(first, end, [&](const Backing& backing) {
        const u64 start = std::max(first, backing.start);
        const u64 stop = std::min(end, backing.end);
        if (start < stop) {
            parts.push_back(backing.SubRange(start, stop));
        }
    });
    if (parts.empty()) {
        return 0;
    }
    const Buffer* arena = address_space[first >> blocks_per_arena_page_shift];
    const u64 tick = scheduler.CurrentTick();
    u64 bytes = 0;
    for (const auto& part : parts) {
        const u64 blocks = part.end - part.start;
        // The shaders' page table now, the memory once the GPU is past this (FlushUnbinds): a
        // shader reading it in between faults and binds it again.
        runtime.FillBuffer(bda_pagetable_buffer.get(), part.start * sizeof(vk::DeviceAddress),
                           blocks * sizeof(vk::DeviceAddress), 0u);
        unbinds.push_back({
            .arena = arena,
            .start = part.start,
            .end = part.end,
            .slab = slab_of.at(static_cast<VkDeviceMemory>(part.memory)),
            .piece = static_cast<u32>(part.offset),
            .clear_tick = tick,
        });
        // Uploaded again from the game's memory when it is bound again.
        memory_tracker->MarkRegionAsCpuModified(part.start << block_shift, blocks << block_shift);
        bytes += blocks << block_shift;
    }
    resident_ranges.Subtract(first, end);
    arena_backed -= bytes;
    g_arena_resident_bytes -= bytes;
    released_bytes += bytes;
    ++released_chunks;
    chunk_flags[chunk] |= CHUNK_RELEASED;
    if (arena_debug) {
        std::printf("Game memory: released chunk %#llx (%zu parts, %llu KiB) of arena %p at tick %llu\n",
                    static_cast<unsigned long long>(chunk << CHUNK_BITS), parts.size(),
                    static_cast<unsigned long long>(bytes >> 10), static_cast<const void*>(arena),
                    static_cast<unsigned long long>(tick));
        std::fflush(stdout);
    }
    return bytes;
}

void BufferCache::FlushUnbinds() {
    if (unbinds.empty()) {
        return;
    }
    // Called while submitting: the submission signals the tick before the current one.
    const u64 tick = scheduler.CurrentTick() - 1;
    std::erase_if(unbinds, [&](const Unbind& unbind) {
        if (!scheduler.IsFree(unbind.clear_tick)) {
            return false;
        }
        BindsForArena(unbind.arena)->binds.push_back(vk::SparseMemoryBind{
            .resourceOffset = (unbind.start << block_shift) - unbind.arena->cpu_addr,
            .size = (unbind.end - unbind.start) << block_shift,
            .memory = vk::DeviceMemory{},
            .memoryOffset = 0,
        });
        released.push_back({tick, unbind.slab, unbind.piece, static_cast<u32>(unbind.end - unbind.start)});
        if (arena_debug) {
            std::printf("Game memory: unbind %#llx-%#llx of arena %p with submission %llu\n",
                        static_cast<unsigned long long>(unbind.start << block_shift),
                        static_cast<unsigned long long>(unbind.end << block_shift),
                        static_cast<const void*>(unbind.arena), static_cast<unsigned long long>(tick));
            std::fflush(stdout);
        }
        return true;
    });
}

void BufferCache::CancelUnbinds(const Buffer* arena, u64 start, u64 end) {
    if (unbinds.empty()) [[likely]] {
        return;
    }
    // The new bind replaces their pieces there: taken again once the GPU is past it.
    const u64 tick = scheduler.CurrentTick();
    for (std::size_t i = 0; i < unbinds.size();) {
        const Unbind unbind = unbinds[i];
        if (unbind.arena != arena || unbind.end <= start || end <= unbind.start) {
            ++i;
            continue;
        }
        const u64 a = std::max(start, unbind.start);
        const u64 b = std::min(end, unbind.end);
        released.push_back({tick, unbind.slab, unbind.piece + static_cast<u32>(a - unbind.start),
                            static_cast<u32>(b - a)});
        if (arena_debug) {
            std::printf("Game memory: bound again before its unbind: %#llx-%#llx of arena %p\n",
                        static_cast<unsigned long long>(a << block_shift),
                        static_cast<unsigned long long>(b << block_shift), static_cast<const void*>(arena));
            std::fflush(stdout);
        }
        Unbind head = unbind;
        head.end = a;
        Unbind tail = unbind;
        tail.start = b;
        tail.piece += static_cast<u32>(b - unbind.start);
        if (head.start < head.end) {
            unbinds[i++] = head;
            if (tail.start < tail.end) {
                unbinds.insert(unbinds.begin() + i++, tail);
            }
        } else if (tail.start < tail.end) {
            unbinds[i++] = tail;
        } else {
            unbinds.erase(unbinds.begin() + i);
        }
    }
}

u64 BufferCache::ReleaseIdleChunks(u64 wanted, u32 idle_seconds) {
    if (Lbp3Toggle::Disabled(Lbp3Toggle::ArenaRelease) || resident_ranges.Empty()) {
        return 0;
    }
    const u64 chunk_shift = CHUNK_BITS - block_shift;
    std::vector<std::pair<u32, u64>> idle; // last use, chunk
    u64 previous = ~u64{0};
    for (const auto& backing : resident_ranges) {
        for (u64 chunk = backing.start >> chunk_shift; chunk <= (backing.end - 1) >> chunk_shift;
             ++chunk) {
            if (chunk == previous) {
                continue;
            }
            previous = chunk;
            if (arena_now - chunk_used[chunk] < idle_seconds || (chunk_flags[chunk] & CHUNK_FAULTED)) {
                continue;
            }
            // GPU-written data lives only here: it stays.
            const VAddr address = chunk << CHUNK_BITS;
            if (gpu_modified_ranges.Intersects(address, CHUNK_SIZE) ||
                memory_tracker->IsRegionGpuModified(address, CHUNK_SIZE)) {
                continue;
            }
            idle.emplace_back(chunk_used[chunk], chunk);
        }
    }
    std::ranges::sort(idle);
    u64 bytes = 0;
    for (const auto& [used, chunk] : idle) {
        if (bytes >= wanted) {
            break;
        }
        bytes += ReleaseChunk(chunk);
    }
    return bytes;
}

void BufferCache::ReportArena(bool force) {
    if (!force && (arena_now - arena_last_report < 60 || (!released_chunks && !system_slab_bytes))) {
        return;
    }
    arena_last_report = arena_now;
    u32 live = 0;
    for (const auto& slab : slabs) {
        live += slab.memory ? 1 : 0;
    }
    std::printf("Game memory: %llu MiB bound (slabs: %llu MiB in VRAM, %llu MiB in system memory, "
                "reserve %llu of %llu MiB used), %u slabs; released %llu MiB in %llu chunks so far, "
                "%llu of them needed again; %llu MiB kept (read by shaders directly)\n",
                static_cast<unsigned long long>(arena_backed >> 20),
                static_cast<unsigned long long>(vram_slab_bytes >> 20),
                static_cast<unsigned long long>(system_slab_bytes >> 20),
                static_cast<unsigned long long>(reserve_used >> 20),
                static_cast<unsigned long long>(reserve_size >> 20), live,
                static_cast<unsigned long long>(released_bytes >> 20),
                static_cast<unsigned long long>(released_chunks),
                static_cast<unsigned long long>(refetched_chunks),
                static_cast<unsigned long long>((faulted_chunks * CHUNK_SIZE) >> 20));
    std::fflush(stdout);
}

void BufferCache::RunArenaCollector() {
    const u64 now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                           std::chrono::steady_clock::now().time_since_epoch())
                           .count();
    arena_now = static_cast<u32>((now_ns - arena_start_ns) / 1'000'000'000ull);
    if (!released.empty()) {
        PutBackReleased();
    }
    if (arena_now == arena_last_collect) {
        return;
    }
    arena_last_collect = arena_now;
    // BB_ARENA_TARGET_MB=N: released down to N MiB bound on any GPU (tests); else when VRAM in
    // use passes 85% of the driver's budget.
    static const u64 target = [] {
        const char* env = std::getenv("BB_ARENA_TARGET_MB");
        return env ? std::strtoull(env, nullptr, 10) << 20 : 0;
    }();
    static const u32 idle_seconds = [] {
        const char* env = std::getenv("BB_ARENA_IDLE_SECONDS");
        return env ? static_cast<u32>(std::strtoul(env, nullptr, 10)) : 60u;
    }();
    u64 wanted = 0;
    if (target) {
        wanted = arena_backed > target ? arena_backed - target : 0;
    } else if (instance.CanReportMemoryUsage()) {
        const u64 budget = instance.GetDeviceMemoryBudgetNow();
        const u64 used = instance.GetDeviceMemoryUsage();
        const u64 mark = budget / 100 * 85;
        if (budget && used > mark) {
            wanted = std::max<u64>(used - mark, SLAB_SIZE);
        }
    }
    if (wanted) {
        ReleaseIdleChunks(wanted, idle_seconds);
    }
    ReportArena(false);
}

void BufferCache::SubmitPendingArenaBinds(Vulkan::SubmitInfo& info) {
    FlushUnbinds(); // bbport: released ranges whose page table entries the GPU has cleared
    if (pending_binds.empty()) {
        return;
    }

    const u64 signal_tick = memory_semaphore.NextTick();
    const auto signal_sema = memory_semaphore.Handle();
    info.AddWait(signal_sema, signal_tick);

    // lbp3: the binds go into the queue right before the submission, once the recording thread
    // is idle (SubmitInfo::before_submit, as bbport 0.5). Called here, from the submit callback,
    // the bind ran while that thread still replayed recorded commands using the same arena:
    // vkQueueBindSparse needs the buffer externally synchronized, and NVIDIA's driver crashed
    // in vkCmdBindVertexBuffers on the recording thread (work/runs/seth_play1_crash_report.txt).
    auto binds = std::make_shared<std::vector<ArenaBinds>>(std::move(pending_binds));
    pending_binds.clear();
    info.before_submit.push_back([this, binds, signal_tick, signal_sema] {
        scheduler.CheckQueueOperation("vkQueueBindSparse (buffer arenas)");
        std::vector<vk::SparseBufferMemoryBindInfo> buffer_binds;
        buffer_binds.reserve(binds->size());
        for (const auto& arena_binds : *binds) {
            buffer_binds.emplace_back(vk::SparseBufferMemoryBindInfo{
                .buffer = arena_binds.arena->Handle(),
                .bindCount = static_cast<u32>(arena_binds.binds.size()),
                .pBinds = arena_binds.binds.data(),
            });
        }
        const vk::TimelineSemaphoreSubmitInfo timeline_si = {
            .signalSemaphoreValueCount = 1u,
            .pSignalSemaphoreValues = &signal_tick,
        };
        const vk::BindSparseInfo sparse_info = {
            .pNext = &timeline_si,
            .bufferBindCount = static_cast<u32>(buffer_binds.size()),
            .pBufferBinds = buffer_binds.data(),
            .signalSemaphoreCount = 1u,
            .pSignalSemaphores = &signal_sema,
        };
        auto submit_result = instance.GetGraphicsQueue().bindSparse(sparse_info);
        Vulkan::SubmitTrace::Note("bindSparse tl=%p sig=%llu buffers=%zu res=%d",
                                  (void*)static_cast<VkSemaphore>(signal_sema),
                                  (unsigned long long)signal_tick, buffer_binds.size(),
                                  int(submit_result));
        if (submit_result == vk::Result::eErrorDeviceLost) {
            Vulkan::GpuFault::Lost(instance.GetDevice(), "vkQueueBindSparse");
        }
        // bbport: a bind that failed never signals: the submission waiting for it (and the game)
        // would stop without a word.
        if (submit_result != vk::Result::eSuccess) {
            std::printf("GPU: game memory binding %s: %zu buffers\n",
                        vk::to_string(submit_result).c_str(), buffer_binds.size());
            // merge M-R2: what was bound (first 48 binds per buffer; slab, heap, offsets).
            for (const auto& arena_binds : *binds) {
                std::printf("  arena %#llx size %llu MiB: %zu binds\n",
                            (unsigned long long)arena_binds.arena->CpuAddr(),
                            (unsigned long long)(arena_binds.arena->SizeBytes() >> 20),
                            arena_binds.binds.size());
                for (std::size_t i = 0; i < arena_binds.binds.size() && i < 48; ++i) {
                    const auto& b = arena_binds.binds[i];
                    const auto it = b.memory ? slab_of.find(static_cast<VkDeviceMemory>(b.memory))
                                             : slab_of.end();
                    const bool known = it != slab_of.end();
                    std::printf("    res %#llx size %#llx mem %p+%#llx slab %d %s\n",
                                (unsigned long long)b.resourceOffset, (unsigned long long)b.size,
                                (void*)static_cast<VkDeviceMemory>(b.memory),
                                (unsigned long long)b.memoryOffset, known ? int(it->second) : -1,
                                !b.memory ? "unbind"
                                          : !known ? "FREED/unknown memory"
                                                   : (slabs[it->second].vram ? "vram" : "system"));
                }
            }
            std::printf("  slabs: %llu MiB vram, %llu MiB system; arena memory type %u\n",
                        (unsigned long long)(vram_slab_bytes >> 20),
                        (unsigned long long)(system_slab_bytes >> 20), arena_memory_type_index);
            const auto& heap_props = instance.GetMemoryProperties();
            VmaBudget budgets[VK_MAX_MEMORY_HEAPS]{};
            vmaGetHeapBudgets(instance.GetAllocator(), budgets);
            for (u32 h = 0; h < heap_props.memoryHeapCount; ++h) {
                std::printf("  heap %u%s: %llu MiB, used %llu of budget %llu MiB (VMA blocks %llu)\n", h,
                            heap_props.memoryHeaps[h].flags & vk::MemoryHeapFlagBits::eDeviceLocal
                                ? " (device-local)" : "",
                            (unsigned long long)(heap_props.memoryHeaps[h].size >> 20),
                            (unsigned long long)(budgets[h].usage >> 20),
                            (unsigned long long)(budgets[h].budget >> 20),
                            (unsigned long long)(budgets[h].statistics.blockBytes >> 20));
            }
            if (const char* vma_dump = std::getenv("BB_VMA_DUMP"); vma_dump && vma_dump[0]) {
                char* stats = nullptr;
                vmaBuildStatsString(instance.GetAllocator(), &stats, VK_TRUE);
                if (FILE* file = std::fopen(vma_dump, "wb")) {
                    std::fputs(stats, file);
                    std::fclose(file);
                }
                vmaFreeStatsString(instance.GetAllocator(), stats);
            }
            std::fflush(stdout);
        }
        ASSERT_MSG(submit_result == vk::Result::eSuccess, "Game memory binding failed: {}",
                   vk::to_string(submit_result));
    });
}

} // namespace VideoCore
