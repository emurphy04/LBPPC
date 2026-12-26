// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cstdlib>
#include <utility>

#include "video_core/renderer_vulkan/vk_gpu_profiler.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"

namespace Vulkan {

void GpuProfiler::Init(const Instance& instance, Scheduler& scheduler) {
    const char* env = std::getenv("LBP3_GPU_PROFILE");
    if (!env || env[0] != '1' || instance_ptr) {
        return;
    }
    instance_ptr = new GpuProfiler(instance, scheduler);
}

GpuProfiler::GpuProfiler(const Instance& instance, Scheduler& scheduler_)
    : device{instance.GetDevice()}, scheduler{scheduler_} {
    const vk::QueryPoolCreateInfo info = {
        .queryType = vk::QueryType::eTimestamp,
        .queryCount = NumSlices * SliceQueries,
    };
    pool = Check<"create timestamp query pool">(device.createQueryPoolUnique(info));
    device.resetQueryPool(*pool, 0, NumSlices * SliceQueries);
    period_ns = instance.GetPhysicalDevice().getProperties().limits.timestampPeriod;
    for (auto& k : keys) {
        k.reserve(SliceQueries);
    }
    // lbp3 F78: LBP3_GPU_PROFILE_FS=1 — fragment shader invocations per segment.
    const char* fs_env = std::getenv("LBP3_GPU_PROFILE_FS");
    if (fs_env && fs_env[0] == '1' &&
        instance.GetPhysicalDevice().getFeatures().pipelineStatisticsQuery) {
        const vk::QueryPoolCreateInfo stats_info = {
            .queryType = vk::QueryType::ePipelineStatistics,
            .queryCount = NumSlices * SliceQueries,
            .pipelineStatistics = vk::QueryPipelineStatisticFlagBits::eFragmentShaderInvocations,
        };
        stats_pool =
            Check<"create pipeline statistics query pool">(device.createQueryPoolUnique(stats_info));
        device.resetQueryPool(*stats_pool, 0, NumSlices * SliceQueries);
    }
    std::printf("GPU profile: on (timestamp period %.2f ns%s)\n", period_ns,
                stats_pool ? ", fragment invocations" : "");
}

void GpuProfiler::WriteTimestamp(u64 key) {
    if (used[slice] + 1 >= SliceQueries) {
        // lbp3 F78: no statistics query may stay open across a submission.
        if (std::exchange(stats_open, false)) {
            scheduler.EndRendering();
            scheduler.Record([pool = *stats_pool, last = last_stats_query](
                                 vk::CommandBuffer cmdbuf) { cmdbuf.endQuery(pool, last); });
        }
        return; // the frame's slice is full: the rest of the frame goes to the last label
    }
    // Outside render passes: radv_CmdWriteTimestamp2 crashed inside some. Marks sit where a
    // pass, dispatch or submission ends anyway.
    scheduler.EndRendering();
    const u32 query = slice * SliceQueries + used[slice]++;
    keys[slice].push_back(key);
    current = key;
    scheduler.Record([pool = *pool, query](vk::CommandBuffer cmdbuf) {
        cmdbuf.writeTimestamp2(vk::PipelineStageFlagBits2::eAllCommands, pool, query);
    });
    StatsAt(query, key);
}

void GpuProfiler::StatsAt(u32 query, u64 key) {
    if (!stats_pool) {
        return;
    }
    // lbp3 F78: ends the open segment's query and begins this one's (same index as its
    // timestamp). The idle label is recorded last in a command buffer
    // (Scheduler::SubmitExecution): its query is closed at once, so no query spans two command
    // buffers. query == ~0u closes the frame: nothing begins.
    const bool open = std::exchange(stats_open, false);
    const bool begin = query != ~0u;
    const bool close_now = key == 0x5B317ull;
    stats_open = begin && !close_now;
    scheduler.Record([pool = *stats_pool, query, open, begin, close_now,
                      last = last_stats_query](vk::CommandBuffer cmdbuf) {
        if (open) {
            cmdbuf.endQuery(pool, last);
        }
        if (begin) {
            cmdbuf.beginQuery(pool, query, {});
            if (close_now) {
                cmdbuf.endQuery(pool, query);
            }
        }
    });
    if (begin) {
        last_stats_query = query;
    }
}

void GpuProfiler::BeginFrame() {
    // Close the frame: one more timestamp without a label.
    if (used[slice] > 0 && used[slice] < SliceQueries) {
        scheduler.EndRendering();
        const u32 query = slice * SliceQueries + used[slice]++;
        scheduler.Record([pool = *pool, query](vk::CommandBuffer cmdbuf) {
            cmdbuf.writeTimestamp2(vk::PipelineStageFlagBits2::eAllCommands, pool, query);
        });
        StatsAt(~0u, 0);
        pending[slice] = true;
    }
    slice = (slice + 1) % NumSlices;
    // The oldest slice: its frame was submitted four frames ago.
    if (pending[slice]) {
        Collect(slice);
    }
    if (used[slice]) {
        device.resetQueryPool(*pool, slice * SliceQueries, used[slice]);
        if (stats_pool) {
            device.resetQueryPool(*stats_pool, slice * SliceQueries, used[slice]);
        }
    }
    used[slice] = 0;
    keys[slice].clear();
    pending[slice] = false;
    Print();
}

void GpuProfiler::Collect(u32 which) {
    const u32 count = used[which];
    std::vector<u64> stamps(count);
    // Four frames on this is complete unless the GPU lags that far: then wait for it.
    const auto result = device.getQueryPoolResults(
        *pool, which * SliceQueries, count, count * sizeof(u64), stamps.data(), sizeof(u64),
        vk::QueryResultFlagBits::e64 | vk::QueryResultFlagBits::eWait);
    if (result != vk::Result::eSuccess) {
        return;
    }
    // lbp3 F78: every timestamp but the frame's closing one began a statistics query.
    std::vector<u64> invocations;
    if (stats_pool && count > 1) {
        invocations.resize(count - 1);
        const auto stats_result = device.getQueryPoolResults(
            *stats_pool, which * SliceQueries, count - 1, (count - 1) * sizeof(u64),
            invocations.data(), sizeof(u64),
            vk::QueryResultFlagBits::e64 | vk::QueryResultFlagBits::eWait);
        if (stats_result != vk::Result::eSuccess) {
            invocations.clear();
        }
    }
    for (u32 i = 0; i + 1 < count; ++i) {
        const double ms = double(stamps[i + 1] - stamps[i]) * period_ns / 1e6;
        auto& total = totals[keys[which][i]];
        total.ms += ms;
        ++total.segments;
        if (!invocations.empty()) {
            total.fs_invocations += invocations[i];
        }
    }
    ++frames;
}

void GpuProfiler::Print() {
    const auto now = std::chrono::steady_clock::now();
    if (now - window < std::chrono::seconds(5) || frames == 0) {
        return;
    }
    window = now;
    std::vector<std::pair<u64, Total>> sorted(totals.begin(), totals.end());
    std::ranges::sort(sorted, [](const auto& a, const auto& b) { return a.second.ms > b.second.ms; });
    double sum = 0;
    for (const auto& [key, total] : sorted) {
        sum += total.ms;
    }
    std::printf("GPU profile: %.2f ms/frame over %llu frames, %zu labels\n", sum / frames,
                static_cast<unsigned long long>(frames), sorted.size());
    for (size_t i = 0; i < std::min<size_t>(sorted.size(), 30); ++i) {
        const auto& [key, total] = sorted[i];
        if (stats_pool) {
            std::printf("  %6.3f ms/frame %5.1f/frame %7.2fM fs  %s\n", total.ms / frames,
                        double(total.segments) / frames,
                        double(total.fs_invocations) / 1e6 / frames, described[key].c_str());
        } else {
            std::printf("  %6.3f ms/frame %5.1f/frame  %s\n", total.ms / frames,
                        double(total.segments) / frames, described[key].c_str());
        }
    }
    totals.clear();
    frames = 0;
}

void GpuFrameTime::Init(const Instance& instance, Scheduler& scheduler) {
    const char* stats = std::getenv("BB_FRAME_STATS");
    const char* off = std::getenv("LBPPC_GPU_TIME");
    if (frame_time_ptr || !stats || stats[0] != '1' || (off && off[0] == '0')) {
        return;
    }
    const auto physical = instance.GetPhysicalDevice();
    const auto families = physical.getQueueFamilyProperties();
    const u32 family = instance.GetGraphicsQueueFamilyIndex();
    const u32 bits = family < families.size() ? families[family].timestampValidBits : 0;
    // The device enables hostQueryReset where offered (vk_instance.cpp).
    const auto chain =
        physical.getFeatures2<vk::PhysicalDeviceFeatures2, vk::PhysicalDeviceVulkan12Features>();
    const bool host_reset = chain.get<vk::PhysicalDeviceVulkan12Features>().hostQueryReset;
    if (!bits || !host_reset) {
        std::printf("GPU time: not measured (%s)\n",
                    !bits ? "the graphics queue has no timestamps" : "no host query reset");
        return;
    }
    frame_time_ptr = new GpuFrameTime(instance, scheduler, bits);
}

GpuFrameTime::GpuFrameTime(const Instance& instance, Scheduler& scheduler_, u32 valid_bits_)
    : device{instance.GetDevice()}, scheduler{&scheduler_}, valid_bits{valid_bits_} {
    const vk::QueryPoolCreateInfo info = {
        .queryType = vk::QueryType::eTimestamp,
        .queryCount = NumPairs * 2,
    };
    auto [result, created] = device.createQueryPoolUnique(info);
    if (result != vk::Result::eSuccess) {
        broken = true;
        std::printf("GPU time: not measured (no query pool)\n");
        return;
    }
    pool = std::move(created);
    device.resetQueryPool(*pool, 0, NumPairs * 2);
    period_ns = instance.GetPhysicalDevice().getProperties().limits.timestampPeriod;
    mask = valid_bits >= 64 ? ~0ull : (1ull << valid_bits) - 1;
    samples.reserve(1024);
    std::printf("GPU time: measured per frame (timestamp period %.2f ns, %u bits)\n", period_ns,
                valid_bits);
}

s64 GpuFrameTime::Signed(u64 a, u64 b) const noexcept {
    // a - b in the timestamps' valid bits, as a signed number (they wrap there).
    const u64 d = (a - b) & mask;
    if (valid_bits < 64 && ((d >> (valid_bits - 1)) & 1)) {
        return s64(d) - s64(mask) - 1;
    }
    return s64(d);
}

void GpuFrameTime::OnBegin(vk::CommandBuffer cmdbuf) {
    std::scoped_lock lock{mutex};
    if (broken) {
        return;
    }
    if (in_use[next_pair]) {
        open_pair = -1; // every pair still waits for the GPU: this submission is not measured
        return;
    }
    open_pair = s32(next_pair);
    in_use[next_pair] = true;
    next_pair = (next_pair + 1) % NumPairs;
    cmdbuf.writeTimestamp2(vk::PipelineStageFlagBits2::eTopOfPipe, *pool, u32(open_pair) * 2);
}

void GpuFrameTime::OnEnd(vk::CommandBuffer cmdbuf) {
    std::scoped_lock lock{mutex};
    if (broken) {
        return;
    }
    if (open_pair < 0) {
        unmeasured_frame = frame;
        return;
    }
    cmdbuf.writeTimestamp2(vk::PipelineStageFlagBits2::eAllCommands, *pool, u32(open_pair) * 2 + 1);
    ended.push_back({u32(open_pair), frame});
    open_pair = -1;
}

void GpuFrameTime::FrameBoundary() {
    std::scoped_lock lock{mutex};
    if (broken) {
        return;
    }
    ++frame;
    Collect();
}

void GpuFrameTime::Collect() {
    while (!ended.empty()) {
        const Ended next = ended.front();
        std::array<u64, 2> stamps{};
        // No wait: a submission the GPU has not finished is read at a later frame.
        const auto result = device.getQueryPoolResults(*pool, next.pair * 2, 2, sizeof(stamps),
                                                       stamps.data(), sizeof(u64),
                                                       vk::QueryResultFlagBits::e64);
        if (result == vk::Result::eNotReady) {
            break;
        }
        if (result != vk::Result::eSuccess) {
            broken = true; // a lost device: no more timestamps
            std::printf("GPU time: stopped (query results %d)\n", int(result));
            return;
        }
        ended.pop_front();
        device.resetQueryPool(*pool, next.pair * 2, 2);
        in_use[next.pair] = false;
        if (next.frame != acc_frame) {
            Finish();
            acc_frame = next.frame;
            acc_ticks = 0;
        }
        const s64 span = Signed(stamps[1], stamps[0]);
        if (span < 0) {
            continue;
        }
        if (!have_prev) {
            acc_ticks += u64(span);
            prev_end = stamps[1];
            have_prev = true;
            continue;
        }
        // The union with the submissions before it: the GPU may start one before the last ends.
        const s64 start = std::max<s64>(Signed(stamps[0], prev_end), 0);
        const s64 end = Signed(stamps[1], prev_end);
        if (end > start) {
            acc_ticks += u64(end - start);
        }
        if (end > 0) {
            prev_end = stamps[1];
        }
    }
    // Every submission of the frame being summed has been read once a later frame has begun.
    if (ended.empty() && acc_frame && acc_frame < frame) {
        Finish();
    }
}

void GpuFrameTime::Finish() {
    if (acc_frame && acc_frame != unmeasured_frame && samples.size() < 8192) {
        samples.push_back(float(double(acc_ticks) * period_ns / 1e6));
    }
    acc_frame = 0;
    acc_ticks = 0;
}

bool GpuFrameTime::TakeWindow(double& mean_ms, double& p99_ms, u32& count) {
    GpuFrameTime* self = frame_time_ptr;
    if (!self) {
        return false;
    }
    std::vector<float> taken;
    {
        std::scoped_lock lock{self->mutex};
        taken.swap(self->samples);
        self->samples.reserve(1024);
    }
    if (taken.empty()) {
        return false;
    }
    double sum = 0;
    for (const float ms : taken) {
        sum += ms;
    }
    std::sort(taken.begin(), taken.end());
    count = u32(taken.size());
    mean_ms = sum / taken.size();
    p99_ms = taken[std::min(taken.size() - 1, taken.size() * 99 / 100)];
    return true;
}

} // namespace Vulkan
