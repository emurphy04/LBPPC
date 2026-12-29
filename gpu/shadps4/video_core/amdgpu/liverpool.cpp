// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <atomic>
#include <chrono>
#include <pthread.h>
#ifndef _WIN32
#include <sys/resource.h>
#endif
#include <time.h>
#include "lbp3_copy.h"
#include "lbp3_toggles.h"
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <cstdlib>
#include <boost/preprocessor/stringize.hpp>

#include "common/assert.h"
#include "common/debug.h"
#include "common/polyfill_thread.h"
#include "common/thread.h"
#include "core/debug_state.h"
#include "core/emulator_settings.h"
#include "core/libraries/kernel/process.h"
#include "core/libraries/videoout/driver.h"
#include "core/memory.h"
#include "core/platform.h"
#include "video_core/amdgpu/lbppc_cp_watch.h"
#include "video_core/amdgpu/liverpool.h"
#include "video_core/buffer_cache/lbppc_drawpos.h"
#include "lbp3_write_log.h"
#include "video_core/amdgpu/pm4_cmds.h"
#include "video_core/renderdoc.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"
#include "video_core/renderer_vulkan/lbppc_async_downloads.h"

// lbppc diagnostics (#43): LBPPC_PARTICLE_LOG: how deep the graphics stream is in debug-marker scopes whose name
// holds "article" (the game's particle passes), read by the rasterizer to name those passes' programs.
std::atomic<int> lbppc_particle_depth{0};
std::atomic<u64> lbppc_particle_draws[2]{};
static const bool lbppc_particle_markers = std::getenv("LBPPC_PARTICLE_LOG") != nullptr;
static std::vector<bool> lbppc_marker_stack;
// lbppc diagnostics: LBPPC_PASS_LOG=<text>: how deep the graphics stream is in debug-marker scopes whose name holds
// that text (e.g. GasClouds); the rasterizer logs the render state of draws inside them (with BB_DRAW_PIPE=0).
std::atomic<int> lbppc_pass_depth{0};
static const char* lbppc_pass_markers = std::getenv("LBPPC_PASS_LOG");
static std::vector<bool> lbppc_pass_stack;
// lbppc: which open marker scopes are the game's "FinalComp" (frame generation's picture before the UI is taken
// where it ends: Rasterizer::LbpFinalCompEnd).
static std::vector<bool> lbppc_final_comp_stack;
// lbppc diagnostics: LBPPC_UI_TRACE=<file>: the open marker scopes' names, for the rasterizer's draw trace.
std::vector<std::string> lbppc_marker_names;
const bool lbppc_marker_names_on = std::getenv("LBPPC_UI_TRACE") != nullptr;

// lbppc (freeze watchdog, WatchReport): flips (videoout/driver.cpp, gnmdriver.cpp) and guest memory read through
// the backing view (src/runtime_memory.c: never faults on the GPU's page protection, so the watchdog thread cannot
// end up waiting on the stuck command thread for a readback).
extern std::atomic<unsigned long long> g_lbp3_flips_submitted, g_lbp3_flips_done, g_lbp3_guest_flips;
extern "C" void runtime_memory_read_backing(uintptr_t address, void* data, uint64_t size);

namespace AmdGpu {

static const char* dcb_task_name{"DCB_TASK"};
static const char* ccb_task_name{"CCB_TASK"};

#define MAX_NAMES 56
static_assert(Liverpool::NumComputeRings <= MAX_NAMES);

#define NAME_NUM(z, n, name) BOOST_PP_STRINGIZE(name) BOOST_PP_STRINGIZE(n),
#define NAME_ARRAY(name, num) {BOOST_PP_REPEAT(num, NAME_NUM, name)}

static const char* acb_task_name[] = NAME_ARRAY(ACB_TASK, MAX_NAMES);

#define YIELD(name)                                                                                \
    FIBER_EXIT;                                                                                    \
    co_yield {};                                                                                   \
    FIBER_ENTER(name);

#define YIELD_CE() YIELD(ccb_task_name)
#define YIELD_GFX() YIELD(dcb_task_name)
#define YIELD_ASC(id) YIELD(acb_task_name[id])

#define RESUME(task, name)                                                                         \
    FIBER_EXIT;                                                                                    \
    task.handle.resume();                                                                          \
    FIBER_ENTER(name);

#define RESUME_CE(task) RESUME(task, ccb_task_name)
#define RESUME_GFX(task) RESUME(task, dcb_task_name)
#define RESUME_ASC(task, id) RESUME(task, acb_task_name[id])

std::array<u8, 48_KB> Liverpool::ConstantEngine::constants_heap;

static std::span<const u32> NextPacket(std::span<const u32> span, size_t offset) {
    if (offset > span.size()) {
        LOG_ERROR(
            Lib_GnmDriver,
            ": packet length exceeds remaining submission size. Packet dword count={}, remaining "
            "submission dwords={}",
            offset, span.size());
        // Return empty subspan so check for next packet bails out
        return {};
    }

    return span.subspan(offset);
}

Liverpool::Liverpool() : guest_markers_enabled{EmulatorSettings.IsVkGuestMarkersEnabled()} {
    num_counter_pairs = Libraries::Kernel::sceKernelIsNeoMode() ? 16 : 8;
    process_thread = std::jthread{std::bind_front(&Liverpool::Process, this)};
    // lbppc: the freeze watchdog (LbppcCpWatch). LBPPC_CP_WATCHDOG=<seconds> (default 10), 0 = off.
    const char* watch_env = std::getenv("LBPPC_CP_WATCHDOG");
    const u32 watch_seconds =
        watch_env && watch_env[0] ? static_cast<u32>(std::strtoul(watch_env, nullptr, 10)) : 10u;
    if (watch_seconds) {
        watch_thread = std::jthread{
            [this, watch_seconds](std::stop_token stoken) { WatchLoop(stoken, watch_seconds); }};
    }
}

Liverpool::~Liverpool() {
    process_thread.request_stop();
    process_thread.join();
}

void Liverpool::ProcessCommands() {
    // Process incoming commands with high priority
    while (num_commands) {
        // lbp3: commands touch the caches and record into the scheduler (readbacks: copies,
        // EndRendering), so the draw pipe's recording stage must be idle first. Drained here,
        // per command: a command queued after an outer "num_commands" check (another thread,
        // a CPU read of GPU-written memory) ran while stage B was still recording draws, and
        // two threads pushing into one record chunk corrupted its command list (lbp3 level 1:
        // crashes in RecordChunk::Execute / the NVIDIA driver on the recorder thread).
        if (rasterizer) {
            rasterizer->DrainDrawPipe(Vulkan::DrawPipe::ReasonCommands);
        }
        Common::UniqueFunction<void> callback{};
        {
            std::scoped_lock lk{submit_mutex};
            callback = std::move(command_queue.front());
            command_queue.pop();
            --num_commands;
        }
        const auto previous_site = LbppcCpWatch::site.load(std::memory_order_relaxed);
        LbppcCpWatch::SetSite(LbppcCpWatch::Site::Command);
        callback();
        LbppcCpWatch::site.store(previous_site, std::memory_order_relaxed);
        LbppcCpWatch::Beat();
    }
}

namespace {
/// lbp3: LBP3_COMPUTE_FLUSH=0 leaves compute-only work in the command buffer (old behaviour).
bool ComputeReleaseFlush() {
    static const bool enabled = [] {
        const char* env = std::getenv("LBP3_COMPUTE_FLUSH");
        return !(env && env[0] == '0');
    }();
    return enabled;
}

} // namespace

void Liverpool::Process(std::stop_token stoken) {
    Common::SetCurrentThreadName("shadPS4:GpuCommandProcessor");
#ifndef _WIN32
    if (clockid_t clock; pthread_getcpuclockid(pthread_self(), &clock) == 0) {
        Lbp3Stats::gpu_thread_clock.store(static_cast<int>(clock));
    }
#else
    Lbp3Stats::gpu_thread_id.store(GetCurrentThreadId());
#endif
    gpu_id = std::this_thread::get_id();
#if defined(__linux__) || defined(_WIN32)
    gpu_tid = gettid();
#endif

    while (!stoken.stop_requested()) {
        {
            const auto idle_start = std::chrono::steady_clock::now();
            LbppcCpWatch::SetSite(LbppcCpWatch::Site::Idle);
            std::unique_lock lk{submit_mutex};
            Common::CondvarWait(submit_cv, lk, stoken,
                                [this] { return num_commands || num_submits || submit_done; });
            LbppcCpWatch::SetSite(LbppcCpWatch::Site::Packets);
            LbppcCpWatch::Beat();
            Lbp3Stats::gpu_idle_ns.fetch_add(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - idle_start).count(),
                std::memory_order_relaxed);
        }
        if (stoken.stop_requested()) {
            break;
        }

        VideoCore::StartCapture();

        curr_qid = -1;
        u32 stuck_turns = 0;

        while (num_submits || num_commands) {
            LbppcCpWatch::Beat();
            ProcessCommands();

            curr_qid = (curr_qid + 1) % num_mapped_queues;

            auto& queue = mapped_queues[curr_qid];

            Task::Handle task{};
            {
                std::scoped_lock lock{queue.m_access};
                if (queue.submits.empty()) {
                    continue;
                }
                task = queue.submits.front();
            }
            task.resume();

            if (task.done()) {
                task.destroy();

                std::scoped_lock lock{queue.m_access};
                queue.submits.pop();

                --num_submits;
                std::scoped_lock lock2{submit_mutex};
                submit_cv.notify_all();
            }

            // lbppc (#135, #137): stuck for the submit gate (IsStuck)? The label waited for may be one the
            // recording threads have yet to write (a slow pipeline compile): finish those, then every queue
            // tests its wait once more.
            if (const u64 now = LbppcCpWatch::NowNs(); !IsStuck(now)) {
                stuck_turns = 0;
            } else if (stuck_turns++ == 0) {
                if (rasterizer) {
                    rasterizer->DrainDrawPipe(Vulkan::DrawPipe::ReasonSubmissionEnd);
                    rasterizer->WaitDeferredSignals();
                }
            } else if (stuck_turns > num_mapped_queues + 1) {
                settled_ns.store(now, std::memory_order_release);
            }
        }

        LbppcCpWatch::SetSite(LbppcCpWatch::Site::SubmitEnd);
        // lbp3 F43 (Step 0): time from the guest's SubmitDone to the GPU idle signal.
        const u64 retire_from = submit_done ? submit_done_ns.exchange(0) : 0;
        u64 retire_decoded = 0, retire_flushed = 0;
        if (submit_done) {
            VideoCore::EndCapture();
            if (rasterizer) {
                retire_decoded = retire_from ? Lbp3Stats::SteadyNs() : 0;
                rasterizer->OnSubmit();
                const u64 ticked = retire_from ? Lbp3Stats::SteadyNs() : 0;
                rasterizer->Flush();
                retire_flushed = retire_from ? Lbp3Stats::SteadyNs() : 0;
                if (retire_from) {
                    Lbp3Stats::retire_flush_ns.fetch_add(retire_flushed - ticked,
                                                         std::memory_order_relaxed);
                }
            }
            submit_done = false;
            compute_release_unflushed = false;
        } else if (compute_release_unflushed && rasterizer && ComputeReleaseFlush()) {
            // lbp3 (after dmitzsaz/shadps4-lbp3 12a2932): compute-only work has no graphics
            // frame boundary to submit it; the guest already saw its release, so it must not
            // wait in the command buffer until the next frame (or a readback) submits it.
            rasterizer->Flush();
            compute_release_unflushed = false;
        }

        // lbp3: the guest takes GPU idle (sceGnmSubmitDone) as its work being done and frees
        // the objects that hold its fence labels. The labels must be written before: the draw
        // recording thread and the fences it deferred to the Vulkan recording thread
        // (RecorderFences). Else a late fence write lands in freed memory (a corrupted guest
        // heap free list after minutes of play).
        // The same holds when sceGnmSubmitDone finds the GPU idle and does not block at all:
        // decoded (num_submits 0) is not done until then (work_retired).
        if (rasterizer) {
            rasterizer->DrainDrawPipe(Vulkan::DrawPipe::ReasonSubmissionEnd);
            rasterizer->WaitDeferredSignals();
        }
        {
            std::scoped_lock lk{submit_mutex};
            if (num_submits == 0) {
                work_retired = true;
            }
        }
        if (retire_from && retire_flushed) {
            const u64 now = Lbp3Stats::SteadyNs();
            Lbp3Stats::retire_count.fetch_add(1, std::memory_order_relaxed);
            Lbp3Stats::retire_ns.fetch_add(now - retire_from, std::memory_order_relaxed);
            Lbp3Stats::AtomicMax(Lbp3Stats::retire_max_ns, now - retire_from);
            Lbp3Stats::retire_decode_ns.fetch_add(retire_decoded - retire_from,
                                                  std::memory_order_relaxed);
            Lbp3Stats::retire_end_ns.fetch_add(now - retire_flushed, std::memory_order_relaxed);
            static u64 previous_retire = 0;
            const u64 label = Lbp3Stats::last_label_ns.load(std::memory_order_relaxed);
            if (label > previous_retire) {
                Lbp3Stats::label_tails.fetch_add(1, std::memory_order_relaxed);
                Lbp3Stats::label_tail_ns.fetch_add(now - std::max(label, retire_from),
                                                   std::memory_order_relaxed);
            }
            previous_retire = now;
        }
        Platform::IrqC::Instance()->Signal(Platform::InterruptId::GpuIdle);
    }
}

u64 Liverpool::SubmitDoneStamp() noexcept {
    return Lbp3Stats::enabled ? Lbp3Stats::SteadyNs() : 0;
}

namespace {
/// lbp3: packets the GPU command thread handles while the draw recording thread may still
/// work on earlier draws (register state, draws it hands over, nested buffers). Every other
/// packet first waits for that thread to run dry (Rasterizer::DrainDrawPipe).
bool PipelinedOpcode(PM4ItOpcode opcode) {
    switch (opcode) {
    case PM4ItOpcode::Nop:
    case PM4ItOpcode::ContextControl:
    case PM4ItOpcode::ClearState:
    case PM4ItOpcode::SetConfigReg:
    case PM4ItOpcode::SetContextReg:
    case PM4ItOpcode::SetShReg:
    case PM4ItOpcode::SetUconfigReg:
    case PM4ItOpcode::IndexType:
    case PM4ItOpcode::NumInstances:
    case PM4ItOpcode::IndexBase:
    case PM4ItOpcode::IndexBufferSize:
    case PM4ItOpcode::SetBase:
    case PM4ItOpcode::DrawIndex2:
    case PM4ItOpcode::DrawIndexOffset2:
    case PM4ItOpcode::DrawIndexAuto:
    case PM4ItOpcode::IndirectBuffer:
    case PM4ItOpcode::AcquireMem:
    case PM4ItOpcode::PfpSyncMe:
    case PM4ItOpcode::IncrementDeCounter:
    case PM4ItOpcode::WaitOnCeCounter:
    case PM4ItOpcode::EventWrite:     // occlusion results only, no rasterizer state
    case PM4ItOpcode::EventWriteEop:  // runs in order on the recording thread (RunInOrder)
    case PM4ItOpcode::EventWriteEos:
    case PM4ItOpcode::WaitRegMem:     // waits for the recording thread only while unmet
    case PM4ItOpcode::DispatchDirect: // handed over like draws (PipelinedDispatch)
    case PM4ItOpcode::DrawIndirect:   // likewise (PipelinedIndirectDraws; else drains itself)
    case PM4ItOpcode::DrawIndirectMulti:
    case PM4ItOpcode::DrawIndexIndirect:
    case PM4ItOpcode::DrawIndexIndirectMulti:
    case PM4ItOpcode::DrawIndexIndirectCountMulti:
    case PM4ItOpcode::DispatchIndirect:
    case PM4ItOpcode::WriteData:     // run in order on the recording thread (RunInOrder)
    case PM4ItOpcode::DmaData:
        return true;
    default:
        return false;
    }
}
} // namespace

