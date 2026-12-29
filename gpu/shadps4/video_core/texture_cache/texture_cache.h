// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include "video_core/texture_cache/readback_queue.h"
#include "video_core/texture_cache/readback_sources.h"
#include <chrono>
#include "lbp3_toggles.h"
#include <optional>
#include <cstdlib>
#include "video_core/renderer_vulkan/vk_staging_buffer_pool.h"

#include <condition_variable>
#include <mutex>
#include <unordered_set>
#include <boost/container/small_vector.hpp>
#include <tsl/robin_map.h>

#include "common/lru_cache.h"
#include "common/multi_level_page_table.h"
#include "common/slot_vector.h"
#include "shader_recompiler/resource.h"
#include "video_core/texture_cache/blit_helper.h"
#include "video_core/texture_cache/image.h"
#include "video_core/texture_cache/image_sync_skip.h"
#include "video_core/texture_cache/image_view.h"
#include "video_core/texture_cache/sampler.h"
#include "video_core/texture_cache/tile_manager.h"

namespace AmdGpu {
struct Liverpool;
}

namespace Vulkan {
class Runtime;
}

namespace VideoCore {

class BufferCache;
class PageManager;

class TextureCache {
    // Default values for garbage collection
    static constexpr s64 DEFAULT_PRESSURE_GC_MEMORY = 1_GB + 512_MB;
    static constexpr s64 DEFAULT_CRITICAL_GC_MEMORY = 3_GB;
    static constexpr s64 TARGET_GC_THRESHOLD = 8_GB;

    using ImageIds = boost::container::small_vector<ImageId, 16>;

    struct Traits {
        using Entry = ImageIds;
        static constexpr size_t ADDRESS_SPACE_BITS = 40;
        static constexpr size_t L1_BITS = 10;
        static constexpr size_t PAGE_BITS = 20;
        static constexpr bool NULL_CHECK = true;
    };
    using PageTable = Common::MultiLevelPageTable<Traits>;

public:
    enum class BindingType : u32 {
        Texture,
        Storage,
        RenderTarget,
        DepthTarget,
        VideoOut,
    };

    struct ImageDesc {
        ImageInfo info;
        ImageViewInfo view_info;
        BindingType type{BindingType::Texture};

        ImageDesc() = default;
        ImageDesc(const AmdGpu::Image& image, const Shader::ImageResource& desc)
            : info{image, desc}, view_info{image, desc},
              type{desc.is_written ? BindingType::Storage : BindingType::Texture} {}
        ImageDesc(const AmdGpu::ColorBuffer& buffer, AmdGpu::CbDbExtent hint)
            : info{buffer, hint}, view_info{buffer}, type{BindingType::RenderTarget} {}
        ImageDesc(const AmdGpu::DepthBuffer& buffer, AmdGpu::DepthView view,
                  AmdGpu::DepthControl ctl, VAddr htile_address, AmdGpu::CbDbExtent hint,
                  bool write_buffer = false)
            : info{buffer, view.NumSlices(), htile_address, hint, write_buffer},
              view_info{buffer, view, ctl}, type{BindingType::DepthTarget} {}
        ImageDesc(const Libraries::VideoOut::BufferAttributeGroup& group, VAddr cpu_address)
            : info{group, cpu_address}, type{BindingType::VideoOut} {}
    };

public:
    TextureCache(const Vulkan::Instance& instance, Vulkan::Scheduler& scheduler,
                 Vulkan::Runtime& runtime, AmdGpu::Liverpool* liverpool, BufferCache& buffer_cache,
                 PageManager& tracker);
    ~TextureCache();

    /// lbp3: changes whenever an image is registered or unregistered.
    [[nodiscard]] u64 RegistryGeneration() const noexcept {
        return registry_generation.load(std::memory_order_acquire);
    }

    /// lbp3: FindImage's access tick for an image found by a memoized lookup. The LRU touch
    /// FindImage also does happens in UpdateImage (FindTexture), which every binding reaches.
    void MarkFound(ImageId image_id) {
        slot_images[image_id].tick_accessed_last = scheduler.CurrentTick();
    }

    TileManager& GetTileManager() noexcept {
        return tile_manager;
    }

    /// Invalidates any image in the logical page range.
    void InvalidateMemory(VAddr addr, size_t size);

    /// Marks an image as dirty if it exists at the provided address.
    void InvalidateMemoryFromGPU(VAddr address, size_t max_size, u64 source = 0);

