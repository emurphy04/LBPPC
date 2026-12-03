// SPDX-FileCopyrightText: Copyright 2020 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <atomic>
#include <cstdio>
#include <condition_variable>
#include <thread>
#include <queue>
#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan {

class Instance;
class Scheduler;

/// lbp3: set by Scheduler::Wait so a stuck wait names its caller.
extern thread_local const char* wait_caller_file;
extern thread_local unsigned wait_caller_line;

/// lbp3 (diagnostic): ring of the last queue operations, dumped when a GPU wait is stuck or
/// the device is lost. On by default (one short line per queue operation; LBP3_SUBMIT_TRACE=0
/// turns it off).
namespace SubmitTrace {
void Note(const char* fmt, ...);
void RegisterTimeline(vk::Semaphore sema);
void SetDevice(vk::Device device);
void Dump(vk::Device device, std::FILE* out = stderr);
} // namespace SubmitTrace

/// lbp3 (diagnostic): GPU breadcrumbs with VK_AMD_buffer_marker. The GPU writes an id at the top
/// of the pipe before a numbered piece of work and at the bottom of the pipe after it, so after a
/// hang or device loss the last started / finished ids name the work that never finished.
/// LBP3_CRUMBS unset (default, "light"): render passes and dispatches are numbered (a few hundred
/// marker writes per frame); draws are only noted on the CPU (shader hashes per pass), no GPU
/// command. LBP3_CRUMBS=1: every draw and dispatch is numbered. LBP3_CRUMBS=0: off.
namespace Crumbs {
bool Wanted();
bool PerDraw();
void SetAvailable(bool available);
void Init(const Instance& instance);
bool Enabled();
u32 Note(const char* fmt, ...);
void Mark(vk::CommandBuffer cmdbuf, u32 id, bool after);
/// Light mode: a draw inside pass `pass` (CPU only, cheap).
void NoteDraw(u32 pass, char kind, u64 vs, u64 ps, u32 count);
void Report(std::FILE* out = stderr);
void SetFaultAvailable(bool available);
void ReportFault(vk::Device device, std::FILE* out = stderr);
} // namespace Crumbs

/// lbp3: a lost device or a GPU wait stuck for seconds writes gpu_fault_report.txt (work
/// directory): queue trace, breadcrumbs (pending passes and their shader hashes) and the
/// VK_EXT_device_fault data. Once per kind per process.
namespace GpuFault {
void Report(vk::Device device, const char* what, vk::Result result);
/// Device lost: report, then stop the process (a lost device cannot recover).
[[noreturn]] void Lost(vk::Device device, const char* what);
/// For the hang watchdog (lbp3gpu_hang_report): GPU state now.
void HangState(std::FILE* out);
} // namespace GpuFault

class Semaphore {
public:
    explicit Semaphore(const Instance& instance_);
    ~Semaphore();

    [[nodiscard]] u64 CurrentTick() const noexcept {
        return current_tick.load(std::memory_order_acquire);
    }

    [[nodiscard]] u64 KnownGpuTick() const noexcept {
        return gpu_tick.load(std::memory_order_acquire);
    }

    [[nodiscard]] bool IsFree(u64 tick) const noexcept {
        return KnownGpuTick() >= tick;
    }

    [[nodiscard]] u64 NextTick() noexcept {
        return current_tick.fetch_add(1, std::memory_order_release);
    }

    [[nodiscard]] vk::Semaphore Handle() const noexcept {
        return semaphore.get();
    }

    /// Refresh the known GPU tick
    void Refresh();

    /// Waits for a tick to be hit on the GPU
    void Wait(u64 tick);

protected:
    const Instance& instance;
    vk::UniqueSemaphore semaphore;    ///< Timeline semaphore.
    std::atomic<u64> gpu_tick{0};     ///< Current known GPU tick.
    std::atomic<u64> current_tick{1}; ///< Current logical tick.
};

} // namespace Vulkan
