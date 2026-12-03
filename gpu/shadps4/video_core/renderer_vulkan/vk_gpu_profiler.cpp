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

} // namespace Vulkan