namespace {
/// lbp3 (F35): asynchronous-compute packets the GPU command thread handles while the draw
/// recording thread may still work on earlier draws. Upstream shadPS4 has no draw pipe; the
/// lbp3/bbport trees drain before every compute packet, which in LBP3's moving scenes meant
/// 600-1380 waits per second for stage B. Register writes go to the queue's own CS state or to
/// stage A's register file (stage B keeps its own copy, as with graphics SetShReg), and direct
/// and indirect dispatches are handed over in order like graphics dispatches (they drain
/// themselves when PipelinedDispatch / PipelinedIndirectDraws are off). Everything that reads
/// or writes guest memory or the caches on this thread (DmaData, WriteData, MemSemaphore,
/// Rewind) still drains first. ReleaseMem (in LBP3 one after nearly every dispatch) runs in
/// order on the recording thread like graphics EVENT_WRITE_EOP (RunReleaseMem), except a GDS
/// store, which drains and runs here; WaitRegMem, which followed it, drains only while its
/// condition is unmet and no fence handed to the recording thread meets it, as on graphics.
bool PipelinedComputeOpcode(PM4ItOpcode opcode) {
    if (Lbp3Toggle::Disabled(Lbp3Toggle::PipelinedCompute)) {
        return false;
    }
    switch (opcode) {
    case PM4ItOpcode::Nop:
    case PM4ItOpcode::SetShReg:
    case PM4ItOpcode::SetQueueReg:
    case PM4ItOpcode::AcquireMem:
    case PM4ItOpcode::EventWrite:
    case PM4ItOpcode::IndirectBuffer:
    case PM4ItOpcode::DispatchDirect:
    case PM4ItOpcode::DispatchIndirect:
    case PM4ItOpcode::ReleaseMem: // runs in order on the recording thread (RunReleaseMem)
    case PM4ItOpcode::WaitRegMem: // waits for the recording thread only while unmet
        return true;
    default:
        return false;
    }
}

/// LBP3_COMPUTE_PIPELINE=1 turns F35 on; default (and 0): the old behaviour, a drain before
/// every compute packet. Opt-in: in level 1 it cut the drains in moving scenes from ~920/s to
/// ~240/s, but stage A's wait share and the late passes stayed the same (the per-submit drain,
/// ~27 % of stage A, dominates), so it is not worth the ordering risk by default yet.
bool ComputeDrainAll() {
    static const bool all = [] {
        const char* env = std::getenv("LBP3_COMPUTE_PIPELINE");
        return !(env && env[0] == '1');
    }();
    return all;
}

void SignalEop(const PM4CmdEventWriteEop& eop) {
    eop.SignalFence(
        [](void* address, u64 data, u32 num_bytes) {
            auto* memory = Core::Memory::Instance();
            Lbp3WriteLog::Note(reinterpret_cast<u64>(address), &data, num_bytes, Lbp3WriteLog::Fence);
            if (!memory->TryWriteBacking(address, &data, num_bytes)) {
                memcpy(address, &data, num_bytes);
            }
        },
        [] { Platform::IrqC::Instance()->Signal(Platform::InterruptId::GfxEop); });
}

// lbp3: end-of-pipe/-shader events run in order with the draws (Rasterizer::RunInOrder: on
// the draw recording thread when the draw pipeline is in use).
void RunEventWriteEop(Vulkan::Rasterizer& rasterizer, const u8* data) {
    Lbp3Stats::NoteLabel(); // F43 Step 0 (Option B estimate)
    const auto eop = *reinterpret_cast<const PM4CmdEventWriteEop*>(data);
    rasterizer.ProcessDownloadImages();
    // Guest memory copies on the copy threads precede the fence the guest sees.
    // LBP3_ASYNC_FENCES=1 writes it once they are done instead of waiting for them; measured
    // slower (79 vs 83 FPS): the guest waits on these fences, and later fences stall it more
    // than the wait costs.
    static const bool async_fences = [] {
        const char* env = std::getenv("LBP3_ASYNC_FENCES");
        return env && env[0] == '1';
    }();
    // lbppc: not with LBPPC_ASYNC_DOWNLOADS (that label would not wait for queued download bytes).
    if (async_fences && !Lbp3Toggle::Disabled(Lbp3Toggle::AsyncFences) && !LbppcAsyncDownloads::Enabled()) {
        Lbp3Copy::AfterCopies([eop] { SignalEop(eop); });
    } else if ((Vulkan::DrawPipe::OnStageB() || LbppcAsyncDownloads::Enabled()) &&
               !Lbp3Toggle::Disabled(Lbp3Toggle::RecorderFences)) {
        // lbppc: with LBPPC_ASYNC_DOWNLOADS on stage A too (behind queued download bytes, no GPU wait).
        // The draw recording thread does not wait: the Vulkan recording thread signals the
        // fence after the copies queued before it.
        rasterizer.SignalAfterHostCopies([eop] { SignalEop(eop); });
    } else {
        // Labels are written in order: not before the ones deferred to the recording thread.
        rasterizer.WaitHostCopies();
        rasterizer.WaitDeferredSignals();
        SignalEop(eop);
    }
}

/// lbp3 (F35): a compute-queue RELEASE_MEM in order with the draws and dispatches before it
/// (Rasterizer::RunInOrder), as RunEventWriteEop does for graphics end-of-pipe events.
struct ReleaseMemTask {
    PM4CmdReleaseMem release_mem;
    u32 pipe_id;
};
void SignalReleaseMem(const ReleaseMemTask& task) {
    task.release_mem.SignalFence(
        [](void* address, u64 data, u32 num_bytes) {
            Lbp3WriteLog::Note(reinterpret_cast<u64>(address), &data, num_bytes,
                               Lbp3WriteLog::Fence);
            if (!Core::Memory::Instance()->TryWriteBacking(address, &data, num_bytes)) {
                std::memcpy(address, &data, num_bytes);
            }
        },
        [pipe_id = task.pipe_id] {
            Platform::IrqC::Instance()->Signal(static_cast<Platform::InterruptId>(pipe_id));
        },
        [](VAddr, u16, u16) { UNREACHABLE_MSG("RELEASE_MEM GDS store is not run in order"); });
}
void RunReleaseMem(Vulkan::Rasterizer& rasterizer, const u8* data) {
    Lbp3Stats::NoteLabel(); // F43 Step 0 (Option B estimate)
    const auto task = *reinterpret_cast<const ReleaseMemTask*>(data);
    rasterizer.ProcessDownloadImages();
    if ((Vulkan::DrawPipe::OnStageB() || LbppcAsyncDownloads::Enabled()) &&
        !Lbp3Toggle::Disabled(Lbp3Toggle::RecorderFences)) {
        // As for EOP: the Vulkan recording thread writes the label after the copies queued
        // before it, the draw recording thread does not wait.
        rasterizer.SignalAfterHostCopies([task] { SignalReleaseMem(task); });
    } else {
        // Copies deferred to the recording thread, and fences deferred to it, precede writes
        // the guest sees.
        rasterizer.WaitHostCopies();
        rasterizer.WaitDeferredSignals();
        SignalReleaseMem(task);
    }
}

void RunDmaData(Vulkan::Rasterizer& rasterizer, const u8* data) {
    const auto* dma_data = reinterpret_cast<const PM4DmaData*>(data);
    ASSERT(dma_data->command.das == 0);
    if (dma_data->src_sel == DmaDataSrc::Data && dma_data->dst_sel == DmaDataDst::Gds) {
        rasterizer.FillBuffer(dma_data->dst_addr_lo, dma_data->NumBytes(),
                               dma_data->data, true);
    } else if ((dma_data->src_sel == DmaDataSrc::Memory ||
                dma_data->src_sel == DmaDataSrc::MemoryUsingL2) &&
               dma_data->dst_sel == DmaDataDst::Gds) {
        rasterizer.CopyBuffer(dma_data->dst_addr_lo, dma_data->SrcAddress<VAddr>(),
                               dma_data->NumBytes(), true, false);
    } else if (dma_data->src_sel == DmaDataSrc::Data &&
               (dma_data->dst_sel == DmaDataDst::Memory ||
                dma_data->dst_sel == DmaDataDst::MemoryUsingL2)) {
        rasterizer.FillBuffer(dma_data->DstAddress<VAddr>(), dma_data->NumBytes(),
                               dma_data->data, false);
    } else if (dma_data->src_sel == DmaDataSrc::Gds &&
               (dma_data->dst_sel == DmaDataDst::Memory ||
                dma_data->dst_sel == DmaDataDst::MemoryUsingL2)) {
        rasterizer.CopyBuffer(dma_data->DstAddress<VAddr>(), dma_data->src_addr_lo,
                               dma_data->NumBytes(), false, true);
    } else if ((dma_data->src_sel == DmaDataSrc::Memory ||
                dma_data->src_sel == DmaDataSrc::MemoryUsingL2) &&
               (dma_data->dst_sel == DmaDataDst::Memory ||
                dma_data->dst_sel == DmaDataDst::MemoryUsingL2)) {
        { // lbp3 F49b: LBP3_F49B_DMALOG=<hex addr>[,<hex addr>...]: memory copies whose destination covers one of them
            static std::vector<u64> watch = [] {
                std::vector<u64> v; const char* e = std::getenv("LBP3_F49B_DMALOG");
                for (const char* q = e; q && *q;) { char* end; const u64 x = std::strtoull(q, &end, 16); if (end == q) break; v.push_back(x); q = *end ? end + 1 : end; }
                return v; }();
            static int lines = 0;
            const u64 d = dma_data->DstAddress<VAddr>(), n = dma_data->NumBytes();
            for (const u64 w : watch)
                if (w >= d && w < d + n && lines < 400) {
                    ++lines;
                    std::printf("F49BDMA dst %llx src %llx bytes %llx (watch %llx at +%llx)\n", (unsigned long long)d,
                                (unsigned long long)dma_data->SrcAddress<VAddr>(), (unsigned long long)n, (unsigned long long)w, (unsigned long long)(w - d));
                    std::fflush(stdout);
                }
        }
        rasterizer.CopyBuffer(dma_data->DstAddress<VAddr>(),
                               dma_data->SrcAddress<VAddr>(), dma_data->NumBytes(),
                               false, false);
    } else {
        UNREACHABLE_MSG("WriteData src_sel = {}, dst_sel = {}", u32(dma_data->src_sel),
                        u32(dma_data->dst_sel));
    }
}

void SignalFlip(Vulkan::Rasterizer& rasterizer, const u8*) {
    if (LbppcDrawPos::Enabled()) {
        LbppcDrawPos::FlipB();
    }
    // sgdc3 6f4b3cd: the texture cache frame epoch advances on flips patched into the command
    // stream, in order with the draws (this runs on the draw recording thread when in use).
    rasterizer.OnGuestFlip();
    rasterizer.WaitDeferredSignals();
    Platform::IrqC::Instance()->Signal(Platform::InterruptId::GfxFlip);
}

void RunWriteData(Vulkan::Rasterizer& rasterizer, const u8* data) {
    Lbp3Stats::NoteLabel(); // F43 Step 0 (Option B estimate)
    const auto* header = reinterpret_cast<const PM4Header*>(data);
    const auto* write_data = reinterpret_cast<const PM4CmdWriteData*>(data);
    // Copies deferred to the recording thread, and fences deferred to it (RecorderFences),
    // precede writes the guest sees.
    rasterizer.WaitHostCopies();
    rasterizer.WaitDeferredSignals();
    Lbp3WriteLog::Note(write_data->Address<u64>(), write_data->data,
                     (header->type3.count.Value() - 2) * sizeof(u32), Lbp3WriteLog::WriteData);
    std::memcpy(write_data->Address<u64*>(), write_data->data,
                (header->type3.count.Value() - 2) * sizeof(u32));
}

// bbport: an occlusion counter dump (EventWrite ZPASS_DONE, PixelPipeStatDump), the value it
// writes to every render backend's slot. Written at once on the command thread, a dump overtook
// the guest's WriteData/DmaData before it, which run in order on the recording thread: those
// could land on the results after it, the query never completed, and its object stayed in a
// list the game copies into a 256 KiB heap every frame. The list grew ~17 objects a second until
// that heap ran out after ~28 minutes (memcpy to NULL at guest 0x21d5b45). In order now,
// like WriteData (BbToggle::ZpassInOrder set: at once, as before).
// lbppc (debug): LBPPC_KNOB_FILE names a text file read twice a second while the game runs: "zpass_step=<hex>" sets
// how many pixels each occlusion counter dump moves the counter by (default 0x2ffffff), "zpass_log=<n>" logs the next
// n dumps (address, value). For the lights investigation (#9, #32).
namespace {
struct DebugKnobs {
    std::atomic<u64> zpass_step{0x2FFFFFFULL};
    std::atomic<int> zpass_log{0};
};
DebugKnobs& Knobs() {
    static DebugKnobs knobs;
    static const char* file = std::getenv("LBPPC_KNOB_FILE");
    static std::atomic<s64> next{0};
    if (file) {
        const s64 now = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now().time_since_epoch()).count();
        if (now >= next.load(std::memory_order_relaxed)) {
            next.store(now + 500, std::memory_order_relaxed);
            if (FILE* f = std::fopen(file, "rb")) {
                char line[256];
                while (std::fgets(line, sizeof(line), f)) {
                    unsigned long long v;
                    int n;
                    if (std::sscanf(line, "zpass_step=%llx", &v) == 1 && v != knobs.zpass_step.load()) {
                        knobs.zpass_step.store(v);
                        std::printf("Knobs: zpass_step %#llx\n", v);
                    } else if (std::sscanf(line, "zpass_log=%d", &n) == 1 && n > 0) {
                        knobs.zpass_log.store(n);
                    }
                }
                std::fclose(f);
                if (knobs.zpass_log.load() > 0) {
                    // a one-off request: the file keeps only the step
                    if (FILE* w = std::fopen(file, "wb")) {
                        std::fprintf(w, "zpass_step=%llx\n", (unsigned long long)knobs.zpass_step.load());
                        std::fclose(w);
                    }
                }
            }
        }
    }
    return knobs;
}
} // namespace

struct ZpassDump {
    u64 address;
    u64 value;
    u32 pairs;
};

void RunZpassDump(Vulkan::Rasterizer& rasterizer, const u8* data) {
    ZpassDump dump;
    std::memcpy(&dump, data, sizeof(dump));
    // Copies deferred to the recording thread precede writes the guest sees.
    rasterizer.WaitHostCopies();
    rasterizer.WaitDeferredSignals(); // lbp3: as their in-order WriteData (merge G1)
    auto* results = reinterpret_cast<u64*>(dump.address);
    for (u32 i = 0; i < dump.pairs; ++i, results += 2) {
        *results = dump.value;
    }
}

