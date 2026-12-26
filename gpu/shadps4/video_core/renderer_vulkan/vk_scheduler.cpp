// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <thread>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <unordered_map>
#ifndef _WIN32
#include <dlfcn.h>
#endif
#include <functional>

#include "lbp3_copy.h"
#include "video_core/renderer_vulkan/lbppc_async_downloads.h"
#include "video_core/renderer_vulkan/vk_gpu_profiler.h"
#include "lbp3_toggles.h"
#include "video_core/renderer_vulkan/vk_wait_diagnostics.h"
#include "common/assert.h"
#include "common/debug.h"
#include "common/thread.h"
#include "imgui/renderer/texture_manager.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "lbp3_threads.h"

namespace Vulkan {

std::mutex Scheduler::submit_mutex;

void Scheduler::SetExecutionQueue(vk::Queue queue) {
    if (execution_queue == queue) {
        return;
    }
    // The timeline and command-pool retirement order span this scheduler's submissions.
    // Drain the old queue before a provider switch can signal a later value on another queue.
    Finish();
    execution_queue = queue;
}

Scheduler::Scheduler(const Instance& instance, bool threaded_recording, vk::Queue queue)
    : instance{instance}, execution_queue{queue ? queue : instance.GetGraphicsQueue()},
      work_semaphore{instance}, command_pool{instance, &work_semaphore} {
    // lbp3: LBP3_VK_RECORD_THREAD=0 records on the calling thread.
    const char* env = std::getenv("LBP3_VK_RECORD_THREAD");
    if (threaded_recording && !(env && env[0] == '0')) {
        record_chunk = AcquireChunk();
        recorder_thread = std::jthread(std::bind_front(&Scheduler::RecorderThread, this));
        recording_threaded = true;
    }
#if TRACY_GPU_ENABLED
    profiler_scope = reinterpret_cast<tracy::VkCtxScope*>(std::malloc(sizeof(tracy::VkCtxScope)));
#endif
    AllocateWorkerCommandBuffers();
    priority_pending_ops_thread =
        std::jthread(std::bind_front(&Scheduler::PriorityPendingOpsThread, this));
}

Scheduler::~Scheduler() {
    if (recorder_thread.joinable()) {
        SyncRecording();
        recorder_thread.request_stop();
        recorder_cv.notify_all();
        recorder_thread.join();
    }
#if TRACY_GPU_ENABLED
    std::free(profiler_scope);
#endif
}

void Scheduler::BeginRendering(const RenderState& new_state) {
    if (is_rendering && render_state == new_state) {
        return;
    }
    EndRendering();
    is_rendering = true;
    render_state = new_state;

    std::array<vk::RenderingAttachmentInfo, 8> color_attachments;
    for (u32 i = 0; i < render_state.num_color_attachments; ++i) {
        const auto& cb = render_state.color_attachments[i];
        color_attachments[i] = vk::RenderingAttachmentInfo{
            .imageView = cb.image_view,
            .imageLayout = cb.image_layout,
            .loadOp = cb.is_clear ? vk::AttachmentLoadOp::eClear : vk::AttachmentLoadOp::eLoad,
            .storeOp = vk::AttachmentStoreOp::eStore,
            .clearValue = vk::ClearValue{.color = vk::ClearColorValue{.uint32 = cb.clear_value}},
        };
    }

    const auto& db = render_state.depth_stencil_attachment;
    const vk::RenderingAttachmentInfo depth_attachment = {
        .imageView = db.image_view,
        .imageLayout = db.image_layout,
        .loadOp = db.depth_clear ? vk::AttachmentLoadOp::eClear : vk::AttachmentLoadOp::eLoad,
        .storeOp = vk::AttachmentStoreOp::eStore,
        .clearValue =
            vk::ClearValue{.depthStencil = vk::ClearDepthStencilValue{.depth = std::bit_cast<float>(
                                                                          db.clear_value[0])}},
    };
    const vk::RenderingAttachmentInfo stencil_attachment = {
        .imageView = db.image_view,
        .imageLayout = db.image_layout,
        .loadOp = db.stencil_clear ? vk::AttachmentLoadOp::eClear : vk::AttachmentLoadOp::eLoad,
        .storeOp = vk::AttachmentStoreOp::eStore,
        .clearValue = vk::ClearValue{.depthStencil =
                                         vk::ClearDepthStencilValue{.stencil = db.clear_value[1]}},
    };

    const vk::RenderingInfo rendering_info = {
        .renderArea =
            {
                .offset = {0, 0},
                .extent = {render_state.width, render_state.height},
            },
        .layerCount = render_state.num_layers,
        .colorAttachmentCount = render_state.num_color_attachments,
        .pColorAttachments = color_attachments.data(),
        .pDepthAttachment = db.has_depth ? &depth_attachment : nullptr,
        .pStencilAttachment = db.has_stencil ? &stencil_attachment : nullptr,
    };

    // lbp3 breadcrumbs (light mode): each render pass is numbered; the draws in it are noted on
    // the CPU only (Rasterizer, CrumbPass()).
    if (Crumbs::Enabled() && !Crumbs::PerDraw()) {
        crumb_pass = Crumbs::Note("pass %ux%u layers %u colors %u depth %d stencil %d",
                                  render_state.width, render_state.height, render_state.num_layers,
                                  render_state.num_color_attachments, int(db.has_depth),
                                  int(db.has_stencil));
        Record([id = crumb_pass](vk::CommandBuffer cmdbuf) { Crumbs::Mark(cmdbuf, id, false); });
    }

    if (!recording_threaded) {
        current_cmdbuf.beginRendering(rendering_info);
        return;
    }
    // The attachment infos live on this stack frame: the recorded closure keeps copies.
    Record([info = rendering_info, color_attachments, depth_attachment,
            stencil_attachment](vk::CommandBuffer cmdbuf) mutable {
        info.pColorAttachments = color_attachments.data();
        if (info.pDepthAttachment) {
            info.pDepthAttachment = &depth_attachment;
        }
        if (info.pStencilAttachment) {
            info.pStencilAttachment = &stencil_attachment;
        }
        cmdbuf.beginRendering(info);
    });
}

void Scheduler::EndRendering() {
    if (!is_rendering) {
        return;
    }
    is_rendering = false;
    Record([id = crumb_pass](vk::CommandBuffer cmdbuf) {
        cmdbuf.endRendering();
        if (id) {
            Crumbs::Mark(cmdbuf, id, true);
        }
    });
    crumb_pass = 0;
}

void Scheduler::TraceDirectRecording(void* caller) {
    static const bool enabled = [] {
        const char* env = std::getenv("LBP3_RECORDER_TRACE");
        return env && env[0] == '1';
    }();
    if (!enabled) {
        return;
    }
    static std::mutex mutex;
    static std::unordered_map<void*, u64> callers;
    static u64 calls;
    std::scoped_lock lk{mutex};
    ++callers[caller];
    if (++calls % 2000) {
        return;
    }
    std::vector<std::pair<u64, void*>> top;
    for (const auto& [address, count] : callers) {
        top.emplace_back(count, address);
    }
    std::ranges::sort(top, std::greater{});
    for (size_t i = 0; i < std::min<size_t>(top.size(), 8); ++i) {
#ifdef _WIN32
        struct { const char* dli_fname; void* dli_fbase; } info{nullptr, nullptr};
#else
        Dl_info info{};
        dladdr(top[i].second, &info);
#endif
        std::printf("Recorder sync caller: %llu x %s+0x%lx\n",
                    static_cast<unsigned long long>(top[i].first),
                    info.dli_fname ? info.dli_fname : "?",
                    static_cast<unsigned long>(reinterpret_cast<uintptr_t>(top[i].second) -
                                               reinterpret_cast<uintptr_t>(info.dli_fbase)));
    }
    callers.clear();
}

std::unique_ptr<RecordChunk> Scheduler::AcquireChunk() {
    std::scoped_lock lk{recorder_mutex};
    if (free_chunks.empty()) {
        return std::make_unique<RecordChunk>();
    }
    auto chunk = std::move(free_chunks.back());
    free_chunks.pop_back();
    return chunk;
}

void Scheduler::SignalAfterHostCopies(std::function<void()> signal) {
    // lbppc (LBPPC_ASYNC_DOWNLOADS / _CHECK): the label notes the last download job issued before it
    // and, when written, checks that job's bytes are in guest memory (lbppc_async_downloads.h).
    if (LbppcAsyncDownloads::Enabled() || LbppcAsyncDownloads::Check()) {
        const u64 seq = LbppcAsyncDownloads::Get().jobs_issued.load(std::memory_order_relaxed);
        signal = [inner = std::move(signal), seq] {
            LbppcAsyncDownloads::LabelWritten(seq);
            inner();
        };
    }
    if (!IsRecordingDeferred()) {
        WaitHostCopies();
        if (gw_started.load(std::memory_order_acquire)) {
            // lbppc: not before the download bytes still queued, nor earlier deferred labels.
            WaitDeferredSignals();
        }
        signal();
        return;
    }
    Lbp3Copy::FlushBatch();
    deferred_signals_issued.fetch_add(1, std::memory_order_relaxed);
    Record([this, signal = std::move(signal), done = deferred_signals_done](vk::CommandBuffer) mutable {
        Lbp3Copy::AfterCopies([this, signal = std::move(signal), done = std::move(done)] {
            // lbppc: runs at once unless download bytes are queued (LBPPC_ASYNC_DOWNLOADS).
            RunOrQueueGuestWrite([signal, done] {
                signal();
                done->fetch_add(1, std::memory_order_release);
            });
        });
    });
    KickRecording(true);
}

void Scheduler::WaitDeferredSignals(std::source_location caller) {
    const u64 issued = deferred_signals_issued.load(std::memory_order_relaxed);
    if (deferred_signals_done->load(std::memory_order_acquire) >= issued ||
        Lbp3Toggle::Disabled(Lbp3Toggle::OrderedGuestWrites)) {
        return;
    }
    Lbp3Stats::WaitTimer timer{Lbp3Stats::host_copies_wait_ns};
    // lbppc (LBPPC_ASYNC_DOWNLOADS): waits that may include queued download jobs (the GPU).
    const bool jobs = gw_started.load(std::memory_order_relaxed);
    const auto start = jobs ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    KickRecording(true);
    while (deferred_signals_done->load(std::memory_order_acquire) < issued) {
        // Helps the copy threads the signals wait for.
        Lbp3Copy::WaitAsync();
        std::this_thread::yield();
    }
    if (jobs) {
        LbppcAsyncDownloads::NoteDirectWait(caller.file_name(), caller.line(),
                                            std::chrono::duration_cast<std::chrono::nanoseconds>(
                                                std::chrono::steady_clock::now() - start).count());
    }
}

void Scheduler::QueueGuestWrite(u64 tick, std::function<void()> write) {
    deferred_signals_issued.fetch_add(1, std::memory_order_relaxed);
    {
        std::scoped_lock lk{gw_mutex};
        if (!gw_started.load(std::memory_order_relaxed)) {
            gw_thread = std::jthread(std::bind_front(&Scheduler::GuestWriterThread, this));
            gw_started.store(true, std::memory_order_release);
        }
        gw_queue.push_back({tick, [write = std::move(write), done = deferred_signals_done] {
                                write();
                                done->fetch_add(1, std::memory_order_release);
                            }});
    }
    gw_cv.notify_one();
}

void Scheduler::RunOrQueueGuestWrite(std::function<void()> write) {
    if (!gw_started.load(std::memory_order_acquire)) {
        write();
        return;
    }
    {
        std::unique_lock lk{gw_mutex};
        if (!gw_queue.empty() || gw_busy) {
            gw_queue.push_back({0, std::move(write)});
            LbppcAsyncDownloads::Get().labels_queued.fetch_add(1, std::memory_order_relaxed);
            lk.unlock();
            gw_cv.notify_one();
            return;
        }
    }
    write();
}

void Scheduler::WaitGuestWrites() {
    if (!gw_started.load(std::memory_order_acquire)) {
        return;
    }
    while (true) {
        {
            std::scoped_lock lk{gw_mutex};
            if (gw_queue.empty() && !gw_busy) {
                return;
            }
        }
        std::this_thread::yield();
    }
}

void Scheduler::GuestWriterThread(std::stop_token stoken) {
    Common::SetCurrentThreadName("lbppc:GuestWrites");
    while (true) {
        GuestWrite entry;
        {
            std::unique_lock lk{gw_mutex};
            gw_cv.wait(lk, stoken, [this] { return !gw_queue.empty(); });
            if (gw_queue.empty()) {
                return; // stop requested
            }
            entry = std::move(gw_queue.front());
            gw_queue.pop_front();
            gw_busy = true;
        }
        if (entry.tick) {
            const auto start = std::chrono::steady_clock::now();
            work_semaphore.Wait(entry.tick);
            LbppcAsyncDownloads::Get().job_wait_ns.fetch_add(
                std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start)
                    .count(),
                std::memory_order_relaxed);
        }
        entry.write();
        std::scoped_lock lk{gw_mutex};
        gw_busy = false;
    }
}