    /// lbppc (BbToggle::BufferWriteImageSync): images in [address, address + size) that a shader's
    /// buffer write reaches: those whose GPU-drawn data is not in the buffer cache, oldest write first
    /// (to be written back before the write), or all of them (to reload after it). Images the buffer
    /// cannot represent (depth, MSAA, scene proxies) are left out of both, as before.
    /// lbppc (LBPPC_FILL_SYNC_SKIP, default on, =0 off): what a surface fill makes unnecessary.
    /// Images wholly inside a full-mask fill's range are not written back (the fill overwrites
    /// every byte of them; they refresh by a clear, F36). The one image a masked fill is applied
    /// to directly (F81 FillMasked) is neither written back nor reloaded (the image already holds
    /// the fill's result; it stays NotInBuffer, so a later write over it still writes it back).
    using SyncSkip = ImageSyncSkip;
    static bool FillSyncSkipEnabled();
    void ImagesUnderBufferWrite(VAddr address, size_t size, bool not_in_buffer_only,
                                boost::container::small_vector<ImageId, 16>& out,
                                const SyncSkip& skip = {});
    /// lbppc: images FillSyncSkip spared (written back, reload marks), for the Image sync line.
    static inline std::atomic<u64> sync_skipped_writebacks{0}, sync_skipped_reloads{0};
    /// lbppc: the images reload from the buffer cache before their next use.
    void MarkImagesGpuDirty(std::span<const ImageId> ids);
    /// lbppc (diagnostics, LBPPC_IMAGE_SYNC_TRACE=1): image sync per writer and image, every 30 s.
    static bool ImageSyncTraceOn();
    static void ImageSyncTraceNote(char kind, u64 shader, VAddr write_address, u64 write_size,
                                   const Image& image);
    static void ImageSyncTraceReport();
    /// The shader whose buffer write is being synced (for the trace only).
    static inline u64 image_sync_shader = 0;
    static inline VAddr image_sync_write_address = 0;
    static inline u64 image_sync_write_size = 0;
    /// lbppc: whether the image's memory can be written back to the buffer cache and reloaded from it.
    static bool BufferCanHoldImage(const Image& image) {
        return !image.info.props.is_depth && image.info.num_samples == 1 && !image.scene_proxy &&
               image.info.guest_address != 0;
    }

    /// Evicts any images that overlap the unmapped range.
    void UnmapMemory(VAddr cpu_addr, size_t size);

    /// Schedules a copy of pending images for download back to CPU memory.
    void ProcessDownloadImages();
    void ProcessCaptureImages();
    bool ResolveReadbacks(VAddr address, u64 size, bool assume_locks = true,
                          ReadbackSource source = ReadbackSource::Unknown);
    void CancelReadbacks(VAddr address, u64 size);
    /// A deferred readback overlapping the range is still waiting for the GPU.
    bool ReadbackBusy(VAddr address, u64 size);

    /// Retrieves the image handle of the image with the provided attributes.
    [[nodiscard]] ImageId FindImage(ImageDesc& desc, bool exact_fmt = false);

    /// Retrieves image whose address matches provided
    [[nodiscard]] ImageId FindImageFromRange(VAddr address, size_t size, bool ensure_valid = true);

    /// lbp3: a FindView result remembered by the caller for the same image and view info.
    struct ViewMemo {
        ImageId image_id{};
        const void* backing = nullptr;
        ImageViewId view_id{};
    };

    /// Retrieves an image view with the properties of the specified image id.
    /// `refresh` false: an image found out of date is used as is (the texture binding helper
    /// checked it beforehand; only a guest write racing with the draw can make it so).
    [[nodiscard]] ImageView& FindTexture(ImageId image_id, const ImageDesc& desc,
                                         ViewMemo* memo = nullptr, bool refresh = true);

    /// Retrieves the render target with specified properties
    [[nodiscard]] ImageView& FindRenderTarget(ImageId image_id, const ImageDesc& desc);

    /// Retrieves the depth target with specified properties
    [[nodiscard]] ImageView& FindDepthTarget(ImageId image_id, const ImageDesc& desc);

    /// lbp3: whether UpdateImage has nothing to do for this image (its fast path).
    [[nodiscard]] bool IsUpToDate(ImageId image_id) const {
        const Image& image = slot_images[image_id];
        const u32 flags = std::atomic_ref<u32>(const_cast<u32&>(reinterpret_cast<const u32&>(image.flags)))
                              .load(std::memory_order_acquire);
        constexpr u32 Dirty = static_cast<u32>(ImageFlagBits::Dirty);
        constexpr u32 Registered = static_cast<u32>(ImageFlagBits::Registered);
        constexpr u32 Aliased = static_cast<u32>(ImageFlagBits::Aliased);
        return (flags & (Dirty | Registered | Aliased)) == Registered &&
               image.track_addr == image.guest_begin && image.track_addr_end == image.guest_end &&
               image.lru_touched_tick == gc_tick;
    }
    /// Links the stencil plane of a depth surface to its depth image.
    void AssociateStencil(ImageId depth_id, const ImageInfo& depth_info);

    /// Staged color copy of a depth/stencil image's stencil plane, refreshed when the contents
    /// change. Returns a null id when the view cannot be expressed as such a copy.
    [[nodiscard]] ImageId FindStencilAliasColorCopy(ImageId depth_image_id, const ImageDesc& desc);