void RunEventWriteEos(Vulkan::Rasterizer& rasterizer, const u8* data) {
    Lbp3Stats::NoteLabel(); // F43 Step 0 (Option B estimate)
    const auto& event_eos = *reinterpret_cast<const PM4CmdEventWriteEos*>(data);
    const auto eos_write = [](void* address, u64 value, u32 num_bytes) {
        auto* memory = Core::Memory::Instance();
        Lbp3WriteLog::Note(reinterpret_cast<u64>(address), &value, num_bytes, Lbp3WriteLog::Fence);
        if (!memory->TryWriteBacking(address, &value, num_bytes)) {
            memcpy(address, &value, num_bytes);
        }
    };
    // lbppc (LBPPC_ASYNC_DOWNLOADS=1, lbppc_async_downloads.h): as EOP does on stage B, the label is
    // written after the copies and the earlier labels, and after download bytes still queued: the GPU
    // thread does not wait for the GPU here. On either thread (A or B): measured, this end-of-shader
    // label follows the per-frame downloads on the GPU command thread (stage A).
    if (LbppcAsyncDownloads::Enabled() &&
        event_eos.command == PM4CmdEventWriteEos::Command::SignalFence &&
        !Lbp3Toggle::Disabled(Lbp3Toggle::RecorderFences)) {
        rasterizer.ProcessDownloadImages();
        rasterizer.SignalAfterHostCopies([eos = event_eos, eos_write] { eos.SignalFence(eos_write); });
        return;
    }
    // Copies deferred to the recording thread precede writes the guest sees.
    rasterizer.WaitHostCopies();
    rasterizer.WaitDeferredSignals();
    rasterizer.ProcessDownloadImages();
    if (LbppcAsyncDownloads::Enabled()) {
        rasterizer.WaitDeferredSignals(); // lbppc: not before the download bytes queued just now
    }
    if (LbppcAsyncDownloads::Check() && event_eos.command == PM4CmdEventWriteEos::Command::SignalFence) {
        LbppcAsyncDownloads::LabelWritten(LbppcAsyncDownloads::Get().jobs_issued.load(std::memory_order_relaxed));
    }
    event_eos.SignalFence(eos_write);
    if (event_eos.command == PM4CmdEventWriteEos::Command::GdsStore) {
        ASSERT(event_eos.size == 1);
        const auto start = std::chrono::steady_clock::now();
        rasterizer.Finish();
        const u32 value = rasterizer.ReadDataFromGds(event_eos.gds_index);
        *event_eos.Address() = value;
        // lbppc (diagnostics, LBPPC_PROFILE=1): GDS stores make the GPU thread wait for the GPU.
        static const bool profile = [] {
            const char* env = std::getenv("LBPPC_PROFILE");
            return env && env[0] == '1';
        }();
        if (profile) {
            static u64 count = 0, ns = 0;
            static auto window = std::chrono::steady_clock::now();
            const auto now = std::chrono::steady_clock::now();
            ++count;
            ns += std::chrono::duration_cast<std::chrono::nanoseconds>(now - start).count();
            if (now - window >= std::chrono::seconds(5)) {
                std::printf("EOS GDS stores: %llu in 5 s, %.1f ms waiting for the GPU\n",
                            (unsigned long long)count, ns / 1e6);
                count = ns = 0;
                window = now;
            }
        }
    }
}
} // namespace

void Liverpool::NotePendingFences(const auto& event) {
    const u64 position = rasterizer->DrawPipeHead();
    while (!pending_fences.empty() && rasterizer->DrawPipeReached(pending_fences.front().position)) {
        pending_fences.pop_front();
    }
    constexpr bool is_eop = requires { event.SignalFence([](void*, u64, u32) {}, [] {}); };
    const auto note = [&](void* address, u64 data, u32 num_bytes) {
        Lbp3WriteLog::NoteIntent(reinterpret_cast<u64>(address), &data, num_bytes,
                               is_eop ? Lbp3WriteLog::FenceIntent : Lbp3WriteLog::EosIntent);
        pending_fences.push_back({reinterpret_cast<VAddr>(address), data, num_bytes, position});
        rasterizer->NotePendingGpuWrite(reinterpret_cast<VAddr>(address), num_bytes);
    };
    if constexpr (requires { event.SignalFence(note, [] {}, [](VAddr, u16, u16) {}); }) {
        event.SignalFence(note, [] {}, [](VAddr, u16, u16) {}); // RELEASE_MEM (F35)
    } else if constexpr (requires { event.SignalFence(note, [] {}); }) {
        event.SignalFence(note, [] {});
    } else {
        event.SignalFence(note);
    }
}

void Liverpool::NotePendingWrite(const PM4CmdWriteData& write_data, u32 num_bytes) {
    if (num_bytes > sizeof(u64)) {
        return; // labels are small; larger writes are not waited on
    }
    u64 data = 0;
    std::memcpy(&data, write_data.data, num_bytes);
    pending_fences.push_back(
        {write_data.Address<VAddr>(), data, num_bytes, rasterizer->DrawPipeHead()});
}

bool Liverpool::PendingFenceValue(VAddr address, u32& value) {
    for (auto it = pending_fences.rbegin(); it != pending_fences.rend(); ++it) {
        if (rasterizer->DrawPipeReached(it->position)) {
            break; // written already: memory holds it (or a later write)
        }
        if (address >= it->address && address + sizeof(u32) <= it->address + it->num_bytes) {
            u64 data = it->data;
            value = static_cast<u32>(data >> ((address - it->address) * 8));
            return true;
        }
    }
    return false;
}

Liverpool::Task Liverpool::ProcessCeUpdate(std::span<const u32> ccb) {
    FIBER_ENTER(ccb_task_name);

    while (!ccb.empty()) {
        ProcessCommands();

        const auto* header = reinterpret_cast<const PM4Header*>(ccb.data());
        const u32 type = header->type;
        if (type != 3) {
            // No other types of packets were spotted so far
            UNREACHABLE_MSG("Invalid PM4 type {}", type);
        }

        const PM4ItOpcode opcode = header->type3.opcode;
        const auto* it_body = reinterpret_cast<const u32*>(header) + 1;
        switch (opcode) {
        case PM4ItOpcode::Nop: {
            // const auto* nop = reinterpret_cast<const PM4CmdNop*>(header);
            break;
        }
        case PM4ItOpcode::WriteConstRam: {
            const auto* write_const = reinterpret_cast<const PM4WriteConstRam*>(header);
            memcpy(cblock.constants_heap.data() + write_const->Offset(), &write_const->data,
                   write_const->Size());
            break;
        }
        case PM4ItOpcode::DumpConstRam: {
            // lbp3: earlier draws on the recording thread may still read constants here.
            if (rasterizer) {
                rasterizer->DrainDrawPipe(Vulkan::DrawPipe::ReasonConstRam);
            }
            const auto* dump_const = reinterpret_cast<const PM4DumpConstRam*>(header);
            memcpy(dump_const->Address<void*>(),
                   cblock.constants_heap.data() + dump_const->Offset(), dump_const->Size());
            break;
        }
        case PM4ItOpcode::IncrementCeCounter: {
            ++cblock.ce_count;
            break;
        }
        case PM4ItOpcode::WaitOnDeCounterDiff: {
            const auto diff = it_body[0];
            while ((cblock.de_count - cblock.ce_count) >= diff) {
                YIELD_CE();
            }
            break;
        }
        case PM4ItOpcode::IndirectBufferConst: {
            const auto* indirect_buffer = reinterpret_cast<const PM4CmdIndirectBuffer*>(header);
            auto task =
                ProcessCeUpdate({indirect_buffer->Address<const u32>(), indirect_buffer->ib_size});
            RESUME_CE(task);

            while (!task.handle.done()) {
                YIELD_CE();
                RESUME_CE(task);
            }
            task.handle.destroy();
            break;
        }
        default:
            const u32 count = header->type3.NumWords();
            UNREACHABLE_MSG("Unknown PM4 type 3 opcode {:#x} with count {}",
                            static_cast<u32>(opcode), count);
        }
        ccb = NextPacket(ccb, header->type3.NumWords() + 1);
    }

    FIBER_EXIT;
}

// lbp3: graphics-register effects of a type-3 packet. The GPU thread and the draw-preparation
// workers both go through this function, and both fold every register-writing packet into a
// running checksum: equal checksums at a draw mean equal register files.
u64 Liverpool::HashRegisterPacket(u64 checksum, const u32* words, u32 count) {
    for (u32 i = 0; i < count; ++i) {
        checksum = (checksum ^ words[i]) * 0x9E3779B97F4A7C15ull;
        checksum ^= checksum >> 29;
    }
    return checksum;
}

void Liverpool::ApplyGraphicsRegisterPacket(Regs& regs, const PM4Header* header, u64& checksum,
                                             RegDirty* dirty) {
    const u32 count = header->type3.NumWords();
    const auto* payload = reinterpret_cast<const u32*>(header + 2);
    const auto mark = [&](u32 word, u32 words) {
        if (dirty) {
            dirty->Mark(word, words);
        }
    };
    const auto mark_field = [&](const auto& field) {
        if (dirty) {
            dirty->MarkField(regs, field);
        }
    };
    switch (header->type3.opcode) {
    case PM4ItOpcode::ClearState:
        regs.SetDefaults();
        if (dirty) {
            dirty->Clear();
            dirty->reset = true;
        }
        break;
    case PM4ItOpcode::SetConfigReg: {
        const auto* set_data = reinterpret_cast<const PM4CmdSetData*>(header);
        std::memcpy(&regs.reg_array[Regs::ConfigRegWordOffset + set_data->reg_offset], payload,
                    (count - 1) * sizeof(u32));
        mark(Regs::ConfigRegWordOffset + set_data->reg_offset, count - 1);
        break;
    }
    case PM4ItOpcode::SetContextReg: {
        const auto* set_data = reinterpret_cast<const PM4CmdSetData*>(header);
        std::memcpy(&regs.reg_array[Regs::ContextRegWordOffset + set_data->reg_offset], payload,
                    (count - 1) * sizeof(u32));
        mark(Regs::ContextRegWordOffset + set_data->reg_offset, count - 1);
        break;
    }
    case PM4ItOpcode::SetShReg: {
        const auto* set_data = reinterpret_cast<const PM4CmdSetData*>(header);
        // The compute program range goes to the queue's cs_state, not to regs.
        if (!(set_data->reg_offset >= 0x200 &&
              set_data->reg_offset <= (0x200 + sizeof(ComputeProgram) / 4))) {
            std::memcpy(&regs.reg_array[Regs::ShRegWordOffset + set_data->reg_offset], payload,
                        (count - 1) * sizeof(u32));
            mark(Regs::ShRegWordOffset + set_data->reg_offset, count - 1);
        }
        break;
    }
    case PM4ItOpcode::SetUconfigReg: {
        const auto* set_data = reinterpret_cast<const PM4CmdSetData*>(header);
        std::memcpy(&regs.reg_array[Regs::UconfigRegWordOffset + set_data->reg_offset], payload,
                    (count - 1) * sizeof(u32));
        mark(Regs::UconfigRegWordOffset + set_data->reg_offset, count - 1);
        break;
    }
    case PM4ItOpcode::IndexType:
        regs.index_buffer_type.raw = reinterpret_cast<const PM4CmdDrawIndexType*>(header)->raw;
        mark_field(regs.index_buffer_type);
        break;
    case PM4ItOpcode::DrawIndex2: {
        const auto* draw_index = reinterpret_cast<const PM4CmdDrawIndex2*>(header);
        regs.max_index_size = draw_index->max_size;
        regs.index_base_address.base_addr_lo = draw_index->index_base_lo;
        regs.index_base_address.base_addr_hi = draw_index->index_base_hi;
        regs.num_indices = draw_index->index_count;
        mark_field(regs.max_index_size);
        mark_field(regs.index_base_address);
        mark_field(regs.num_indices);
        regs.draw_initiator = draw_index->draw_initiator;
        mark_field(regs.draw_initiator);
        break;
    }
    case PM4ItOpcode::DrawIndexOffset2: {
        const auto* draw_index_off = reinterpret_cast<const PM4CmdDrawIndexOffset2*>(header);
        regs.max_index_size = draw_index_off->max_size;
        regs.num_indices = draw_index_off->index_count;
        regs.draw_initiator = draw_index_off->draw_initiator;
        mark_field(regs.max_index_size);
        mark_field(regs.num_indices);
        mark_field(regs.draw_initiator);
        break;
    }
    case PM4ItOpcode::DrawIndexAuto: {
        const auto* draw_index = reinterpret_cast<const PM4CmdDrawIndexAuto*>(header);
        mark_field(regs.num_indices);
        mark_field(regs.draw_initiator);
        regs.num_indices = draw_index->index_count;
        regs.draw_initiator = draw_index->draw_initiator;
        break;
    }
    case PM4ItOpcode::NumInstances:
        regs.num_instances.num_instances =
            reinterpret_cast<const PM4CmdDrawNumInstances*>(header)->num_instances;
        mark_field(regs.num_instances);
        break;
    case PM4ItOpcode::IndexBase: {
        const auto* index_base = reinterpret_cast<const PM4CmdDrawIndexBase*>(header);
        regs.index_base_address.base_addr_lo = index_base->addr_lo;
        regs.index_base_address.base_addr_hi = index_base->addr_hi;
        mark_field(regs.index_base_address);
        break;
    }
    case PM4ItOpcode::IndexBufferSize:
        // INDEX_BUFFER_SIZE writes VGT_DMA_MAX_SIZE: the index buffer capacity indirect draws
        // use, not the index count (upstream #5278 keeps it in index_buffer_num_indices and
        // copies it at each indirect draw; here every register consumer sees it).
        regs.max_index_size =
            reinterpret_cast<const PM4CmdDrawIndexBufferSize*>(header)->num_indices;
        mark_field(regs.max_index_size);
        break;
    case PM4ItOpcode::EventWrite: {
        const auto* event = reinterpret_cast<const PM4CmdEventWrite*>(header);
        if (event->event_type.Value() != EventType::SoVgtStreamoutFlush) {
            return;
        }
        // TODO: handle proper synchronization, for now signal that update is done immediately
        regs.cp_strmout_cntl.offset_update_done = 1;
        mark_field(regs.cp_strmout_cntl);
        break;
    }
    default:
        return;
    }
    checksum = HashRegisterPacket(checksum, reinterpret_cast<const u32*>(header), count + 1);
}

