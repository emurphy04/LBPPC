// SPDX-License-Identifier: GPL-2.0-or-later
// lbppc (0.2.0, M-R13): the LittleBigPlanet 3 half of the temporal upscaler (vk_temporal_upscaler.h): the scene
// profile's trigger, F108/F109 super resolution at the display pass, F114 UI depth, F116 alpha, F51 RESOLVEDCOPY and
// the camera cut reset. Ported from LittleBigPlanet 3 PC (sethlikepie, Emre_exe; GPL-2.0-or-later, their
// vk_temporal_upscaler.cpp at 0b07b21), adapted to LBPPC's camera (LbpCamera: CameraMotion::FrameStep for the cuts)
// and settings. docs/merge/G1-NOTES.md "Temporal upscalers (M-R12)".

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <utility>

#include "bbport_settings.h"
#include "bbport_toggles.h"
#include "video_core/host_shaders/sr_compose_comp.h"
#include "video_core/host_shaders/sr_tail_comp.h"
#include "video_core/renderer_vulkan/scene_profile.h"
#include "video_core/renderer_vulkan/vk_camera_motion.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_platform.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "video_core/renderer_vulkan/vk_temporal_upscaler.h"
#include "video_core/texture_cache/texture_cache.h"

#include <vk_mem_alloc.h>