    /// Updates image contents if it was modified by CPU.
    void UpdateImage(ImageId image_id) {
        // lbp3: a clean image already tracked and touched in this GC period needs nothing.
        // Every texture binding comes here; the mutex (shared with the fault handlers of the
        // guest threads) was ~3% of the GPU thread. Flags are read atomically: an invalidation
        // racing with this check races the same way with the locked path.
        if (!Lbp3Toggle::Disabled(Lbp3Toggle::UpdateImageFastPath)) {
            const Image& image = slot_images[image_id];
            const u32 flags = std::atomic_ref<u32>(const_cast<u32&>(reinterpret_cast<const u32&>(image.flags)))
                                  .load(std::memory_order_acquire);
            constexpr u32 Dirty = static_cast<u32>(ImageFlagBits::Dirty);
            constexpr u32 Registered = static_cast<u32>(ImageFlagBits::Registered);
            // Images sharing memory with another take the locked path: SynchronizeAlias.
            constexpr u32 Aliased = static_cast<u32>(ImageFlagBits::Aliased);
            if ((flags & (Dirty | Registered | Aliased)) == Registered &&
                image.track_addr == image.guest_begin && image.track_addr_end == image.guest_end &&
                image.lru_touched_tick == gc_tick) {
                return;
            }
        }
        std::scoped_lock lock{mutex};
        Image& image = slot_images[image_id];
        TrackImage(image_id);
        TouchImage(image);
        RefreshImage(image);
        SynchronizeAlias(image_id);
    }

    /// lbp3: a GPU write to the image (render target, storage): images sharing its memory
    /// copy from it before their next read. From cuesta4/shadPS4 (eltutz), which fixed God of
    /// War III's exposure: it is measured into a small image and read through an alias.
    void PublishAliasWrite(ImageId image_id);
    /// lbp3 B1-RENDER ATLAS: copies render targets drawn as row blocks of a sampled image.
    void SyncAtlasTiles(ImageId image_id);
    void NoteAtlasTileWrite(const Image& target);
    static bool AtlasEnabled();

    /// Resolves overlap between existing cache image and pending merged image
    [[nodiscard]] std::tuple<ImageId, int, int> ResolveOverlap(const ImageInfo& info,
                                                               BindingType binding,
                                                               ImageId cache_img_id,
                                                               ImageId merged_image_id);

    /// Resolves depth overlap and either re-creates the image or returns existing one
    [[nodiscard]] ImageId ResolveDepthOverlap(const ImageInfo& requested_info, BindingType binding,
                                              ImageId cache_img_id);

    /// Creates a new image with provided image info and copies subresources from image_id
    [[nodiscard]] ImageId ExpandImage(const ImageInfo& info, ImageId image_id);

    /// Reuploads image contents.
    void RefreshImage(Image& image);

    /// lbppc: colour targets stacked back to back in the memory of a taller sampled image, copied into its rows.
    void GatherStackedTargets(ImageId image_id);

    /// Retrieves the sampler that matches the provided S# descriptor.
    /// extra_lod_bias: lbp3, added to the S#'s bias (reduced scene rendering).
    [[nodiscard]] vk::Sampler GetSampler(const AmdGpu::Sampler& sampler,
                                         AmdGpu::BorderColorBuffer border_color_base,
                                         bool is_depth, float extra_lod_bias = 0.0f);

    /// bbport: out of GPU memory for an image of its own (scene proxies): unused textures go at
    /// once, up to `bytes` (ReclaimMemoryFor). Not with the cache's lock held.
    u64 ReclaimMemory(u64 bytes) {
        std::scoped_lock lock{mutex};
        return ReclaimMemoryFor(0, 0, bytes);
    }

    /// Retrieves the image with the specified id.
    Image* TryGetImage(ImageId id, u64 uid) {
        if (!slot_images.IsAllocated(id)) return nullptr;
        auto& image = slot_images[id];
        return !uid || image.image_uid == uid ? &image : nullptr;
    }
    [[nodiscard]] Image& GetImage(ImageId id) {
        auto& image = slot_images[id];
        TouchImage(image);
        return image;
    }

    /// Retrieves the image view with the specified id.
    [[nodiscard]] ImageView& GetImageView(ImageId id) {
        return slot_image_views[id];
    }

    /// Get the associated depth stencil image if it is still valid.
    ImageId GetAssociatedDepth(Image& image) {
        if (!image.depth_id) {
            return {};
        }
        if (slot_images.IsAllocated(image.depth_id)) {
            auto& depth_image = slot_images[image.depth_id];
            if (depth_image.image_uid == image.depth_uid &&
                depth_image.flags & ImageFlagBits::Registered) {
                return image.depth_id;
            }
        }
        // The linked depth image is no longer valid, disassociate it.
        image.DisassociateDepth();
        return {};
    }