// lbp3: LBP3_DCB_STATS=1 — structure of graphics command buffers (read-only scan, printed every
// 5 s): how many buffers, draws per buffer, state set before the first draw. Input for
// processing command buffers on several threads.
namespace {
struct DcbStats {
    u64 buffers[2]{}, with_draws[2]{}, draws[2]{}, dispatches[2]{}, max_draws[2]{};
    u64 clear_first[2]{}, ctx_before[2]{}, sh_before[2]{}, ibs[2]{}, dwords[2]{};
    u64 hist[2][6]{}; // draws per buffer: 0, 1-9, 10-99, 100-499, 500-1999, 2000+
    std::chrono::steady_clock::time_point window = std::chrono::steady_clock::now();
};
DcbStats g_dcb_stats;
int g_dcb_depth;

bool IsDrawOpcode(PM4ItOpcode op) {
    switch (op) {
    case PM4ItOpcode::DrawIndex2:
    case PM4ItOpcode::DrawIndexOffset2:
    case PM4ItOpcode::DrawIndexAuto:
    case PM4ItOpcode::DrawIndirect:
    case PM4ItOpcode::DrawIndirectMulti:
    case PM4ItOpcode::DrawIndexIndirect:
    case PM4ItOpcode::DrawIndexIndirectMulti:
    case PM4ItOpcode::DrawIndexIndirectCountMulti:
        return true;
    default:
        return false;
    }
}

void ScanDcb(std::span<const u32> dcb, int depth) {
    auto& st = g_dcb_stats;
    const int d = depth > 0 ? 1 : 0;
    u64 draws = 0, dispatches = 0, ctx = 0, sh = 0, ibs = 0;
    bool clear_first = false;
    st.dwords[d] += dcb.size();
    for (size_t at = 0; at < dcb.size();) {
        const auto* header = reinterpret_cast<const PM4Header*>(dcb.data() + at);
        if (header->type == 2) {
            ++at;
            continue;
        }
        if (header->type != 3) {
            break;
        }
        const PM4ItOpcode op = header->type3.opcode;
        if (IsDrawOpcode(op)) {
            ++draws;
        } else if (op == PM4ItOpcode::DispatchDirect || op == PM4ItOpcode::DispatchIndirect) {
            ++dispatches;
        } else if (op == PM4ItOpcode::IndirectBuffer) {
            ++ibs;
        } else if (draws == 0) {
            if (op == PM4ItOpcode::ClearState) {
                clear_first = true;
            } else if (op == PM4ItOpcode::SetContextReg) {
                ctx += header->type3.NumWords() - 1;
            } else if (op == PM4ItOpcode::SetShReg) {
                sh += header->type3.NumWords() - 1;
            }
        }
        at += header->type3.NumWords() + 1;
    }
    ++st.buffers[d];
    st.draws[d] += draws;
    st.dispatches[d] += dispatches;
    st.ibs[d] += ibs;
    st.max_draws[d] = std::max(st.max_draws[d], draws);
    if (draws) {
        ++st.with_draws[d];
        st.clear_first[d] += clear_first;
        st.ctx_before[d] += ctx;
        st.sh_before[d] += sh;
    }
    const int bucket = draws == 0 ? 0 : draws < 10 ? 1 : draws < 100 ? 2 : draws < 500 ? 3
                     : draws < 2000 ? 4 : 5;
    ++st.hist[d][bucket];

    const auto now = std::chrono::steady_clock::now();
    const double secs = std::chrono::duration<double>(now - st.window).count();
    if (depth == 0 && secs >= 5.0) {
        for (int k = 0; k < 2; ++k) {
            const double with = std::max<u64>(st.with_draws[k], 1);
            std::printf("DCB stats %s: %.0f buffers/s (%.0f with draws), %.0f draws/s, %.0f "
                        "dispatches/s, max %llu draws in one buffer, %.0f IBs/s, %.0f kdw/s; "
                        "draw buffers: %.0f%% start with ClearState, %.0f ctx + %.0f sh reg "
                        "writes before first draw; draws/buffer hist 0:%llu 1-9:%llu 10-99:%llu "
                        "100-499:%llu 500-1999:%llu 2000+:%llu\n",
                        k ? "indirect" : "submitted", st.buffers[k] / secs, st.with_draws[k] / secs,
                        st.draws[k] / secs, st.dispatches[k] / secs,
                        static_cast<unsigned long long>(st.max_draws[k]), st.ibs[k] / secs,
                        st.dwords[k] / secs / 1000.0, 100.0 * st.clear_first[k] / with,
                        st.ctx_before[k] / with, st.sh_before[k] / with,
                        static_cast<unsigned long long>(st.hist[k][0]),
                        static_cast<unsigned long long>(st.hist[k][1]),
                        static_cast<unsigned long long>(st.hist[k][2]),
                        static_cast<unsigned long long>(st.hist[k][3]),
                        static_cast<unsigned long long>(st.hist[k][4]),
                        static_cast<unsigned long long>(st.hist[k][5]));
        }
        st = DcbStats{};
    }
}
} // namespace

