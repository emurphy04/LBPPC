// SPDX-License-Identifier: GPL-2.0-or-later
// lbp3: LBP3_GPU_PROFILE=1 — GPU time per render pass, dispatch and upscaler run. A timestamp is
// written where each of them starts (and at the frame end); the time to the next timestamp is
// charged to its label, barriers and copies recorded in between included. Results are read four
// frames later and printed every 5 s: GPU ms per frame by label.
// lbp3 F78: LBP3_GPU_PROFILE_FS=1 also counts fragment shader invocations per segment (pipeline
// statistics query begun and ended with the timestamps, outside render passes): "M fs" column,
// millions per frame (3840x2160 = 8.29 M per full-screen layer).

#pragma once

#include <array>
#include <chrono>
#include <cstdio>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan {

class Instance;
class Scheduler;

class GpuProfiler {
public:
    /// The profiler when LBP3_GPU_PROFILE=1, else null.
    static GpuProfiler* Get() noexcept {
        return instance_ptr;
    }
    static void Init(const Instance& instance, Scheduler& scheduler);

    /// Starts a segment labelled `key`; `describe` names it the first time the key is seen.
    template <typename Describe>
    void Mark(u64 key, Describe&& describe) {
        if (!described.contains(key)) {
            described.emplace(key, describe());
        }
        WriteTimestamp(key);
    }

    /// The label of the open segment, for Resume after a nested segment (transfers).
    [[nodiscard]] u64 Current() const noexcept {
        return current;
    }
    /// Continues the segment of `key` (a label seen before) where a nested one ends.
    void Resume(u64 key) {
        WriteTimestamp(key);
    }

    /// Whether `other` is the scheduler it records into (the presenter has its own).
    [[nodiscard]] bool Records(const Scheduler* other) const noexcept {
        return other == &scheduler;
    }

    /// At the display pass: closes the frame's last segment, reads an old frame's results.
    void BeginFrame();

private:
    GpuProfiler(const Instance& instance, Scheduler& scheduler);
    void WriteTimestamp(u64 key);
    void Collect(u32 slice);
    void Print();
    void StatsAt(u32 query, u64 key);

    static constexpr u32 NumSlices = 4;
    static constexpr u32 SliceQueries = 4096;
    static inline GpuProfiler* instance_ptr = nullptr;

    vk::Device device;
    Scheduler& scheduler;
    vk::UniqueQueryPool pool;
    vk::UniqueQueryPool stats_pool; ///< F78: fragment invocations, same indices as `pool`
    bool stats_open = false;
    u32 last_stats_query = 0;
    double period_ns = 1.0;
    u32 slice = 0;
    std::array<std::vector<u64>, NumSlices> keys; ///< label of each timestamp but the last
    std::array<u32, NumSlices> used{};
    std::array<bool, NumSlices> pending{};
    std::unordered_map<u64, std::string> described;
    struct Total {
        double ms = 0;
        u64 segments = 0;
        u64 fs_invocations = 0;
    };
    std::unordered_map<u64, Total> totals;
    u64 frames = 0;
    u64 current = 0;
    std::chrono::steady_clock::time_point window = std::chrono::steady_clock::now();
};

/// lbppc: the GPU's busy time per drawn frame, for the 5 s "Frame stats" line (BB_FRAME_STATS=1;
/// LBPPC_GPU_TIME=0 turns it off), so a player's log tells a GPU-limited PC from a CPU-limited one.
/// Two timestamps per submission of the game's scheduler (where its command buffer begins and
/// where it ends, outside any render pass), nothing per draw; read back without waiting, a frame
/// or more later. A frame's busy time is the union of the spans of the submissions that ended
/// in it (between two flips). Off where the queue has no timestamps
/// (timestampValidBits 0) or the device no host query reset.
class GpuFrameTime {
public:
    static void Init(const Instance& instance, Scheduler& scheduler);
    /// The measurer when `scheduler` is the one it measures, else null.
    static GpuFrameTime* Get(const Scheduler* scheduler) noexcept {
        return frame_time_ptr && frame_time_ptr->scheduler == scheduler ? frame_time_ptr : nullptr;
    }
    static GpuFrameTime* Get() noexcept {
        return frame_time_ptr;
    }
    /// Just after the scheduler began `cmdbuf` / just before it ends it (its recorder idle).
    void OnBegin(vk::CommandBuffer cmdbuf);
    void OnEnd(vk::CommandBuffer cmdbuf);
    /// At each flip (VideoOutDriver::SubmitFlip): a new frame; reads what the GPU has finished.
    void FrameBoundary();
    /// Mean and p99 GPU busy ms of the frames read since the last call; false when none.
    static bool TakeWindow(double& mean_ms, double& p99_ms, u32& frames);

private:
    GpuFrameTime(const Instance& instance, Scheduler& scheduler, u32 valid_bits);
    void Collect();
    void Finish();
    s64 Signed(u64 a, u64 b) const noexcept;

    static constexpr u32 NumPairs = 512;
    static inline GpuFrameTime* frame_time_ptr = nullptr;

    vk::Device device;
    const Scheduler* scheduler;
    vk::UniqueQueryPool pool;
    double period_ns = 1.0;
    u32 valid_bits = 64;
    u64 mask = ~0ull;
    std::mutex mutex;
    bool broken = false;
    u32 next_pair = 0;
    s32 open_pair = -1;
    std::array<bool, NumPairs> in_use{};
    struct Ended {
        u32 pair;
        u64 frame;
    };
    std::deque<Ended> ended; ///< submitted, not read yet, oldest first
    u64 frame = 1;
    u64 unmeasured_frame = 0; ///< a frame with a submission not measured (left out)
    u64 acc_frame = 0;        ///< the frame being summed (0: none)
    u64 acc_ticks = 0;
    bool have_prev = false;
    u64 prev_end = 0;
    std::vector<float> samples; ///< busy ms of the window's frames
};

} // namespace Vulkan