void Scheduler::WaitHostCopies() {
    if (host_copies_done.load(std::memory_order_acquire) < host_copies_issued) {
        Lbp3Stats::WaitTimer timer{Lbp3Stats::host_copies_wait_ns};
        Lbp3Stats::host_copy_waits.fetch_add(1, std::memory_order_relaxed);
        KickRecording(true);
        while (host_copies_done.load(std::memory_order_acquire) < host_copies_issued) {
            std::this_thread::yield();
        }
    }
    Lbp3Stats::WaitTimer timer{Lbp3Stats::copy_threads_wait_ns};
    Lbp3Copy::WaitAsync();
}

void Scheduler::KickRecording(bool force) {
    if (!recording_threaded) {
        return;
    }
    RecordCheck::ProducerScope producer{producer_owner, "KickRecording"};
    // Callers kick where nobody holds the raw command buffer: deferral resumes.
    direct_mode = false;
    // Batches of tens of KiB keep the queue handoff cheap relative to the work it carries.
    if (!force && full_chunks.empty() && record_chunk->Size() < 32 * 1024) {
        return;
    }
    if (full_chunks.empty() && record_chunk->Empty()) {
        return;
    }
    // The chunk taking the current one's place, taken first (AcquireChunk locks
    // recorder_mutex) and swapped in below: record_chunk is never null, not even for a fault
    // handler recording on this thread meanwhile (bbport 0.5-pre4, issue #100).
    std::unique_ptr<RecordChunk> next_record = record_chunk->Empty() ? nullptr : AcquireChunk();
    bool wake;
    {
        std::scoped_lock lk{recorder_mutex};
        for (auto& chunk : full_chunks) {
            recorder_queue.push_back(std::move(chunk));
        }
        if (next_record) {
            record_chunk.swap(next_record); // next_record: the chunk handed over
            recorder_queue.push_back(std::move(next_record));
        }
        wake = recorder_sleeping;
        queued_chunks.store(recorder_queue.size(), std::memory_order_release);
    }
    full_chunks.clear();
    // A busy recorder picks the new chunks up by itself: waking it is a syscall per draw.
    if (wake) {
        recorder_cv.notify_one();
    }
}