Liverpool::Task Liverpool::ProcessGraphics(std::span<const u32> dcb, std::span<const u32> ccb,
                                           u64 seq) {
    FIBER_ENTER(dcb_task_name);
    // Top-level buffers enqueued for the draw preparation workers (nested IBs are not).
    Vulkan::DrawPreparation* draw_prep =
        seq != NoSeq && rasterizer ? &rasterizer->GetDrawPreparation() : nullptr;
    if (draw_prep) {
        draw_prep->BeginSubmission(seq, regs, gfx_reg_checksum);
    }
    static const bool dcb_stats = EmulatorSettingsImpl::Flag("LBP3_DCB_STATS", false);
    const int dcb_depth = g_dcb_depth;
    if (dcb_stats) {
        ScanDcb(dcb, dcb_depth);
    }

    cblock.Reset();

    // TODO: potentially, ASCs also can depend on CE and in this case the
    // CE task should be moved into more global scope
    Task ce_task{};

    if (!ccb.empty()) {
        // In case of CCB provided kick off CE asap to have the constant heap ready to use
        ce_task = ProcessCeUpdate(ccb);
        RESUME_GFX(ce_task);
    }

    const auto base_addr = reinterpret_cast<uintptr_t>(dcb.data());
    while (!dcb.empty()) {
        ProcessCommands();

        const auto* header = reinterpret_cast<const PM4Header*>(dcb.data());
        const u32 type = header->type;

        switch (type) {
        default:
        case 0:
            // bbport: a garbage dword read as a packet header (a command buffer the game was
            // already reusing: "Unimplemented PM4 type 0 ... size: 15810") stopped the whole
            // game. The rest of this buffer is dropped instead; the loop ends normally, so the
            // submission's cleanup below still runs. Idea from parsifal295 (PR #57).
            if (static int reported = 0; reported < 16) {
                ++reported;
                LOG_WARNING(Render, "PM4 header {:#010x} (type {}) at +{:#x}: rest of the buffer "
                                    "dropped",
                            header->raw, type, reinterpret_cast<uintptr_t>(dcb.data()) - base_addr);
            }
            dcb = {};
            continue;
        case 2:
            // Type-2 packet are used for padding purposes
            dcb = NextPacket(dcb, 1);
            continue;
        case 3:
            const u32 count = header->type3.NumWords();
            const PM4ItOpcode opcode = header->type3.opcode;
            LbppcCpWatch::last_opcode[0].store(static_cast<u32>(opcode), std::memory_order_relaxed);
            ApplyGraphicsRegisterPacket(regs, header, gfx_reg_checksum, &pipe_dirty);
            // DmaData to 0x3022C does nothing here (skipped below): no need to wait.
            if (rasterizer && !PipelinedOpcode(opcode) &&
                !(opcode == PM4ItOpcode::DmaData &&
                  reinterpret_cast<const PM4DmaData*>(header)->dst_addr_lo == 0x3022C)) {
                rasterizer->DrainDrawPipe(static_cast<u32>(opcode));
                // They may write guest memory: not before fences deferred earlier.
                rasterizer->WaitDeferredSignals();
            }
            switch (opcode) {
            case PM4ItOpcode::Nop: {
                const auto* nop = reinterpret_cast<const PM4CmdNop*>(header);
                if (nop->header.count.Value() == 0) {
                    break;
                }

                switch (nop->data_block[0]) {
                case PM4CmdNop::PayloadType::PatchedFlip: {
                    // There is no evidence that GPU CP drives flip events by parsing
                    // special NOP packets. For convenience lets assume that it does.
                    // lbp3: after the writes before it (the buffer label: WriteData, which
                    // may still be queued on the draw recording thread).
                    if (LbppcDrawPos::Enabled()) {
                        LbppcDrawPos::FlipA();
                    }
                    if (rasterizer) {
                        rasterizer->RunInOrder(&SignalFlip, header, sizeof(u32),
                                               Lbp3Toggle::PipelinedMemoryWrites);
                    } else {
                        Platform::IrqC::Instance()->Signal(Platform::InterruptId::GfxFlip);
                    }
                    break;
                }
                case PM4CmdNop::PayloadType::DebugMarkerPush: {
                    if (lbppc_particle_markers) {
                        const auto marker_sz = nop->header.count.Value() * 2;
                        const std::string_view label{
                            reinterpret_cast<const char*>(&nop->data_block[1]), marker_sz};
                        const bool particle = label.find("article") != std::string_view::npos;
                        lbppc_marker_stack.push_back(particle);
                        lbppc_particle_depth.fetch_add(particle ? 1 : 0, std::memory_order_relaxed);
                        static u64 pushes = 0, matched = 0;
                        ++pushes;
                        matched += particle;
                        if (pushes % 5000 == 1) {
                            std::printf("Particle log: marker pushes %llu, particle %llu, depth %zu, draws %llu "
                                        "direct %llu indirect\n",
                                        (unsigned long long)pushes, (unsigned long long)matched,
                                        lbppc_marker_stack.size(),
                                        (unsigned long long)lbppc_particle_draws[0].load(),
                                        (unsigned long long)lbppc_particle_draws[1].load());
                        }
                    }
                    {
                        const auto marker_sz = nop->header.count.Value() * 2;
                        const std::string_view label{
                            reinterpret_cast<const char*>(&nop->data_block[1]), marker_sz};
                        if (lbppc_final_comp_stack.size() > 1024) {
                            lbppc_final_comp_stack.clear(); // pushes without pops: start over
                        }
                        lbppc_final_comp_stack.push_back(label.starts_with("FinalComp"));
                        if (lbppc_marker_names_on) {
                            if (rasterizer) rasterizer->DrainDrawPipe();
                            if (lbppc_marker_names.size() > 1024) lbppc_marker_names.clear();
                            std::string name{label};
                            name.resize(std::strlen(name.c_str()));
                            lbppc_marker_names.push_back(std::move(name));
                        }
                        // lbppc diagnostics: LBPPC_MARKER_ORDER=<n>: the game's markers (nesting up to 4) of one
                        // frame, from the n-th ClearStuffWhileWaitingForMLAA to the next, in submission order.
                        static const int marker_order_at = [] {
                            const char* env = std::getenv("LBPPC_MARKER_ORDER");
                            return env ? std::atoi(env) : 0;
                        }();
                        if (marker_order_at > 0) {
                            static int clears = 0;
                            if (label.starts_with("ClearStuffWhileWaitingForMLAA")) {
                                ++clears;
                            }
                            if (clears == marker_order_at && lbppc_final_comp_stack.size() <= 4) {
                                std::printf("Marker order: %*s%.*s\n", int(lbppc_final_comp_stack.size() * 2), "",
                                            int(label.size()), label.data());
                            }
                        }
                        // The scene is drawn; the HTILE clear in this scope empties its depth for the frame's end.
                        if (rasterizer && label.starts_with("ClearStuffWhileWaitingForMLAA")) {
                            rasterizer->LbpSceneEnd();
                        }
                    }
                    if (lbppc_pass_markers && *lbppc_pass_markers) {
                        const auto marker_sz = nop->header.count.Value() * 2;
                        const std::string_view label{
                            reinterpret_cast<const char*>(&nop->data_block[1]), marker_sz};
                        const bool match = label.find(lbppc_pass_markers) != std::string_view::npos;
                        lbppc_pass_stack.push_back(match);
                        lbppc_pass_depth.fetch_add(match ? 1 : 0, std::memory_order_relaxed);
                    }
                    if (guest_markers_enabled) {
                        const auto marker_sz = nop->header.count.Value() * 2;
                        const std::string_view label{
                            reinterpret_cast<const char*>(&nop->data_block[1]), marker_sz};
                        rasterizer->ScopeMarkerBegin(label, true);
                    }
                    break;
                }
                case PM4CmdNop::PayloadType::DebugColorMarkerPush: {
                    if (guest_markers_enabled) {
                        const auto marker_sz = nop->header.count.Value() * 2;
                        const std::string_view label{
                            reinterpret_cast<const char*>(&nop->data_block[1]), marker_sz};
                        const u32 color = *reinterpret_cast<const u32*>(
                            reinterpret_cast<const u8*>(&nop->data_block[1]) + marker_sz);
                        rasterizer->ScopedMarkerInsertColor(label, color, true);
                    }
                    break;
                }
                case PM4CmdNop::PayloadType::DebugMarkerPop: {
                    if (lbppc_particle_markers && !lbppc_marker_stack.empty()) {
                        if (lbppc_marker_stack.back()) {
                            lbppc_particle_depth.fetch_sub(1, std::memory_order_relaxed);
                        }
                        lbppc_marker_stack.pop_back();
                    }
                    if (lbppc_marker_names_on && !lbppc_marker_names.empty()) {
                        if (rasterizer) rasterizer->DrainDrawPipe();
                        lbppc_marker_names.pop_back();
                    }
                    if (!lbppc_final_comp_stack.empty()) {
                        const bool final_comp = lbppc_final_comp_stack.back();
                        lbppc_final_comp_stack.pop_back();
                        if (final_comp && rasterizer) {
                            rasterizer->LbpFinalCompEnd();
                        }
                    }
                    if (lbppc_pass_markers && !lbppc_pass_stack.empty()) {
                        if (lbppc_pass_stack.back()) {
                            lbppc_pass_depth.fetch_sub(1, std::memory_order_relaxed);
                        }
                        lbppc_pass_stack.pop_back();
                    }
                    if (guest_markers_enabled) {
                        rasterizer->ScopeMarkerEnd(true);
                    }
                    break;
                }
                default:
                    break;
                }
                break;
            }
            case PM4ItOpcode::ContextControl: {
                break;
            }
            case PM4ItOpcode::ClearState:
            case PM4ItOpcode::SetConfigReg: {
                break; // registers: ApplyGraphicsRegisterPacket
            }
            case PM4ItOpcode::SetContextReg: {
                const auto* set_data = reinterpret_cast<const PM4CmdSetData*>(header);
                const auto reg_addr = Regs::ContextRegWordOffset + set_data->reg_offset;
                const auto* payload = reinterpret_cast<const u32*>(header + 2);

                // In the case of HW, render target memory has alignment as color block operates on
                // tiles. There is no information of actual resource extents stored in CB context
                // regs, so any deduction of it from slices/pitch will lead to a larger surface
                // created. The same applies to the depth targets. Fortunately, the guest always
                // sends a trailing NOP packet right after the context regs setup, so we can use the
                // heuristic below and extract the hint to determine actual resource dims.

                switch (reg_addr) {
                case ContextRegs::CbColor0Base:
                case ContextRegs::CbColor1Base:
                case ContextRegs::CbColor2Base:
                case ContextRegs::CbColor3Base:
                case ContextRegs::CbColor4Base:
                case ContextRegs::CbColor5Base:
                case ContextRegs::CbColor6Base:
                case ContextRegs::CbColor7Base: {
                    const auto col_buf_id = (reg_addr - ContextRegs::CbColor0Base) /
                                            (ContextRegs::CbColor1Base - ContextRegs::CbColor0Base);
                    ASSERT(col_buf_id < NUM_COLOR_BUFFERS);

                    const auto nop_offset = header->type3.count;
                    if (nop_offset == 0x0e || nop_offset == 0x0d || nop_offset == 0x0b) {
                        ASSERT_MSG(payload[nop_offset] == 0xc0001000,
                                   "NOP hint is missing in CB setup sequence");
                        last_cb_extent[col_buf_id].raw = payload[nop_offset + 1];
                    } else {
                        last_cb_extent[col_buf_id].raw = 0;
                    }
                    break;
                }
                case ContextRegs::CbColor0Cmask:
                case ContextRegs::CbColor1Cmask:
                case ContextRegs::CbColor2Cmask:
                case ContextRegs::CbColor3Cmask:
                case ContextRegs::CbColor4Cmask:
                case ContextRegs::CbColor5Cmask:
                case ContextRegs::CbColor6Cmask:
                case ContextRegs::CbColor7Cmask: {
                    const auto col_buf_id =
                        (reg_addr - ContextRegs::CbColor0Cmask) /
                        (ContextRegs::CbColor1Cmask - ContextRegs::CbColor0Cmask);
                    ASSERT(col_buf_id < NUM_COLOR_BUFFERS);

                    const auto nop_offset = header->type3.count;
                    if (nop_offset == 0x04) {
                        ASSERT_MSG(payload[nop_offset] == 0xc0001000,
                                   "NOP hint is missing in CB setup sequence");
                        last_cb_extent[col_buf_id].raw = payload[nop_offset + 1];
                    }
                    break;
                }
                case ContextRegs::DbZInfo: {
                    if (header->type3.count == 8) {
                        ASSERT_MSG(payload[20] == 0xc0001000,
                                   "NOP hint is missing in DB setup sequence");
                        last_db_extent.raw = payload[21];
                    } else {
                        last_db_extent.raw = 0;
                    }
                    break;
                }
                default:
                    break;
                }
                break;
            }
            case PM4ItOpcode::SetShReg: {
                const auto* set_data = reinterpret_cast<const PM4CmdSetData*>(header);
                const auto set_size = (count - 1) * sizeof(u32);

                if (set_data->reg_offset >= 0x200 &&
                    set_data->reg_offset <= (0x200 + sizeof(ComputeProgram) / 4)) {
                    ASSERT(set_size <= sizeof(ComputeProgram));
                    auto* addr = reinterpret_cast<u32*>(&mapped_queues[GfxQueueId].cs_state) +
                                 (set_data->reg_offset - 0x200);
                    std::memcpy(addr, header + 2, set_size);
                } // other SH registers: ApplyGraphicsRegisterPacket
                break;
            }
            case PM4ItOpcode::SetUconfigReg: {
                break; // registers: ApplyGraphicsRegisterPacket
            }
            case PM4ItOpcode::SetPredication: {
                // lbp3: once; God of War III sets it around most draws (~1000 lines a frame).
                static std::once_flag predication_logged;
                std::call_once(predication_logged,
                               [] { LOG_WARNING(Render, "Unimplemented IT_SET_PREDICATION"); });
                break;
            }
            case PM4ItOpcode::IndexType: {
                break; // registers: ApplyGraphicsRegisterPacket
            }
            case PM4ItOpcode::DrawIndex2: {
                if (DebugState.DumpingCurrentReg()) {
                    DebugState.PushRegsDump(base_addr, reinterpret_cast<uintptr_t>(header), regs);
                }
                if (!rasterizer) {
                    break;
                }
                const auto cmd_address = reinterpret_cast<const void*>(header);
                const auto* prepared = draw_prep ? draw_prep->NextDraw() : nullptr;
                rasterizer->ScopeMarker("gfx:{}:DrawIndex2", fmt::make_format_args(cmd_address),
                                        [&] { rasterizer->Draw(true, 0, prepared); });
                break;
            }
            case PM4ItOpcode::DrawIndexOffset2: {
                const auto* draw_index_off =
                    reinterpret_cast<const PM4CmdDrawIndexOffset2*>(header);
                if (DebugState.DumpingCurrentReg()) {
                    DebugState.PushRegsDump(base_addr, reinterpret_cast<uintptr_t>(header), regs);
                }
                if (!rasterizer) {
                    break;
                }
                const auto cmd_address = reinterpret_cast<const void*>(header);
                const auto* prepared = draw_prep ? draw_prep->NextDraw() : nullptr;
                rasterizer->ScopeMarker(
                    "gfx:{}:DrawIndexOffset2", fmt::make_format_args(cmd_address),
                    [&] { rasterizer->Draw(true, draw_index_off->index_offset, prepared); });
                break;
            }
            case PM4ItOpcode::DrawIndexAuto: {
                const auto* draw_index = reinterpret_cast<const PM4CmdDrawIndexAuto*>(header);
                if (DebugState.DumpingCurrentReg()) {
                    DebugState.PushRegsDump(base_addr, reinterpret_cast<uintptr_t>(header), regs);
                }
                if (!rasterizer) {
                    break;
                }
                const auto cmd_address = reinterpret_cast<const void*>(header);
                const auto* prepared = draw_prep ? draw_prep->NextDraw() : nullptr;
                rasterizer->ScopeMarker("gfx:{}:DrawIndexAuto", fmt::make_format_args(cmd_address),
                                        [&] { rasterizer->Draw(false, 0, prepared); });
                break;
            }
            case PM4ItOpcode::DrawIndirect: {
                const auto* draw_indirect = reinterpret_cast<const PM4CmdDrawIndirect*>(header);
                const auto offset = draw_indirect->data_offset;
                const auto stride = sizeof(DrawIndirectArgs);
                if (DebugState.DumpingCurrentReg()) {
                    DebugState.PushRegsDump(base_addr, reinterpret_cast<uintptr_t>(header), regs);
                }
                if (!rasterizer) {
                    break;
                }
                const auto cmd_address = reinterpret_cast<const void*>(header);
                rasterizer->ScopeMarker(
                    "gfx:{}:DrawIndirect", fmt::make_format_args(cmd_address), [&] {
                        rasterizer->DrawIndirect(false, indirect_args_addr, offset, stride, 1, 0,
                                                 draw_indirect->base_vtx_loc,
                                                 draw_indirect->start_inst_loc);
                    });
                break;
            }
            case PM4ItOpcode::DrawIndirectMulti: {
                const auto* draw_indirect =
                    reinterpret_cast<const PM4CmdDrawIndirectMulti*>(header);
                const auto offset = draw_indirect->data_offset;
                if (DebugState.DumpingCurrentReg()) {
                    DebugState.PushRegsDump(base_addr, reinterpret_cast<uintptr_t>(header), regs);
                }
                if (!rasterizer) {
                    break;
                }
                const auto cmd_address = reinterpret_cast<const void*>(header);
                rasterizer->ScopeMarker(
                    "gfx:{}:DrawIndirectMulti", fmt::make_format_args(cmd_address), [&] {
                        rasterizer->DrawIndirect(false, indirect_args_addr, offset,
                                                 draw_indirect->stride, draw_indirect->count, 0,
                                                 draw_indirect->base_vtx_loc,
                                                 draw_indirect->start_inst_loc);
                    });
                break;
            }
            case PM4ItOpcode::DrawIndexIndirect: {
                const auto* draw_index_indirect =
                    reinterpret_cast<const PM4CmdDrawIndexIndirect*>(header);
                const auto offset = draw_index_indirect->data_offset;
                const auto stride = sizeof(DrawIndexedIndirectArgs);
                if (DebugState.DumpingCurrentReg()) {
                    DebugState.PushRegsDump(base_addr, reinterpret_cast<uintptr_t>(header), regs);
                }
                if (!rasterizer) {
                    break;
                }
                const auto cmd_address = reinterpret_cast<const void*>(header);
                rasterizer->ScopeMarker(
                    "gfx:{}:DrawIndexIndirect", fmt::make_format_args(cmd_address), [&] {
                        rasterizer->DrawIndirect(true, indirect_args_addr, offset, stride, 1, 0,
                                                 draw_index_indirect->base_vtx_loc,
                                                 draw_index_indirect->start_inst_loc);
                    });
                break;
            }
            case PM4ItOpcode::DrawIndexIndirectMulti: {
                const auto* draw_index_indirect =
                    reinterpret_cast<const PM4CmdDrawIndexIndirectMulti*>(header);
                const auto offset = draw_index_indirect->data_offset;
                if (DebugState.DumpingCurrentReg()) {
                    DebugState.PushRegsDump(base_addr, reinterpret_cast<uintptr_t>(header), regs);
                }
                if (!rasterizer) {
                    break;
                }
                const auto cmd_address = reinterpret_cast<const void*>(header);
                rasterizer->ScopeMarker(
                    "gfx:{}:DrawIndexIndirectMulti", fmt::make_format_args(cmd_address), [&] {
                        rasterizer->DrawIndirect(
                            true, indirect_args_addr, offset, draw_index_indirect->stride,
                            draw_index_indirect->count, 0, draw_index_indirect->base_vtx_loc,
                            draw_index_indirect->start_inst_loc);
                    });
                break;
            }
            case PM4ItOpcode::DrawIndexIndirectCountMulti: {
                const auto* draw_index_indirect =
                    reinterpret_cast<const PM4CmdDrawIndexIndirectCountMulti*>(header);
                const auto offset = draw_index_indirect->data_offset;
                if (DebugState.DumpingCurrentReg()) {
                    DebugState.PushRegsDump(base_addr, reinterpret_cast<uintptr_t>(header), regs);
                }
                if (!rasterizer) {
                    break;
                }
                const auto cmd_address = reinterpret_cast<const void*>(header);
                rasterizer->ScopeMarker(
                    "gfx:{}:DrawIndexIndirectCountMulti", fmt::make_format_args(cmd_address), [&] {
                        rasterizer->DrawIndirect(
                            true, indirect_args_addr, offset, draw_index_indirect->stride,
                            draw_index_indirect->count,
                            draw_index_indirect->count_indirect_enable.Value()
                                ? draw_index_indirect->count_addr
                                : 0,
                            draw_index_indirect->base_vtx_loc, draw_index_indirect->start_inst_loc);
                    });
                break;
            }
            case PM4ItOpcode::DispatchDirect: {
                const auto* dispatch_direct = reinterpret_cast<const PM4CmdDispatchDirect*>(header);
                auto& cs_program = GetCsRegs();
                cs_program.dim_x = dispatch_direct->dim_x;
                cs_program.dim_y = dispatch_direct->dim_y;
                cs_program.dim_z = dispatch_direct->dim_z;
                cs_program.dispatch_initiator = dispatch_direct->dispatch_initiator;
                if (DebugState.DumpingCurrentReg()) {
                    DebugState.PushRegsDumpCompute(base_addr, reinterpret_cast<uintptr_t>(header),
                                                   cs_program);
                }
                if (!rasterizer || (cs_program.dispatch_initiator & 1) == 0) {
                    break;
                }
                const auto cmd_address = reinterpret_cast<const void*>(header);
                rasterizer->ScopeMarker("gfx:{}:DispatchDirect", fmt::make_format_args(cmd_address),
                                        [&] { rasterizer->DispatchDirect(); });
                break;
            }
            case PM4ItOpcode::DispatchIndirect: {
                const auto* dispatch_indirect =
                    reinterpret_cast<const PM4CmdDispatchIndirect*>(header);
                auto& cs_program = GetCsRegs();
                const auto offset = dispatch_indirect->data_offset;
                const auto size = sizeof(PM4CmdDispatchIndirect::GroupDimensions);
                if (DebugState.DumpingCurrentReg()) {
                    DebugState.PushRegsDumpCompute(base_addr, reinterpret_cast<uintptr_t>(header),
                                                   cs_program);
                }
                if (!rasterizer || (cs_program.dispatch_initiator & 1) == 0) {
                    break;
                }
                const auto cmd_address = reinterpret_cast<const void*>(header);
                rasterizer->ScopeMarker(
                    "gfx:{}:DispatchIndirect", fmt::make_format_args(cmd_address),
                    [&] { rasterizer->DispatchIndirect(indirect_args_addr, offset, size); });
                break;
            }
            case PM4ItOpcode::NumInstances:
            case PM4ItOpcode::IndexBase:
            case PM4ItOpcode::IndexBufferSize: {
                break; // registers: ApplyGraphicsRegisterPacket
            }
            case PM4ItOpcode::SetBase: {
                const auto* set_base = reinterpret_cast<const PM4CmdSetBase*>(header);
                ASSERT(set_base->base_index == PM4CmdSetBase::BaseIndex::DrawIndexIndirPatchTable);
                indirect_args_addr = set_base->Address<u64>();
                break;
            }
            case PM4ItOpcode::EventWrite: {
                const auto* event = reinterpret_cast<const PM4CmdEventWrite*>(header);
                LOG_DEBUG(Render, "Encountered EventWrite: event_type = {}, event_index = {}",
                          magic_enum::enum_name(event->event_type.Value()),
                          magic_enum::enum_name(event->event_index.Value()));
                if (event->event_type.Value() == EventType::SoVgtStreamoutFlush) {
                    // registers: ApplyGraphicsRegisterPacket
                } else if (event->event_index.Value() == EventIndex::ZpassDone) {
                    if (event->event_type.Value() == EventType::PixelPipeStatDump) {
                        static constexpr u64 OcclusionCounterValidMask = 0x8000000000000000ULL;
                        static constexpr u64 OcclusionCounterStep = 0x2FFFFFFULL;
                        const ZpassDump dump{event->Address<u64>(),
                                             pixel_counter | OcclusionCounterValidMask,
                                             static_cast<u32>(num_counter_pairs)};
                        auto& knobs = Knobs();
                        if (knobs.zpass_log.load(std::memory_order_relaxed) > 0) {
                            knobs.zpass_log.fetch_sub(1);
                            std::printf("Zpass: dump at %#llx value %#llx (%u pairs)\n",
                                        static_cast<unsigned long long>(dump.address),
                                        static_cast<unsigned long long>(dump.value), dump.pairs);
                        }
                        pixel_counter += knobs.zpass_step.load(std::memory_order_relaxed);
                        if (rasterizer && !BbToggle::Disabled(BbToggle::ZpassInOrder)) {
                            if (rasterizer->RunInOrder(&RunZpassDump, &dump, sizeof(dump),
                                                       BbToggle::PipelinedMemoryWrites)) {
                                rasterizer->NotePendingGpuWrite(dump.address,
                                                                dump.pairs * 2 * sizeof(u64));
                            }
                        } else {
                            u64* results = event->Address<u64*>();
                            for (u32 i = 0; i < dump.pairs; ++i, results += 2) {
                                *results = dump.value;
                            }
                        }
                        (void)OcclusionCounterStep; // the step is the knob's (default the same)
                    }
                }
                break;
            }
            case PM4ItOpcode::EventWriteEos: {
                const auto* event_eos = reinterpret_cast<const PM4CmdEventWriteEos*>(header);
                if (rasterizer &&
                    rasterizer->RunInOrder(&RunEventWriteEos, event_eos, sizeof(*event_eos))) {
                    NotePendingFences(*event_eos);
                }
                break;
            }
            case PM4ItOpcode::EventWriteEop: {
                const auto* event_eop = reinterpret_cast<const PM4CmdEventWriteEop*>(header);
                if (rasterizer) {
                    if (rasterizer->RunInOrder(&RunEventWriteEop, event_eop, sizeof(*event_eop))) {
                        NotePendingFences(*event_eop);
                    }
                } else {
                    SignalEop(*event_eop);
                }
                break;
            }
            case PM4ItOpcode::DmaData: {
                const auto* dma_data = reinterpret_cast<const PM4DmaData*>(header);
                if (dma_data->dst_addr_lo == 0x3022C || !rasterizer) {
                    break;
                }
                if (rasterizer->RunInOrder(&RunDmaData, dma_data, sizeof(PM4DmaData),
                                           Lbp3Toggle::PipelinedMemoryWrites) &&
                    (dma_data->dst_sel == DmaDataDst::Memory ||
                     dma_data->dst_sel == DmaDataDst::MemoryUsingL2)) {
                    rasterizer->NotePendingGpuWrite(dma_data->DstAddress<VAddr>(),
                                                    dma_data->NumBytes());
                }
                break;
            }
            case PM4ItOpcode::WriteData: {
                const auto* write_data = reinterpret_cast<const PM4CmdWriteData*>(header);
                ASSERT(write_data->dst_sel.Value() == 2 || write_data->dst_sel.Value() == 5);
                ASSERT(!write_data->wr_one_addr.Value());
                if (rasterizer) {
                    // In order with the draws (on the draw recording thread when in use).
                    Lbp3WriteLog::NoteIntent(write_data->Address<u64>(), write_data->data,
                                           (count - 2) * sizeof(u32),
                                           Lbp3WriteLog::WriteDataIntent);
                    if (rasterizer->RunInOrder(&RunWriteData, header, (count + 1) * sizeof(u32),
                                               Lbp3Toggle::PipelinedMemoryWrites)) {
                        NotePendingWrite(*write_data, (count - 2) * sizeof(u32));
                        rasterizer->NotePendingGpuWrite(write_data->Address<VAddr>(),
                                                        (count - 2) * sizeof(u32));
                    }
                } else {
                    std::memcpy(write_data->Address<u64*>(), write_data->data, (count - 2) * 4);
                }
                break;
            }
            case PM4ItOpcode::CopyData: {
                const auto* copy_data = reinterpret_cast<const PM4CmdCopyData*>(header);
                LOG_WARNING(Render,
                            "unhandled IT_COPY_DATA src_sel = {}, dst_sel = {}, "
                            "count_sel = {}, wr_confirm = {}, engine_sel = {}",
                            u32(copy_data->src_sel.Value()), u32(copy_data->dst_sel.Value()),
                            copy_data->count_sel.Value(), copy_data->wr_confirm.Value(),
                            u32(copy_data->engine_sel.Value()));
                break;
            }
            case PM4ItOpcode::MemSemaphore: {
                const auto* mem_semaphore = reinterpret_cast<const PM4CmdMemSemaphore*>(header);
                if (mem_semaphore->IsSignaling()) {
                    mem_semaphore->Signal();
                } else {
                    LbppcCpWatch::Scope watch{GfxQueueId};
                    while (!mem_semaphore->Signaled()) {
                        watch.Start(LbppcCpWatch::Kind::MemSemaphore, 1,
                                    reinterpret_cast<u64>(header), 0, 0, 0);
                        YIELD_GFX();
                    }
                    mem_semaphore->Decrement();
                }
                break;
            }
            case PM4ItOpcode::AcquireMem: {
                // const auto* acquire_mem = reinterpret_cast<PM4CmdAcquireMem*>(header);
                break;
            }
            case PM4ItOpcode::Rewind: {
                if (!rasterizer) {
                    break;
                }
                const PM4CmdRewind* rewind = reinterpret_cast<const PM4CmdRewind*>(header);
                LbppcCpWatch::Scope watch{GfxQueueId};
                while (!rewind->Valid()) {
                    watch.Start(LbppcCpWatch::Kind::Rewind, 1, reinterpret_cast<u64>(rewind), 0, 0,
                                0);
                    YIELD_GFX();
                }
                break;
            }
            case PM4ItOpcode::WaitRegMem: {
                const auto* wait_reg_mem = reinterpret_cast<const PM4CmdWaitRegMem*>(header);
                // ASSERT(wait_reg_mem->engine.Value() == PM4CmdWaitRegMem::Engine::Me);
                // Optimization: VO label waits are special because the emulator
                // will write to the label when presentation is finished. So if
                // there are no other submits to yield to we can sleep the thread
                // instead and allow other tasks to run.
                const u64* wait_addr = wait_reg_mem->Address<u64*>();
                // lbppc (freeze): LBPPC_VO_WAIT_POLL=1 (default off): a VideoOut label wait yields like every
                // other wait instead of sleeping. Asleep, the thread runs no command (a guest thread's write
                // fault, a sceVideoOutSubmitFlip flip: if that flip is the one whose FlipDone clears the label,
                // the wait cannot end) and no compute submission that arrives meanwhile.
                static const bool vo_poll = [] {
                    const char* env = std::getenv("LBPPC_VO_WAIT_POLL");
                    return env && env[0] == '1';
                }();
                if (!vo_poll && vo_port->IsVoLabel(wait_addr) &&
                    num_submits == mapped_queues[GfxQueueId].submits.size()) {
                    if (rasterizer) {
                        rasterizer->DrainDrawPipe(static_cast<u32>(opcode));
                    }
                    // lbppc: the watchdog names this sleep (LbppcCpWatch); nothing is noted when met.
                    LbppcCpWatch::Scope watch{GfxQueueId};
                    if (!wait_reg_mem->Test(regs.reg_array)) {
                        watch.Start(LbppcCpWatch::Kind::VoLabel, 1,
                                    wait_reg_mem->Address<u64>(), wait_reg_mem->ref,
                                    wait_reg_mem->mask, u32(wait_reg_mem->function.Value()));
                    }
                    vo_port->WaitVoLabel([&] { return wait_reg_mem->Test(regs.reg_array); });
                    break;
                }
                // lbp3: a fence handed to the draw recording thread counts as written: that
                // thread runs everything in stream order.
                if (u32 value; wait_reg_mem->mem_space.Value() ==
                                   PM4CmdWaitRegMem::MemSpace::Memory &&
                               !Lbp3Toggle::Disabled(Lbp3Toggle::PendingFenceWaits) &&
                               PendingFenceValue(wait_reg_mem->Address<VAddr>(), value) &&
                               wait_reg_mem->TestValue(value)) {
                    break;
                }
                // Else the value may come from a fence that thread has yet to write: let it
                // catch up before yielding to other queues.
                LbppcCpWatch::Scope watch{GfxQueueId};
                while (!wait_reg_mem->Test(regs.reg_array)) {
                    watch.Start(LbppcCpWatch::Kind::WaitRegMem, u32(wait_reg_mem->mem_space.Value()),
                                wait_reg_mem->mem_space.Value() ==
                                        PM4CmdWaitRegMem::MemSpace::Memory
                                    ? wait_reg_mem->Address<u64>()
                                    : u64(wait_reg_mem->Reg()),
                                wait_reg_mem->ref, wait_reg_mem->mask,
                                u32(wait_reg_mem->function.Value()));
                    if (rasterizer && !rasterizer->DrawPipeIdle()) {
                        rasterizer->DrainDrawPipe(static_cast<u32>(opcode));
                        continue;
                    }
                    YIELD_GFX();
                }
                break;
            }
            case PM4ItOpcode::IndirectBuffer: {
                const auto* indirect_buffer = reinterpret_cast<const PM4CmdIndirectBuffer*>(header);
                auto task = ProcessGraphics(
                    {indirect_buffer->Address<const u32>(), indirect_buffer->ib_size}, {});
                // Tasks start suspended: the nested body (and its scan) runs on this resume.
                g_dcb_depth = dcb_depth + 1;
                RESUME_GFX(task);
                g_dcb_depth = dcb_depth;

                while (!task.handle.done()) {
                    YIELD_GFX();
                    RESUME_GFX(task);
                }
                task.handle.destroy();
                break;
            }
            case PM4ItOpcode::IncrementDeCounter: {
                ++cblock.de_count;
                break;
            }
            case PM4ItOpcode::WaitOnCeCounter: {
                while (cblock.ce_count <= cblock.de_count && !ce_task.handle.done()) {
                    RESUME_GFX(ce_task);
                }
                break;
            }
            case PM4ItOpcode::PfpSyncMe: {
                break;
            }
            case PM4ItOpcode::StrmoutBufferUpdate: {
                const auto* strmout = reinterpret_cast<const PM4CmdStrmoutBufferUpdate*>(header);
                LOG_WARNING(Render_Vulkan,
                            "Unimplemented IT_STRMOUT_BUFFER_UPDATE, update_memory = {}, "
                            "source_select = {}, buffer_select = {}",
                            strmout->update_memory.Value(),
                            magic_enum::enum_name(strmout->source_select.Value()),
                            strmout->buffer_select.Value());
                break;
            }
            case PM4ItOpcode::GetLodStats: {
                LOG_WARNING(Render_Vulkan, "Unimplemented IT_GET_LOD_STATS");
                break;
            }
            case PM4ItOpcode::CondExec: {
                const auto* cond_exec = reinterpret_cast<const PM4CmdCondExec*>(header);
                if (cond_exec->command.Value() != 0) {
                    LOG_WARNING(Render, "IT_COND_EXEC used a reserved command");
                }
                const auto skip = *cond_exec->Address() == false;
                if (skip) {
                    dcb = NextPacket(dcb,
                                     header->type3.NumWords() + 1 + cond_exec->exec_count.Value());
                    continue;
                }
                break;
            }
            default:
                UNREACHABLE_MSG("Unknown PM4 type 3 opcode {:#x} with count {}",
                                static_cast<u32>(opcode), count);
            }
            dcb = NextPacket(dcb, header->type3.NumWords() + 1);
            break;
        }
    }

    if (ce_task.handle) {
        while (!ce_task.handle.done()) {
            RESUME_GFX(ce_task);
        }
        ce_task.handle.destroy();
    }

    if (rasterizer && seq != NoSeq) {
        rasterizer->RetireSubmission(); // prepared draws live until the recording thread is past
    }
    if (draw_prep) {
        draw_prep->EndSubmission();
    }
    if (seq != NoSeq && BbStats::enabled) {
        BbStats::submissions.fetch_add(1, std::memory_order_relaxed);
#ifndef _WIN32 // bbport: per-thread rusage (Windows: CPU times only)
        if (rusage usage{}; getrusage(RUSAGE_THREAD, &usage) == 0) {
            Lbp3Stats::gpu_user_us.store(u64(usage.ru_utime.tv_sec) * 1000000 + usage.ru_utime.tv_usec,
                                       std::memory_order_relaxed);
            Lbp3Stats::gpu_sys_us.store(u64(usage.ru_stime.tv_sec) * 1000000 + usage.ru_stime.tv_usec,
                                      std::memory_order_relaxed);
            Lbp3Stats::gpu_invol_switches.store(usage.ru_nivcsw, std::memory_order_relaxed);
            Lbp3Stats::gpu_vol_switches.store(usage.ru_nvcsw, std::memory_order_relaxed);
            Lbp3Stats::gpu_minor_faults.store(usage.ru_minflt, std::memory_order_relaxed);
        }
#else
        u64 user_us, kernel_us;
        Common::GetCurrentThreadCpuTimes(&user_us, &kernel_us);
        BbStats::gpu_user_us.store(user_us, std::memory_order_relaxed);
        BbStats::gpu_sys_us.store(kernel_us, std::memory_order_relaxed);
#endif
    }

    FIBER_EXIT;
}