    enum class MetaType {
        CMask,
        FMask,
        HTile,
    };

    /// Returns meta type if the specified address is a metadata surface.
    std::optional<MetaType> IsMeta(VAddr address) const {
        auto it = surface_metas.find(address);
        if (it != surface_metas.end()) {
            return it->second.type;
        }
        return std::nullopt;
    }

    /// Returns true if a slice of the specified metadata surface has been cleared.
    bool IsMetaCleared(VAddr address, u32 slice) const {
        const auto& it = surface_metas.find(address);
        if (it != surface_metas.end()) {
            return it.value().clear_mask & (1u << slice);
        }
        return false;
    }

    /// Clears all slices of the specified metadata surface.
    bool ClearMeta(VAddr address) {
        auto it = surface_metas.find(address);
        if (it != surface_metas.end()) {
            it.value().clear_mask = u32(-1);
            return true;
        }
        return false;
    }

    /// Updates the state of a slice of the specified metadata surface.
    bool TouchMeta(VAddr address, u32 slice, bool is_clear) {
        auto it = surface_metas.find(address);
        if (it != surface_metas.end()) {
            if (is_clear) {
                it.value().clear_mask |= 1u << slice;
            } else {
                it.value().clear_mask &= ~(1u << slice);
            }
            return true;
        }
        return false;
    }

    /// Runs the garbage collector.
    void RunGarbageCollector();

    /// Advances the frame epoch on a guest flip.
    void OnGuestFlip() {
        if (F85Trace()) {
            F85Present(); // lbp3: lbp3 F85, in stream order with the draws
        }
        frame_epoch.fetch_add(1, std::memory_order_relaxed);
    }

    /// lbp3: lbp3 F85 trace (LBP3_F85_TRACE=1): one line per guest present with its masked
    /// fills, the image the final composite read and that image's last content operations.
    static bool F85Trace();
    /// An operation on an image's contents (letters: see Image::f85_op).
    void F85Op(Image& image, char op, u64 ps = 0);
    /// A matched masked fill: 'A' applied, else the reason letter it stayed a buffer write.
    void F85MaskedFill(VAddr address, u64 size, char result, ImageId target);
    /// A sampled image of the final composite (or of the first display-buffer draw).
    void F85Composite(u64 ps, ImageId image_id, bool redirected);
    /// The 60 fps kind of the next guest flip (queued at submission, used at the flip).
    static void F85PushKind(int kind);
    void F85Present();

    /// Refreshes the image exactly aliasing a range a fill dispatch just rewrote, in stream,
    /// bypassing the mid-frame deferral once.
    void RefreshFillAlias(VAddr address, u64 size);
    /// lbp3: lbp3 F85 FILLNOW (LBP3_F85=1). A full-mask surface fill dispatch is in the
    /// command stream: images wholly inside its range that were already written this frame
    /// take it now (the F36 clear) instead of at the next frame's first use, so later draws
    /// of the same frame see the filled texels as on the PS4.
    static bool FillNowEnabled();
    /// lbppc (merge G1, PLAN row 15 / A2): LittleBigPlanet 3 PC's surface fill path (fill match
    /// sgdc3 3a4d9b0, F36 FILLCLEAR, F80 FILLHLE / FILLKEEP, F81 FILLMASKED, F85). On by default
    /// since M-R4 (LBPPC_FILL_MATCH=0 = off: BufferWriteImageSync alone). Same picture as beta 4
    /// (pod 0.6, map 1.9, manor 23.5, A2 orange series) with about 6x fewer image reload bytes
    /// (14 vs 92 GB per 30 s on the movie: filled images are cleared, not reloaded). It also
    /// fixed the merge's picture while the deferred render-target refresh was on (the masked
    /// fill F81 is applied to the image), but that refresh is off now (emulator_settings.h).
    /// BufferWriteImageSync still runs on every buffer write, fills included (measured so).
    static bool TheirFillMatch() {
        static const bool on = [] {
            const char* env = std::getenv("LBPPC_FILL_MATCH");
            return !(env && env[0] == '0');
        }();
        return on;
    }
    void ApplyFullFill(VAddr address, u64 size, bool on_gfx);
    /// lbp3 (F36): a compute dispatch wrote `value` to every dword of [address, address+size).
    void NoteSurfaceFill(VAddr address, u64 size, u32 value);