namespace Vulkan {

namespace {
bool EnvOff(const char* lbppc, const char* lbp3) {
    const char* v = std::getenv(lbppc);
    if (!v) v = std::getenv(lbp3);
    return v && v[0] == '0';
}
} // namespace

void TemporalUpscaler::OnPixelShader(u64 ps_hash) {
    // lbp3: F108: super resolution runs at the display pass (OnDisplayPass); here it only notes this frame's
    // scene colour and depth (and the jitter ends, as for DLAA).
    if (sr_session && profile && ps_hash == trigger_ps && !sr_captured && !done_this_frame) {
        sr_captured = true;
        sr_scene_color = camera_motion.SceneColor();
        sr_scene_depth = camera_motion.Depth();
        // LBPPC_SR_UI_AFTER: the tail can be drawn at the output size when the scene depth can be copied to it (F114's
        // output-size depth: a blit of D32S8; without it the UI would lose its depth test).
        sr_tail_possible = false;
        static const bool sr_debug = [] {
            const char* v = std::getenv("LBPPC_SR_DEBUG"); // 1: no upscale (OnDisplayPass)
            return v && std::atoi(v) == 1;
        }();
        if (SrUiAfterNow() && !sr_debug && sr_scene_color && sr_scene_depth && depth_blit && SrDisplayDepthOn() &&
            Active()) {
            const auto& color = texture_cache.GetImage(sr_scene_color);
            const auto& depth = texture_cache.GetImage(sr_scene_depth);
            sr_scene_address = color.info.guest_address;
            sr_tail_possible = depth.info.pixel_format == vk::Format::eD32SfloatS8Uint &&
                               depth.info.size.width == color.info.size.width &&
                               depth.info.size.height == color.info.size.height;
            static VAddr told = 0;
            if (sr_tail_possible && told != sr_scene_address) {
                told = sr_scene_address;
                std::printf("Upscaler: UI after the upscale: scene colour %#llx (%s %ux%u), scene depth %#llx\n",
                            static_cast<unsigned long long>(sr_scene_address),
                            vk::to_string(color.info.pixel_format).c_str(), color.info.size.width,
                            color.info.size.height, static_cast<unsigned long long>(depth.info.guest_address));
            }
        }
        return;
    }
    if (!profile || sr_session || ps_hash != trigger_ps || done_this_frame || failed) {
        return;
    }
    // Native AA: before the post composite, on the anti-aliased scene colour, written back in place.
    done_this_frame = true;
    scene_color = camera_motion.SceneColor();
    if (!scene_color || !camera_motion.Ready() || !Active()) {
        reset = true;
        return;
    }
    Run();
}

bool TemporalUpscaler::SrUiAfterOn() {
    static const bool on = [] {
        const bool r = !EnvOff("LBPPC_SR_UI_AFTER", "LBP3_SR_UI_AFTER");
        std::printf("Upscaler: UI drawn into the scene colour after the scene: %s (LBPPC_SR_UI_AFTER)\n",
                    r ? "at the output size, after the upscale" : "upscaled with the scene");
        return r;
    }();
    return on;
}

bool TemporalUpscaler::SrUiAfterNow() const {
    return sw_after >= 0 ? sw_after != 0 : SrUiAfterOn();
}

u32 TemporalUpscaler::SrTailDepthMode() const {
    static const u32 mode = [] {
        const char* v = std::getenv("LBPPC_SR_UI_DEPTH");
        const u32 r = v && *v ? u32(std::clamp(std::atoi(v), 0, 3)) : 2u;
        static constexpr const char* names[] = {"the jittered scene depth, nearest", "unjittered, nearest",
                                                "unjittered, colour-guided, with history",
                                                "unjittered, colour-guided, no history"};
        std::printf("Upscaler: UI after the upscale: tail depth %s (LBPPC_SR_UI_DEPTH=%u)\n", names[r], r);
        return r;
    }();
    return sw_depth >= 0 ? u32(std::min(sw_depth, 3)) : mode;
}

u32 TemporalUpscaler::SrTailBack() const {
    static const u32 back = [] {
        const char* v = std::getenv("LBPPC_SR_UI_BACK");
        const u32 r = v && *v ? u32(std::atoi(v)) & 3u : 3u;
        std::printf("Upscaler: UI after the upscale: the tail's depth %s, its colour %s the game's scene "
                    "(LBPPC_SR_UI_BACK=%u)\n", (r & 1) ? "written back to" : "not in", (r & 2) ? "written back to" : "not in",
                    r);
        return r;
    }();
    return sw_back >= 0 ? u32(sw_back) & 3u : back;
}

void TemporalUpscaler::ReadSrUiSwitch() {
    static const char* file = std::getenv("LBPPC_SR_UI_SWITCH");
    if (!file) {
        return;
    }
    int after = -1, depth = -1, back = -1, camera = -1;
    if (FILE* f = std::fopen(file, "r")) {
        char line[128]{};
        if (std::fgets(line, sizeof(line), f)) {
            if (const char* p = std::strstr(line, "after=")) after = std::atoi(p + 6);
            if (const char* p = std::strstr(line, "depth=")) depth = std::atoi(p + 6);
            if (const char* p = std::strstr(line, "back=")) back = std::atoi(p + 5);
            if (const char* p = std::strstr(line, "cam=")) camera = std::atoi(p + 4);
        }
        std::fclose(f);
    }
    if (after != sw_after || depth != sw_depth || back != sw_back || camera != sw_camera) {
        std::printf("Upscaler: UI switch (LBPPC_SR_UI_SWITCH): after %d depth %d back %d cam %d\n", after, depth,
                    back, camera);
        sw_after = after;
        sw_depth = depth;
        sw_back = back;
        sw_camera = camera;
    }
}

void TemporalUpscaler::DestroySrBuffers() {
    for (SrBuffer* b : {&sr_pre_depth, &sr_post_depth, &sr_guest_depth}) {
        if (b->buffer) {
            vmaDestroyBuffer(instance.GetAllocator(), b->buffer, b->allocation);
        }
        *b = {};
    }
}

bool TemporalUpscaler::EnsureSrTailResources(u32 rw, u32 rh) {
    const auto device = instance.GetDevice();
    if (!sr_image) {
        return false;
    }
    if (!sr_tail_pipeline) {
        std::array<vk::DescriptorSetLayoutBinding, 8> bindings{};
        const vk::DescriptorType types[8] = {
            vk::DescriptorType::eSampledImage,  vk::DescriptorType::eSampledImage,  vk::DescriptorType::eStorageImage,
            vk::DescriptorType::eStorageBuffer, vk::DescriptorType::eStorageBuffer, vk::DescriptorType::eStorageBuffer,
            vk::DescriptorType::eStorageImage,  vk::DescriptorType::eStorageImage};
        for (u32 i = 0; i < bindings.size(); ++i) {
            bindings[i] = {.binding = i, .descriptorType = types[i], .descriptorCount = 1,
                           .stageFlags = vk::ShaderStageFlagBits::eCompute};
        }
        sr_tail_desc_layout = Check(device.createDescriptorSetLayoutUnique({
            .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
            .bindingCount = u32(bindings.size()),
            .pBindings = bindings.data(),
        }));
        const vk::PushConstantRange push{.stageFlags = vk::ShaderStageFlagBits::eCompute, .offset = 0,
                                         .size = 4 * sizeof(u32)};
        sr_tail_pipeline_layout = Check(device.createPipelineLayoutUnique({
            .setLayoutCount = 1,
            .pSetLayouts = &*sr_tail_desc_layout,
            .pushConstantRangeCount = 1,
            .pPushConstantRanges = &push,
        }));
        const auto module = CompileSPV(SR_TAIL_COMP, device);
        sr_tail_pipeline = Check(device.createComputePipelineUnique(
            {}, vk::ComputePipelineCreateInfo{
                    .stage = {.stage = vk::ShaderStageFlagBits::eCompute, .module = module, .pName = "main"},
                    .layout = *sr_tail_pipeline_layout,
                }));
        device.destroyShaderModule(module);
    }
    if (sr_pre_image && sr_pre_width == sr_width && sr_pre_height == sr_height && sr_tail_rw == rw &&
        sr_tail_rh == rh) {
        return true;
    }
    if (sr_pre_image || sr_pre_depth.buffer) {
        scheduler.Finish();
    }
    sr_pre_view.reset();
    sr_pre_image = VideoCore::UniqueImage(device, instance.GetAllocator());
    sr_pre_image.Create(vk::ImageCreateInfo{
        .imageType = vk::ImageType::e2D,
        .format = vk::Format::eR8G8B8A8Unorm,
        .extent = {sr_width, sr_height, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = vk::SampleCountFlagBits::e1,
        .tiling = vk::ImageTiling::eOptimal,
        .usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eTransferDst,
        .initialLayout = vk::ImageLayout::eUndefined,
    });
    sr_pre_view = Check(device.createImageViewUnique({
        .image = vk::Image(sr_pre_image),
        .viewType = vk::ImageViewType::e2D,
        .format = vk::Format::eR8G8B8A8Unorm,
        .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
    }));
    DestroySrBuffers();
    const auto make = [&](SrBuffer& b, VkDeviceSize size) {
        const VkBufferCreateInfo buffer_ci{
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size = size,
            .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                     VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        };
        const VmaAllocationCreateInfo alloc_ci{.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        b.size = size;
        return vmaCreateBuffer(instance.GetAllocator(), &buffer_ci, &alloc_ci, &b.buffer, &b.allocation, nullptr) ==
               VK_SUCCESS;
    };
    const VkDeviceSize out_bytes = VkDeviceSize(sr_width) * sr_height * 4;
    if (!make(sr_pre_depth, out_bytes) || !make(sr_post_depth, out_bytes) ||
        !make(sr_guest_depth, VkDeviceSize(rw) * rh * 4)) {
        DestroySrBuffers();
        sr_pre_view.reset();
        sr_pre_image.Destroy();
        sr_pre_width = sr_pre_height = 0;
        std::printf("Upscaler: UI after the upscale: no memory for the tail's helpers\n");
        return false;
    }
    sr_pre_width = sr_width;
    sr_pre_height = sr_height;
    sr_tail_hist_pass = ~0ull - 1;
    sr_tail_rw = rw;
    sr_tail_rh = rh;
    std::printf("Upscaler: UI after the upscale: tail helpers %ux%u (render %ux%u)\n", sr_width, sr_height, rw, rh);
    return true;
}

void TemporalUpscaler::RecordSrTail(vk::CommandBuffer cmdbuf, u32 op, u32 mode, u32 groups_w, u32 groups_h) {
    auto& depth = texture_cache.GetImage(sr_scene_depth);
    auto& color = texture_cache.GetImage(sr_scene_color);
    const vk::ImageView depth_view = CachedView(depth, depth.info.pixel_format, vk::ImageAspectFlagBits::eDepth);
    const vk::ImageView color_view = CachedView(color, color.info.pixel_format, vk::ImageAspectFlagBits::eColor);
    const vk::DescriptorImageInfo depth_info{.imageView = depth_view, .imageLayout = vk::ImageLayout::eGeneral};
    const vk::DescriptorImageInfo color_info{.imageView = color_view, .imageLayout = vk::ImageLayout::eGeneral};
    const vk::DescriptorImageInfo after_info{.imageView = *sr_storage_view, .imageLayout = vk::ImageLayout::eGeneral};
    const vk::DescriptorImageInfo before_info{.imageView = *sr_pre_view, .imageLayout = vk::ImageLayout::eGeneral};
    const vk::DescriptorBufferInfo pre_info{.buffer = sr_pre_depth.buffer, .offset = 0, .range = VK_WHOLE_SIZE};
    const vk::DescriptorBufferInfo post_info{.buffer = sr_post_depth.buffer, .offset = 0, .range = VK_WHOLE_SIZE};
    const vk::DescriptorBufferInfo guest_info{.buffer = sr_guest_depth.buffer, .offset = 0, .range = VK_WHOLE_SIZE};
    const std::array<vk::WriteDescriptorSet, 8> writes{{
        {.dstBinding = 0, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eSampledImage,
         .pImageInfo = &depth_info},
        {.dstBinding = 1, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eSampledImage,
         .pImageInfo = &color_info},
        {.dstBinding = 2, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eStorageImage,
         .pImageInfo = &after_info},
        {.dstBinding = 3, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eStorageBuffer,
         .pBufferInfo = &pre_info},
        {.dstBinding = 4, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eStorageBuffer,
         .pBufferInfo = &post_info},
        {.dstBinding = 5, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eStorageBuffer,
         .pBufferInfo = &guest_info},
        {.dstBinding = 6, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eStorageImage,
         .pImageInfo = &before_info},
        {.dstBinding = 7, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eStorageImage,
         .pImageInfo = &color_info},
    }};
    cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, *sr_tail_pipeline);
    cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, *sr_tail_pipeline_layout, 0, writes);
    struct {
        u32 op, mode;
        float jx, jy;
    } const pc{op, mode, jitter[0], jitter[1]};
    cmdbuf.pushConstants(*sr_tail_pipeline_layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(pc), &pc);
    cmdbuf.dispatch((groups_w + 7) / 8, (groups_h + 7) / 8, 1);
}

void TemporalUpscaler::SrTailWriteBack() {
    // LBPPC_SR_UI_BACK: the game's own render-size scene targets get what the tail drew, as the game drew it there
    // (later readers of the scene colour or depth: the game's photos and thumbnails, the next passes).
    const u32 back = SrTailBack();
    if (!back || !sr_pre_valid || !sr_scene_color || !sr_scene_depth) {
        return;
    }
    auto& depth = texture_cache.GetImage(sr_scene_depth);
    auto& color = texture_cache.GetImage(sr_scene_color);
    const u32 rw = color.info.size.width, rh = color.info.size.height;
    if (rw != sr_tail_rw || rh != sr_tail_rh || depth.info.size.width != rw || depth.info.size.height != rh ||
        color.info.pixel_format != vk::Format::eR8G8B8A8Unorm ||
        !(color.usage_flags & vk::ImageUsageFlagBits::eStorage)) {
        return;
    }
    ++sr_tail_backs;
    scheduler.EndRendering();
    if ((back & 1) && sr_tail_depth) {
        // The tail's depth at its end -> sr_post_depth; where it differs from the depth the tail started with
        // (sr_pre_depth), into the game's depth (depth aspect; its stencil is not written back).
        {
            const auto cmd = scheduler.CommandBuffer();
            const vk::ImageMemoryBarrier2 b{
                .srcStageMask = vk::PipelineStageFlagBits2::eEarlyFragmentTests |
                                vk::PipelineStageFlagBits2::eLateFragmentTests,
                .srcAccessMask = vk::AccessFlagBits2::eDepthStencilAttachmentWrite,
                .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
                .dstAccessMask = vk::AccessFlagBits2::eTransferRead,
                .oldLayout = vk::ImageLayout::eGeneral,
                .newLayout = vk::ImageLayout::eGeneral,
                .image = vk::Image(sr_depth_image),
                .subresourceRange = {vk::ImageAspectFlagBits::eDepth | vk::ImageAspectFlagBits::eStencil, 0, 1, 0, 1},
            };
            cmd.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b});
            const vk::BufferImageCopy region{
                .imageSubresource = {vk::ImageAspectFlagBits::eDepth, 0, 0, 1},
                .imageExtent = {sr_width, sr_height, 1},
            };
            cmd.copyImageToBuffer(vk::Image(sr_depth_image), vk::ImageLayout::eGeneral, sr_post_depth.buffer, region);
            const vk::MemoryBarrier2 m{
                .srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
                .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
                .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
                .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
            };
            cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &m});
        }
        runtime.Transit(&depth, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eComputeShader,
                        vk::AccessFlagBits2::eShaderRead);
        runtime.Transit(&color, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eComputeShader,
                        vk::AccessFlagBits2::eShaderRead);
        runtime.FlushBarriers();
        RecordSrTail(scheduler.CommandBuffer(), 1, 0, rw, rh);
        {
            const vk::MemoryBarrier2 m{
                .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader,
                .srcAccessMask = vk::AccessFlagBits2::eShaderWrite,
                .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
                .dstAccessMask = vk::AccessFlagBits2::eTransferRead,
            };
            scheduler.CommandBuffer().pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &m});
        }
        runtime.Transit(&depth, vk::ImageLayout::eTransferDstOptimal, vk::PipelineStageFlagBits2::eTransfer,
                        vk::AccessFlagBits2::eTransferWrite);
        runtime.FlushBarriers();
        const vk::BufferImageCopy region{
            .imageSubresource = {vk::ImageAspectFlagBits::eDepth, 0, 0, 1},
            .imageExtent = {rw, rh, 1},
        };
        scheduler.CommandBuffer().copyBufferToImage(sr_guest_depth.buffer, depth.GetImage(),
                                                    vk::ImageLayout::eTransferDstOptimal, region);
    }
    if (back & 2) {
        // The tail's colour: sr_image (after) minus sr_pre_image (before), box-averaged into the game's scene colour.
        runtime.Transit(&depth, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eComputeShader,
                        vk::AccessFlagBits2::eShaderRead);
        runtime.Transit(&color, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eComputeShader,
                        vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite);
        runtime.FlushBarriers();
        RecordSrTail(scheduler.CommandBuffer(), 2, 0, rw, rh);
    }
    if (sr_tail_backs == 1) {
        std::printf("Upscaler: UI after the upscale: the tail written back into the game's scene (%s%s)\n",
                    (back & 1) ? "depth " : "", (back & 2) ? "colour" : "");
    }
}

