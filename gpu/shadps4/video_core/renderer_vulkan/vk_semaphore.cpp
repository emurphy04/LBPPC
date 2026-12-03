// SPDX-FileCopyrightText: Copyright 2020 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cstdio>
#include <atomic>
#include <cstdarg>
#include <limits>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <mutex>
#include <algorithm>
#include <ctime>
#include <vector>
#include <unordered_set>
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_semaphore.h"
#include <vk_mem_alloc.h>

#include "common/assert.h"

namespace Vulkan {

// (merge G1: their unused WAIT_TIMEOUT constant removed; with VK_USE_PLATFORM_WIN32_KHR, LBPPC's
// Windows build sees <windows.h> here, where WAIT_TIMEOUT is a macro.)

Semaphore::Semaphore(const Instance& instance_) : instance{instance_} {
    const vk::StructureChain semaphore_chain = {
        vk::SemaphoreCreateInfo{},
        vk::SemaphoreTypeCreateInfo{
            .semaphoreType = vk::SemaphoreType::eTimeline,
            .initialValue = 0,
        },
    };
    auto [semaphore_result, sem] =
        instance.GetDevice().createSemaphoreUnique(semaphore_chain.get());
    ASSERT_MSG(semaphore_result == vk::Result::eSuccess, "Failed to create master semaphore: {}",
               vk::to_string(semaphore_result));
    semaphore = std::move(sem);
    SubmitTrace::RegisterTimeline(semaphore.get());
    SubmitTrace::SetDevice(instance.GetDevice());
}

Semaphore::~Semaphore() = default;

namespace SubmitTrace {
static std::timed_mutex trace_mutex;
static char trace_ring[64][240];
static u64 trace_count = 0;
static std::unordered_set<VkSemaphore> timelines;
static vk::Device trace_device{};

void Note(const char* fmt, ...) {
    static const bool enabled = [] {
        const char* env = std::getenv("LBP3_SUBMIT_TRACE");
        return !(env && *env == '0');
    }();
    if (!enabled) {
        return;
    }
    char line[200];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(line, sizeof(line), fmt, args);
    va_end(args);
    static const auto t0 = std::chrono::steady_clock::now();
    const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - t0).count();
    std::scoped_lock lk{trace_mutex};
    std::snprintf(trace_ring[trace_count % 64], sizeof(trace_ring[0]), "#%llu t=%lldms %s",
                  (unsigned long long)trace_count, ms, line);
    ++trace_count;
}

void RegisterTimeline(vk::Semaphore sema) {
    std::scoped_lock lk{trace_mutex};
    timelines.insert(static_cast<VkSemaphore>(sema));
}

void SetDevice(vk::Device device) {
    trace_device = device;
}

void Dump(vk::Device device, std::FILE* out) {
    // A diagnostic must not hang on a thread stuck while holding the lock (hang watchdog).
    std::unique_lock lk{trace_mutex, std::defer_lock};
    if (!lk.try_lock_for(std::chrono::milliseconds(200))) {
        std::fprintf(out, "GPUTRACE (trace lock busy, skipped)\n");
        return;
    }
    const u64 first = trace_count > 64 ? trace_count - 64 : 0;
    for (u64 i = first; i < trace_count; ++i) {
        std::fprintf(out, "GPUTRACE %s\n", trace_ring[i % 64]);
    }
    for (VkSemaphore sema : timelines) {
        auto [result, counter] = device.getSemaphoreCounterValue(vk::Semaphore{sema});
        std::fprintf(out, "GPUTRACE timeline %p counter %llu (%s)\n", (void*)sema,
                     (unsigned long long)counter, vk::to_string(result).c_str());
    }
    std::fflush(out);
}
} // namespace SubmitTrace