    /// lbp3: lbp3 F80 FILLKEEP (LBP3_FILL_KEEP=1). Ranges of the buffer-cache arena known to
    /// hold one dword value everywhere. RefreshImage clears an image inside such a range
    /// instead of uploading the arena. See work/research/PERF_F80_compute_upload.md.
    static bool FillKeepEnabled();
    /// Before the bindings of a surface fill dispatch (mask/value as the shader applies them):
    /// seeds the images it touches whose memory never had a GPU write, then makes the fill's
    /// own arena write the active one.
    void BeginSurfaceFill(VAddr address, u64 size, u32 mask, u32 value);
    /// After the bindings: applies the fill to the known ranges (`applied`: the dispatch or
    /// its replacement was recorded; false drops every range it touches).
    void EndSurfaceFill(bool applied);
    /// Any other write into the arena (DMA, copy, CPU upload, image tiling).
    void NoteArenaWrite(VAddr address, u64 size);
    /// A written buffer binding (BufferCache::ObtainBuffer); the active fill's own destination
    /// is left to EndSurfaceFill.
    void NoteArenaShaderWrite(VAddr address, u64 size);
    /// lbp3 F113 MASKSKIP (LBPPC_F113_MASKSKIP=1 skip, =2 verify only): a masked surface fill whose
    /// masked bits the arena range already holds (the same fill ran last frame, no arena write
    /// since) rewrites the same bytes. True when [address, address+size) is such a range.
    static u32 MaskSkipMode();
    bool MaskedArenaHolds(VAddr address, u64 size, u32 mask, u32 value);
    /// After a surface fill dispatch: `written` = it was recorded (the arena changed under
    /// `mask`), false = skipped (nothing changed). Keeps the model in step.
    void NoteMaskedArenaFill(VAddr address, u64 size, u32 mask, u32 value, bool written);
    /// True when every dword of the arena in [address, address+size) is known to hold `value`
    /// (during a fill: the contents before it).
    bool ArenaHoldsValue(VAddr address, u64 size, u32& value) {
        return ArenaUniform(address, address + size, value);
    }

    /// lbp3: lbp3 F81 FILLMASKED (LBP3_FILL_MASKED=1, default off). A surface fill with a
    /// partial write mask keeps the unmasked bits of what was rendered; the arena never holds
    /// rendered contents, so the image refreshed from it lost them (LBP3: the scene target's
    /// alpha-only reset turned its RGB to zero, a frame late through the deferred refresh).
    static bool FillMaskedEnabled();
    /// Before the bindings: the one image wholly inside the fill whose GPU contents are
    /// current (nothing to refresh, not aliased, 32-bit colour, mip 0 / layer 0 only); none
    /// when the fill must stay a buffer write only.
    ImageId MaskedFillTarget(VAddr address, u64 size);
    /// After the fill's arena write: applies it to `image_id` (Runtime::MaskFillImage) instead
    /// of leaving the image to refresh from the arena; the arena range is no longer modelled
    /// as a known value (FILLKEEP). lbppc: false when the image is still there but the fill was
    /// not applied to it (it must reload from the arena).
    bool ApplyMaskedFill(ImageId image_id, VAddr address, u64 size, u32 mask, u32 value);
    /// lbp3 F82 diagnostics: the image the last masked fill was applied to, and a mask fill on
    /// it outside a guest fill (LBP3_F82_DIAG experiments only).
    ImageId LastMaskedFillImage() const {
        return last_masked_image;
    }
    void DiagMaskImage(ImageId image_id, u32 mask, u32 value);
    void BloomHold(ImageId image_id, bool store); // lbp3: F96 BLOOMTICK

    template <typename Func>
    void ForEachImageInRegion(VAddr cpu_addr, size_t size, Func&& func) {
        using FuncReturn = typename std::invoke_result<Func, ImageId, Image&>::type;
        static constexpr bool BOOL_BREAK = std::is_same_v<FuncReturn, bool>;
        ImageIds images;
        ForEachPage(cpu_addr, size, [this, &images, cpu_addr, size, func](u64 page) {
            const auto it = page_table.find(page);
            if (it == nullptr) {
                if constexpr (BOOL_BREAK) {
                    return false;
                } else {
                    return;
                }
            }
            for (const ImageId image_id : *it) {
                Image& image = slot_images[image_id];
                if (image.flags & ImageFlagBits::Picked) {
                    continue;
                }
                if (!image.Overlaps(cpu_addr, size)) {
                    continue;
                }
                image.flags |= ImageFlagBits::Picked;
                images.push_back(image_id);
                if constexpr (BOOL_BREAK) {
                    if (func(image_id, image)) {
                        return true;
                    }
                } else {
                    func(image_id, image);
                }
            }
            if constexpr (BOOL_BREAK) {
                return false;
            }
        });
        for (const ImageId image_id : images) {
            slot_images[image_id].flags &= ~ImageFlagBits::Picked;
        }
    }

