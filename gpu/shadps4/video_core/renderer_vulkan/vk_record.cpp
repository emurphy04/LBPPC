// SPDX-License-Identifier: GPL-2.0-or-later
#include "video_core/renderer_vulkan/vk_record.h"

#include <cstdio>
#include <cstdlib>
#include "lbp3_record.h"
#include "video_core/host_shaders/record_nv12_comp.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"

#ifdef MemoryBarrier
#undef MemoryBarrier
#endif

namespace Vulkan {

namespace {
struct Push {
    u32 width, height, encode_srgb, pad;
};
} // namespace

RecordPass::RecordPass(const Instance& instance_, Scheduler& scheduler_)
    : instance{instance_}, scheduler{scheduler_} {
    const vk::Device device = instance.GetDevice();
    Lbp3Record::SetGpuWait([device](uint64_t semaphore, uint64_t tick) {
        const vk::Semaphore handle{reinterpret_cast<VkSemaphore>(semaphore)};
        const vk::SemaphoreWaitInfo info{.semaphoreCount = 1, .pSemaphores = &handle, .pValues = &tick};
        for (int i = 0; i < 10; ++i) { // 10 s at most (a lost device is reported elsewhere)
            const vk::Result result = device.waitSemaphores(&info, 1'000'000'000);
            if (result != vk::Result::eTimeout) {
                break;
            }
        }
    });
}

RecordPass::~RecordPass() {
    Release();
}

void RecordPass::CreatePipeline() {
    if (pipeline) {
        return;
    }
    const vk::Device device = instance.GetDevice();
    sampler = Check(device.createSamplerUnique(vk::SamplerCreateInfo{
        .magFilter = vk::Filter::eLinear,
        .minFilter = vk::Filter::eLinear,
        .mipmapMode = vk::SamplerMipmapMode::eNearest,
        .addressModeU = vk::SamplerAddressMode::eClampToEdge,
        .addressModeV = vk::SamplerAddressMode::eClampToEdge,
        .addressModeW = vk::SamplerAddressMode::eClampToEdge,
        .maxAnisotropy = 1.0f,
    }));
    const std::array bindings{
        vk::DescriptorSetLayoutBinding{.binding = 0,
                                       .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                                       .descriptorCount = 1,
                                       .stageFlags = vk::ShaderStageFlagBits::eCompute,
                                       .pImmutableSamplers = &sampler.get()},
        vk::DescriptorSetLayoutBinding{.binding = 1,
                                       .descriptorType = vk::DescriptorType::eStorageBuffer,
                                       .descriptorCount = 1,
                                       .stageFlags = vk::ShaderStageFlagBits::eCompute},
    };
    layout = Check(device.createDescriptorSetLayoutUnique({
        .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
        .bindingCount = u32(bindings.size()),
        .pBindings = bindings.data(),
    }));
    const vk::PushConstantRange range{.stageFlags = vk::ShaderStageFlagBits::eCompute, .size = sizeof(Push)};
    pipeline_layout = Check(device.createPipelineLayoutUnique({
        .setLayoutCount = 1,
        .pSetLayouts = &*layout,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &range,
    }));
    const auto module = CompileSPV(RECORD_NV12_COMP, device);
    pipeline = Check(device.createComputePipelineUnique(
        {}, vk::ComputePipelineCreateInfo{
                .stage = {.stage = vk::ShaderStageFlagBits::eCompute, .module = module, .pName = "main"},
                .layout = *pipeline_layout,
            }));
    device.destroyShaderModule(module);
}

void RecordPass::Release() {
    for (int i = 0; i < Lbp3Record::SlotCount; ++i) {
        if (buffers[i].buffer) {
            vmaDestroyBuffer(instance.GetAllocator(), buffers[i].buffer, buffers[i].allocation);
            buffers[i] = {};
        }
        Lbp3Record::GetSlot(i).data = nullptr;
    }
    width = height = 0;
}

bool RecordPass::Allocate(u32 w, u32 h) {
    Release();
    const VkBufferCreateInfo buffer_ci{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                       .size = VkDeviceSize(w) * h * 3 / 2,
                                       .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT};
    // Written by the GPU over the bus, read by the encoder thread: host memory, cached.
    const VmaAllocationCreateInfo alloc_ci{
        .flags = VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT,
        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST};
    for (int i = 0; i < Lbp3Record::SlotCount; ++i) {
        VmaAllocationInfo info{};
        if (vmaCreateBuffer(instance.GetAllocator(), &buffer_ci, &alloc_ci, &buffers[i].buffer,
                            &buffers[i].allocation, &info) != VK_SUCCESS) {
            std::printf("Recording: cannot allocate %ux%u frame buffers\n", w, h);
            buffers[i] = {};
            Release();
            return false;
        }
        Lbp3Record::GetSlot(i).data = info.pMappedData;
    }
    width = w;
    height = h;
    return true;
}

void RecordPass::Capture(vk::CommandBuffer cmdbuf, vk::ImageView view, vk::Extent2D size, bool srgb_view,
                         double seconds, vk::ImageLayout layout) {
    if (!Lbp3Record::Active()) {
        if (width && Lbp3Record::Idle()) {
            Release(); // 8 x 12 MB at 4K: only while recording
        }
        return;
    }
    int w = 0, h = 0;
    uint32_t session_id = 0;
    const int slot = Lbp3Record::Claim(seconds, int(size.width), int(size.height), w, h, session_id);
    if (slot < 0) {
        return;
    }
    if (session_id != session || u32(w) != width || u32(h) != height) {
        // A new recording: every slot is free (the previous one finished first).
        session = session_id;
        if ((u32(w) != width || u32(h) != height) && !Allocate(u32(w), u32(h))) {
            Lbp3Record::GetSlot(slot).state = 0;
            Lbp3Record::Toggle();
            return;
        }
    }
    CreatePipeline();
    static const bool profile = [] {
        const char* env = std::getenv("LBP3_RECORD_PROFILE");
        return env && *env == '1';
    }();
    if (profile && !queries) {
        queries = Check(instance.GetDevice().createQueryPoolUnique(
            {.queryType = vk::QueryType::eTimestamp, .queryCount = 2 * Lbp3Record::SlotCount}));
        profile_period_ns = instance.GetPhysicalDevice().getProperties().limits.timestampPeriod;
        timed.fill(false);
    }
    if (queries && timed[slot]) { // the slot was free: its last conversion has finished
        u64 stamps[2]{};
        if (instance.GetDevice().getQueryPoolResults(*queries, 2 * slot, 2, sizeof(stamps), stamps, sizeof(u64),
                                                     vk::QueryResultFlagBits::e64) == vk::Result::eSuccess) {
            profile_ms += double(stamps[1] - stamps[0]) * profile_period_ns / 1e6;
            ++profile_frames;
        }
        if (seconds - profile_last >= 5.0 && profile_frames) {
            std::printf("Recording GPU: %.3f ms per recorded frame (%d frames, %ux%u)\n",
                        profile_ms / profile_frames, profile_frames, width, height);
            profile_ms = 0.0;
            profile_frames = 0;
            profile_last = seconds;
        }
    }
    if (queries) {
        cmdbuf.resetQueryPool(*queries, 2 * slot, 2);
        cmdbuf.writeTimestamp2(vk::PipelineStageFlagBits2::eAllCommands, *queries, 2 * slot);
        timed[slot] = true;
    }
    // The source was made readable for the fragment stage (or written by a compute/attachment
    // pass just before): make it visible to this compute shader.
    const vk::MemoryBarrier2 before{.srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
                                    .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
                                    .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
                                    .dstAccessMask = vk::AccessFlagBits2::eShaderRead};
    cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &before});
    const vk::DescriptorImageInfo image{.imageView = view, .imageLayout = layout};
    const vk::DescriptorBufferInfo buffer{.buffer = buffers[slot].buffer, .offset = 0, .range = VK_WHOLE_SIZE};
    const std::array writes{
        vk::WriteDescriptorSet{.dstBinding = 0,
                               .descriptorCount = 1,
                               .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                               .pImageInfo = &image},
        vk::WriteDescriptorSet{.dstBinding = 1,
                               .descriptorCount = 1,
                               .descriptorType = vk::DescriptorType::eStorageBuffer,
                               .pBufferInfo = &buffer},
    };
    const Push push{u32(w), u32(h), srgb_view ? 1u : 0u, 0};
    cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, *pipeline);
    cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, *pipeline_layout, 0, writes);
    cmdbuf.pushConstants(*pipeline_layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(Push), &push);
    cmdbuf.dispatch((u32(w) / 4 + 7) / 8, (u32(h) / 2 + 7) / 8, 1);
    const vk::MemoryBarrier2 after{.srcStageMask = vk::PipelineStageFlagBits2::eComputeShader,
                                   .srcAccessMask = vk::AccessFlagBits2::eShaderWrite,
                                   .dstStageMask = vk::PipelineStageFlagBits2::eHost,
                                   .dstAccessMask = vk::AccessFlagBits2::eHostRead};
    cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &after});
    if (queries) {
        cmdbuf.writeTimestamp2(vk::PipelineStageFlagBits2::eAllCommands, *queries, 2 * slot + 1);
    }
    const vk::Semaphore semaphore = scheduler.GetWorkSemaphore()->Handle();
    Lbp3Record::Submit(slot, reinterpret_cast<uint64_t>(static_cast<VkSemaphore>(semaphore)),
                       scheduler.CurrentTick());
}

} // namespace Vulkan