void TemporalUpscaler::OnSrTail() {
    // The scene is complete (the trigger noted its colour and depth, LbpEndScene took the camera): upscale it now, and
    // let the tail draw into the result (RedirectColor / RedirectDepth) instead of the render-size scene colour.
    done_this_frame = true;
    sr_captured = false;
    sr_tail_possible = false;
    scene_color = sr_scene_color;
    if (!scene_color || !sr_scene_depth || !camera_motion.Ready() || !Active()) {
        reset = true;
        return;
    }
    sr_tail_upscale = true;
    Run();
    sr_tail_upscale = false;
    if (!sr_tail) {
        return; // not dispatched: the tail draws into the scene colour; the display pass shows it unscaled
    }
    // F114's output-size depth is copied again from the scene depth at the tail's first depth pass.
    sr_depth_pass = ~0ull;
    sr_tail_depth = false;
    // The upscaled image before the tail (sr_pre_image): the guide of the tail's depth (LBPPC_SR_UI_DEPTH=2) and,
    // against the image after the tail, what the tail drew (LBPPC_SR_UI_BACK).
    sr_pre_valid = false;
    {
        const auto& color = texture_cache.GetImage(sr_scene_color);
        if ((SrTailDepthMode() != 0 || SrTailBack()) &&
            EnsureSrTailResources(color.info.size.width, color.info.size.height)) {
            scheduler.EndRendering();
            const auto cmd = scheduler.CommandBuffer();
            vk::ImageMemoryBarrier2 b{
                .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
                .srcAccessMask = vk::AccessFlagBits2::eNone,
                .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
                .dstAccessMask = vk::AccessFlagBits2::eTransferWrite,
                .oldLayout = vk::ImageLayout::eUndefined,
                .newLayout = vk::ImageLayout::eGeneral,
                .image = vk::Image(sr_pre_image),
                .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
            };
            cmd.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b});
            const vk::ImageCopy region{
                .srcSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
                .dstSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
                .extent = {sr_width, sr_height, 1},
            };
            cmd.copyImage(vk::Image(sr_image), vk::ImageLayout::eGeneral, vk::Image(sr_pre_image),
                          vk::ImageLayout::eGeneral, region);
            b.srcStageMask = vk::PipelineStageFlagBits2::eTransfer;
            b.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
            b.dstStageMask = vk::PipelineStageFlagBits2::eComputeShader;
            b.dstAccessMask = vk::AccessFlagBits2::eShaderRead;
            b.oldLayout = vk::ImageLayout::eGeneral;
            cmd.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b});
            // The tail draws into sr_image after this copy read it.
            const vk::MemoryBarrier2 m{
                .srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
                .srcAccessMask = vk::AccessFlagBits2::eNone,
                .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                .dstAccessMask = vk::AccessFlagBits2::eNone,
            };
            cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &m});
            sr_pre_valid = true;
        }
    }
    if (++sr_tails == 1 || sr_tails % 3600 == 0) {
        std::printf("Upscaler: UI after the upscale: tail %llu (%llu passes drawn at %ux%u so far)\n",
                    static_cast<unsigned long long>(sr_tails), static_cast<unsigned long long>(sr_tail_passes),
                    sr_width, sr_height);
    }
    // LBPPC_UI_HUDLESS_DUMP=1 with the presenter's frame dump: the upscaled image before the tail (tailpre) and at the
    // display pass (tailpost); they differ where the tail drew. Numbers only.
    static const bool dump_on = [] {
        const char* env = std::getenv("LBPPC_UI_HUDLESS_DUMP");
        return env && env[0] == '1';
    }();
    static const char* trigger = std::getenv("BB_FRAME_DUMP_TRIGGER");
    static int remaining = 0, index = 0;
    sr_tail_dump = -1;
    if (dump_on && trigger) {
        std::error_code ec;
        if (remaining == 0 && std::filesystem::exists(trigger, ec)) {
            const char* count = std::getenv("BB_FRAME_DUMP_COUNT");
            remaining = count ? std::max(1, std::atoi(count)) : 1;
            index = 0;
        }
        if (remaining > 0) {
            --remaining;
            sr_tail_dump = index++;
            scheduler.EndRendering();
            DumpSrImage(sr_tail_dump, "tailpre");
        }
    }
}

