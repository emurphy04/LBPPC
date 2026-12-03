// SPDX-License-Identifier: GPL-2.0-or-later
// lbp3 video recording, GPU side (shim/lbp3_record.h): the presented game image (display buffer
// or upscaler output, or the generated frame) to NV12 at the recording size in a host-visible
// slot buffer, independent of the window and the swapchain.

#pragma once

#include <array>
#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"
#include <vk_mem_alloc.h>

namespace Vulkan {

class Instance;
class Scheduler;

class RecordPass {
public:
    RecordPass(const Instance& instance, Scheduler& scheduler);
    ~RecordPass();

    /// Present thread, for every presented frame in presentation order: `seconds` on the
    /// recording clock. `view` is sampled in ShaderReadOnlyOptimal; `srgb_view`: the view decodes
    /// sRGB. Records the conversion into the scheduler's current command buffer when the frame
    /// is recorded; Submit happens with the scheduler's next flush (`tick`).
    /// lbppc (merge M-R8): `layout` the view's image is in (General for the presented / generated frames).
    void Capture(vk::CommandBuffer cmdbuf, vk::ImageView view, vk::Extent2D size, bool srgb_view,
                 double seconds, vk::ImageLayout layout = vk::ImageLayout::eShaderReadOnlyOptimal);

private:
    void CreatePipeline();
    bool Allocate(u32 width, u32 height);
    void Release();

    const Instance& instance;
    Scheduler& scheduler;
    vk::UniqueSampler sampler;
    vk::UniqueDescriptorSetLayout layout;
    vk::UniquePipelineLayout pipeline_layout;
    vk::UniquePipeline pipeline;
    struct Buffer {
        VkBuffer buffer{};
        VmaAllocation allocation{};
    };
    std::array<Buffer, 8> buffers{};
    u32 width = 0, height = 0, session = 0;
    /// LBP3_RECORD_PROFILE=1: GPU time of the conversion (timestamps per slot), every 5 s.
    vk::UniqueQueryPool queries;
    std::array<bool, 8> timed{};
    double profile_ms = 0.0, profile_period_ns = 1.0, profile_last = 0.0;
    int profile_frames = 0;
};

} // namespace Vulkan