void Scheduler::SyncRecording() {
    if (!recording_threaded) {
        return;
    }
    KickRecording(true);
    Lbp3Stats::WaitTimer timer{Lbp3Stats::sync_recording_ns};
    std::unique_lock lk{recorder_mutex};
    recorder_idle_cv.wait(lk, [this] { return recorder_queue.empty() && !recorder_busy; });
}

void Scheduler::RecorderThread(std::stop_token stoken) {
    Common::SetCurrentThreadName("lbp3:VkRecorder");
    while (true) {
        // Spin briefly before sleeping: the next chunk usually follows within microseconds,
        // and a sleeping recorder costs the GPU thread a wake-up syscall per kick. With few
        // hardware threads (Steam Deck: 8) the spin would take time from guest threads.
        static const auto spin_time = std::chrono::microseconds(
            Lbp3Threads::Available() >= 12 ? 200 : 20);
        const auto spin_until = std::chrono::steady_clock::now() + spin_time;
        for (u32 spins = 1; queued_chunks.load(std::memory_order_acquire) == 0; ++spins) {
            __builtin_ia32_pause();
            // The clock is read every 256 pauses, not per iteration.
            if (!(spins & 255) &&
                (stoken.stop_requested() || std::chrono::steady_clock::now() >= spin_until)) {
                break;
            }
        }
        std::unique_ptr<RecordChunk> chunk;
        {
            std::unique_lock lk{recorder_mutex};
            recorder_sleeping = true;
            recorder_cv.wait(lk, stoken, [this] { return !recorder_queue.empty(); });
            recorder_sleeping = false;
            if (recorder_queue.empty()) {
                return; // stop requested
            }
            chunk = std::move(recorder_queue.front());
            recorder_queue.pop_front();
            queued_chunks.store(recorder_queue.size(), std::memory_order_release);
            recorder_busy = true;
        }
        // current_cmdbuf only changes after SyncRecording(), which waits for this thread.
        chunk->Execute(current_cmdbuf);
        {
            std::scoped_lock lk{recorder_mutex};
            free_chunks.push_back(std::move(chunk));
            recorder_busy = false;
            if (recorder_queue.empty()) {
                recorder_idle_cv.notify_all();
            }
        }
    }
}