    template <typename Func>
    void ForEachImageWithAddress(VAddr cpu_addr, Func&& func) {
        const auto it = page_table.find(cpu_addr >> Traits::PAGE_BITS);
        if (it == nullptr) {
            return;
        }
        // Every image is registered in all of its pages: one with this exact address is in the
        // bucket of the first page (upstream #5240).
        for (const ImageId image_id : *it) {
            Image& image = slot_images[image_id];
            if (image.info.guest_address == cpu_addr) {
                func(image_id, image);
            }
        }
    }

private:
    /// Iterate over all page indices in a range
    template <typename Func>
    static void ForEachPage(PAddr addr, size_t size, Func&& func) {
        static constexpr bool RETURNS_BOOL = std::is_same_v<std::invoke_result<Func, u64>, bool>;
        const u64 page_end = (addr + size - 1) >> Traits::PAGE_BITS;
        for (u64 page = addr >> Traits::PAGE_BITS; page <= page_end; ++page) {
            if constexpr (RETURNS_BOOL) {
                if (func(page)) {
                    break;
                }
            } else {
                func(page);
            }
        }
    }

    /// Copies image memory back to CPU.
    void DownloadImageMemory(ImageId image_id, bool sync = false);

    /// lbp3: a recorded image-to-staging copy, written to guest memory after a GPU wait.
    struct PendingDownload {
        VAddr guest_address;
        u32 size;
        Vulkan::StagingBufferRef staging;
        bool is_volume = false; ///< lbppc (#43 diagnostics, merge M-R5): LBPPC_DISPATCH_LOG's volume download line
        u32 pitch = 0;
    };
    /// Records the copy of a GPU-modified image into a deferred staging allocation.
    std::optional<PendingDownload> RecordImageDownload(ImageId image_id);
    /// lbp3: staging bytes for a download of `image` (host-format size, at least guest_bytes).
    u64 StagingSize(const Image& image, const vk::BufferImageCopy& copy, u64 guest_bytes);
    /// lbppc: writes a finished batched download to guest memory (on the GPU thread, or with
    /// LBPPC_ASYNC_DOWNLOADS=1 on the scheduler's guest-write thread; lbppc_async_downloads.h).
    void WriteDownload(const PendingDownload& download);
    /// lbppc (LBPPC_ASYNC_DOWNLOADS): before another write of image bytes to guest memory from this
    /// thread, the queued download bytes (older) are written first, so they cannot land over it.
    void WaitAsyncDownloads();
    /// lbppc (LBPPC_ASYNC_DOWNLOADS): staging the guest-write thread is done with; freed on the GPU
    /// thread (the staging pool is not thread-safe).
    std::mutex async_done_mutex;
    std::vector<Vulkan::StagingBufferRef> async_done_staging;

    /// Thread function for copying downloaded images out to CPU memory.
    void DownloadedImagesThread(const std::stop_token& token);

    /// Create an image from the given parameters
    [[nodiscard]] ImageId InsertImage(const ImageInfo& info, VAddr cpu_addr);

    /// Register image in the page table
    void RegisterImage(ImageId image);

    /// Unregister image from the page table
    void UnregisterImage(ImageId image);

    /// Track CPU reads and writes for image
    void TrackImage(ImageId image_id);
    void TrackImageHead(ImageId image_id);
    void TrackImageTail(ImageId image_id);

    /// Stop tracking CPU reads and writes for image
    void UntrackImage(ImageId image_id);
    void UntrackImageHead(ImageId image_id);
    void UntrackImageTail(ImageId image_id);

    void MarkAsMaybeDirty(ImageId image_id, Image& image);
    static u64 MaybeDirtyHash(const Image& image);

    /// Removes the image and any views/surface metas that reference it.
    /// bbport: now: at once, for an image the GPU is done with (ReclaimMemoryFor).
    void DeleteImage(ImageId image_id, bool now = false);

    /// bbport: a new image in slot_images; out of GPU memory for it, frees unused images and
    /// tries again (ReclaimMemoryFor) rather than ending the game.
    ImageId InsertImage(const ImageInfo& info);

    /// bbport: destroys at once up to `bytes` of images unused for a few seconds that can be
    /// recreated from guest memory, none overlapping [addr, addr + size). Returns bytes freed.
    u64 ReclaimMemoryFor(VAddr addr, size_t size, u64 bytes);

    /// Touch the image in the LRU cache.
    void TouchImage(const Image& image);

    void FreeImage(ImageId image_id, unsigned line = __builtin_LINE()) {
        const auto& image = slot_images[image_id];
        if (TraceRegistrations()) {
            std::printf("REGFREE %llx line %u %ux%u layers %u\n",
                        (unsigned long long)image.info.guest_address, line,
                        image.info.size.width, image.info.size.height, image.info.resources.layers);
        }
        ResolveReadbacks(image.info.guest_address, image.info.guest_size, true,
                         ReadbackSource::ImageFree);
        UntrackImage(image_id);
        UnregisterImage(image_id);
        DeleteImage(image_id);
    }

