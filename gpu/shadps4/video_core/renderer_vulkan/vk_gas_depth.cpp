// SPDX-License-Identifier: GPL-2.0-or-later
// lbppc gas (T3, "gas drawn in front of Sackboy / the front layer", docs/merge/G1-NOTES.md "Gas in front of
// Sackboy"). LBP3 draws its gas clouds (DrawGasClouds: the front and back face passes ps 680522e4 / 6931948a with a
// depth test, then the 960x540 march ps f790 that fades by (sampled depth - fragment z)) against the depth of its
// velocity pass (vs ed24e101 at 0x1078938000), not against the scene depth (0x1071478000). The velocity pass draws
// the level's things but no creature: Sackboy and the other creatures (vs 95fc9845) go into the scene depth only, and
// their fuzz shells test the velocity depth without writing it. Measured (numbers only): at the gas, 4-30 % of the
// drawn pixels of level frames have the scene depth nearer than the gas depth, in creature-shaped blobs at 40-60
// units; in some frames a near plane covering the whole picture. The gas had nothing to hide behind there.
//
// Before the first gas face pass of a frame, the scene depth is drawn into the gas depth where it is nearer (depth
// test LESS, a full-screen triangle exporting the sampled scene depth; zero, which the scene never drew, is left
// out). LBPPC_GAS_SCENE_DEPTH=0: not (as before). Scene proxies (reduced rendering) are left as they are.
//
// Diagnostics, off by default: LBPPC_GAS_DUMP=<every n-th frame>[,<samples>] dumps, in a sampled frame, the gas and
// scene depths at the first face pass (before the merge), the gas depth at the march ("after"), and at the gas
// composite (ps ebb656d6) the two full-res gas targets and the march target, to LBPPC_GAS_DUMP_DIR or BB_DUMP_DIR
// (gas_<sample>_<tag>_<address>_<W>x<H>.raw; depth f32). LBPPC_GAS_AB=1: samples in threes two frames apart, the
// first and last drawn without the merge (A/B on the same scene; out/tools/gasab3.py reads them).

#include <array>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <vector>

#include "video_core/host_shaders/fs_tri_vert.h"
#include "video_core/host_shaders/gas_depth_merge_frag.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_platform.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "video_core/texture_cache/texture_cache.h"