void Scheduler::Flush(SubmitInfo& info) {
    // When flushing, we only send data to the driver; no waiting is necessary.
    SubmitExecution(info);
}

void Scheduler::Flush() {
    SubmitInfo info{};
    Flush(info);
}

void Scheduler::Finish(std::source_location caller) {
    // When finishing, we need to wait for the submission to have executed on the device.
    const u64 presubmit_tick = CurrentTick();
    const bool diagnose = WaitDiagnostics::Enabled();
    const auto start = diagnose ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    SubmitInfo info{};
    SubmitExecution(info);
    const u64 submit_ns = diagnose ? std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - start).count() : 0;
    Wait(presubmit_tick, caller, submit_ns);
}

void Scheduler::WaitSubmitted(std::source_location caller) {
    const u64 tick = CurrentTick();
    if (tick > 1) {
        Wait(tick - 1, caller);
    }
}

void Scheduler::Wait(u64 tick, std::source_location caller, u64 submit_ns) {
    const bool diagnose = WaitDiagnostics::Enabled();
    auto start = diagnose ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    if (tick >= work_semaphore.CurrentTick()) {
        // Make sure we are not waiting for the current tick without signalling
        SubmitInfo info{};
        Flush(info);
    }
    Lbp3Stats::WaitTimer timer{Lbp3Stats::tick_wait_ns};
    const auto submitted = diagnose ? std::chrono::steady_clock::now() : start;
    wait_caller_file = caller.file_name();
    wait_caller_line = caller.line();
    // lbppc (BB_FRAME_STATS): the stall report names the site that waited longest.
    const bool note_site = BbStats::enabled && !work_semaphore.IsFree(tick);
    const auto site_start = note_site ? std::chrono::steady_clock::now() : submitted;
    work_semaphore.Wait(tick);
    if (note_site) {
        BbStats::NoteWaitSite(caller.file_name(), caller.line(),
                              std::chrono::duration_cast<std::chrono::nanoseconds>(
                                  std::chrono::steady_clock::now() - site_start)
                                  .count());
    }
    if (diagnose) {
        const auto completed = std::chrono::steady_clock::now();
        WaitDiagnostics::Get().Add(caller.file_name(), caller.line(),
            submit_ns + std::chrono::duration_cast<std::chrono::nanoseconds>(submitted - start).count(),
            std::chrono::duration_cast<std::chrono::nanoseconds>(completed - submitted).count());
    }
}