namespace Crumbs {
static bool available = false;
static vk::Buffer buffer{};
static volatile u32* mapped = nullptr;
static std::atomic<u32> next_id{1};
static char notes[8192][112];

// Light mode: draws noted on the CPU with the pass they belong to (no GPU command).
struct DrawNote {
    u32 pass;
    u32 count;
    u64 vs;
    u64 ps;
    char kind;
};
static DrawNote draw_ring[8192];
static std::atomic<u32> draw_next{0};

static int Mode() { // 0 off, 1 light (default), 2 per draw
    static const int mode = [] {
        const char* env = std::getenv("LBP3_CRUMBS");
        if (!env || !*env) {
            return 1;
        }
        return *env == '0' ? 0 : *env == '1' ? 2 : 1;
    }();
    return mode;
}
bool Wanted() {
    return Mode() != 0;
}
bool PerDraw() {
    return Mode() == 2 && mapped != nullptr;
}
void SetAvailable(bool value) {
    available = value;
}
void Init(const Instance& instance) {
    if (!available || mapped) {
        return;
    }
    const VkBufferCreateInfo buffer_ci{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                       .size = 256,
                                       .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VmaAllocationCreateInfo alloc_ci{};
    alloc_ci.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT;
    alloc_ci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
    alloc_ci.requiredFlags = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VkBuffer vk_buffer{};
    VmaAllocation allocation{};
    VmaAllocationInfo info{};
    if (vmaCreateBuffer(instance.GetAllocator(), &buffer_ci, &alloc_ci, &vk_buffer, &allocation,
                        &info) != VK_SUCCESS) {
        std::fprintf(stderr, "CRUMBS: buffer allocation failed\n");
        return;
    }
    buffer = vk::Buffer{vk_buffer};
    std::memset(info.pMappedData, 0, 256);
    mapped = static_cast<volatile u32*>(info.pMappedData);
    std::fprintf(stderr, "CRUMBS: enabled (%s)\n",
                 Mode() == 2 ? "every draw and dispatch" : "light: passes and dispatches");
}
bool Enabled() {
    return mapped != nullptr;
}
static bool fault_available = false;
void SetFaultAvailable(bool value) {
    fault_available = value;
}
void ReportFault(vk::Device device, std::FILE* out) {
    if (!fault_available) {
        std::fprintf(out, "DEVICEFAULT: VK_EXT_device_fault unavailable\n");
        return;
    }
    vk::DeviceFaultCountsEXT counts{};
    auto result = device.getFaultInfoEXT(&counts, nullptr);
    std::fprintf(out, "DEVICEFAULT: counts result %d: %u address infos, %u vendor infos\n",
                 int(result), counts.addressInfoCount, counts.vendorInfoCount);
    std::vector<vk::DeviceFaultAddressInfoEXT> addresses(counts.addressInfoCount);
    std::vector<vk::DeviceFaultVendorInfoEXT> vendors(counts.vendorInfoCount);
    counts.vendorBinarySize = 0;
    vk::DeviceFaultInfoEXT info{};
    info.pAddressInfos = addresses.data();
    info.pVendorInfos = vendors.data();
    result = device.getFaultInfoEXT(&counts, &info);
    std::fprintf(out, "DEVICEFAULT: %s (result %d)\n", info.description.data(), int(result));
    for (const auto& a : addresses) {
        std::fprintf(out, "DEVICEFAULT: address type %s addr 0x%llx precision 0x%llx\n",
                     vk::to_string(a.addressType).c_str(), (unsigned long long)a.reportedAddress,
                     (unsigned long long)a.addressPrecision);
    }
    for (const auto& v : vendors) {
        std::fprintf(out, "DEVICEFAULT: vendor %s code 0x%llx data 0x%llx\n", v.description.data(),
                     (unsigned long long)v.vendorFaultCode, (unsigned long long)v.vendorFaultData);
    }
    std::fflush(out);
}
u32 Note(const char* fmt, ...) {
    const u32 id = next_id.fetch_add(1, std::memory_order_relaxed);
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(notes[id % 8192], sizeof(notes[0]), fmt, args);
    va_end(args);
    return id;
}
void Mark(vk::CommandBuffer cmdbuf, u32 id, bool after) {
    cmdbuf.writeBufferMarkerAMD(after ? vk::PipelineStageFlagBits::eBottomOfPipe
                                      : vk::PipelineStageFlagBits::eTopOfPipe,
                                buffer, after ? 4 : 0, id);
}
void NoteDraw(u32 pass, char kind, u64 vs, u64 ps, u32 count) {
    // Consecutive draws with the same shaders in the same pass share an entry. One producer per
    // pass; a race only blurs a diagnostic.
    const u32 last = draw_next.load(std::memory_order_relaxed);
    if (last) {
        DrawNote& prev = draw_ring[(last - 1) % 8192];
        if (prev.pass == pass && prev.vs == vs && prev.ps == ps && prev.kind == kind) {
            ++prev.count;
            return;
        }
    }
    const u32 slot = draw_next.fetch_add(1, std::memory_order_relaxed);
    draw_ring[slot % 8192] = DrawNote{pass, 1, vs, ps, kind};
    (void)count;
}
static void ReportPassDraws(std::FILE* out, u32 pass) {
    const u32 end = draw_next.load(std::memory_order_relaxed);
    const u32 begin = end > 8192 ? end - 8192 : 0;
    int shown = 0;
    for (u32 i = begin; i < end && shown < 32; ++i) {
        const DrawNote& d = draw_ring[i % 8192];
        if (d.pass != pass) {
            continue;
        }
        std::fprintf(out, "CRUMBS     %s x%u vs %016llx ps %016llx\n",
                     d.kind == 'I' ? "drawIndirect" : "draw", d.count, (unsigned long long)d.vs,
                     (unsigned long long)d.ps);
        ++shown;
    }
    if (!shown) {
        std::fprintf(out, "CRUMBS     (no draws noted for this pass)\n");
    }
}
void Report(std::FILE* out) {
    if (!mapped) {
        std::fprintf(out, "CRUMBS: off (%s)\n",
                     Mode() == 0 ? "LBP3_CRUMBS=0" : "VK_AMD_buffer_marker unavailable");
        return;
    }
    const u32 started = mapped[0];
    const u32 finished = mapped[1];
    const u32 noted = next_id.load() - 1;
    std::fprintf(out, "CRUMBS: last started %u, last finished %u, last noted %u (%s)\n", started,
                 finished, noted, Mode() == 2 ? "per draw" : "light");
    // From a little before the last finished id to a little after the last started one; in
    // light mode the draws noted for every pending pass are listed with their shader hashes.
    const u32 last = std::min(std::max(started, finished) + 2, noted);
    const u32 first = finished > 3 ? finished - 3 : 1;
    for (u32 id = std::max(first, last > 40 ? last - 40 : 1); id <= last; ++id) {
        if (id + 8192 <= noted) {
            continue; // overwritten
        }
        const bool done = id <= finished;
        std::fprintf(out, "CRUMBS %s %u: %s\n", done ? "done" : "PENDING", id, notes[id % 8192]);
        if (!done && Mode() == 1 && std::strncmp(notes[id % 8192], "pass", 4) == 0) {
            ReportPassDraws(out, id);
        }
    }
    std::fflush(out);
}
} // namespace Crumbs

thread_local const char* wait_caller_file = nullptr;
thread_local unsigned wait_caller_line = 0;

namespace GpuFault {
// The wait in progress on the timeline (for the hang report).
static std::atomic<u64> waiting_tick{0};
static std::atomic<long long> waiting_since_ns{0};
static std::atomic<const char*> waiting_file{nullptr};
static std::atomic<unsigned> waiting_line{0};

static long long NowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

static void PrintWait(std::FILE* out, const char* prefix) {
    const u64 tick = waiting_tick.load();
    if (!tick) {
        std::fprintf(out, "%s: no timeline wait in progress\n", prefix);
        return;
    }
    const char* file = waiting_file.load();
    std::fprintf(out, "%s: timeline wait for tick %llu in progress for %.1f s (%s:%u)\n", prefix,
                 (unsigned long long)tick, (NowNs() - waiting_since_ns.load()) / 1e9,
                 file ? file : "?", waiting_line.load());
}

void Report(vk::Device device, const char* what, vk::Result result) {
    static std::mutex mutex;
    static bool reported_lost = false, reported_stuck = false, file_started = false;
    const bool lost = result == vk::Result::eErrorDeviceLost;
    std::scoped_lock lk{mutex};
    bool& reported = lost ? reported_lost : reported_stuck;
    if (reported) {
        return;
    }
    reported = true;
    std::fflush(stdout);
    std::FILE* out = std::fopen("gpu_fault_report.txt", file_started ? "a" : "w");
    file_started = true;
    if (!out) {
        out = stderr;
    }
    const std::time_t now = std::time(nullptr);
    char stamp[64] = "?";
    std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", std::localtime(&now));
    std::fprintf(out, "GPUFAULT: %s: %s (%s) at %s\n", lost ? "device lost" : "GPU stuck", what,
                 vk::to_string(result).c_str(), stamp);
    PrintWait(out, "GPUFAULT");
    SubmitTrace::Dump(device, out);
    Crumbs::Report(out);
    if (lost) {
        Crumbs::ReportFault(device, out);
    }
    if (out != stderr) {
        std::fclose(out);
    }
    std::fprintf(stderr, "GPUFAULT: %s: %s (%s); report in gpu_fault_report.txt\n",
                 lost ? "device lost" : "GPU stuck", what, vk::to_string(result).c_str());
    std::fflush(stderr);
}

void Lost(vk::Device device, const char* what) {
    Report(device, what, vk::Result::eErrorDeviceLost);
    std::fflush(stdout);
    std::fprintf(stderr, "STOP: Vulkan device lost (GPU driver reset or GPU fault) in %s\n", what);
    std::fflush(stderr);
    std::_Exit(24);
}

void HangState(std::FILE* out) {
    PrintWait(out, "GPU");
    if (!SubmitTrace::trace_device) {
        std::fprintf(out, "GPU: no device yet\n");
        return;
    }
    SubmitTrace::Dump(SubmitTrace::trace_device, out);
    Crumbs::Report(out);
}
} // namespace GpuFault

void Semaphore::Refresh() {
    u64 this_tick{};
    u64 counter{};
    do {
        this_tick = gpu_tick.load(std::memory_order_acquire);
        auto [counter_result, cntr] = instance.GetDevice().getSemaphoreCounterValue(*semaphore);
        if (counter_result == vk::Result::eErrorDeviceLost) {
            GpuFault::Lost(instance.GetDevice(), "getSemaphoreCounterValue");
        }
        ASSERT_MSG(counter_result == vk::Result::eSuccess,
                   "Failed to get master semaphore value: {}", vk::to_string(counter_result));
        counter = cntr;
        if (counter < this_tick) {
            return;
        }
    } while (!gpu_tick.compare_exchange_weak(this_tick, counter, std::memory_order_release,
                                             std::memory_order_relaxed));
}

void Semaphore::Wait(u64 tick) {
    // No need to wait if the GPU is ahead of the tick
    if (IsFree(tick)) {
        return;
    }
    // Update the GPU tick and try again
    Refresh();
    if (IsFree(tick)) {
        return;
    }

    // If none of the above is hit, fallback to a regular wait
    const vk::SemaphoreWaitInfo wait_info = {
        .semaphoreCount = 1,
        .pSemaphores = &semaphore.get(),
        .pValues = &tick,
    };

    // lbp3: a wait that never ends is a deadlock or a GPU hang; after 5 s report what is waited
    // for (once per tick; gpu_fault_report.txt once per process), then keep waiting. A lost
    // device ends the process with a report (before, the wait loop spun forever).
    GpuFault::waiting_since_ns.store(GpuFault::NowNs(), std::memory_order_relaxed);
    GpuFault::waiting_file.store(wait_caller_file, std::memory_order_relaxed);
    GpuFault::waiting_line.store(wait_caller_line, std::memory_order_relaxed);
    GpuFault::waiting_tick.store(tick, std::memory_order_release);
    constexpr u64 REPORT_AFTER_NS = 5'000'000'000ULL;
    for (;;) {
        const vk::Result result = instance.GetDevice().waitSemaphores(&wait_info, REPORT_AFTER_NS);
        if (result == vk::Result::eSuccess) {
            break;
        }
        if (result == vk::Result::eErrorDeviceLost) {
            GpuFault::Lost(instance.GetDevice(), "waitSemaphores (timeline)");
        }
        static std::atomic<u64> reported_tick{0};
        if (reported_tick.exchange(tick) != tick) {
            auto [counter_result, counter] =
                instance.GetDevice().getSemaphoreCounterValue(*semaphore);
            std::fprintf(stderr,
                         "GPUWAIT: stuck >5 s waiting for tick %llu: semaphore counter %llu (%s), "
                         "next tick to submit %llu, waiter %s:%u, wait result %s\n",
                         (unsigned long long)tick, (unsigned long long)counter,
                         vk::to_string(counter_result).c_str(), (unsigned long long)CurrentTick(),
                         wait_caller_file ? wait_caller_file : "?", wait_caller_line,
                         vk::to_string(result).c_str());
            std::fflush(stderr);
            if (counter_result == vk::Result::eErrorDeviceLost) {
                GpuFault::Lost(instance.GetDevice(), "GPUWAIT getSemaphoreCounterValue");
            }
            GpuFault::Report(instance.GetDevice(), "timeline wait stuck > 5 s", result);
        }
    }
    u64 expected = tick; // another thread may wait now; then it stays the one shown
    GpuFault::waiting_tick.compare_exchange_strong(expected, 0, std::memory_order_relaxed);
    Refresh();
}

} // namespace Vulkan