    /// lbp3 F43: LBP3_REG_TRACE (registration churn diagnostics).
    static bool TraceRegistrations();
    /// lbp3 F44: a 2D-array-compatible volume can serve this slice render target (LBP3_VOLUME_RT).
    static bool VolumeServesSliceTargets(const ImageInfo& volume, const ImageInfo& info,
                                         BindingType binding, const SubresourceRange* range);
    u64 volume_slice_targets = 0;
    void GarbageCollectImages();
    void GarbageCollectSamplers();

private:
    const Vulkan::Instance& instance;
    Vulkan::Scheduler& scheduler;
    Vulkan::Runtime& runtime;
    AmdGpu::Liverpool* liverpool;
    BufferCache& buffer_cache;
    PageManager& tracker;
    Common::SlotVector<Image> slot_images;
    Common::SlotVector<ImageView> slot_image_views;
    BlitHelper blit_helper;
    TileManager tile_manager;
    tsl::robin_map<u64, Sampler> samplers;
    std::unordered_set<ImageId> download_images;
    /// lbp3 F111: linear colour targets of picture size (photo / Pod thumbnail captures) written
    /// since the last fence. Downloaded to guest memory before that fence is signalled, also when
    /// linear image readbacks are off (LBP3_READBACK_LINEAR=0, F07). LBP3_F111_CAPTURE=0: off.
    std::unordered_set<ImageId> capture_images;
    const bool capture_readbacks = [] {
        const char* value = std::getenv("LBP3_F111_CAPTURE");
        return !value || value[0] != '0';
    }();
    /// lbppc (#43): linear volumes written by compute (the fluid simulation's wind field) go back to guest memory
    /// also when linear image readbacks are off. LBPPC_WIND_READBACK=0: off.
    const bool volume_readbacks = [] {
        const char* value = std::getenv("LBPPC_WIND_READBACK");
        return !value || value[0] != '0';
    }();
    u64 capture_downloads = 0;
public:
    /// lbp3 F111 THUMBWAIT: the image the last capture copy sampled (the game's picture source).
    VAddr CaptureSource() const { return capture_source.load(std::memory_order_relaxed); }
private:
    std::atomic<VAddr> capture_source{0};
    std::vector<ImageId> capture_dump_sources; ///< F111 diagnostics (LBP3_F111_DUMP)
    u64 total_used_memory = 0;
    u64 gc_evictions = 0, gc_downloads = 0, gc_dropped = 0; ///< lbp3: pressure report
    u64 gc_kept = 0, gc_kept_bytes = 0; ///< bbport: old images the latest pass could not evict
    std::chrono::steady_clock::time_point gc_report_time{};
    u64 image_bytes = 0;  // lbp3 F68: registered images (guest sizes)
    u64 image_count = 0;
    /// bbport: the once-a-minute memory line.
    std::chrono::steady_clock::time_point memory_report_time{};
    void ReportMemory();
    /// bbport: gc_tick at each of the last 64 seconds (GarbageCollectImages).
    std::array<u64, 64> gc_tick_at_second{};
    u64 gc_second = 0;
    u64 trigger_gc_memory = 0;
    u64 pressure_gc_memory = 0;
    u64 critical_gc_memory = 0;
    u64 total_used_samplers = 0;
    u64 trigger_gc_samplers = 0;
    u64 pressure_gc_samplers = 0;
    u64 critical_gc_samplers = 0;
    u64 gc_tick = 0;
    Common::LeastRecentlyUsedCache<ImageId, u64> lru_cache;
    Common::LeastRecentlyUsedCache<u64, u64> sampler_lru_cache;
    /// sgdc3 3a4d9b0: one-shot bypass of the mid-frame refresh deferral (RefreshFillAlias).
    bool force_refresh_once = false;
    /// lbp3: lbp3 F80 FILLKEEP state (guarded by `arena_mutex`, a leaf lock: it is taken from
    /// buffer-cache paths that may run under `mutex`).
    struct UniformArenaRange {
        VAddr begin;
        VAddr end;
        u32 value;
    };
    std::mutex arena_mutex;
    std::vector<UniformArenaRange> uniform_ranges;
    std::atomic<u32> uniform_range_count{0};
    struct ActiveFill {
        VAddr address;
        u64 size;
        u32 mask;
        u32 value;
        bool active;
    } active_fill{};
    std::vector<std::pair<VAddr, u32>> fill_seeded; ///< seeding tries per image address
    /// lbp3 F113 MASKSKIP: arena ranges whose bits under `mask` are known to hold `value` (a masked
    /// surface fill ran there and nothing has written the range since). Under `arena_mutex`.
    struct MaskedArenaRecord {
        VAddr begin;
        VAddr end;
        u32 mask;
        u32 value;
    };
    std::vector<MaskedArenaRecord> masked_records;
    std::atomic<u32> masked_record_count{0};
    /// True when every dword of the arena in [begin, end) is known to hold `value`.
    bool ArenaUniform(VAddr begin, VAddr end, u32& value);
    bool UniformCoverLocked(VAddr begin, VAddr end, u32& value,
                            std::vector<std::pair<VAddr, VAddr>>* gaps);
    const bool readback_linear_images;
    const u64 readback_linear_max_pixels; // 0: any size
    bool ReadbackSizeOk(const ImageInfo& info) const {
        return readback_linear_max_pixels == 0 ||
               u64(info.size.width) * info.size.height <= readback_linear_max_pixels;
    }
    // sgdc3 6f4b3cd: frame epoch, advanced on guest flips patched into the command stream
    // (SignalFlip, in order with the draws); read from the presenter too.
    std::atomic<u64> frame_epoch = 1;
    ImageId last_masked_image{}; ///< lbp3 F82: target of the last applied masked fill
    /// LBP3_DEFER_RT_REFRESH=1 turns the deferral of mid-frame reuploads on (LBPPC default off, M-R4).
    const bool defer_rt_refresh;
    /// lbp3: deferred readbacks: the images the game reads back each frame are copied without the
    /// GPU thread waiting for the GPU (Scheduler::Finish) each time. lbppc: on by default, as
    /// LittleBigPlanet 3 PC 0.1.1 ran (its run.py set them from lbp3.ini deferred_readback /
    /// stale_readback, both 1 unless changed); in 0.2.0 nothing set them, and these waits were about
    /// a quarter of the GPU thread's time in the Ziggurat Grand Hall. LBPPC_DEFERRED_READBACK=0 off.
    const bool deferred_readbacks = [] {
        const char* value = std::getenv("LBPPC_DEFERRED_READBACK");
        return !(value && value[0] == '0');
    }();
    /// lbp3: stale readbacks (needs deferred readbacks). A pending copy only blocks CPU
    /// writes: CPU reads see the version the GPU published last (one frame late) instead of
    /// waiting for the GPU. Writes still wait, so no byte is lost. lbppc: on by default, as
    /// 0.1.1 ran; LBPPC_STALE_READBACK=0 off.
    const bool stale_readbacks = deferred_readbacks && [] {
        const char* value = std::getenv("LBPPC_STALE_READBACK");
        return !(value && value[0] == '0');
    }();
    template <bool track>
    void WatchReadback(VAddr address, u64 size);
    struct ReadbackImageStat {
        VAddr address;
        u32 width, height, bits, copies, cpu_accesses;
        vk::Format format;
        u64 Bytes() const { return u64{width} * height * bits / 8; }
    };
    std::array<ReadbackImageStat, 16> readback_images{};
    u64 readbacks_released = 0;
    ReadbackQueue<Vulkan::StagingBufferRef> pending_readbacks;
    std::mutex readback_mutex;
    std::atomic<bool> has_pending_readbacks{false};
    u64 readbacks_queued = 0, readbacks_completed = 0, readbacks_waited = 0;
    u64 readbacks_canceled = 0, readbacks_peak_bytes = 0;
    std::chrono::steady_clock::time_point readback_report = std::chrono::steady_clock::now();
    ReadbackSourceStats readback_sources;
    void RetireReadbacks();
    PageTable page_table;
    std::mutex mutex;
    /// lbp3: images with the same guest address (guarded by `mutex`). `backing` holds the
    /// complete contents; `writer` is a newer write not yet copied into it.
    struct AliasState {
        u64 backing_uid{};
        u64 writer_uid{};
        ImageId backing{};
        ImageId writer{};
        u32 members{};
        void ResetAuthority() {
            const u32 count = members;
            *this = {};
            members = count;
        }
    };
    tsl::robin_map<VAddr, AliasState> alias_states;
    std::atomic<u64> alias_generation{};
    [[nodiscard]] bool IsLiveImage(ImageId image_id, u64 image_uid) const {
        return image_id && slot_images.IsAllocated(image_id) &&
               slot_images[image_id].image_uid == image_uid;
    }
    template <typename Func>
    void ForEachAlias(const Image& image, Func&& func);
    void SynchronizeAlias(ImageId image_id);
    [[nodiscard]] bool CommitAliasWriter(AliasState& state);
    void CopyAlias(ImageId src_id, ImageId dst_id, const Extent3D& extent);
    void InvalidateAlias(Image& image);
    // lbp3: FindImage results for unchanged image registrations (guarded by `mutex`).
    struct FindImageCacheEntry {
        VAddr address = 0;
        u64 size = 0;
        Extent3D extent{};
        vk::Format format{};
        AmdGpu::ImageType type{};
        bool exact_fmt = false;
        BindingType binding{};
        u32 levels = 0;
        u32 layers = 0;
        u64 generation = ~0ULL;
        ImageId image_id{};
        int view_mip = -1;
        int view_slice = -1;
    };
    std::array<FindImageCacheEntry, 1024> find_image_cache{};
    std::atomic<u64> registry_generation{0};
    std::mutex samplers_mutex;
    std::mutex download_images_mutex;
    struct MetaDataInfo {
        MetaType type;
        s32 clear_mask = -1;
    };
    tsl::robin_map<VAddr, MetaDataInfo> surface_metas;
};

} // namespace VideoCore