void Scheduler::PopPendingOperations() {
    if (num_pending_ops.load(std::memory_order_acquire) == 0) {
        return; // every draw comes here
    }
    std::unique_lock lk(pending_ops_mutex);
    // lbp3: this runs on every draw and dispatch. Querying the timeline semaphore is an
    // ioctl, so it is skipped when nothing waits and done once per 32 calls (~0.3 ms; reading
    // the clock per draw instead was itself a hot spot).
    if (pending_ops.empty()) {
        return;
    }
    if (!work_semaphore.IsFree(pending_ops.front().gpu_tick)) {
        if ((++pending_polls & 31) != 0 && !Lbp3Toggle::Disabled(Lbp3Toggle::PendingPollLimit)) {
            return;
        }
        work_semaphore.Refresh();
    }
    while (!pending_ops.empty() && work_semaphore.IsFree(pending_ops.front().gpu_tick)) {
        pending_ops.front().callback();
        pending_ops.pop();
        num_pending_ops.fetch_sub(1, std::memory_order_release);
    }
}

void Scheduler::AllocateWorkerCommandBuffers() {
    const vk::CommandBufferBeginInfo begin_info = {
        .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit,
    };

    current_cmdbuf = command_pool.Commit();
    Check(current_cmdbuf.begin(begin_info));
    if (auto* gpu_time = GpuFrameTime::Get(this)) {
        gpu_time->OnBegin(current_cmdbuf); // lbppc (BB_FRAME_STATS): GPU busy time per frame
    }

    // Invalidate dynamic state so it gets applied to the new command buffer.
    dynamic_state.Invalidate();

#if TRACY_GPU_ENABLED
    auto* profiler_ctx = instance.GetProfilerContext();
    if (profiler_ctx) {
        static const auto scope_loc =
            GPU_SCOPE_LOCATION("Guest Frame", MarkersPalette::GpuMarkerColor);
        new (profiler_scope) tracy::VkCtxScope{profiler_ctx, &scope_loc, current_cmdbuf, true};
    }
#endif
}