namespace Vulkan {

namespace {
constexpr u64 kMainVs = 0x8af210a5e06f1b3eull;     // scene: characters' things, the camera's main shader
constexpr u64 kLevelVs = 0x9d4e1cf1010b7667ull;    // scene: level geometry
constexpr u64 kCreatureVs = 0x95fc9845f4fb945cull; // scene: Sackboy and the other creatures
constexpr u64 kGasFrontPs = 0x680522e4fad54825ull;
constexpr u64 kGasBackPs = 0x6931948a3dbda21full;
constexpr u64 kGasMarchPs = 0xf790c0f92f865e6dull;
constexpr u64 kGasCompositePs = 0xebb656d6240b4b34ull;

// Made once and kept for the session (the process ends without tearing the device down).
struct GasMergeObjects {
    vk::ShaderModule vert{}, frag{};
    vk::DescriptorSetLayout set_layout{};
    vk::PipelineLayout layout{};
    std::vector<std::pair<vk::Format, vk::Pipeline>> pipelines;
};

GasMergeObjects& Objects(const Instance& instance) {
    static GasMergeObjects objects = [&] {
        const auto device = instance.GetDevice();
        GasMergeObjects o;
        o.vert = CompileSPV(FS_TRI_VERT, device);
        o.frag = CompileSPV(GAS_DEPTH_MERGE_FRAG, device);
        const vk::DescriptorSetLayoutBinding binding{0, vk::DescriptorType::eSampledImage, 1,
                                                     vk::ShaderStageFlagBits::eFragment};
        o.set_layout = Check(device.createDescriptorSetLayout({
            .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
            .bindingCount = 1,
            .pBindings = &binding,
        }));
        o.layout = Check(device.createPipelineLayout({.setLayoutCount = 1, .pSetLayouts = &o.set_layout}));
        return o;
    }();
    return objects;
}

vk::Pipeline MergePipeline(const Instance& instance, GasMergeObjects& o, vk::Format format) {
    for (const auto& [f, p] : o.pipelines) {
        if (f == format) return p;
    }
    const vk::PipelineInputAssemblyStateCreateInfo input_assembly{.topology = vk::PrimitiveTopology::eTriangleList};
    const vk::PipelineMultisampleStateCreateInfo multisampling{.rasterizationSamples = vk::SampleCountFlagBits::e1};
    // Nearer only: the gas depth keeps what is already nearer there.
    const vk::PipelineDepthStencilStateCreateInfo depth_state{
        .depthTestEnable = true,
        .depthWriteEnable = true,
        .depthCompareOp = vk::CompareOp::eLess,
    };
    const std::array dynamic_states{vk::DynamicState::eViewportWithCount, vk::DynamicState::eScissorWithCount};
    const vk::PipelineDynamicStateCreateInfo dynamic_info{.dynamicStateCount = u32(dynamic_states.size()),
                                                          .pDynamicStates = dynamic_states.data()};
    const std::array stages{
        vk::PipelineShaderStageCreateInfo{.stage = vk::ShaderStageFlagBits::eVertex, .module = o.vert, .pName = "main"},
        vk::PipelineShaderStageCreateInfo{.stage = vk::ShaderStageFlagBits::eFragment, .module = o.frag, .pName = "main"},
    };
    const vk::PipelineRenderingCreateInfo rendering{.depthAttachmentFormat = format};
    const vk::PipelineColorBlendStateCreateInfo color_blending{};
    const vk::PipelineViewportStateCreateInfo viewport_info{};
    const vk::PipelineVertexInputStateCreateInfo vertex_input{};
    const vk::PipelineRasterizationStateCreateInfo raster{.lineWidth = 1.f};
    const auto pipeline = Check(instance.GetDevice().createGraphicsPipeline(VK_NULL_HANDLE, {
        .pNext = &rendering,
        .stageCount = u32(stages.size()),
        .pStages = stages.data(),
        .pVertexInputState = &vertex_input,
        .pInputAssemblyState = &input_assembly,
        .pViewportState = &viewport_info,
        .pRasterizationState = &raster,
        .pMultisampleState = &multisampling,
        .pDepthStencilState = &depth_state,
        .pColorBlendState = &color_blending,
        .pDynamicState = &dynamic_info,
        .layout = o.layout,
    }));
    o.pipelines.emplace_back(format, pipeline);
    return pipeline;
}

u64 StageHash(const GraphicsPipeline* pipeline, Shader::SwStage stage) {
    const auto* info = pipeline->GetStages()[u32(stage)];
    return info ? info->pgm_hash : 0;
}
} // namespace

bool Rasterizer::GasSceneDepthOn() {
    static const bool on = [] {
        const char* env = std::getenv("LBPPC_GAS_SCENE_DEPTH");
        const bool value = !(env && env[0] == '0');
        std::printf("Gas scene depth: %s (LBPPC_GAS_SCENE_DEPTH): the gas is %s\n", value ? "on" : "off",
                    value ? "hidden behind the scene depth too (Sackboy, creatures)"
                          : "tested against the velocity pass's depth alone (as before)");
        return value;
    }();
    return on;
}

void Rasterizer::GasDepthBeforeDraw(const GraphicsPipeline* pipeline, bool depth_write) {
    if (!db_desc.first || !GasSceneDepthOn()) return;
    const u64 vs_hash = StageHash(pipeline, Shader::SwStage::Vertex);
    if ((vs_hash == kMainVs || vs_hash == kLevelVs || vs_hash == kCreatureVs) && depth_write) {
        gas_scene_depth = db_desc.first;
        gas_scene_frame = gas_frame;
        return;
    }
    const u64 ps_hash = StageHash(pipeline, Shader::SwStage::Fragment);
    if ((ps_hash != kGasFrontPs && ps_hash != kGasBackPs) || gas_merged_frame == gas_frame) return;
    gas_merged_frame = gas_frame;
    // Only this frame's scene depth (an older id may name an image since freed).
    if (gas_scene_depth && gas_scene_frame == gas_frame && gas_scene_depth != db_desc.first &&
        gas_ab_off_frame != gas_frame) {
        MergeGasDepth(db_desc.first, gas_scene_depth);
    }
}

void Rasterizer::MergeGasDepth(VideoCore::ImageId gas_id, VideoCore::ImageId scene_id) {
    static u64 merges = 0, skipped = 0;
    auto& gas = texture_cache.GetImage(gas_id);
    auto& scene = texture_cache.GetImage(scene_id);
    const auto gas_format = gas.backing->image.image_ci.format;
    const auto scene_format = scene.backing->image.image_ci.format;
    // Scene proxies (reduced rendering) hold the current depth elsewhere; a multisampled depth is not sampled here.
    if (gas.scene_proxy || scene.scene_proxy || gas.info.num_samples != 1 || scene.info.num_samples != 1 ||
        !(gas.aspect_mask & vk::ImageAspectFlagBits::eDepth) || !(scene.aspect_mask & vk::ImageAspectFlagBits::eDepth)) {
        if (skipped++ < 4) {
            std::printf("Gas scene depth: not merged (gas %#llx %ux%u proxy %d, scene %#llx %ux%u proxy %d)\n",
                        (unsigned long long)gas.info.guest_address, gas.info.size.width, gas.info.size.height,
                        int(gas.scene_proxy), (unsigned long long)scene.info.guest_address, scene.info.size.width,
                        scene.info.size.height, int(scene.scene_proxy));
        }
        return;
    }
    auto& o = Objects(instance);
    const auto pipeline = MergePipeline(instance, o, gas_format);
    const auto device = instance.GetDevice();
    scheduler.EndRendering();
    texture_cache.UpdateImage(scene_id);
    texture_cache.UpdateImage(gas_id);
    bool flush = runtime.Transit(&scene, vk::ImageLayout::eShaderReadOnlyOptimal,
                                 vk::PipelineStageFlagBits2::eFragmentShader, vk::AccessFlagBits2::eShaderSampledRead);
    flush |= runtime.Transit(&gas, vk::ImageLayout::eDepthStencilAttachmentOptimal,
                             vk::PipelineStageFlagBits2::eEarlyFragmentTests |
                                 vk::PipelineStageFlagBits2::eLateFragmentTests,
                             vk::AccessFlagBits2::eDepthStencilAttachmentRead |
                                 vk::AccessFlagBits2::eDepthStencilAttachmentWrite);
    if (flush) {
        runtime.FlushBarriers();
    }
    const auto make_view = [&](vk::Image image, vk::Format format, vk::ImageUsageFlags usage) {
        const vk::ImageViewUsageCreateInfo usage_ci{.usage = usage};
        return Check(device.createImageView({
            .pNext = &usage_ci,
            .image = image,
            .viewType = vk::ImageViewType::e2D,
            .format = format,
            .subresourceRange = {vk::ImageAspectFlagBits::eDepth, 0, 1, 0, 1},
        }));
    };
    const auto scene_view = make_view(scene.GetImage(), scene_format, vk::ImageUsageFlagBits::eSampled);
    const auto gas_view = make_view(gas.GetImage(), gas_format, vk::ImageUsageFlagBits::eDepthStencilAttachment);
    scheduler.DeferOperation([device, scene_view, gas_view] {
        device.destroyImageView(scene_view);
        device.destroyImageView(gas_view);
    });
    const vk::Extent2D size{gas.info.size.width, gas.info.size.height};
    const auto layout = o.layout;
    scheduler.Record([=](vk::CommandBuffer cmd) {
        const vk::RenderingAttachmentInfo attachment{
            .imageView = gas_view,
            .imageLayout = vk::ImageLayout::eDepthStencilAttachmentOptimal,
            .loadOp = vk::AttachmentLoadOp::eLoad,
            .storeOp = vk::AttachmentStoreOp::eStore,
        };
        cmd.beginRendering({.renderArea = {{0, 0}, size}, .layerCount = 1, .pDepthAttachment = &attachment});
        const vk::DescriptorImageInfo info{{}, scene_view, vk::ImageLayout::eShaderReadOnlyOptimal};
        const vk::WriteDescriptorSet write{.dstBinding = 0,
                                           .descriptorCount = 1,
                                           .descriptorType = vk::DescriptorType::eSampledImage,
                                           .pImageInfo = &info};
        cmd.pushDescriptorSetKHR(vk::PipelineBindPoint::eGraphics, layout, 0, write);
        cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, pipeline);
        cmd.setViewportWithCount(vk::Viewport{0.f, 0.f, float(size.width), float(size.height), 0.f, 1.f});
        cmd.setScissorWithCount(vk::Rect2D{{0, 0}, size});
        cmd.draw(3, 1, 0, 0);
        cmd.endRendering();
    });
    // The guest pipelines' dynamic state must be emitted again after this pipeline.
    scheduler.GetDynamicState().Invalidate();
    gas.flags |= VideoCore::ImageFlagBits::GpuModified;
    gas.flags &= ~VideoCore::ImageFlagBits::Dirty;
    gas.MarkGpuWritten();
    ++merges;
    if ((merges & (merges - 1)) == 0) {
        std::printf("Gas scene depth: merged %llu times (gas %#llx %ux%u, scene %#llx %ux%u)\n",
                    (unsigned long long)merges, (unsigned long long)gas.info.guest_address, gas.info.size.width,
                    gas.info.size.height, (unsigned long long)scene.info.guest_address, scene.info.size.width,
                    scene.info.size.height);
    }
}