void TemporalUpscaler::FinishSrTail() {
    sr_tail = false;
    scheduler.EndRendering();
    const vk::ImageMemoryBarrier2 b{
        .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .dstAccessMask = vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eTransferRead,
        .oldLayout = vk::ImageLayout::eGeneral,
        .newLayout = vk::ImageLayout::eGeneral,
        .image = vk::Image(sr_image),
        .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
    };
    scheduler.CommandBuffer().pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b});
    SrTailWriteBack();
    sr_pre_valid = false;
}

bool TemporalUpscaler::SrTwoScenesOn() {
    static const bool on = !EnvOff("LBPPC_SR_UI_TWO_SCENES", "LBP3_SR_UI_TWO_SCENES");
    return on;
}

void TemporalUpscaler::EndSrTailEarly() {
    FinishSrTail();
    sr_tail_dump = -1;
    sr_tail_depth = false;
    sr_depth_pass = ~0ull; // the display pass's UI tests the second scene's depth, not this tail's
    // The display pass upscales the scene colour as it is then (OnDisplayPass).
    sr_captured = true;
    done_this_frame = false;
    static u32 told = 0;
    if (++told <= 3) {
        std::printf("Upscaler: UI after the upscale: a second scene in one frame (a fade between backdrops): its UI is "
                    "upscaled with it this frame\n");
    }
}