void Scheduler::CheckQueueOperation(const char* what) {
    if (!RecordCheck::Enabled()) {
        return;
    }
    bool idle = true;
    if (recording_threaded) {
        std::scoped_lock lk{recorder_mutex};
        idle = recorder_queue.empty() && !recorder_busy;
    }
    RecordCheck::OnQueueOperation(what, idle);
}

void Scheduler::SubmitExecution(SubmitInfo& info) {
    RecordCheck::ProducerScope producer{producer_owner, "SubmitExecution"};
    std::scoped_lock lk{submit_mutex};
    const u64 signal_value = work_semaphore.NextTick();

#if TRACY_GPU_ENABLED
    auto* profiler_ctx = instance.GetProfilerContext();
    if (profiler_ctx) {
        profiler_scope->~VkCtxScope();
        TracyVkCollect(profiler_ctx, current_cmdbuf);
    }
#endif

    if (on_submit) {
        on_submit(info);
    }

    EndRendering();
    if (auto* profiler = GpuProfiler::Get(); profiler && profiler->Records(this)) {
        // Until the next submission's first timestamp: mostly the GPU waiting for it.
        profiler->Mark(0x5B317ull, [] { return std::string{"(between submissions: GPU idle)"}; });
    }
    SyncRecording();
    // Guest memory copies into staging read by this submission (copy threads).
    WaitHostCopies();
    if (auto* gpu_time = GpuFrameTime::Get(this)) {
        gpu_time->OnEnd(current_cmdbuf); // the recorder is idle (SyncRecording), no render pass open
    }
    Check(current_cmdbuf.end());

    // Queue operations of the submit callback (sparse binds), in queue order before this
    // submission. The recording thread is idle now: nothing records commands that use their
    // buffers while the driver changes them.
    for (auto& operation : info.before_submit) {
        operation();
    }
    info.before_submit.clear();

    const vk::Semaphore timeline = work_semaphore.Handle();
    info.AddSignal(timeline, signal_value);

    // Every wait covers all commands: presentation work after an acquire includes transfers
    // and fragment reads, not only attachment output (upstream #5231).
    std::array<vk::PipelineStageFlags, std::tuple_size_v<decltype(info.wait_semas)>>
        wait_stage_masks;
    wait_stage_masks.fill(vk::PipelineStageFlagBits::eAllCommands);
    if (pending_external_wait) { // bbport: WaitExternal
        ASSERT(info.num_wait_semas < info.wait_semas.size());
        info.AddWait(pending_external_wait, pending_external_value);
        pending_external_wait = nullptr;
    }

    const vk::TimelineSemaphoreSubmitInfo timeline_si = {
        .waitSemaphoreValueCount = info.num_wait_semas,
        .pWaitSemaphoreValues = info.wait_ticks.data(),
        .signalSemaphoreValueCount = info.num_signal_semas,
        .pSignalSemaphoreValues = info.signal_ticks.data(),
    };

    const vk::SubmitInfo submit_info = {
        .pNext = &timeline_si,
        .waitSemaphoreCount = info.num_wait_semas,
        .pWaitSemaphores = info.wait_semas.data(),
        .pWaitDstStageMask = wait_stage_masks.data(),
        .commandBufferCount = 1U,
        .pCommandBuffers = &current_cmdbuf,
        .signalSemaphoreCount = info.num_signal_semas,
        .pSignalSemaphores = info.signal_semas.data(),
    };

    ImGui::Core::TextureManager::Submit();
    auto submit_result = execution_queue.submit(submit_info, info.fence);
    {
        char waits[160]{};
        int pos = 0;
        for (u32 i = 0; i < info.num_wait_semas && pos < 150; ++i) {
            pos += std::snprintf(waits + pos, sizeof(waits) - pos, " w%p=%llu",
                                 (void*)static_cast<VkSemaphore>(info.wait_semas[i]),
                                 (unsigned long long)info.wait_ticks[i]);
        }
        SubmitTrace::Note("submit tl=%p sig=%llu nsig=%u fence=%d res=%d%s",
                          (void*)static_cast<VkSemaphore>(timeline),
                          (unsigned long long)signal_value, info.num_signal_semas,
                          info.fence ? 1 : 0, int(submit_result), waits);
    }
    if (submit_result == vk::Result::eErrorDeviceLost) {
        GpuFault::Lost(instance.GetDevice(), "vkQueueSubmit (scheduler)");
    }

    work_semaphore.Refresh();
    AllocateWorkerCommandBuffers();

    // Apply pending operations
    PopPendingOperations();
}

void Scheduler::PriorityPendingOpsThread(std::stop_token stoken) {
    Common::SetCurrentThreadName("shadPS4:GpuSchedPriorityPendingOpsRunner");

    while (!stoken.stop_requested()) {
        PendingOp op;
        {
            std::unique_lock lk(priority_pending_ops_mutex);
            priority_pending_ops_cv.wait(lk, stoken,
                                         [this] { return !priority_pending_ops.empty(); });
            if (stoken.stop_requested()) {
                break;
            }

            op = std::move(priority_pending_ops.front());
            priority_pending_ops.pop();
        }

        work_semaphore.Wait(op.gpu_tick);
        if (stoken.stop_requested()) {
            break;
        }

        op.callback();
    }
}

void DynamicState::Commit(const Instance& instance, const vk::CommandBuffer& cmdbuf) {
    // A null command buffer only updates the dirty flags, exactly as recording would.
    CommitWith(instance.IsDepthBoundsSupported(), instance.IsDynamicColorWriteMaskSupported(),
               instance.IsAttachmentFeedbackLoopLayoutSupported(), [&](auto&& command) {
                   if (cmdbuf) {
                       command(cmdbuf);
                   }
               });
}

} // namespace Vulkan