template <bool is_indirect>
Liverpool::Task Liverpool::ProcessCompute(std::span<const u32> acb, u32 vqid) {
    FIBER_ENTER(acb_task_name[vqid]);
    auto& queue = asc_queues[{vqid}];

    struct IndirectPatch {
        const PM4Header* header;
        VAddr indirect_addr;
    };
    boost::container::small_vector<IndirectPatch, 4> indirect_patches;

    auto base_addr = reinterpret_cast<VAddr>(acb.data());
    size_t acb_size = acb.size_bytes();
    while (!acb.empty()) {
        ProcessCommands();
        // lbp3 (F35): the drain before each compute packet moved below, after the opcode is
        // known; packets that only set registers or hand a dispatch to the draw pipe skip it.
        const bool drain_all = rasterizer && ComputeDrainAll();
        if (drain_all) {
            rasterizer->DrainDrawPipe(Vulkan::DrawPipe::ReasonCompute); // lbp3: compute work uses the caches
        }

        auto* header = reinterpret_cast<const PM4Header*>(acb.data());
        u32 next_dw_off = header->type3.NumWords() + 1;

        // If we have a buffered packet, use it.
        if (queue.tmp_dwords > 0) [[unlikely]] {
            header = reinterpret_cast<const PM4Header*>(queue.tmp_packet.data());
            next_dw_off = header->type3.NumWords() + 1 - queue.tmp_dwords;
            std::memcpy(queue.tmp_packet.data() + queue.tmp_dwords, acb.data(),
                        next_dw_off * sizeof(u32));
            queue.tmp_dwords = 0;
        }

        // If the packet is split across ring boundary, buffer until next submission
        if (next_dw_off > acb.size()) [[unlikely]] {
            std::memcpy(queue.tmp_packet.data(), acb.data(), acb.size_bytes());
            queue.tmp_dwords = acb.size();
            if constexpr (!is_indirect) {
                *queue.read_addr += acb.size();
                *queue.read_addr %= queue.ring_size_dw;
            }
            break;
        }

        if (header->type == 2) {
            // Type-2 packet are used for padding purposes
            next_dw_off = 1;
            acb = NextPacket(acb, next_dw_off);
            if constexpr (!is_indirect) {
                *queue.read_addr += next_dw_off;
                *queue.read_addr %= queue.ring_size_dw;
            }
            continue;
        }

        if (header->type != 3) {
            // No other types of packets were spotted so far
            UNREACHABLE_MSG("Invalid PM4 type {}", header->type.Value());
        }

        const PM4ItOpcode opcode = header->type3.opcode;
        LbppcCpWatch::last_opcode[1].store(static_cast<u32>(opcode), std::memory_order_relaxed);
        // lbppc diagnostics (#43): LBPPC_DISPATCH_LOG: the compute queue's packets (opcode numbers), the first 300
        // and then a count by opcode every 20,000.
        {
            static const bool dispatch_log = std::getenv("LBPPC_DISPATCH_LOG") != nullptr;
            if (dispatch_log) {
                static std::atomic<u64> packets{0};
                static std::array<std::atomic<u32>, 256> by_op{};
                const u64 n = packets.fetch_add(1, std::memory_order_relaxed);
                by_op[u32(opcode) & 255].fetch_add(1, std::memory_order_relaxed);
                if (n < 300) {
                    std::printf("Dispatch log: queue %u packet %llu op %#x words %u indirect %d\n", vqid,
                                (unsigned long long)n, u32(opcode), header->type3.NumWords(),
                                int(is_indirect));
                } else if (n % 20000 == 0) {
                    std::string line = "Dispatch log: queue packets by op:";
                    for (u32 op = 0; op < 256; ++op) {
                        if (const u32 c = by_op[op].load()) {
                            line += fmt::format(" {:#x}={}", op, c);
                        }
                    }
                    std::puts(line.c_str());
                }
            }
        }
        if (rasterizer && !drain_all && !PipelinedComputeOpcode(opcode)) {
            rasterizer->DrainDrawPipe(static_cast<u32>(opcode)); // lbp3: compute work uses the caches (reason: the compute opcode)
        }

        const auto* it_body = reinterpret_cast<const u32*>(header) + 1;
        switch (opcode) {
        case PM4ItOpcode::Nop: {
            const auto* nop = reinterpret_cast<const PM4CmdNop*>(header);
            // lbppc diagnostics (#43): a long NOP in a compute IB: what the same words hold 2 IBs later.
            static const bool dispatch_log = std::getenv("LBPPC_DISPATCH_LOG") != nullptr;
            if (dispatch_log && is_indirect && header->type3.NumWords() > 100) {
                static std::array<std::pair<const u32*, u32>, 4> seen{};
                static u32 count = 0, told = 0;
                const auto [old, words] = seen[count % 4];
                if (old && (count < 12 || count % 300 == 0) && told < 60) {
                    ++told;
                    std::string line = fmt::format("Dispatch log: NOP area 3 IBs later ({} words):", words);
                    u32 at = 0;
                    for (int i = 0; i < 24 && at < words; ++i) {
                        const auto* h = reinterpret_cast<const PM4Header*>(old + at);
                        if (h->type == 2) {
                            line += " t2";
                            at += 1;
                            continue;
                        }
                        line += fmt::format(" {:#x}/{}", u32(h->type3.opcode.Value()), h->type3.NumWords());
                        at += h->type3.NumWords() + 1;
                    }
                    std::puts(line.c_str());
                }
                seen[count % 4] = {reinterpret_cast<const u32*>(header), header->type3.NumWords() + 1};
                ++count;
            }
            break;
        }
        case PM4ItOpcode::IndirectBuffer: {
            const auto* indirect_buffer = reinterpret_cast<const PM4CmdIndirectBuffer*>(header);
            auto task = ProcessCompute<true>(
                {indirect_buffer->Address<const u32>(), indirect_buffer->ib_size}, vqid);
            RESUME_ASC(task, vqid);

            while (!task.handle.done()) {
                YIELD_ASC(vqid);
                RESUME_ASC(task, vqid);
            }
            task.handle.destroy();
            break;
        }
        case PM4ItOpcode::DmaData: {
            const auto* dma_data = reinterpret_cast<const PM4DmaData*>(header);
            if (dma_data->dst_addr_lo == 0x3022C || !rasterizer) {
                break;
            }
            ASSERT(dma_data->command.das == 0);
            if (dma_data->src_sel == DmaDataSrc::Data && dma_data->dst_sel == DmaDataDst::Gds) {
                rasterizer->FillBuffer(dma_data->dst_addr_lo, dma_data->NumBytes(), dma_data->data,
                                       true);
            } else if ((dma_data->src_sel == DmaDataSrc::Memory ||
                        dma_data->src_sel == DmaDataSrc::MemoryUsingL2) &&
                       dma_data->dst_sel == DmaDataDst::Gds) {
                rasterizer->CopyBuffer(dma_data->dst_addr_lo, dma_data->SrcAddress<VAddr>(),
                                       dma_data->NumBytes(), true, false);
            } else if (dma_data->src_sel == DmaDataSrc::Data &&
                       (dma_data->dst_sel == DmaDataDst::Memory ||
                        dma_data->dst_sel == DmaDataDst::MemoryUsingL2)) {
                rasterizer->FillBuffer(dma_data->DstAddress<VAddr>(), dma_data->NumBytes(),
                                       dma_data->data, false);
            } else if (dma_data->src_sel == DmaDataSrc::Gds &&
                       (dma_data->dst_sel == DmaDataDst::Memory ||
                        dma_data->dst_sel == DmaDataDst::MemoryUsingL2)) {
                rasterizer->CopyBuffer(dma_data->DstAddress<VAddr>(), dma_data->src_addr_lo,
                                       dma_data->NumBytes(), false, true);
            } else if ((dma_data->src_sel == DmaDataSrc::Memory ||
                        dma_data->src_sel == DmaDataSrc::MemoryUsingL2) &&
                       (dma_data->dst_sel == DmaDataDst::Memory ||
                        dma_data->dst_sel == DmaDataDst::MemoryUsingL2)) {
                const u32 num_bytes = dma_data->NumBytes();
                const VAddr src_addr = dma_data->SrcAddress<VAddr>();
                const VAddr dst_addr = dma_data->DstAddress<VAddr>();
                const PM4Header* header =
                    reinterpret_cast<const PM4Header*>(dst_addr - sizeof(PM4Header));
                if (dst_addr >= base_addr && dst_addr < base_addr + acb_size &&
                    num_bytes == sizeof(PM4CmdDispatchIndirect::GroupDimensions) &&
                    header->type == 3 && header->type3.opcode == PM4ItOpcode::DispatchDirect) {
                    indirect_patches.emplace_back(header, src_addr);
                } else {
                    rasterizer->CopyBuffer(dst_addr, src_addr, num_bytes, false, false);
                }
            } else {
                UNREACHABLE_MSG("WriteData src_sel = {}, dst_sel = {}", u32(dma_data->src_sel),
                                u32(dma_data->dst_sel));
            }
            break;
        }
        case PM4ItOpcode::AcquireMem: {
            break;
        }
        case PM4ItOpcode::Rewind: {
            if (!rasterizer) {
                break;
            }
            const PM4CmdRewind* rewind = reinterpret_cast<const PM4CmdRewind*>(header);
            LbppcCpWatch::Scope watch{vqid + 1};
            while (!rewind->Valid()) {
                watch.Start(LbppcCpWatch::Kind::Rewind, 1, reinterpret_cast<u64>(rewind), 0, 0, 0);
                YIELD_ASC(vqid);
            }
            break;
        }
        case PM4ItOpcode::SetShReg: {
            const auto* set_data = reinterpret_cast<const PM4CmdSetData*>(header);
            const auto set_size = (header->type3.NumWords() - 1) * sizeof(u32);

            if (set_data->reg_offset >= 0x200 &&
                set_data->reg_offset <= (0x200 + sizeof(ComputeProgram) / 4)) {
                ASSERT(set_size <= sizeof(ComputeProgram));
                auto* addr = reinterpret_cast<u32*>(&mapped_queues[vqid + 1].cs_state) +
                             (set_data->reg_offset - 0x200);
                std::memcpy(addr, header + 2, set_size);
            } else {
                std::memcpy(&regs.reg_array[Regs::ShRegWordOffset + set_data->reg_offset],
                            header + 2, set_size);
                // lbp3: interleaves with the graphics stream at an unpredictable point, so
                // draw-preparation workers cannot reproduce it: make their checksums differ.
                gfx_reg_checksum = HashRegisterPacket(gfx_reg_checksum ^ 0xA5C0A5C0A5C0ull,
                                                      reinterpret_cast<const u32*>(header),
                                                      header->type3.NumWords() + 1);
            }
            break;
        }
        case PM4ItOpcode::SetQueueReg: {
            const auto* set_data = reinterpret_cast<const PM4CmdSetQueueReg*>(header);
            LOG_WARNING(Render, "Encountered compute SetQueueReg: vqid = {}, reg_offset = {:#x}",
                        set_data->vqid.Value(), set_data->reg_offset.Value());
            break;
        }
        case PM4ItOpcode::DispatchDirect: {
            const auto* dispatch_direct = reinterpret_cast<const PM4CmdDispatchDirect*>(header);
            if (auto it = std::ranges::find(indirect_patches, header, &IndirectPatch::header);
                it != indirect_patches.end()) {
                const auto size = sizeof(PM4CmdDispatchIndirect::GroupDimensions);
                rasterizer->DispatchIndirect(it->indirect_addr, 0, size);
                break;
            }
            auto& cs_program = GetCsRegs();
            cs_program.dim_x = dispatch_direct->dim_x;
            cs_program.dim_y = dispatch_direct->dim_y;
            cs_program.dim_z = dispatch_direct->dim_z;
            cs_program.dispatch_initiator = dispatch_direct->dispatch_initiator;
            if (DebugState.DumpingCurrentReg()) {
                DebugState.PushRegsDumpCompute(base_addr, reinterpret_cast<uintptr_t>(header),
                                               cs_program);
            }
            // lbppc diagnostics (#43): LBPPC_DISPATCH_LOG counts the compute queue's dispatches.
            static const bool dispatch_log = std::getenv("LBPPC_DISPATCH_LOG") != nullptr;
            if (dispatch_log) {
                static std::atomic<u64> seen{0}, skipped{0};
                const u64 n = seen.fetch_add(1, std::memory_order_relaxed);
                if (!rasterizer || (cs_program.dispatch_initiator & 1) == 0) {
                    skipped.fetch_add(1, std::memory_order_relaxed);
                }
                if (n < 4 || n % 1000 == 0) {
                    std::printf("Dispatch log: queue %u dispatch #%llu (%llu not started)\n", vqid,
                                (unsigned long long)n, (unsigned long long)skipped.load());
                }
            }
            if (!rasterizer || (cs_program.dispatch_initiator & 1) == 0) {
                break;
            }
            const auto cmd_address = reinterpret_cast<const void*>(header);
            rasterizer->ScopeMarker("asc[{}]:{}:DispatchDirect",
                                    fmt::make_format_args(vqid, cmd_address),
                                    [&] { rasterizer->DispatchDirect(); });
            break;
        }
        case PM4ItOpcode::DispatchIndirect: {
            const auto* dispatch_indirect =
                reinterpret_cast<const PM4CmdDispatchIndirectMec*>(header);
            auto& cs_program = GetCsRegs();
            const auto ib_address = dispatch_indirect->Address<VAddr>();
            const auto size = sizeof(PM4CmdDispatchIndirect::GroupDimensions);
            if (DebugState.DumpingCurrentReg()) {
                DebugState.PushRegsDumpCompute(base_addr, reinterpret_cast<uintptr_t>(header),
                                               cs_program);
            }
            if (!rasterizer || (cs_program.dispatch_initiator & 1) == 0) {
                break;
            }
            const auto cmd_address = reinterpret_cast<const void*>(header);
            rasterizer->ScopeMarker("asc[{}]:{}:DispatchIndirect",
                                    fmt::make_format_args(vqid, cmd_address),
                                    [&] { rasterizer->DispatchIndirect(ib_address, 0, size); });
            break;
        }
        case PM4ItOpcode::WriteData: {
            // lbp3: copies deferred to the recording thread precede writes the guest sees, and
            // so do graphics fences deferred to it (the pipe was drained before this packet).
            if (rasterizer) {
                rasterizer->WaitHostCopies();
                rasterizer->WaitDeferredSignals();
            }
            const auto* write_data = reinterpret_cast<const PM4CmdWriteData*>(header);
            ASSERT(write_data->dst_sel.Value() == 2 || write_data->dst_sel.Value() == 5);
            const u32 data_size = (header->type3.count.Value() - 2) * 4;
            if (!write_data->wr_one_addr.Value()) {
                if (rasterizer) {
                    rasterizer->OnFence();
                }
                std::memcpy(write_data->Address<void*>(), write_data->data, data_size);
            } else {
                UNREACHABLE();
            }
            break;
        }
        case PM4ItOpcode::MemSemaphore: {
            const auto* mem_semaphore = reinterpret_cast<const PM4CmdMemSemaphore*>(header);
            if (mem_semaphore->IsSignaling()) {
                mem_semaphore->Signal();
            } else {
                LbppcCpWatch::Scope watch{vqid + 1};
                while (!mem_semaphore->Signaled()) {
                    watch.Start(LbppcCpWatch::Kind::MemSemaphore, 1, reinterpret_cast<u64>(header), 0,
                                0, 0);
                    YIELD_ASC(vqid);
                }
                mem_semaphore->Decrement();
            }
            break;
        }
        case PM4ItOpcode::WaitRegMem: {
            const auto* wait_reg_mem = reinterpret_cast<const PM4CmdWaitRegMem*>(header);
            ASSERT(wait_reg_mem->engine.Value() == PM4CmdWaitRegMem::Engine::Me);
            {
                static const bool dispatch_log = std::getenv("LBPPC_DISPATCH_LOG") != nullptr;
                static std::atomic<u32> told{0};
                if (dispatch_log && !wait_reg_mem->Test(regs.reg_array) && told.fetch_add(1) < 40) {
                    const bool memory_space =
                        wait_reg_mem->mem_space.Value() == PM4CmdWaitRegMem::MemSpace::Memory;
                    std::printf("Dispatch log: queue %u waits: mem %d addr %#llx value %#x ref %#x mask %#x "
                                "function %u\n",
                                vqid, int(memory_space),
                                memory_space ? (unsigned long long)wait_reg_mem->Address<uintptr_t>() : 0ull,
                                memory_space ? *wait_reg_mem->Address<const u32*>() : 0u, wait_reg_mem->ref,
                                wait_reg_mem->mask, u32(wait_reg_mem->function.Value()));
                }
            }
            // lbp3 (F35): as the graphics WaitRegMem. A fence handed to the draw recording
            // thread counts as written (that thread runs everything in stream order); else
            // the value may come from such a fence: let it catch up before yielding.
            if (u32 value; rasterizer && !drain_all &&
                           wait_reg_mem->mem_space.Value() == PM4CmdWaitRegMem::MemSpace::Memory &&
                           !Lbp3Toggle::Disabled(Lbp3Toggle::PendingFenceWaits) &&
                           PendingFenceValue(wait_reg_mem->Address<VAddr>(), value) &&
                           wait_reg_mem->TestValue(value)) {
                break;
            }
            // Unmet: yield to the other queues (upstream behaviour) while the recording thread
            // runs on by itself; the graphics stream keeps feeding it instead of stage A
            // blocking in a drain. Only a wait that lasts (> 1 ms) drains, in case the value
            // depends on work only a drained pipe finishes.
            const auto wait_start = std::chrono::steady_clock::now();
            LbppcCpWatch::Scope watch{vqid + 1};
            while (!wait_reg_mem->Test(regs.reg_array)) {
                watch.Start(LbppcCpWatch::Kind::WaitRegMem, u32(wait_reg_mem->mem_space.Value()),
                            wait_reg_mem->mem_space.Value() == PM4CmdWaitRegMem::MemSpace::Memory
                                ? wait_reg_mem->Address<u64>()
                                : u64(wait_reg_mem->Reg()),
                            wait_reg_mem->ref, wait_reg_mem->mask,
                            u32(wait_reg_mem->function.Value()));
                if (rasterizer && !rasterizer->DrawPipeIdle() &&
                    (drain_all || std::chrono::steady_clock::now() - wait_start >
                                      std::chrono::milliseconds(1))) {
                    rasterizer->DrainDrawPipe(static_cast<u32>(opcode));
                    continue;
                }
                YIELD_ASC(vqid);
            }
            break;
        }
        case PM4ItOpcode::ReleaseMem: {
            const auto* release_mem = reinterpret_cast<const PM4CmdReleaseMem*>(header);
            // lbp3 (F35): in order on the recording thread, without draining the draw pipe
            // (RunInOrder runs it here after a drain when the pipe is off or toggled off).
            if (rasterizer && !drain_all && !Lbp3Toggle::Disabled(Lbp3Toggle::PipelinedCompute) &&
                release_mem->data_sel != DataSelect::GdsMemStore) {
                const ReleaseMemTask task{*release_mem, queue.pipe_id};
                if (rasterizer->RunInOrder(&RunReleaseMem, &task, sizeof(task),
                                           Lbp3Toggle::PipelinedCompute)) {
                    NotePendingFences(*release_mem);
                }
                compute_release_unflushed = true;
                break;
            }
            if (rasterizer && !drain_all) {
                rasterizer->DrainDrawPipe(Vulkan::DrawPipe::ReasonCompute);
            }
            // lbppc (LBPPC_ASYNC_DOWNLOADS=1, lbppc_async_downloads.h): the label is written after the
            // copies, the earlier labels and the download bytes still queued, without the GPU thread
            // waiting for the GPU (measured: this wait took over the one the downloads left).
            if (rasterizer && LbppcAsyncDownloads::Enabled() &&
                release_mem->data_sel != DataSelect::GdsMemStore &&
                !Lbp3Toggle::Disabled(Lbp3Toggle::RecorderFences)) {
                rasterizer->OnFence();
                const ReleaseMemTask task{*release_mem, queue.pipe_id};
                rasterizer->SignalAfterHostCopies([task] { SignalReleaseMem(task); });
                compute_release_unflushed = true;
                break;
            }
            // lbp3: copies deferred to the recording thread precede writes the guest sees, and
            // so do graphics fences deferred to it (the pipe was drained before this packet).
            if (rasterizer) {
                rasterizer->WaitHostCopies();
                rasterizer->WaitDeferredSignals();
            }
            if (rasterizer) {
                rasterizer->OnFence();
            }
            // lbp3 (after dmitzsaz/shadps4-lbp3 12a2932): labels are written like EOP fences
            // (TryWriteBacking: the page may be write-protected by the caches).
            release_mem->SignalFence(
                [](void* address, u64 data, u32 num_bytes) {
                    Lbp3WriteLog::Note(reinterpret_cast<u64>(address), &data, num_bytes,
                                       Lbp3WriteLog::Fence);
                    if (!Core::Memory::Instance()->TryWriteBacking(address, &data, num_bytes)) {
                        std::memcpy(address, &data, num_bytes);
                    }
                },
                [pipe_id = queue.pipe_id] {
                    Platform::IrqC::Instance()->Signal(static_cast<Platform::InterruptId>(pipe_id));
                },
                [this](VAddr dst, u16 gds_index, u16 num_dwords) {
                    rasterizer->CopyBuffer(dst, gds_index, num_dwords * sizeof(u32), false, true);
                });
            if (rasterizer) {
                // The compute work before a guest-visible release must reach the GPU even
                // when no graphics submission follows (Process flushes it); a GDS store is a
                // GPU copy the guest is told about now, so it is submitted right away.
                if (release_mem->data_sel == DataSelect::GdsMemStore) {
                    rasterizer->Flush();
                    compute_release_unflushed = false;
                } else {
                    compute_release_unflushed = true;
                }
            }
            break;
        }
        case PM4ItOpcode::EventWrite: {
            // const auto* event = reinterpret_cast<const PM4CmdEventWrite*>(header);
            break;
        }
        default:
            UNREACHABLE_MSG("Unknown PM4 type 3 opcode {:#x} with count {}",
                            static_cast<u32>(opcode), header->type3.NumWords());
        }

        acb = NextPacket(acb, next_dw_off);

        if constexpr (!is_indirect) {
            *queue.read_addr += next_dw_off;
            *queue.read_addr %= queue.ring_size_dw;
        }
    }

    FIBER_EXIT;
}