void TemporalUpscaler::OnDisplayPass() {
    ++display_passes; // F114: the scene depth copy is refreshed once per display pass
    sr_redirect = false;
    if (sr_tail) {
        // LBPPC_SR_UI_AFTER: the tail is drawn: the display pass reads the upscaled image with it.
        FinishSrTail();
        if (sr_tail_dump >= 0) {
            DumpSrImage(sr_tail_dump, "tailpost");
            sr_tail_dump = -1;
        }
        sr_redirect = true;
        return;
    }
    if (!sr_session || !profile || failed || done_this_frame) {
        return;
    }
    done_this_frame = true; // OnFrameStart (same draw, after this) starts the next frame
    const bool captured = std::exchange(sr_captured, false);
    // LBPPC_SR_DEBUG=1: no upscale (the game's own bilinear display pass).
    static const int sr_debug = [] {
        const char* v = std::getenv("LBPPC_SR_DEBUG");
        return v ? std::atoi(v) : 0;
    }();
    if (sr_debug == 1) {
        return;
    }
    scene_color = sr_scene_color;
    if (!captured || !scene_color || !sr_scene_depth || !camera_motion.Ready() || !Active()) {
        reset = true;
        return;
    }
    Run();
}

bool TemporalUpscaler::SrDisplayOn() {
    static const bool on = [] {
        const bool r = !EnvOff("LBPPC_F109_SRDISPLAY", "LBP3_F109_SRDISPLAY");
        return r;
    }();
    return on;
}

bool TemporalUpscaler::SrDisplayDepthOn() {
    static const bool on = !EnvOff("LBPPC_F114_UIDEPTH", "LBP3_F114_UIDEPTH");
    return on;
}

