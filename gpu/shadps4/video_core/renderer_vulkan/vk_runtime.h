// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/types.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/renderer_vulkan/vk_barrier_tracker.h"
#include "video_core/renderer_vulkan/vk_staging_buffer_pool.h"
#include "video_core/texture_cache/image.h"
#include "video_core/texture_cache/types.h"

namespace VideoCore {
class BlitHelper;
} // namespace VideoCore

namespace Vulkan {

class GpuProfiler;
class SceneTargets;

class Instance;
class Scheduler;

class Runtime {
public:
    explicit Runtime(const Instance& instance, Scheduler& scheduler);
    ~Runtime() = default;

    Scheduler& GetScheduler() {
        return scheduler;
    }

    const Instance& GetInstance() const {
        return instance;
    }

    StagingBufferPool& GetStagingPool() {
        return staging_pool;
    }

    void TickFrame();
    SceneTargets* scene_targets = nullptr;

    void CopyBuffer(const VideoCore::Buffer* src, const VideoCore::Buffer* dst,
                    std::span<const vk::BufferCopy> copies);

    void FillBuffer(const VideoCore::Buffer* dst, u64 offset, u64 size, u32 value);

    void InlineData(VideoCore::Buffer* dst, u64 offset, u32 value);

    bool Transit(VideoCore::Image* image, vk::ImageLayout dst_layout,
                 vk::PipelineStageFlags2 dst_stage, vk::AccessFlags2 dst_access,
                 std::optional<VideoCore::SubresourceRange> subres_range = {});

    /// LBP3_GPU_PROFILE: a profiler segment for a transfer of `image` while it lives; the
    /// segment it interrupted continues afterwards.
    class TransferMark {
    public:
        TransferMark(Runtime& runtime, const char* what, const VideoCore::Image& image);
        ~TransferMark();
        TransferMark(const TransferMark&) = delete;
        TransferMark& operator=(const TransferMark&) = delete;

    private:
        GpuProfiler* profiler = nullptr;
        u64 resume = 0;
    };
    void UploadImage(VideoCore::Image* dst, const VideoCore::Buffer* src,
                     std::span<const vk::BufferImageCopy> upload_copies);
    /// Returns false (with a warning) when the copies do not fit in `dst`; nothing is recorded.
    bool DownloadImage(VideoCore::Image* src, const VideoCore::Buffer* dst,
                       std::span<const vk::BufferImageCopy> download_copies);
    /// lbp3: the format the image was created with (GetSupportedFormat fallbacks applied).
    [[nodiscard]] vk::Format HostFormat(const VideoCore::Image& image) const;
    /// lbp3: buffer bytes `copies` of `image` write (end of the furthest copy).
    [[nodiscard]] u64 DownloadSize(const VideoCore::Image& image,
                                   std::span<const vk::BufferImageCopy> copies) const;

    void CopyImage(VideoCore::Image* src, VideoCore::Image* dst);
    /// lbp3: mip 0 of an image sharing guest memory with `dst` (texture_cache aliasing).
    void CopyAliasImage(VideoCore::Image* src, VideoCore::Image* dst, const vk::Extent3D& extent);
    /// lbp3 B1-RENDER ATLAS: src (whole, mip 0 layer 0) into dst at row dst_y.
    void CopyImageRows(VideoCore::Image* src, VideoCore::Image* dst, u32 dst_y,
                       const vk::Extent3D& extent);
    void CopyImageWithBuffer(VideoCore::Image* src, VideoCore::Image* dst,
                             const VideoCore::Buffer* buffer, u64 offset);
    void CopyMip(VideoCore::Image* src, VideoCore::Image* dst, u32 mip, u32 slice);
    /// lbppc: the whole of src (one mip, one layer) into dst's first mip and layer, starting at row dst_y.
    void CopyIntoRows(VideoCore::Image* src, VideoCore::Image* dst, u32 dst_y);
    /// lbppc (debug): the image's first mip and layer as it stands after the commands recorded so far,
    /// written to `path` as raw texels once the GPU has done them.
    void DumpImage(VideoCore::Image* image, const std::string& path);

    void CopyColorAndDepth(VideoCore::Image* src, VideoCore::Image* dst);

    void CopyDepthStencil(VideoCore::Image* src, VideoCore::Image* dst,
                          const VideoCore::SubresourceRange& sub_range);

    void CopyStencilToColor(VideoCore::Image* src, VideoCore::Image* dst, u32 pack);

    void ResolveImage(VideoCore::Image* src, VideoCore::Image* dst,
                      const VideoCore::SubresourceRange& src_range,
                      const VideoCore::SubresourceRange& dst_range);
    void ClearImage(VideoCore::Image* dst, const VideoCore::SubresourceRange& range,
                    const vk::ClearValue& clear_value);

    /// lbp3: lbp3 F81: dst = (mask & value) | (~mask & dst) on every texel of mip 0 / layer 0
    /// of a 32-bit colour image, through an R32 uint storage view (the guest's masked fill).
    void MaskFillImage(VideoCore::Image* dst, u32 mask, u32 value);

    /// lbp3: F96 BLOOMTICK: store = copy image (mip 0, layer 0) to a private copy, else copy the
    /// private copy back, so the bloom source's feedback sees the same image for one 60 Hz tick.
    void BloomHold(VideoCore::Image* image, bool store);

    void SetBackingSamples(VideoCore::Image* image, u32 num_samples, bool copy_backing = true);

    void AccessBuffer(const VideoCore::Buffer* handle, u64 offset, u64 size,
                      vk::PipelineStageFlags2 src_stage, vk::AccessFlags2 src_access);

    bool IsBufferAccessed(const VideoCore::Buffer* handle, u64 offset, u64 size,
                          bool check_read_access = false);

    void FlushBarriers();

    /// lbp3: runs before this thread changes image state (layouts, pending image
    /// barriers): the rasterizer joins its texture binding helper there (BindHelper).
    void SetImageAccessHook(void (*hook)(void*), void* context) {
        image_access_hook = hook;
        image_access_context = context;
    }
    void BeforeImageAccess() {
        if (image_access_hook) {
            image_access_hook(image_access_context);
        }
    }

private:
    void (*image_access_hook)(void*) = nullptr;
    void* image_access_context = nullptr;
    const Instance& instance;
    Scheduler& scheduler;
    std::unique_ptr<VideoCore::BlitHelper> blit_helper;
    StagingBufferPool staging_pool;
    BarrierTracker barrier_tracker;
    VideoCore::Image::Barriers image_barriers;
    vk::MemoryBarrier2 memory_barrier{};
    // lbp3: ranges inserted into barrier_tracker since its last Clear(); re-inserting a
    // contained range is a no-op, and draws re-bind the same ranges constantly.
    struct AccessMemo {
        u64 resource;
        u64 start;
        u64 end;
        u32 epoch;
        u32 access;
    };
    std::array<AccessMemo, 512> access_memo{};
    u32 access_epoch = 1;
    // lbp3: lbp3 F81 masked fill pipeline (created on first use).
    vk::UniqueDescriptorSetLayout mask_fill_set_layout;
    VideoCore::UniqueImage bloom_hold_image; // lbp3: F96 BLOOMTICK
    std::vector<VideoCore::UniqueImage> bloom_hold_retired; // lbp3: F96 only on a size change
    vk::ImageLayout bloom_hold_layout{vk::ImageLayout::eUndefined};
    vk::UniquePipelineLayout mask_fill_layout;
    vk::UniquePipeline mask_fill_pipeline;
};

} // namespace Vulkan