Liverpool::CmdBuffer Liverpool::CopyCmdBuffers(std::span<const u32> dcb, std::span<const u32> ccb) {
    auto& queue = mapped_queues[GfxQueueId];
    ASSERT_MSG(queue.dcb_buffer.capacity() >= queue.dcb_buffer_offset + dcb.size(),
               "dcb copy buffer out of reserved space");
    ASSERT_MSG(queue.ccb_buffer.capacity() >= queue.ccb_buffer_offset + ccb.size(),
               "ccb copy buffer out of reserved space");

    queue.dcb_buffer.resize(
        std::max(queue.dcb_buffer.size(), queue.dcb_buffer_offset + dcb.size()));
    queue.ccb_buffer.resize(
        std::max(queue.ccb_buffer.size(), queue.ccb_buffer_offset + ccb.size()));

    const u32 prev_dcb_buffer_offset = queue.dcb_buffer_offset;
    const u32 prev_ccb_buffer_offset = queue.ccb_buffer_offset;
    if (!dcb.empty()) {
        std::memcpy(queue.dcb_buffer.data() + queue.dcb_buffer_offset, dcb.data(),
                    dcb.size_bytes());
        queue.dcb_buffer_offset += dcb.size();
        dcb = std::span<const u32>{queue.dcb_buffer.begin() + prev_dcb_buffer_offset,
                                   queue.dcb_buffer.begin() + queue.dcb_buffer_offset};
    }

    if (!ccb.empty()) {
        std::memcpy(queue.ccb_buffer.data() + queue.ccb_buffer_offset, ccb.data(),
                    ccb.size_bytes());
        queue.ccb_buffer_offset += ccb.size();
        ccb = std::span<const u32>{queue.ccb_buffer.begin() + prev_ccb_buffer_offset,
                                   queue.ccb_buffer.begin() + queue.ccb_buffer_offset};
    }

    return std::make_pair(dcb, ccb);
}