bool TemporalUpscaler::SrDisplayDepth(VideoCore::ImageId depth_id, u32 out_w, u32 out_h, Target& target) {
    if (!sr_session || !depth_id || !depth_blit || !SrDisplayDepthOn()) {
        return false;
    }
    auto& source = texture_cache.GetImage(depth_id);
    const u32 sw = source.info.size.width, sh = source.info.size.height;
    const vk::Format format = source.info.pixel_format;
    if ((sw >= out_w && sh >= out_h) || format != vk::Format::eD32SfloatS8Uint) {
        return false;
    }
    const auto device = instance.GetDevice();
    if (!sr_depth_image || sr_depth_width != out_w || sr_depth_height != out_h || sr_depth_format != format) {
        scheduler.Finish();
        sr_depth_view.reset();
        sr_depth_image = VideoCore::UniqueImage(device, instance.GetAllocator());
        sr_depth_image.Create(vk::ImageCreateInfo{
            .imageType = vk::ImageType::e2D,
            .format = format,
            .extent = {out_w, out_h, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = vk::SampleCountFlagBits::e1,
            .tiling = vk::ImageTiling::eOptimal,
            .usage = vk::ImageUsageFlagBits::eDepthStencilAttachment | vk::ImageUsageFlagBits::eTransferDst |
                     vk::ImageUsageFlagBits::eTransferSrc,
            .initialLayout = vk::ImageLayout::eUndefined,
        });
        sr_depth_view = Check(device.createImageViewUnique({
            .image = vk::Image(sr_depth_image),
            .viewType = vk::ImageViewType::e2D,
            .format = format,
            .subresourceRange = {vk::ImageAspectFlagBits::eDepth | vk::ImageAspectFlagBits::eStencil, 0, 1, 0, 1},
        }));
        sr_depth_width = out_w;
        sr_depth_height = out_h;
        sr_depth_format = format;
        sr_depth_pass = ~0ull;
        std::printf("Upscaler: F114 UIDEPTH output-size scene depth %ux%u (scene depth %ux%u)\n", out_w, out_h,
                    sw, sh);
    }
    if (sr_depth_pass != display_passes || sr_depth_src != depth_id) {
        // Once per display pass: the scene depth is final (the UI passes do not write it).
        sr_depth_pass = display_passes;
        sr_depth_src = depth_id;
        ++sr_depth_copies;
        scheduler.EndRendering();
        // LBPPC_SR_UI_AFTER: the tail's depth (LBPPC_SR_UI_DEPTH 1-3: unjittered, sr_tail.comp op 0 into
        // sr_pre_depth, copied over the blit's depth below; the stencil stays the blit's).
        const bool tail = sr_tail && depth_id == sr_scene_depth && sr_pre_valid;
        const u32 tail_mode = tail ? SrTailDepthMode() : 0u;
        if (tail_mode != 0) {
            auto& color = texture_cache.GetImage(sr_scene_color);
            runtime.Transit(&source, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eComputeShader,
                            vk::AccessFlagBits2::eShaderRead);
            runtime.Transit(&color, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eComputeShader,
                            vk::AccessFlagBits2::eShaderRead);
            runtime.FlushBarriers();
            // Mode 2's history: sr_pre_depth holds the previous frame's tail depth of this mode.
            const bool history = tail_mode == 2 && sr_tail_hist_pass + 1 == display_passes;
            const vk::MemoryBarrier2 last{
                .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eTransfer,
                .srcAccessMask = vk::AccessFlagBits2::eShaderWrite | vk::AccessFlagBits2::eTransferWrite,
                .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
                .dstAccessMask = vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite,
            };
            scheduler.CommandBuffer().pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &last});
            RecordSrTail(scheduler.CommandBuffer(), 0, tail_mode | (history ? 16u : 0u), out_w, out_h);
            sr_tail_hist_pass = tail_mode == 2 ? display_passes : ~0ull - 1;
            const vk::MemoryBarrier2 m{
                .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader,
                .srcAccessMask = vk::AccessFlagBits2::eShaderWrite,
                .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
                .dstAccessMask = vk::AccessFlagBits2::eTransferRead,
            };
            scheduler.CommandBuffer().pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &m});
        } else if (tail) {
            sr_tail_hist_pass = ~0ull - 1; // sr_pre_depth gets the blit's depth (no history for mode 2)
        }
        runtime.Transit(&source, vk::ImageLayout::eTransferSrcOptimal, vk::PipelineStageFlagBits2::eTransfer,
                        vk::AccessFlagBits2::eTransferRead);
        runtime.FlushBarriers();
        const auto cmd = scheduler.CommandBuffer();
        const vk::ImageAspectFlags aspect = vk::ImageAspectFlagBits::eDepth | vk::ImageAspectFlagBits::eStencil;
        const vk::ImageSubresourceRange range{aspect, 0, 1, 0, 1};
        vk::ImageMemoryBarrier2 barrier{
            .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .srcAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
            .dstAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .oldLayout = vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eTransferDstOptimal,
            .image = vk::Image(sr_depth_image),
            .subresourceRange = range,
        };
        cmd.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &barrier});
        // Nearest, depth and stencil (the game's UI tests both against the scene's).
        const vk::ImageBlit region{
            .srcSubresource = {aspect, 0, 0, 1},
            .srcOffsets = std::array{vk::Offset3D{0, 0, 0}, vk::Offset3D{s32(sw), s32(sh), 1}},
            .dstSubresource = {aspect, 0, 0, 1},
            .dstOffsets = std::array{vk::Offset3D{0, 0, 0}, vk::Offset3D{s32(out_w), s32(out_h), 1}},
        };
        cmd.blitImage(vk::Image(source.backing->image), vk::ImageLayout::eTransferSrcOptimal,
                      vk::Image(sr_depth_image), vk::ImageLayout::eTransferDstOptimal, region, vk::Filter::eNearest);
        barrier.srcStageMask = vk::PipelineStageFlagBits2::eTransfer;
        barrier.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
        barrier.dstStageMask =
            vk::PipelineStageFlagBits2::eEarlyFragmentTests | vk::PipelineStageFlagBits2::eLateFragmentTests;
        barrier.dstAccessMask =
            vk::AccessFlagBits2::eDepthStencilAttachmentRead | vk::AccessFlagBits2::eDepthStencilAttachmentWrite;
        barrier.oldLayout = vk::ImageLayout::eTransferDstOptimal;
        barrier.newLayout = vk::ImageLayout::eGeneral;
        if (tail) {
            barrier.dstStageMask |= vk::PipelineStageFlagBits2::eTransfer;
            barrier.dstAccessMask |= vk::AccessFlagBits2::eTransferRead | vk::AccessFlagBits2::eTransferWrite;
        }
        cmd.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &barrier});
        if (tail) {
            // Mode 1/2: the computed depth over the blit's; mode 0: the blit's depth kept as the tail's start
            // (sr_pre_depth, for the write-back's "did the tail change it").
            const vk::BufferImageCopy region{
                .imageSubresource = {vk::ImageAspectFlagBits::eDepth, 0, 0, 1},
                .imageExtent = {out_w, out_h, 1},
            };
            if (tail_mode != 0) {
                cmd.copyBufferToImage(sr_pre_depth.buffer, vk::Image(sr_depth_image), vk::ImageLayout::eGeneral,
                                      region);
            } else {
                cmd.copyImageToBuffer(vk::Image(sr_depth_image), vk::ImageLayout::eGeneral, sr_pre_depth.buffer,
                                      region);
            }
            const vk::MemoryBarrier2 m{
                .srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
                .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
                .dstStageMask = vk::PipelineStageFlagBits2::eEarlyFragmentTests |
                                vk::PipelineStageFlagBits2::eLateFragmentTests |
                                vk::PipelineStageFlagBits2::eComputeShader,
                .dstAccessMask = vk::AccessFlagBits2::eDepthStencilAttachmentRead |
                                 vk::AccessFlagBits2::eDepthStencilAttachmentWrite |
                                 vk::AccessFlagBits2::eShaderRead,
            };
            cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &m});
        }
        if (sr_depth_copies == 1) {
            std::printf("Upscaler: F114 UIDEPTH: display-buffer UI passes test an output-size scene depth\n");
        }
    }
    target = {*sr_depth_view, vk::ImageLayout::eGeneral, out_w, out_h, false};
    return true;
}