void Rasterizer::GasDumpBeforeDraw(const GraphicsPipeline* pipeline) {
    struct Cfg {
        u32 every = 0, max = 8;
        bool ab = false;
        std::vector<VAddr> depths{0x1078938000ull, 0x1071478000ull};
        std::vector<VAddr> colors{0x107b018000ull, 0x107b818000ull, 0x107a018000ull};
    };
    static const Cfg cfg = [] {
        Cfg c;
        if (const char* env = std::getenv("LBPPC_GAS_DUMP")) {
            char* end = nullptr;
            c.every = u32(std::strtoul(env, &end, 0));
            if (end && *end == ',') c.max = u32(std::strtoul(end + 1, nullptr, 0));
        }
        const char* ab = std::getenv("LBPPC_GAS_AB");
        c.ab = ab && ab[0] == '1';
        if (c.every) std::printf("Gas dump: every %u frames, %u samples%s\n", c.every, c.max, c.ab ? ", A/B" : "");
        return c;
    }();
    if (!cfg.every) return;
    const u64 ps = StageHash(pipeline, Shader::SwStage::Fragment);
    const bool face = ps == kGasFrontPs, march = ps == kGasMarchPs, comp = ps == kGasCompositePs;
    if (!face && !march && !comp) return;
    static u32 samples = 0;
    static u64 armed_frame = ~0ull, next_frame = 0;
    static bool depth_done = false, after_done = false, comp_done = false;
    if (samples >= cfg.max) return;
    if (armed_frame != gas_frame) {
        if (gas_frame < std::max<u64>(next_frame, cfg.every) || !face) return;
        armed_frame = gas_frame;
        // A/B: threes two frames apart, the first and the last drawn without the merge.
        next_frame = gas_frame + (cfg.ab && samples % 3 != 2 ? 2 : cfg.every);
        if (cfg.ab && samples % 3 != 1) gas_ab_off_frame = gas_frame;
        depth_done = after_done = comp_done = false;
    }
    const char* dir = std::getenv("LBPPC_GAS_DUMP_DIR");
    if (!dir || !*dir) dir = std::getenv("BB_DUMP_DIR");
    const auto dump_at = [&](VAddr addr, bool want_depth, const char* tag) {
        VideoCore::ImageId best{};
        u64 best_uid = 0;
        texture_cache.ForEachImageInRegion(addr, 1, [&](VideoCore::ImageId id, VideoCore::Image& image) {
            if (image.info.guest_address != addr || bool(image.info.props.is_depth) != want_depth) return;
            if (!best || image.image_uid >= best_uid) {
                best_uid = image.image_uid;
                best = id;
            }
        });
        if (!best) return;
        auto& image = texture_cache.GetImage(best);
        runtime.DumpImage(&image, std::format("{}/gas_{}_{}_{:x}_{}x{}.raw", dir && *dir ? dir : "out/dump", samples,
                                              tag, addr, image.info.size.width, image.info.size.height));
        std::printf("Gas dump: frame %llu sample %u %s %#llx %ux%u\n", (unsigned long long)gas_frame, samples, tag,
                    (unsigned long long)addr, image.info.size.width, image.info.size.height);
    };
    if (face && !depth_done) {
        depth_done = true;
        for (const VAddr a : cfg.depths) dump_at(a, true, "depth");
    } else if (march && depth_done && !after_done) {
        after_done = true;
        dump_at(cfg.depths[0], true, "after");
    } else if (comp && depth_done && !comp_done) {
        comp_done = true;
        for (const VAddr a : cfg.colors) dump_at(a, false, a == 0x107a018000ull ? "march" : "color");
        ++samples;
    }
}

} // namespace Vulkan