void Liverpool::SubmitGfx(std::span<const u32> dcb, std::span<const u32> ccb) {
    auto& queue = mapped_queues[GfxQueueId];

    if (EmulatorSettings.IsCopyGpuBuffers()) {
        std::tie(dcb, ccb) = CopyCmdBuffers(dcb, ccb);
    }

    // The copy for the draw preparation workers is made before taking the queue lock, which
    // the GPU thread needs to pick up work.
    auto* draw_prep = rasterizer ? &rasterizer->GetDrawPreparation() : nullptr;
    auto prep_submission = draw_prep ? draw_prep->Build(dcb) : nullptr;
    {
        // Numbering, enqueueing and queueing under one lock keep the three orders identical.
        std::scoped_lock lock{queue.m_access};
        u64 seq = NoSeq;
        if (draw_prep) {
            seq = gfx_submit_seq++;
            draw_prep->Enqueue(seq, std::move(prep_submission));
        }
        auto task = ProcessGraphics(dcb, ccb, seq);
        queue.submits.emplace(task.handle);
    }

    std::scoped_lock lk{submit_mutex};
    ++num_submits;
    work_retired = false;
    submit_cv.notify_one();
}

void Liverpool::SubmitAsc(u32 gnm_vqid, std::span<const u32> acb) {
    ASSERT_MSG(gnm_vqid > 0 && gnm_vqid < NumTotalQueues, "Invalid virtual ASC queue index");
    auto& queue = mapped_queues[gnm_vqid];

    const auto vqid = gnm_vqid - 1;
    const auto& task = ProcessCompute(acb, vqid);
    {
        std::scoped_lock lock{queue.m_access};
        queue.submits.emplace(task.handle);
    }

    std::scoped_lock lk{submit_mutex};
    num_mapped_queues = std::max(num_mapped_queues, gnm_vqid + 1);
    ++num_submits;
    work_retired = false;
    submit_cv.notify_one();
}

// lbppc: the freeze watchdog. Reads only atomics, try-locks, and guest memory through the backing view: it
// never waits on the command thread or a guest thread, so it reports while they are stuck.
void Liverpool::WatchReport(std::FILE* out, double stuck_seconds) {
    namespace W = LbppcCpWatch;
    const u64 now = W::NowNs();
    const auto ago = [now](u64 ns) { return ns && now > ns ? (now - ns) / 1e9 : 0.0; };
    std::string text = fmt::format(
        "CP watchdog: a wait has lasted {:.1f} s (LBPPC_CP_WATCHDOG; a freeze if it does not end)\n",
        stuck_seconds);
    static const char* const kinds[] = {"-", "WAIT_REG_MEM", "VideoOut label (thread asleep)",
                                        "MEM_SEMAPHORE", "REWIND"};
    for (u32 q = 0; q < W::NumSlots; ++q) {
        const auto& s = W::slots[q];
        const u64 start = s.start_ns.load(std::memory_order_acquire);
        if (!start) {
            continue;
        }
        const u32 kind = s.kind.load(std::memory_order_relaxed);
        const u32 mem = s.mem.load(std::memory_order_relaxed);
        const u64 addr = s.addr.load(std::memory_order_relaxed);
        const u32 ref = s.ref.load(std::memory_order_relaxed);
        const u32 mask = s.mask.load(std::memory_order_relaxed);
        const u32 func = s.func.load(std::memory_order_relaxed);
        const std::string queue = q == GfxQueueId ? std::string{"graphics"}
                                                  : fmt::format("compute vqid {}", q - 1);
        std::string now_value = "?";
        if (kind == u32(W::Kind::WaitRegMem) || kind == u32(W::Kind::VoLabel)) {
            u32 value = 0;
            if (!mem) {
                value = addr < regs.reg_array.size() ? regs.reg_array[addr] : 0u;
                now_value = fmt::format("{:#x} (register {:#x})", value, addr);
            } else if (vo_port && vo_port->IsVoLabel(reinterpret_cast<const u64*>(addr))) {
                value = *reinterpret_cast<const volatile u32*>(addr);
                now_value = fmt::format("{:#x}", value);
            } else {
                runtime_memory_read_backing(addr, &value, sizeof(value));
                now_value = fmt::format("{:#x}", value);
            }
            const u32 v = value & mask;
            const bool met = func == 0 || (func == 1 && v < ref) || (func == 2 && v <= ref) ||
                             (func == 3 && v == ref) || (func == 4 && v != ref) ||
                             (func == 5 && v >= ref) || (func == 6 && v > ref);
            now_value += fmt::format(", masked {:#x}: test {}", v, met ? "MET" : "unmet");
        }
        text += fmt::format("  {}: {} at {:#x}: wants (value & {:#x}) {} {:#x}; now {}; waiting {:.1f} s "
                            "(unmet waits on this queue: {})\n",
                            queue, kinds[kind < 5 ? kind : 0], addr, mask, W::FunctionName(func), ref,
                            now_value, ago(start), s.waits.load(std::memory_order_relaxed));
    }
    static const char* const sites[] = {"packets", "a command from another thread (fault, flip...)",
                                        "end of submission (draw pipe drain, deferred labels, flush)",
                                        "idle"};
    const u32 site = W::site.load(std::memory_order_relaxed);
    text += fmt::format("  command thread: {}; last packet: graphics op {:#x}, compute op {:#x}; "
                        "heartbeat {}\n",
                        sites[site < 4 ? site : 0], W::last_opcode[0].load(std::memory_order_relaxed),
                        W::last_opcode[1].load(std::memory_order_relaxed),
                        W::heartbeat.load(std::memory_order_relaxed));
    std::string depths;
    for (u32 q = 0; q < num_mapped_queues && q < NumTotalQueues; ++q) {
        auto& queue = mapped_queues[q];
        std::unique_lock lock{queue.m_access, std::try_to_lock};
        depths += lock.owns_lock() ? fmt::format(" {}:{}", q, queue.submits.size())
                                   : fmt::format(" {}:busy", q);
    }
    text += fmt::format("  queued: submissions {} (per queue{}), commands {}, submit_done {}, "
                        "work_retired {}\n",
                        num_submits.load(), depths, num_commands.load(), submit_done.load(),
                        work_retired.load());
    const u64 gate_start = W::gate_wait_start_ns.load(std::memory_order_relaxed);
    static const char* const callers[] = {"-", "sceGnmSubmitCommandBuffers",
                                          "sceGnmSubmitAndFlipCommandBuffers", "sceGnmSubmitDone",
                                          "sceGnmDingDong"};
    const u32 caller = W::gate_wait_caller.load(std::memory_order_relaxed);
    text += fmt::format("  guest: submit gate last closed {:.1f} s ago; {}; gate releases by timeout {}; "
                        "threads waiting on a command {} (since {:.1f} s)\n",
                        ago(W::gate_set_ns.load(std::memory_order_relaxed)),
                        gate_start ? fmt::format("a thread waits in it in {} for {:.1f} s",
                                                 callers[caller < 5 ? caller : 0], ago(gate_start))
                                   : std::string{"no thread waits in it"},
                        W::gate_timeouts.load(std::memory_order_relaxed),
                        W::command_waiters.load(std::memory_order_relaxed),
                        W::command_waiters.load(std::memory_order_relaxed)
                            ? ago(W::command_wait_start_ns.load(std::memory_order_relaxed))
                            : 0.0);
    std::string labels;
    s32 pending = -1;
    if (vo_port) {
        pending = vo_port->flip_status.flip_pending_num;
        for (u32 i = 0; i < 16; ++i) {
            if (vo_port->buffer_slots[i].group_index >= 0) {
                labels += fmt::format(" {}={}", i, vo_port->buffer_labels[i]);
            }
        }
    }
    text += fmt::format("  flips: guest {}, submitted {}, done {}; pending {}; buffer labels{}\n",
                        g_lbp3_guest_flips.load(), g_lbp3_flips_submitted.load(),
                        g_lbp3_flips_done.load(), pending, labels.empty() ? " -" : labels);
    std::fputs(text.c_str(), out);
    std::fflush(out);
}

void Liverpool::WatchLoop(std::stop_token stoken, u32 seconds) {
    Common::SetCurrentThreadName("lbppc:CpWatch");
    namespace W = LbppcCpWatch;
    const u64 limit = u64(seconds) * 1'000'000'000ull;
    u64 last_beat = W::heartbeat.load(std::memory_order_relaxed);
    u64 beat_change = W::NowNs();
    u64 episode_start = 0;
    int reports = 0;
    while (!stoken.stop_requested()) {
        for (int i = 0; i < 5 && !stoken.stop_requested(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        if (stoken.stop_requested()) {
            break;
        }
        const u64 now = W::NowNs();
        const u64 beat = W::heartbeat.load(std::memory_order_relaxed);
        if (beat != last_beat) {
            last_beat = beat;
            beat_change = now;
        }
        const auto since = [now](u64 ns) { return ns && now > ns ? now - ns : u64{0}; };
        u64 longest = 0;
        for (const auto& s : W::slots) {
            longest = std::max(longest, since(s.start_ns.load(std::memory_order_acquire)));
        }
        longest = std::max(longest, since(W::gate_wait_start_ns.load(std::memory_order_relaxed)));
        if (W::command_waiters.load(std::memory_order_relaxed)) {
            longest = std::max(longest, since(W::command_wait_start_ns.load(std::memory_order_relaxed)));
        }
        // The command thread itself not turning (a drain, a deferred label, a GPU wait) while work is queued.
        if ((num_submits || num_commands) &&
            W::site.load(std::memory_order_relaxed) != u32(W::Site::Idle)) {
            longest = std::max(longest, since(beat_change));
        }
        if (longest >= limit) {
            if (!episode_start) {
                episode_start = now - longest;
            }
            // Once at the limit, once more at six times it (did anything move in between?).
            if (reports == 0 || (reports == 1 && longest >= 6 * limit)) {
                ++reports;
                WatchReport(stdout, longest / 1e9);
            }
        } else if (reports) {
            std::printf("CP watchdog: the wait reported ended after %.1f s\n",
                        (now - episode_start) / 1e9);
            std::fflush(stdout);
            reports = 0;
            episode_start = 0;
        }
    }
}

} // namespace AmdGpu