void TemporalUpscaler::OnResolveTarget(u64 ps_hash, VideoCore::ImageId color) {
    // LBP3 SMAA blend (scene_profile.h): before the upscale, in the frame's scene.
    if (profile && !done_this_frame && ps_hash == 0x8e1db4f9563309a5ull) {
        resolve_copy = color;
    }
}

bool TemporalUpscaler::ResolvedCopyOn() {
    static const bool on = SceneProfile::UpscaleProfile() && !EnvOff("LBPPC_RESOLVED_COPY", "LBP3_RESOLVED_COPY");
    return on;
}

void TemporalUpscaler::CameraCutReset() {
    // lbp3 F90 CUTRESET (their thresholds): the history starts over when the camera jumps: moved more than 150
    // units and 6 times its last step, or turned more than 6 degrees and 6 times its last turn. LbpCamera's own
    // cut (no matching draws) already ends the motion (CameraMotion::Ready false). LBPPC_UPSCALE_CUTRESET=0 off.
    static const bool on = !EnvOff("LBPPC_UPSCALE_CUTRESET", "LBP3_UPSCALE_CUTRESET");
    float move = 0.0f, turn = 0.0f;
    if (!on || !camera_motion.FrameStep(move, turn)) {
        cut_last_move = cut_last_turn = 0.0f;
        return;
    }
    const bool cut = (move > 150.0f && move > 6.0f * cut_last_move) ||
                     (turn > 6.0f && turn > 6.0f * std::max(cut_last_turn, 0.1f));
    if (cut) {
        if (!reset && (++cut_resets <= 200 || cut_resets % 100 == 0)) {
            std::printf("Upscaler: camera cut %u (moved %.1f, turned %.2f deg; last step %.1f, %.2f deg): history "
                        "reset\n",
                        cut_resets, move, turn, cut_last_move, cut_last_turn);
        }
        reset = true;
    }
    cut_last_move = move;
    cut_last_turn = turn;
}

void TemporalUpscaler::RecordSrCompose(vk::CommandBuffer cmdbuf, vk::ImageView output, vk::ImageView scene_view,
                                       u32 w, u32 h, u32 ow, u32 oh) {
    const auto device = instance.GetDevice();
    if (!sr_pipeline) {
        const std::array<vk::DescriptorSetLayoutBinding, 4> bindings{{
            {.binding = 0, .descriptorType = vk::DescriptorType::eStorageImage, .descriptorCount = 1,
             .stageFlags = vk::ShaderStageFlagBits::eCompute},
            {.binding = 1, .descriptorType = vk::DescriptorType::eStorageImage, .descriptorCount = 1,
             .stageFlags = vk::ShaderStageFlagBits::eCompute},
            {.binding = 2, .descriptorType = vk::DescriptorType::eSampledImage, .descriptorCount = 1,
             .stageFlags = vk::ShaderStageFlagBits::eCompute},
            {.binding = 3, .descriptorType = vk::DescriptorType::eSampledImage, .descriptorCount = 1,
             .stageFlags = vk::ShaderStageFlagBits::eCompute},
        }};
        sr_desc_layout = Check(device.createDescriptorSetLayoutUnique({
            .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
            .bindingCount = u32(bindings.size()),
            .pBindings = bindings.data(),
        }));
        const vk::PushConstantRange push{.stageFlags = vk::ShaderStageFlagBits::eCompute, .offset = 0,
                                         .size = 4 * sizeof(u32)};
        sr_pipeline_layout = Check(device.createPipelineLayoutUnique({
            .setLayoutCount = 1,
            .pSetLayouts = &*sr_desc_layout,
            .pushConstantRangeCount = 1,
            .pPushConstantRanges = &push,
        }));
        const auto module = CompileSPV(SR_COMPOSE_COMP, device);
        sr_pipeline = Check(device.createComputePipelineUnique(
            {}, vk::ComputePipelineCreateInfo{
                    .stage = {.stage = vk::ShaderStageFlagBits::eCompute, .module = module, .pName = "main"},
                    .layout = *sr_pipeline_layout,
                }));
        device.destroyShaderModule(module);
    }
    if (!sr_image || sr_width != ow || sr_height != oh) {
        if (sr_image) {
            scheduler.WaitSubmitted();
        }
        sr_views.clear();
        sr_storage_view.reset();
        sr_image = VideoCore::UniqueImage(device, instance.GetAllocator());
        sr_image.Create(vk::ImageCreateInfo{
            .flags = vk::ImageCreateFlagBits::eMutableFormat,
            .imageType = vk::ImageType::e2D,
            .format = vk::Format::eR8G8B8A8Unorm,
            .extent = {ow, oh, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = vk::SampleCountFlagBits::e1,
            .tiling = vk::ImageTiling::eOptimal,
            .usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled |
                     vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferSrc,
            .initialLayout = vk::ImageLayout::eUndefined,
        });
        const vk::ImageViewUsageCreateInfo usage{.usage = vk::ImageUsageFlagBits::eStorage};
        sr_storage_view = Check(device.createImageViewUnique({
            .pNext = &usage,
            .image = vk::Image(sr_image),
            .viewType = vk::ImageViewType::e2D,
            .format = vk::Format::eR8G8B8A8Unorm,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        }));
        sr_width = ow;
        sr_height = oh;
        std::printf("Upscaler: F108 output image %ux%u (render %ux%u)\n", ow, oh, w, h);
    }
    const auto barrier = [&](vk::ImageLayout old_layout, vk::PipelineStageFlags2 src, vk::AccessFlags2 src_access,
                             vk::PipelineStageFlags2 dst, vk::AccessFlags2 dst_access) {
        const vk::ImageMemoryBarrier2 b{
            .srcStageMask = src,
            .srcAccessMask = src_access,
            .dstStageMask = dst,
            .dstAccessMask = dst_access,
            .oldLayout = old_layout,
            .newLayout = vk::ImageLayout::eGeneral,
            .image = vk::Image(sr_image),
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        };
        cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b});
    };
    // The previous frame's reads (display pass) are done before the overwrite.
    barrier(vk::ImageLayout::eUndefined, vk::PipelineStageFlagBits2::eAllCommands, vk::AccessFlagBits2::eNone,
            vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderWrite);
    const vk::MemoryBarrier2 output_done{
        .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .srcAccessMask = vk::AccessFlagBits2::eShaderWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
    };
    cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &output_done});
    const vk::DescriptorImageInfo out_info{.imageView = output, .imageLayout = vk::ImageLayout::eGeneral};
    const vk::DescriptorImageInfo result_info{.imageView = *sr_storage_view,
                                              .imageLayout = vk::ImageLayout::eGeneral};
    const vk::DescriptorImageInfo scene_info{.imageView = scene_view, .imageLayout = vk::ImageLayout::eGeneral};
    const vk::DescriptorImageInfo motion_info{.imageView = *motion_view, .imageLayout = vk::ImageLayout::eGeneral};
    const std::array<vk::WriteDescriptorSet, 4> writes{{
        {.dstBinding = 0, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eStorageImage,
         .pImageInfo = &out_info},
        {.dstBinding = 1, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eStorageImage,
         .pImageInfo = &result_info},
        {.dstBinding = 2, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eSampledImage,
         .pImageInfo = &scene_info},
        {.dstBinding = 3, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eSampledImage,
         .pImageInfo = &motion_info},
    }};
    // LBPPC_SR_DEBUG=2: the redirect without the upscaler; menu debug view: the motion vectors.
    static const int sr_debug = [] {
        const char* v = std::getenv("LBPPC_SR_DEBUG");
        return v ? std::atoi(v) : 0;
    }();
    const u32 mode = sr_debug == 2                                                   ? 3u
                     : BbSettings::Get().debug_view == BbSettings::DebugMotion ? 2u
                                                                                 : 0u;
    // lbp3 F116 SRALPHA (LBPPC_F116_SRALPHA, default 2): the scene alpha (the game's distortion mask) read
    // unjittered and upsampled with the upscaled RGB as the guide.
    static const u32 alpha_mode = [] {
        const char* v = std::getenv("LBPPC_F116_SRALPHA");
        return v ? u32(std::atoi(v)) : 2u;
    }();
    cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, *sr_pipeline);
    cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, *sr_pipeline_layout, 0, writes);
    struct {
        u32 mode, alpha_mode;
        float jx, jy;
    } const pc{mode, alpha_mode, jitter[0], jitter[1]};
    cmdbuf.pushConstants(*sr_pipeline_layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(pc), &pc);
    cmdbuf.dispatch((ow + 7) / 8, (oh + 7) / 8, 1);
    // (LBPPC_SR_UI_AFTER: the tail's draws blend into it as a colour attachment first.)
    barrier(vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eComputeShader,
            vk::AccessFlagBits2::eShaderWrite, vk::PipelineStageFlagBits2::eAllCommands,
            vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eColorAttachmentRead |
                vk::AccessFlagBits2::eColorAttachmentWrite | vk::AccessFlagBits2::eTransferRead);
    sr_source = scene_color;
    if (sr_tail_upscale) {
        sr_tail = true; // the display pass (OnDisplayPass) starts the redirect after the tail
    } else {
        sr_redirect = true;
    }
    if (++sr_runs == 1 || sr_runs % 3600 == 0) {
        std::printf("Upscaler: F108 super resolution %ux%u -> %ux%u, run %llu (jitter %.3f %.3f)\n", w, h, ow, oh,
                    static_cast<unsigned long long>(sr_runs), jitter[0], jitter[1]);
    }
}

} // namespace Vulkan
