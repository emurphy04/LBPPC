// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "common/debug.h"
#include "common/elf_info.h"
#include "common/io_file.h"
#include "common/path_util.h"
#include "common/singleton.h"
#include "core/debug_state.h"
#include "core/emulator_settings.h"
#include "sdl_window.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/renderdoc.h"
#include "video_core/renderer_vulkan/vk_platform.h"
#include "bbport_overlay.h"
#include "bbport_settings.h"
#include "lbp3_record.h" // lbp3 (merge M-R7): video recording
#include "bbport_bug_report.h" // lbp3 (merge M-R8): the bug report's picture (opt-in)
#include "lbp3_drawdiff.h"     // lbp3 (merge M-R8): F10 effect capture pictures
#include "miniz.h"
#include "video_core/renderer_vulkan/vk_temporal_upscaler.h"
#include "common/thread.h"
#include "video_core/renderer_vulkan/vk_low_latency.h"
#include "video_core/renderer_vulkan/vk_present_timing.h"
#include "video_core/renderer_vulkan/vk_presenter.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"
#include "video_core/texture_cache/image.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <csetjmp>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string_view>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <limits>
#include <memory>
#include <span>
#include <sstream>
#include <system_error>
#include <thread>
#include <vector>
#include <vk_mem_alloc.h>
#include "lbp3_frame_rate.h"
#include "video_core/buffer_cache/lbppc_drawpos.h"
#ifdef MemoryBarrier
#undef MemoryBarrier // bbport: winnt.h macro (through fmt), clashes with vk::MemoryBarrier
#endif

namespace Vulkan {

bool CanBlitToSwapchain(const vk::PhysicalDevice physical_device, vk::Format format) {
    const vk::FormatProperties props{physical_device.getFormatProperties(format)};
    return static_cast<bool>(props.optimalTilingFeatures & vk::FormatFeatureFlagBits::eBlitDst);
}

[[nodiscard]] vk::ImageSubresourceLayers MakeImageSubresourceLayers() {
    return vk::ImageSubresourceLayers{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .mipLevel = 0,
        .baseArrayLayer = 0,
        .layerCount = 1,
    };
}

[[nodiscard]] vk::ImageBlit MakeImageBlit(s32 frame_width, s32 frame_height, s32 dst_width,
                                          s32 dst_height, s32 offset_x, s32 offset_y) {
    return vk::ImageBlit{
        .srcSubresource = MakeImageSubresourceLayers(),
        .srcOffsets =
            std::array{
                vk::Offset3D{
                    .x = 0,
                    .y = 0,
                    .z = 0,
                },
                vk::Offset3D{
                    .x = frame_width,
                    .y = frame_height,
                    .z = 1,
                },
            },
        .dstSubresource = MakeImageSubresourceLayers(),
        .dstOffsets =
            std::array{
                vk::Offset3D{
                    .x = offset_x,
                    .y = offset_y,
                    .z = 0,
                },
                vk::Offset3D{
                    .x = offset_x + dst_width,
                    .y = offset_y + dst_height,
                    .z = 1,
                },
            },
    };
}

[[nodiscard]] vk::ImageBlit MakeImageBlitStretch(s32 frame_width, s32 frame_height,
                                                 s32 swapchain_width, s32 swapchain_height) {
    return MakeImageBlit(frame_width, frame_height, swapchain_width, swapchain_height, 0, 0);
}

static vk::Rect2D FitImage(s32 frame_width, s32 frame_height, s32 swapchain_width,
                           s32 swapchain_height) {
    float frame_aspect = static_cast<float>(frame_width) / frame_height;
    float swapchain_aspect = static_cast<float>(swapchain_width) / swapchain_height;

    u32 dst_width = swapchain_width;
    u32 dst_height = swapchain_height;

    if (frame_aspect > swapchain_aspect) {
        dst_height = static_cast<s32>(swapchain_width / frame_aspect);
    } else {
        dst_width = static_cast<s32>(swapchain_height * frame_aspect);
    }

    const s32 offset_x = (swapchain_width - dst_width) / 2;
    const s32 offset_y = (swapchain_height - dst_height) / 2;

    return vk::Rect2D{{offset_x, offset_y}, {dst_width, dst_height}};
}

[[nodiscard]] vk::ImageBlit MakeImageBlitFit(s32 frame_width, s32 frame_height, s32 swapchain_width,
                                             s32 swapchain_height) {
    const auto& dst_rect = FitImage(frame_width, frame_height, swapchain_width, swapchain_height);

    return MakeImageBlit(frame_width, frame_height, dst_rect.extent.width, dst_rect.extent.height,
                         dst_rect.offset.x, dst_rect.offset.y);
}

// lbppc: the whole frame into the 16:9 area its picture was laid out for, centred in the swapchain.
[[nodiscard]] vk::ImageBlit MakeImageBlitPillarbox(s32 frame_width, s32 frame_height, s32 swapchain_width,
                                                   s32 swapchain_height) {
    const auto& dst_rect = FitImage(frame_height * 16 / 9, frame_height, swapchain_width, swapchain_height);
    return MakeImageBlit(frame_width, frame_height, dst_rect.extent.width, dst_rect.extent.height,
                         dst_rect.offset.x, dst_rect.offset.y);
}

// bbport: screenshot capture and ImGui overlays removed; the port presents directly.

Presenter::Presenter(Frontend::WindowSDL& window_, AmdGpu::Liverpool* liverpool_)
    : window{window_}, liverpool{liverpool_},
      instance{window, EmulatorSettings.GetGpuId(), EmulatorSettings.IsVkValidationEnabled(),
               EmulatorSettings.IsVkCrashDiagnosticEnabled()},
      draw_scheduler{instance, true}, present_scheduler{instance}, flip_scheduler{instance},
      swapchain{instance, window}, runtime{instance, draw_scheduler},
      rasterizer{std::make_unique<Rasterizer>(instance, draw_scheduler, runtime, liverpool)},
      texture_cache{rasterizer->GetTextureCache()} {
    const u32 num_images = swapchain.GetImageCount();
    const vk::Device device = instance.GetDevice();

    // Create presentation frames.
    present_frames.resize(num_images);
    overlap_hudless_frames.resize(num_images);
    for (u32 i = 0; i < num_images; i++) {
        Frame& frame = present_frames[i];
        frame.id = i;
        auto fence = Check<"create present done fence">(
            device.createFence({.flags = vk::FenceCreateFlagBits::eSignaled}));
        frame.present_done = fence;
        free_queue.push(&frame);
    }

    fsr_settings.enable = EmulatorSettings.IsFsrEnabled();
    fsr_settings.use_rcas = EmulatorSettings.IsRcasEnabled();
    fsr_settings.rcas_attenuation =
        static_cast<float>(EmulatorSettings.GetRcasAttenuation() / 1000.f);

    fsr_pass.Create(device, instance.GetAllocator(), num_images);
    // bbport: frames are composed in RGBA8 (what frame generation reads and writes) and
    // blitted into the swapchain's format.
    pp_pass.Create(device, FrameGenerator::ColorFormat);
    // bbport: the overlay draws over every presented image, generated ones included: its
    // vertex buffers must not be reused while one of them is still drawn.
    BbOverlay::Init(instance, swapchain.GetSurfaceFormat().format,
                    num_images * (FrameGenerator::MaxGenerated + 1));

    frame_generator = std::make_unique<FrameGenerator>(instance, draw_scheduler);
    swapchain_frame_gen = frame_generator->Wanted();
    rasterizer->GetUpscaler().SetFrameGenerator(frame_generator.get());
}

Presenter::~Presenter() {
    rasterizer->GetUpscaler().SetFrameGenerator(nullptr);

    draw_scheduler.Finish();
    frame_generator->DrainOverlap();
    present_scheduler.Finish();
    flip_scheduler.Finish();
    Check(draw_scheduler.CommandBuffer().reset());
    Check(present_scheduler.CommandBuffer().reset());
    Check(flip_scheduler.CommandBuffer().reset());

    const vk::Device device = instance.GetDevice();
    for (auto& frame : present_frames) {
        DestroyGenerated(&frame);
        vmaDestroyImage(instance.GetAllocator(), frame.image, frame.allocation);
        device.destroyImageView(frame.image_view);
        device.destroyFence(frame.present_done);
    }
    for (auto& frame : overlap_hudless_frames) {
        if (frame.image_view) device.destroyImageView(frame.image_view);
        if (frame.image) vmaDestroyImage(instance.GetAllocator(), frame.image, frame.allocation);
    }
    if (hudless_frame.image) {
        vmaDestroyImage(instance.GetAllocator(), hudless_frame.image, hudless_frame.allocation);
        device.destroyImageView(hudless_frame.image_view);
    }
}

void Presenter::DestroyGenerated(Frame* frame, u32 from) {
    const vk::Device device = instance.GetDevice();
    for (u32 i = from; i < frame->generated.size(); ++i) {
        auto& generated = frame->generated[i];
        if (generated.view) {
            device.destroyImageView(generated.view);
        }
        if (generated.image) {
            vmaDestroyImage(instance.GetAllocator(), generated.image, generated.allocation);
        }
        generated = {};
    }
    frame->generated_count = std::min(frame->generated_count, from);
}

u32 Presenter::EnsureGenerated(Frame* frame, u32 count) {
    // Only as many as the setting asks for (FSR 3.1 and DLSS 2x: one): at 4K each is 33 MB,
    // and every presentation frame has its own. The rest are freed (the frame's fence was
    // waited for in GetRenderFrame, so the GPU is done with them).
    count = std::min<u32>(count, u32(frame->generated.size()));
    DestroyGenerated(frame, count);
    const vk::Device device = instance.GetDevice();
    for (u32 i = 0; i < count; ++i) {
        auto& generated = frame->generated[i];
        if (generated.image) {
            continue;
        }
        const VkImageCreateInfo image_info = static_cast<VkImageCreateInfo>(vk::ImageCreateInfo{
            .imageType = vk::ImageType::e2D,
            .format = FrameGenerator::ColorFormat,
            .extent = {frame->width, frame->height, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = vk::SampleCountFlagBits::e1,
            .usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled |
                     vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst,
        });
        const VmaAllocationCreateInfo alloc_info = {
            .usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE,
        };
        VkImage image{};
        if (vmaCreateImage(instance.GetAllocator(), &image_info, &alloc_info, &image,
                           &generated.allocation, nullptr) != VK_SUCCESS) {
            LOG_ERROR(Render_Vulkan, "Frame generation: no memory for the generated frames");
            DestroyGenerated(frame, i);
            return i;
        }
        generated.image = vk::Image{image};
        SetObjectName(device, generated.image, "Generated frame #{}.{}", frame->id, i);
        generated.view = Check<"create generated frame view">(device.createImageView({
            .image = generated.image,
            .viewType = vk::ImageViewType::e2D,
            .format = FrameGenerator::ColorFormat,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        }));
    }
    return count;
}

void Presenter::ReleaseFrameGen(Frame* frame) {
    DestroyGenerated(frame);
    if (frame_generator->Wanted()) {
        return; // HDR output only: the rest is kept for when it is off again
    }
    // Switched off: the other frames free theirs when they are next used.
    if (hudless_frame.image) {
        // The previous frames' commands may still read it.
        draw_scheduler.DeferOperation([allocator = instance.GetAllocator(),
                                       device = instance.GetDevice(),
                                       image = hudless_frame.image, view = hudless_frame.image_view,
                                       allocation = hudless_frame.allocation] {
            device.destroyImageView(view);
            vmaDestroyImage(allocator, image, allocation);
        });
        hudless_frame.image = vk::Image{};
        hudless_frame.image_view = vk::ImageView{};
        hudless_frame.allocation = {};
        hudless_frame.width = hudless_frame.height = 0;
    }
    frame_generator->Release();
}

bool Presenter::IsVideoOutSurface(const AmdGpu::ColorBuffer& color_buffer) const {
    return std::ranges::find(vo_buffers_addr, color_buffer.Address()) != vo_buffers_addr.cend();
}

void Presenter::RecreateFrame(Frame* frame, u32 width, u32 height) {
    const vk::Device device = instance.GetDevice();
    if (frame->image_view) {
        device.destroyImageView(frame->image_view);
    }
    if (frame->image) {
        vmaDestroyImage(instance.GetAllocator(), frame->image, frame->allocation);
    }
    DestroyGenerated(frame); // made again at the new size when needed

    const vk::Format format = FrameGenerator::ColorFormat;
    const vk::ImageCreateInfo image_info = {
        .flags = vk::ImageCreateFlagBits::eMutableFormat,
        .imageType = vk::ImageType::e2D,
        .format = format,
        .extent = {width, height, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = vk::SampleCountFlagBits::e1,
        .usage = vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferDst |
                 vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eSampled,
    };

    const VmaAllocationCreateInfo alloc_info = {
        .flags = VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT,
        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE,
        .requiredFlags = 0,
        .preferredFlags = 0,
        .pool = VK_NULL_HANDLE,
        .pUserData = nullptr,
    };

    VkImage unsafe_image{};
    VkImageCreateInfo unsafe_image_info = static_cast<VkImageCreateInfo>(image_info);

    VkResult result = vmaCreateImage(instance.GetAllocator(), &unsafe_image_info, &alloc_info,
                                     &unsafe_image, &frame->allocation, nullptr);
    if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY) {
        // bbport: VRAM full (the texture cache fills the budget on 4-8 GB cards): past the
        // budget, in system memory if need be, as buffers and images do (buffer.cpp).
        NoteOverBudget("presentation frame");
        VmaAllocationCreateInfo over_budget = alloc_info;
        over_budget.flags &= ~VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT;
        result = vmaCreateImage(instance.GetAllocator(), &unsafe_image_info, &over_budget,
                                &unsafe_image, &frame->allocation, nullptr);
    }
    if (result != VK_SUCCESS) [[unlikely]] {
        LOG_CRITICAL(Render_Vulkan, "Failed allocating texture with error {}",
                     vk::to_string(vk::Result{result}));
        UNREACHABLE();
    }
    frame->image = vk::Image{unsafe_image};
    SetObjectName(device, frame->image, "Frame image #{}", frame->id);

    const vk::ImageViewCreateInfo view_info = {
        .image = frame->image,
        .viewType = vk::ImageViewType::e2D,
        .format = format,
        .subresourceRange{
            .aspectMask = vk::ImageAspectFlagBits::eColor,
            .baseMipLevel = 0,
            .levelCount = 1,
            .baseArrayLayer = 0,
            .layerCount = 1,
        },
    };
    auto view = Check<"create frame image view">(device.createImageView(view_info));
    frame->image_view = view;
    frame->width = width;
    frame->height = height;

    frame->is_hdr = swapchain.GetHDR();
}

Frame* Presenter::PrepareLastFrame() {
    if (last_submit_frame == nullptr) {
        return nullptr;
    }

    Frame* frame = last_submit_frame;

    while (true) {
        vk::Result result = instance.GetDevice().waitForFences(frame->present_done, false,
                                                               std::numeric_limits<u64>::max());
        if (result == vk::Result::eSuccess) {
            break;
        }
        if (result == vk::Result::eTimeout) {
            continue;
        }
        if (result == vk::Result::eErrorDeviceLost) {
            instance.ReportDeviceLost("waiting for a frame");
        }
        ASSERT_MSG(result != vk::Result::eErrorDeviceLost,
                   "Device lost during waiting for a frame");
    }

    auto& scheduler = flip_scheduler;
    scheduler.EndRendering();
    const auto cmdbuf = scheduler.CommandBuffer();

    const auto frame_subresources = vk::ImageSubresourceRange{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .baseMipLevel = 0,
        .levelCount = 1,
        .baseArrayLayer = 0,
        .layerCount = VK_REMAINING_ARRAY_LAYERS,
    };

    const auto pre_barrier =
        vk::ImageMemoryBarrier2{.srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                                .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentRead,
                                .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                                .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
                                .oldLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
                                .newLayout = vk::ImageLayout::eGeneral,
                                .image = frame->image,
                                .subresourceRange{frame_subresources}};

    cmdbuf.pipelineBarrier2(vk::DependencyInfo{
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &pre_barrier,
    });

    // Flush frame creation commands.
    frame->ready_semaphore = scheduler.GetWorkSemaphore()->Handle();
    frame->ready_tick = scheduler.CurrentTick();
    SubmitInfo info{};
    scheduler.Flush(info);
    return frame;
}

static vk::Format GetFrameViewFormat(const Libraries::VideoOut::PixelFormat format) {
    switch (format) {
    case Libraries::VideoOut::PixelFormat::A8B8G8R8Srgb:
        return vk::Format::eR8G8B8A8Srgb;
    case Libraries::VideoOut::PixelFormat::A8R8G8B8Srgb:
        return vk::Format::eB8G8R8A8Srgb;
    case Libraries::VideoOut::PixelFormat::A2R10G10B10:
    case Libraries::VideoOut::PixelFormat::A2R10G10B10Srgb:
    case Libraries::VideoOut::PixelFormat::A2R10G10B10Bt2020Pq:
        return vk::Format::eA2R10G10B10UnormPack32;
    default:
        break;
    }
    UNREACHABLE_MSG("Unknown format={}", static_cast<u32>(format));
    return {};
}

// lbppc (blur/smear fix): the index of the frame dump PrepareFrame just made, for driver.cpp's present kind line.
std::atomic<int> g_frame_dumped{-1};

// bbport: raw copy of an image for BB_FRAME_DUMP_TRIGGER, written once the GPU is done.
static void DumpRaw(const Instance& instance, Scheduler& scheduler, vk::CommandBuffer cmdbuf,
                    vk::Image image, vk::ImageLayout layout, u32 w, u32 h, const char* name,
                    int index) {
    const VkBufferCreateInfo buffer_ci{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                       .size = VkDeviceSize(w) * h * 4,
                                       .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    const VmaAllocationCreateInfo alloc_ci{
        .flags = VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT,
        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST};
    VkBuffer buffer{};
    VmaAllocation allocation{};
    VmaAllocationInfo info{};
    if (vmaCreateBuffer(instance.GetAllocator(), &buffer_ci, &alloc_ci, &buffer, &allocation,
                        &info) != VK_SUCCESS) {
        return;
    }
    cmdbuf.copyImageToBuffer(image, layout, buffer,
                             vk::BufferImageCopy{.imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
                                                 .imageExtent = {w, h, 1}});
    const char* dir = std::getenv("BB_DUMP_DIR");
    char path[512];
    std::snprintf(path, sizeof(path), "%s/%s_%03d_%ux%u.raw", dir && *dir ? dir : "out/dump", name,
                  index, w, h);
    scheduler.DeferPriorityOperation([allocator = instance.GetAllocator(), buffer, allocation, info,
                                      size = buffer_ci.size, file = std::string{path}] {
        vmaInvalidateAllocation(allocator, allocation, 0, VK_WHOLE_SIZE);
        if (FILE* f = std::fopen(file.c_str(), "wb")) {
            std::fwrite(info.pMappedData, 1, size, f);
            std::fclose(f);
        }
        vmaDestroyBuffer(allocator, buffer, allocation);
    });
}

// lbp3 (merge M-R8; their DumpCapturePng, F75 / PT4-REPORT): the presented image as a PNG, scaled down to at most
// `max_width` pixels wide (by at least `min_factor`), encoded on a worker thread; `done` is called with whether the
// file was written. Their effect capture (present_NN_<kind>.png in the capture folder) and the bug report's picture
// (only when the player turned report_picture on) use it.
static void DumpCapturePng(const Instance& instance, Scheduler& scheduler, vk::CommandBuffer cmdbuf,
                           vk::Image image, vk::ImageLayout layout, u32 w, u32 h, bool bgr, std::string path,
                           u32 max_width = 960, u32 min_factor = 2, std::function<void(bool)> done = {}) {
    const VkBufferCreateInfo buffer_ci{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                       .size = VkDeviceSize(w) * h * 4,
                                       .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    const VmaAllocationCreateInfo alloc_ci{
        .flags = VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT,
        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST};
    VkBuffer buffer{};
    VmaAllocation allocation{};
    VmaAllocationInfo info{};
    if (vmaCreateBuffer(instance.GetAllocator(), &buffer_ci, &alloc_ci, &buffer, &allocation, &info) != VK_SUCCESS) {
        if (done) {
            done(false);
        }
        return;
    }
    cmdbuf.copyImageToBuffer(image, layout, buffer,
                             vk::BufferImageCopy{.imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
                                                 .imageExtent = {w, h, 1}});
    scheduler.DeferPriorityOperation([allocator = instance.GetAllocator(), buffer, allocation, info, w, h, bgr,
                                      path = std::move(path), max_width, min_factor, done = std::move(done)] {
        vmaInvalidateAllocation(allocator, allocation, 0, VK_WHOLE_SIZE);
        const u32 k = std::max(min_factor, (w + max_width - 1) / max_width);
        const u32 ow = w / k, oh = h / k;
        std::vector<u8> rgb(size_t(ow) * oh * 3);
        const u8* src = static_cast<const u8*>(info.pMappedData);
        for (u32 y = 0; y < oh; ++y) {
            for (u32 x = 0; x < ow; ++x) {
                u8* d = &rgb[(size_t(y) * ow + x) * 3];
                for (int c = 0; c < 3; ++c) {
                    const int sc = bgr ? 2 - c : c;
                    u32 sum = 0;
                    for (u32 yy = 0; yy < k; ++yy) {
                        const u8* row = src + (size_t(k * y + yy) * w + size_t(k) * x) * 4;
                        for (u32 xx = 0; xx < k; ++xx) {
                            sum += row[xx * 4 + sc];
                        }
                    }
                    d[c] = u8((sum + k * k / 2) / (k * k));
                }
            }
        }
        vmaDestroyBuffer(allocator, buffer, allocation);
        std::thread([rgb = std::move(rgb), ow, oh, path, done] {
            size_t len = 0;
            void* png = tdefl_write_image_to_png_file_in_memory_ex(rgb.data(), int(ow), int(oh), 3, &len,
                                                                   done ? 6 : 9, MZ_FALSE);
            bool written = false;
            if (png) {
                std::ofstream f(std::filesystem::path(std::u8string(path.begin(), path.end())), std::ios::binary);
                written = bool(f.write(static_cast<const char*>(png), std::streamsize(len)));
                mz_free(png);
            }
            if (done) {
                done(written);
            }
        }).detach();
    });
}

Frame* Presenter::PrepareFrame(const Libraries::VideoOut::BufferAttributeGroup& attribute,
                               VAddr cpu_address) {
    // bbport: BB_FRAME_DUMP_TRIGGER=<file>: when the file exists it is removed and this frame's
    // guest display buffer and presented image are written to BB_DUMP_DIR (default out/dump)
    // as raw 32-bit pixels (menus and movies included; the upscaler dumps scene frames only).
    static const char* frame_dump_trigger = std::getenv("BB_FRAME_DUMP_TRIGGER");
    static int frame_dump_index = 0;
    // lbppc diagnostics: BB_FRAME_DUMP_COUNT=<n>: each trigger dumps n frames in a row (frame generation checks).
    static const int frame_dump_count = [] {
        const char* env = std::getenv("BB_FRAME_DUMP_COUNT");
        return env ? std::max(1, std::atoi(env)) : 1;
    }();
    static int frame_dump_more = 0;
    bool frame_dump = frame_dump_trigger && std::remove(frame_dump_trigger) == 0;
    if (frame_dump) {
        frame_dump_more = frame_dump_count - 1;
    } else if (frame_dump_more > 0) {
        --frame_dump_more;
        frame_dump = true;
    }
    // bbport: scaled upscaler presets: the output-size display buffer drawn by the port.
    TemporalUpscaler::Display display{};
    const bool upscaled = rasterizer->GetUpscaler().DisplayOverride(cpu_address, display);
    VideoCore::ImageId image_id{};
    if (!upscaled) {
        auto desc = VideoCore::TextureCache::ImageDesc{attribute, cpu_address};
        image_id = texture_cache.FindImage(desc);
        texture_cache.UpdateImage(image_id);
    }

    Frame* frame = GetRenderFrame();

    const auto frame_subresources = vk::ImageSubresourceRange{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .baseMipLevel = 0,
        .levelCount = 1,
        .baseArrayLayer = 0,
        .layerCount = VK_REMAINING_ARRAY_LAYERS,
    };

    const auto pre_barrier = vk::ImageMemoryBarrier2{
        .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentRead,
        .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
        .oldLayout = vk::ImageLayout::eUndefined,
        .newLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .image = frame->image,
        .subresourceRange{frame_subresources},
    };

    draw_scheduler.EndRendering();
    auto cmdbuf = draw_scheduler.CommandBuffer();
    cmdbuf.pipelineBarrier2(vk::DependencyInfo{
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &pre_barrier,
    });

    VideoCore::ImageViewInfo view_info{};
    view_info.format = GetFrameViewFormat(attribute.attrib.pixel_format);
    // Exclude alpha from output frame to avoid blending with UI.
    view_info.mapping.a = vk::ComponentSwizzle::eOne;

    vk::ImageView image_view{};
    vk::Extent2D image_size{};
    if (upscaled) {
        const auto device = instance.GetDevice();
        image_view = Check(device.createImageView({
            .image = display.image,
            .viewType = vk::ImageViewType::e2D,
            .format = view_info.format,
            .components = {vk::ComponentSwizzle::eIdentity, vk::ComponentSwizzle::eIdentity,
                           vk::ComponentSwizzle::eIdentity, vk::ComponentSwizzle::eOne},
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        }));
        draw_scheduler.DeferOperation([device, image_view] { device.destroyImageView(image_view); });
        image_size = vk::Extent2D{display.width, display.height};
        const vk::ImageMemoryBarrier2 to_read{
            .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
            .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
            .oldLayout = vk::ImageLayout::eGeneral,
            .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .image = display.image,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        };
        cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &to_read});
    } else {
        auto& image = texture_cache.GetImage(image_id);
        if (frame_dump) {
            runtime.Transit(&image, vk::ImageLayout::eTransferSrcOptimal,
                            vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferRead);
            runtime.FlushBarriers();
            DumpRaw(instance, draw_scheduler, cmdbuf, image.GetImage(),
                    vk::ImageLayout::eTransferSrcOptimal, image.info.size.width,
                    image.info.size.height, "display", frame_dump_index);
        }
        image_view = *image.FindView(view_info).image_view;
        image_size = vk::Extent2D{image.info.size.width, image.info.size.height};
        runtime.Transit(&image, vk::ImageLayout::eShaderReadOnlyOptimal,
                        vk::PipelineStageFlagBits2::eFragmentShader,
                        vk::AccessFlagBits2::eShaderRead);
        runtime.FlushBarriers();
    }
    expected_ratio = static_cast<float>(image_size.width) / static_cast<float>(image_size.height);

    // lbp3 (merge M-R7): video recording (lbp3_record.h; off unless lbppc.ini recording=1 and F9): the game image at
    // the recording size, independent of the window. LBPPC's generated frames (frame generation) are not recorded:
    // a video of a frame-generation session has the game's own frames.
    // merge M-R8: lbppc.ini record_generated=1 (off by default; their recording has frame generation's frames): with
    // frame generation on, the presented pictures (window size) are recorded instead, generated ones first, after
    // generation below.
    const double record_now = Lbp3Record::Now();
    const double record_interval =
        record_last_prepare > 0.0 ? std::min(record_now - record_last_prepare, 0.1) : 0.0;
    record_last_prepare = record_now;
    const bool record_after_generation = Lbp3Record::Active() && BbSettings::Get().record_generated &&
                                         frame_generator->Wanted() && !frame->is_hdr;
    if (!record_after_generation) {
        const bool record_srgb =
            view_info.format == vk::Format::eR8G8B8A8Srgb || view_info.format == vk::Format::eB8G8R8A8Srgb;
        record_pass.Capture(cmdbuf, image_view, image_size, record_srgb, record_now);
    }

    image_view = fsr_pass.Render(cmdbuf, image_view, image_size, {frame->width, frame->height},
                                 fsr_settings, frame->is_hdr);

    // Vulkan has no sRGB variant of the 10-bit format, so an A2R10G10B10Srgb buffer reaches
    // the post process pass still sRGB encoded and has to be decoded there instead.
    pp_settings.srgb_input =
        attribute.attrib.pixel_format == Libraries::VideoOut::PixelFormat::A2R10G10B10Srgb;
    // bbport: Bloodborne is an SDR game, so with HDR on in Windows the desktop decodes the
    // swapchain as sRGB; the pass corrects that to gamma 2.2 (BB_HDR_GAMMA=0 turns it off).
    pp_settings.sdr_on_hdr = window.IsOnHdrDisplay() && EmulatorSettings.IsHdrGammaEnabled();
    pp_pass.Render(cmdbuf, image_view, image_size, *frame, pp_settings);

    // bbport: frame generation: the frames between the previous frame and this one.
    frame->generated_count = 0;
    frame->detached_output = false;
    BbSettings::Get().frame_gen_hdr = frame->is_hdr;
    // bbport: also for the upscaled display (outputs other than 1080p): composed the same way.
    if (!frame_generator->Wanted() || frame->is_hdr) {
        ReleaseFrameGen(frame);
        frame_generator->Skip(); // HDR: this frame's inputs are not used
    } else {
        // At most the frames the display can show between two of the game's (present thread):
        // more are dropped by Mailbox, and with FIFO they would slow the game to the display.
        const u32 count = std::min(EnsureGenerated(frame, frame_generator->WantedCount()),
                                   frame_gen_limit.load(std::memory_order_relaxed));
        // Detached HUD composition needs a frame-owned image, kept until its present fence.
        Frame& hudless_target = FrameGenerator::OverlapWanted()
            ? overlap_hudless_frames.at(frame->id) : hudless_frame;
        // The picture before the UI, composed like the frame (equal outside the UI).
        vk::Image hudless{};
        vk::ImageView hudless_view{};
        vk::Extent2D hudless_size{};
        if (const auto source = frame_generator->Hudless(view_info.format, hudless_size);
            count && source && hudless_size == image_size) {
            if (hudless_target.width != frame->width || hudless_target.height != frame->height ||
                !hudless_target.image) {
                // A single image: the previous frames' commands may still read the old one.
                draw_scheduler.WaitSubmitted();
                RecreateFrame(&hudless_target, frame->width, frame->height);
            }
            const vk::ImageMemoryBarrier2 to_target{
                .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
                .srcAccessMask = vk::AccessFlagBits2::eShaderRead,
                .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
                .oldLayout = vk::ImageLayout::eUndefined,
                .newLayout = vk::ImageLayout::eColorAttachmentOptimal,
                .image = hudless_target.image,
                .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
            };
            cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &to_target});
            const auto scaled = fsr_pass.Render(cmdbuf, source, hudless_size,
                                                {frame->width, frame->height}, fsr_settings,
                                                frame->is_hdr);
            pp_pass.Render(cmdbuf, scaled, hudless_size, hudless_target, pp_settings);
            hudless = hudless_target.image;
            hudless_view = hudless_target.image_view;
        }
        // Also with none: a frame without generation starts the sequence over.
        std::array<FrameGenerator::Output, FrameGenerator::MaxGenerated> outputs{};
        for (u32 i = 0; i < count; ++i) {
            outputs[i] = {frame->generated[i].image, frame->generated[i].view};
        }
        frame->generated_count = frame_generator->Generate(
            cmdbuf, frame->image, frame->image_view,
            vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferDst |
                vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eSampled,
            hudless, hudless_view, frame->width, frame->height,
            std::span<const FrameGenerator::Output>{outputs.data(), count});
    }
    if (frame_dump) {
        // The presented image as the swapchain blit reads it (General after the pass), and
        // the generated frames shown before it.
        const vk::MemoryBarrier2 done{.srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
                                      .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
                                      .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
                                      .dstAccessMask = vk::AccessFlagBits2::eTransferRead};
        cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &done});
        for (u32 i = 0; i < frame->generated_count; ++i) {
            char name[16];
            std::snprintf(name, sizeof(name), "generated%u", i);
            DumpRaw(instance, draw_scheduler, cmdbuf, frame->generated[i].image,
                    vk::ImageLayout::eGeneral, frame->width, frame->height, name,
                    frame_dump_index);
        }
        DumpRaw(instance, draw_scheduler, cmdbuf, frame->image, vk::ImageLayout::eGeneral,
                frame->width, frame->height, "output", frame_dump_index);
        // lbppc: the picture before the UI the generated frame was composed with (frame generation checks).
        if (frame->generated_count && !FrameGenerator::OverlapWanted() && hudless_frame.image &&
            hudless_frame.width == frame->width && hudless_frame.height == frame->height) {
            DumpRaw(instance, draw_scheduler, cmdbuf, hudless_frame.image, vk::ImageLayout::eGeneral,
                    frame->width, frame->height, "hudless", frame_dump_index);
        }
        g_frame_dumped = frame_dump_index;
        ++frame_dump_index;
    }

    // Flush frame creation commands.
    const u64 draw_ready_tick = draw_scheduler.CurrentTick();
    const auto detached = frame_generator->CompletionTicket();
    if (record_after_generation) { // merge M-R8 (see above): in the order they are shown
        constexpr bool srgb = FrameGenerator::ColorFormat == vk::Format::eR8G8B8A8Srgb ||
                              FrameGenerator::ColorFormat == vk::Format::eB8G8R8A8Srgb;
        const vk::Extent2D size{frame->width, frame->height};
        // Generated frames finished on another queue (a detached ticket) are not in this command buffer's order.
        const u32 generated = detached.semaphore ? 0 : frame->generated_count;
        for (u32 i = 0; i < generated; ++i) {
            const double at = record_now - record_interval * double(generated - i) / double(generated + 1);
            record_pass.Capture(cmdbuf, frame->generated[i].view, size, srgb, at, vk::ImageLayout::eGeneral);
        }
        record_pass.Capture(cmdbuf, frame->image_view, size, srgb, record_now, vk::ImageLayout::eGeneral);
    }
    frame->detached_output = bool(detached.semaphore);
    frame->ready_semaphore = detached.semaphore ? detached.semaphore : draw_scheduler.GetWorkSemaphore()->Handle();
    frame->ready_tick = detached.semaphore ? detached.tick : draw_ready_tick;
    SubmitInfo info{};
    draw_scheduler.Flush(info);

    // bbport: the GPU command thread runs at most BB_FRAMES_AHEAD (default 1) guest frames
    // ahead of the GPU: it waits here for the frame that many flips back. When the GPU is the
    // bottleneck it finishes frames at an even rate; without this bound the command thread ran
    // ahead and then blocked wherever a resource ran out, so flips (and the guest's frame
    // timing) came in bursts: 12.5/25 ms alternation at 80 FPS. 0 turns it off.
    static const u32 frames_ahead = [] {
        const char* env = std::getenv("BB_FRAMES_AHEAD");
        return env ? u32(std::max(0, std::atoi(env))) : 1u;
    }();
    if (frames_ahead) {
        recent_frame_ticks.push_back(draw_ready_tick);
        while (recent_frame_ticks.size() > frames_ahead) {
            const u64 tick = recent_frame_ticks.front();
            recent_frame_ticks.pop_front();
            if (recent_frame_ticks.size() == frames_ahead) {
                draw_scheduler.Wait(tick);
            }
        }
    }
    // lbppc: LBPPC_PILLARBOX=1 shows a frame without a 3D scene (movies, loading and boot screens) in a centred
    // 16:9 area of a wider display buffer. Off by default: since probe.c widens the game's 2D layout for
    // ultrawide, those screens are laid out for the full width, and the 16:9 area squeezed them (a narrow
    // loading badge between black bars).
    static const bool pillarbox = [] {
        const char* env = std::getenv("LBPPC_PILLARBOX");
        return env && env[0] == '1';
    }();
    const bool scene = rasterizer->TakeSceneDrawn();
    frame->pillarbox = pillarbox && !scene && frame->width * 9 > frame->height * 16 + 9;
    static bool was_pillarbox = false;
    if (frame->pillarbox != was_pillarbox && std::getenv("LBPPC_PILLARBOX_LOG")) {
        std::printf("Presenter: %s\n", frame->pillarbox ? "16:9 (no 3D scene)" : "full width");
    }
    was_pillarbox = frame->pillarbox;
    return frame;
}

Frame* Presenter::PrepareBlankFrame(bool present_thread) {
    // Request a free presentation frame.
    Frame* frame = GetRenderFrame();
    frame->generated_count = 0;
    frame->detached_output = false;
    frame->pillarbox = false;

    auto& scheduler = present_thread ? present_scheduler : draw_scheduler;
    scheduler.EndRendering();

    const auto cmdbuf = scheduler.CommandBuffer();

    constexpr vk::ImageSubresourceRange simple_subresource = {
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .levelCount = 1,
        .layerCount = 1,
    };
    const auto pre_barrier = vk::ImageMemoryBarrier2{
        .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentRead,
        .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
        .oldLayout = vk::ImageLayout::eUndefined,
        .newLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .image = frame->image,
        .subresourceRange = simple_subresource,
    };

    const auto post_barrier = vk::ImageMemoryBarrier2{
        .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
        .oldLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .newLayout = vk::ImageLayout::eGeneral,
        .image = frame->image,
        .subresourceRange = simple_subresource,
    };

    const vk::RenderingAttachmentInfo attachment = {
        .imageView = frame->image_view,
        .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eClear,
        .storeOp = vk::AttachmentStoreOp::eStore,
    };
    const vk::RenderingInfo rendering_info = {
        .renderArea =
            {
                .extent = {frame->width, frame->height},
            },
        .layerCount = 1,
        .colorAttachmentCount = 1u,
        .pColorAttachments = &attachment,
    };

    cmdbuf.pipelineBarrier2(vk::DependencyInfo{
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &pre_barrier,
    });

    cmdbuf.beginRendering(rendering_info);
    cmdbuf.endRendering();

    cmdbuf.pipelineBarrier2(vk::DependencyInfo{
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &post_barrier,
    });

    // Flush frame creation commands.
    frame->ready_semaphore = scheduler.GetWorkSemaphore()->Handle();
    frame->ready_tick = scheduler.CurrentTick();
    SubmitInfo info{};
    scheduler.Flush(info);
    return frame;
}

// lbp3 (merge S2, from LittleBigPlanet 3 PC vk_presenter.cpp): the GPU has finished a frame (F94 timed flips).
void Presenter::WaitRendered(vk::Semaphore ready, u64 tick) {
    if (!ready) {
        return;
    }
    const vk::SemaphoreWaitInfo info{
        .semaphoreCount = 1,
        .pSemaphores = &ready,
        .pValues = &tick,
    };
    // A lost device ends the process with a report; a timeout waits again (reported once > 5 s).
    for (int seconds = 1;; ++seconds) {
        const vk::Result result = instance.GetDevice().waitSemaphores(&info, 1'000'000'000);
        if (result == vk::Result::eSuccess) {
            break;
        }
        if (result == vk::Result::eErrorDeviceLost) {
            GpuFault::Lost(instance.GetDevice(), "waitSemaphores (frame rendered)");
        }
        if (result != vk::Result::eTimeout) {
            break;
        }
        if (seconds == 5) {
            GpuFault::Report(instance.GetDevice(), "frame-rendered wait stuck > 5 s", result);
        }
    }
}

void Presenter::Present(Frame* frame, bool is_reusing_frame, bool is_game_frame) {
    if (!is_reusing_frame && is_game_frame && LbppcDrawPos::Enabled()) {
        LbppcDrawPos::FlipStage(6);
    }
    present_scheduler.SetExecutionQueue(frame->detached_output
        ? instance.GetPresentQueue() : instance.GetGraphicsQueue());
    // Free the frame for reuse
    const auto free_frame = [&] {
        if (!is_reusing_frame) {
            last_submit_frame = frame;
            std::scoped_lock fl{free_mutex};
            free_queue.push(frame);
            free_cv.notify_one();
        }
    };

    // bbport: a minimized window has no pixels on Windows (0x0); keep the swapchain and skip
    // presenting until the window is restored.
    // lbppc (#114): SDL can still give the old size then (exclusive fullscreen): the surface itself says so.
    if (window.GetWidth() == 0 || window.GetHeight() == 0 || swapchain.IsPaused()) {
        free_frame();
        return;
    }

    // Recreate the swapchain if the window was resized.
    // bbport: also when frame generation was switched in the menu: it presents several images
    // per game frame and the swapchain gets one more for them (Swapchain::SetSurfaceProperties).
    // lbppc test: LBPPC_FG_CYCLE=<seconds>: frame generation switched as from the menu every that many seconds,
    // through every change between Off, FSR 3.1 and DLSS (DLSS left out where it is unsupported).
    if (static const double cycle_s = [] {
            const char* env = std::getenv("LBPPC_FG_CYCLE");
            return env ? std::strtod(env, nullptr) : 0.0;
        }();
        cycle_s > 0.0) {
        static auto next = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        static u32 step = 0;
        if (std::chrono::steady_clock::now() >= next) {
            next = std::chrono::steady_clock::now() +
                   std::chrono::milliseconds(static_cast<long long>(cycle_s * 1000));
            static constexpr int order[] = {BbSettings::FrameGenFsr3, BbSettings::FrameGenDlss,
                                            BbSettings::FrameGenOff,  BbSettings::FrameGenDlss,
                                            BbSettings::FrameGenFsr3, BbSettings::FrameGenOff};
            int provider = order[step++ % 6];
            if (provider == BbSettings::FrameGenDlss && BbSettings::Get().dlssg_max_multiplier <= 1) {
                provider = BbSettings::FrameGenFsr3;
            }
            std::printf("Frame generation test: switching to %d (step %u)\n", provider, step);
            std::fflush(stdout);
            BbSettings::SelectFrameGen(provider);
        }
    }
    // lbppc: switched off, the frame generation swapchain stays until the draw thread has released the
    // provider (FrameGenerator::Holds).
    const bool frame_gen = frame_generator->Wanted() || frame_generator->Holds();
    if (window.GetWidth() != swapchain.GetWidth() || window.GetHeight() != swapchain.GetHeight() ||
        frame_gen != swapchain_frame_gen) {
        swapchain_frame_gen = frame_gen;
        // lbppc: the old swapchain is destroyed after vkDeviceWaitIdle, which must not run while another thread
        // submits or presents (Vulkan: every queue externally synchronized): switching frame generation in a level
        // crashed in the driver on this thread (#43 test LBPPC_FG_CYCLE).
        std::scoped_lock submit_lock{Scheduler::submit_mutex};
        swapchain.Recreate(window.GetWidth(), window.GetHeight());
    }

    // bbport: frame generation: the generated frames first, then the game's own, evenly
    // spaced over the interval between the game's frames (the generated ones belong to the
    // time before this frame). A frame shown again has none.
    u32 generated = is_reusing_frame ? 0 : frame->generated_count;
    const auto start = std::chrono::steady_clock::now();
    if (!is_reusing_frame && is_game_frame) {
        const double ms =
            std::chrono::duration<double, std::milli>(start - last_game_present).count();
        if (ms > 1.0 && ms < 100.0) {
            game_frame_ms = game_frame_ms + (ms - game_frame_ms) * 0.1;
        }
        last_game_present = start;
    }
    const auto step = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
        std::chrono::duration<double, std::milli>(game_frame_ms / (generated + 1)));
    // The game must never wait for generated frames: when every frame is in use (the GPU
    // thread would block on the next one, and the game on its GPU work: Uncharted 3 asserts
    // in FrameBegin) they are dropped and the game's frame goes out at once.
    const auto behind = [this] {
        std::scoped_lock lock{free_mutex};
        return free_queue.empty();
    };
    if (generated && behind()) {
        generated = 0;
    }
    const auto wait_until = [](std::chrono::steady_clock::time_point at) {
        // The system sleep is coarse: sleep most of the way, then spin.
        constexpr auto spin = std::chrono::microseconds(1500);
        const auto now = std::chrono::steady_clock::now();
        if (at - now > spin) {
            std::this_thread::sleep_for(at - now - spin);
        }
        while (std::chrono::steady_clock::now() < at) {
            std::this_thread::yield();
        }
    };
    u32 shown = 0;
    for (; shown < generated; ++shown) {
        if (shown > 0) {
            if (behind()) {
                break;
            }
            wait_until(start + step * shown);
        }
        PresentImage(frame, frame->generated[shown].image, false);
    }
    if (shown && !behind()) {
        wait_until(start + step * shown);
    }
    // lbppc (#71/#38): LBPPC_PRESENT_PACE (off by default; not with frame generation, which paces its own images).
    // "gpu": a game frame is presented once the GPU has finished it, not while it still draws (low latency shows
    // it at once, and the driver then took it ~10 ms later, at times ~20 ms for 12 frames in a row: one 41-44 ms
    // and one 23-25 ms interval on screen). "<ms>": held until that long after its flip (a fixed delay).
    static const double pace_ms = [] {
        const char* env = std::getenv("LBPPC_PRESENT_PACE");
        if (!env || !env[0] || env[0] == '0') {
            return 0.0;
        }
        const double ms = std::string_view{env} == "gpu" ? -1.0 : std::strtod(env, nullptr);
        std::printf("Present pacing: %s\n", ms < 0 ? "after the GPU finished the frame" : env);
        return ms;
    }();
    if (pace_ms != 0.0 && !is_reusing_frame && is_game_frame && !frame_gen && !shown &&
        frame->flip_time != std::chrono::steady_clock::time_point{}) {
        if (pace_ms < 0.0) {
            const vk::SemaphoreWaitInfo gpu_done{
                .semaphoreCount = 1,
                .pSemaphores = &frame->ready_semaphore,
                .pValues = &frame->ready_tick,
            };
            (void)instance.GetDevice().waitSemaphores(gpu_done, 100'000'000); // at most 100 ms
        } else {
            Common::PreciseSleepUntil(frame->flip_time +
                                      std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                          std::chrono::duration<double, std::milli>(pace_ms)));
        }
    }
    if (!is_reusing_frame && is_game_frame && PresentTiming::Wanted()) {
        PresentTiming::WatchGpu(instance.GetDevice(), frame->ready_semaphore, frame->ready_tick);
    }
    const auto presented_generated = std::chrono::steady_clock::now();
    present_latency_id = !is_reusing_frame && is_game_frame ? frame->latency_id : 0;
    LowLatency::WatchGpu(present_latency_id, frame->ready_semaphore, frame->ready_tick);
    const bool presented = PresentImage(frame, frame->image, true);
    present_latency_id = 0;
    if (!presented) {
        if (shown) {
            // The frame's fence was not reset and so does not cover the generated frames'
            // blits: they must be done before the frame is drawn again.
            present_scheduler.Finish();
        }
        free_frame();
        return;
    }
    if (!is_reusing_frame && is_game_frame) {
        UpdateFrameGenLimit(frame_gen, std::chrono::duration<double, std::milli>(
                                           std::chrono::steady_clock::now() - start)
                                           .count());
    }
    // bbport: BB_FPS_LOG=1: frame generation's pacing every 5 seconds.
    static const bool fg_trace = [] {
        const char* env = std::getenv("BB_FPS_LOG");
        return env && env[0] == '1';
    }();
    if (fg_trace && is_game_frame && !is_reusing_frame) {
        static auto window = start;
        static u32 frames = 0, made = 0, shown_total = 0;
        static double busy_ms = 0.0, present_ms = 0.0;
        ++frames;
        made += frame->generated_count;
        shown_total += shown;
        const auto end = std::chrono::steady_clock::now();
        busy_ms += std::chrono::duration<double, std::milli>(end - start).count();
        present_ms += std::chrono::duration<double, std::milli>(end - presented_generated).count();
        const double elapsed = std::chrono::duration<double>(end - window).count();
        if (elapsed >= 5.0) {
            std::printf("Frame generation pacing: %.1f game frames/s, %u generated, %u shown, "
                        "Present %.2f ms/frame (last image %.2f ms), interval %.2f ms\n",
                        frames / elapsed, made, shown_total, busy_ms / frames, present_ms / frames,
                        game_frame_ms.load());
            window = end;
            frames = made = shown_total = 0;
            busy_ms = present_ms = 0.0;
        }
    }

    free_frame();
    if (!is_reusing_frame && is_game_frame) {
        DebugState.IncFlipFrameNum();
    }
}

void Presenter::UpdateFrameGenLimit(bool wanted, double present_ms) {
    auto& settings = BbSettings::Get();
    settings.game_fps = float(1000.0 / game_frame_ms.load(std::memory_order_relaxed));
    if (!wanted) {
        frame_gen_limit = 0;
        settings.frame_gen_now = 0;
        settings.frame_gen_flip_limit = 0;
        present_busy = 0.0;
        present_behind_since = {};
        return;
    }
    const double interval = game_frame_ms.load(std::memory_order_relaxed);
    const u32 hz = BbDisplayRefreshHz();
    const auto now = std::chrono::steady_clock::now();
    const u32 before = frame_gen_limit.load(std::memory_order_relaxed);
    u32 limit = before;
    // The images the display shows per game frame: 60 FPS on 144 Hz has room for one generated
    // frame, on 240 Hz for three. Decided once a second from that second's game frame rate
    // (single slow frames while an area loads do not count): down at once when 10% short, up
    // after two seconds with 5% to spare.
    ++limit_frames;
    const double window_s = std::chrono::duration<double>(now - limit_window).count();
    if (window_s >= 1.0) {
        const double ratio = hz * window_s / limit_frames;
        limit_window = now;
        limit_frames = 0;
        if (window_s < 2.0) { // not the first, nor after a pause of the game
            if (limit > 0 && ratio < (limit + 1) * 0.9) {
                while (limit > 0 && ratio < (limit + 1) * 0.9) {
                    --limit;
                }
                limit_up_seconds = 0;
            } else if (limit < FrameGenerator::MaxGenerated && ratio >= (limit + 2) * 0.95) {
                if (++limit_up_seconds >= 2) {
                    ++limit;
                    limit_up_seconds = 0;
                }
            } else {
                limit_up_seconds = 0;
            }
        }
    }
    const bool fifo = swapchain.WaitsForDisplay();
    if (!settings.frame_gen_fit_display || fifo) {
        // The multiplier as chosen, past the display's refresh rate with an uncapped game (the
        // display shows the newest image at each refresh); with FIFO the game is capped below
        // instead. The pause below still applies.
        limit = FrameGenerator::MaxGenerated;
    }
    // The share of the game's frame interval spent presenting its images: paced, about
    // count / (count + 1). Near one the presentation holds the game back (FIFO on a display
    // slower than measured, a GPU too slow for generation): off for a while, longer each time.
    // Each frame counts at most 1.2: one long hitch (a load, a shader compile) is not a
    // display that cannot keep up; about ten overloaded frames in a row are.
    present_busy += (std::min(present_ms / interval, 1.2) - present_busy) * 0.1;
    // lbppc: steadier (0.1.6; testers' FSR drop-outs). With FIFO and the game capped so that its
    // frames and the generated ones fit, presenting fills the interval by design (each image waits
    // for its refresh: "33.6 of 33.5 ms" at 30 FPS on 60 Hz): there presenting is behind only when
    // the game falls clearly below the cap. And it must stay behind for 2 s without a break: a
    // hitch (a shader compile at a bubble pickup, 217 ms) is not a display that cannot keep up.
    const int cap = settings.frame_gen_flip_limit.load(std::memory_order_relaxed);
    const bool held_back =
        present_busy > 0.97 && (!fifo || cap <= 0 || interval > 1.1 * 1000.0 / cap);
    if (!held_back) {
        present_behind_since = {};
    } else if (present_behind_since == std::chrono::steady_clock::time_point{}) {
        present_behind_since = now;
    }
    if (before && held_back && now - present_behind_since >= std::chrono::seconds(2)) {
        present_behind_since = {};
        frame_gen_hold_seconds =
            now - frame_gen_hold_until > std::chrono::seconds(60)
                ? 5
                : std::min(frame_gen_hold_seconds * 2, 120);
        frame_gen_hold_until = now + std::chrono::seconds(frame_gen_hold_seconds);
        std::printf("Frame generation: paused for %d s, presenting does not keep up (%.1f of "
                    "%.1f ms per game frame; FIFO present mode or a slower display?)\n",
                    frame_gen_hold_seconds, present_ms, interval);
        present_busy = 0.0;
    }
    if (now < frame_gen_hold_until) {
        limit = 0;
    }
    if (limit != before && settings.frame_gen_fit_display) {
        std::printf("Frame generation: %u generated per game frame (display %u Hz, game %.0f "
                    "FPS)\n",
                    limit, hz, 1000.0 / interval);
    }
    // FIFO (V-Sync; AMD's Windows driver has no Mailbox) shows at most `hz` images a second
    // and makes each one more wait for the display: the game is capped so that its frames and
    // the generated ones fit, e.g. 72 FPS for 2x on 144 Hz (VideoOut applies it).
    int flip_limit = 0;
    if (fifo && limit) {
        const u32 count = std::min(frame_generator->WantedCount(), limit);
        flip_limit = count ? int(hz / (count + 1)) : 0;
    }
    if (flip_limit != settings.frame_gen_flip_limit.exchange(flip_limit) && flip_limit) {
        std::printf("Frame generation: V-Sync (FIFO) at %u Hz: the game is capped at %d FPS so "
                    "its frames and the generated ones fit\n",
                    hz, flip_limit);
    }
    frame_gen_limit = limit;
    settings.frame_gen_now = int(limit);
    settings.frame_gen_display_hz = int(hz);
}

bool Presenter::PresentImage(Frame* frame, vk::Image image, bool last) {
    // lbppc (#71, LBPPC_DRAWPOS): where the present's time goes (DrawPresent lines).
    const bool timing = LbppcDrawPos::Enabled();
    if (timing) {
        LbppcDrawPos::PresentStage(0);
    }
    if (swapchain.PresentModeChanged()) { // lbppc: the menu's V-Sync, live
        std::scoped_lock submit_lock{Scheduler::submit_mutex};
        swapchain.UpdatePresentMode();
    }
    const bool acquired = swapchain.AcquireNextImage();
    if (timing) {
        LbppcDrawPos::PresentStage(1);
    }
    if (!acquired) {
        {
            std::scoped_lock submit_lock{Scheduler::submit_mutex}; // lbppc: as for the frame generation switch
            swapchain.Recreate(window.GetWidth(), window.GetHeight());
        }
        if (!swapchain.AcquireNextImage()) {
            // User resizes the window too fast and GPU can't keep up. Skip this frame.
            LOG_WARNING(Render_Vulkan, "Skipping frame!");
            return false;
        }
    }

    // Reset fence for queue submission. Do it here instead of GetRenderFrame() because we may
    // skip frame because of slow swapchain recreation. If a frame skip occurs, we skip signal
    // the frame's present fence and future GetRenderFrame() call will hang waiting for this frame.
    if (last) {
        const auto reset_result = instance.GetDevice().resetFences(frame->present_done);
        ASSERT_MSG(reset_result == vk::Result::eSuccess,
                   "Unexpected error resetting present done fence: {}",
                   vk::to_string(reset_result));
    }

    // bbport: the frame is blitted (letterboxed) straight into the swapchain image.
    const vk::Image swapchain_image = swapchain.Image();
    auto& scheduler = present_scheduler;
    const auto cmdbuf = scheduler.CommandBuffer();

    if (EmulatorSettings.IsVkHostMarkersEnabled()) {
        cmdbuf.beginDebugUtilsLabelEXT(vk::DebugUtilsLabelEXT{
            .pLabelName = "Present",
        });
    }

    {
        const vk::Extent2D extent = swapchain.GetExtent();
        SetExpectedGameSize(s32(extent.width), s32(extent.height));
        const vk::ImageSubresourceRange color_range{
            .aspectMask = vk::ImageAspectFlagBits::eColor,
            .baseMipLevel = 0,
            .levelCount = 1,
            .baseArrayLayer = 0,
            .layerCount = VK_REMAINING_ARRAY_LAYERS,
        };
        const std::array pre_barriers{
            vk::ImageMemoryBarrier{
                .srcAccessMask = vk::AccessFlagBits::eNone,
                .dstAccessMask = vk::AccessFlagBits::eTransferWrite,
                .oldLayout = vk::ImageLayout::eUndefined,
                .newLayout = vk::ImageLayout::eTransferDstOptimal,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = swapchain_image,
                .subresourceRange = color_range,
            },
            vk::ImageMemoryBarrier{
                .srcAccessMask =
                    vk::AccessFlagBits::eColorAttachmentWrite | vk::AccessFlagBits::eShaderWrite,
                .dstAccessMask = vk::AccessFlagBits::eTransferRead,
                .oldLayout = vk::ImageLayout::eGeneral,
                .newLayout = vk::ImageLayout::eTransferSrcOptimal,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = image,
                .subresourceRange = color_range,
            },
        };
        cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands,
                               vk::PipelineStageFlagBits::eTransfer, vk::DependencyFlagBits::eByRegion,
                               {}, {}, pre_barriers);
        const vk::ClearColorValue black{std::array<float, 4>{0.0f, 0.0f, 0.0f, 1.0f}};
        cmdbuf.clearColorImage(swapchain_image, vk::ImageLayout::eTransferDstOptimal, black, color_range);
        const vk::MemoryBarrier clear_done{
            .srcAccessMask = vk::AccessFlagBits::eTransferWrite,
            .dstAccessMask = vk::AccessFlagBits::eTransferWrite,
        };
        cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer, vk::PipelineStageFlagBits::eTransfer,
                               vk::DependencyFlagBits::eByRegion, clear_done, {}, {});
        cmdbuf.blitImage(image, vk::ImageLayout::eTransferSrcOptimal, swapchain_image,
                         vk::ImageLayout::eTransferDstOptimal,
                         frame->pillarbox
                             ? MakeImageBlitPillarbox(frame->width, frame->height, extent.width,
                                                      extent.height)
                             : MakeImageBlitFit(frame->width, frame->height, extent.width, extent.height),
                         vk::Filter::eLinear);
        // lbp3 (merge M-R8): their effect capture's pictures (F10, off by default) and the bug report's picture (only
        // with report_picture on): the game frame as shown, without the menu, before the overlay draws.
        if (last && image == frame->image && !frame->is_hdr) {
            constexpr vk::Format format = FrameGenerator::ColorFormat;
            const bool bgr = format == vk::Format::eB8G8R8A8Srgb || format == vk::Format::eB8G8R8A8Unorm;
            const bool rgba = format == vk::Format::eR8G8B8A8Srgb || format == vk::Format::eR8G8B8A8Unorm;
            if (frame->drawdiff_index >= 0 && (bgr || rgba)) {
                char name[64];
                std::snprintf(name, sizeof(name), "/present_%02d_%c.png", frame->drawdiff_index,
                              frame->lbp3_kind ? char(frame->lbp3_kind) : '-');
                DumpCapturePng(instance, scheduler, cmdbuf, image, vk::ImageLayout::eTransferSrcOptimal,
                               frame->width, frame->height, bgr, Lbp3DrawDiff::CaptureDir() + name);
            }
            if (std::string shot = BbBugReport::TakePictureRequest(); !shot.empty()) {
                if (bgr || rgba) {
                    DumpCapturePng(instance, scheduler, cmdbuf, image, vk::ImageLayout::eTransferSrcOptimal,
                                   frame->width, frame->height, bgr, std::move(shot), 1920, 1,
                                   [](bool ok) { BbBugReport::PictureWritten(ok); });
                } else {
                    BbBugReport::PictureWritten(false);
                }
            }
        }
        // bbport: the settings menu / FPS counter over the frame, at display resolution.
        BbOverlay::NotePresent();
        Lbp3FrameRate::NotePresent(); // lbp3 F119 (merge S2): presents per second for the frame rate status
        const bool overlay = BbOverlay::Visible();
        const std::array post_barriers{
            vk::ImageMemoryBarrier{
                .srcAccessMask = vk::AccessFlagBits::eTransferWrite,
                .dstAccessMask = overlay ? vk::AccessFlagBits::eColorAttachmentRead |
                                               vk::AccessFlagBits::eColorAttachmentWrite
                                         : vk::AccessFlagBits::eNone,
                .oldLayout = vk::ImageLayout::eTransferDstOptimal,
                .newLayout = overlay ? vk::ImageLayout::eColorAttachmentOptimal
                                     : vk::ImageLayout::ePresentSrcKHR,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = swapchain_image,
                .subresourceRange = color_range,
            },
            vk::ImageMemoryBarrier{
                .srcAccessMask = vk::AccessFlagBits::eTransferRead,
                .dstAccessMask = vk::AccessFlagBits::eColorAttachmentWrite,
                .oldLayout = vk::ImageLayout::eTransferSrcOptimal,
                .newLayout = vk::ImageLayout::eGeneral,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = image,
                .subresourceRange = color_range,
            },
        };
        cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer,
                               vk::PipelineStageFlagBits::eAllCommands,
                               vk::DependencyFlagBits::eByRegion, {}, {}, post_barriers);
        if (overlay) {
            BbOverlay::Render(cmdbuf, swapchain.ImageView(), extent);
            const vk::ImageMemoryBarrier to_present{
                .srcAccessMask = vk::AccessFlagBits::eColorAttachmentWrite,
                .dstAccessMask = vk::AccessFlagBits::eNone,
                .oldLayout = vk::ImageLayout::eColorAttachmentOptimal,
                .newLayout = vk::ImageLayout::ePresentSrcKHR,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = swapchain_image,
                .subresourceRange = color_range,
            };
            cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eColorAttachmentOutput,
                                   vk::PipelineStageFlagBits::eBottomOfPipe,
                                   vk::DependencyFlagBits::eByRegion, {}, {}, to_present);
        }
    }
    if (EmulatorSettings.IsVkHostMarkersEnabled()) {
        cmdbuf.endDebugUtilsLabelEXT();
    }

    // Flush vulkan commands.

    SubmitInfo info{};
    info.AddWait(swapchain.GetImageAcquiredSemaphore());
    info.AddWait(frame->ready_semaphore, frame->ready_tick);
    info.AddSignal(swapchain.GetPresentReadySemaphore());
    if (last) {
        // Also covers the generated frames' submissions before it on this queue.
        info.AddSignal(frame->present_done);
    }

    if (timing) {
        LbppcDrawPos::PresentStage(2);
    }
    scheduler.Flush(info);
    if (timing) {
        LbppcDrawPos::PresentStage(3);
    }

    // Present to swapchain.
    {
        std::scoped_lock submit_lock{Scheduler::submit_mutex};
        if (timing) {
            LbppcDrawPos::PresentStage(4);
        }
        const u64 latency_id = last ? present_latency_id : 0;
        LowLatency::PresentStart(latency_id);
        if (!swapchain.Present(present_scheduler.ExecutionQueue(), latency_id) && window.GetWidth() != 0 && window.GetHeight() != 0) {
            swapchain.Recreate(window.GetWidth(), window.GetHeight());
        }
        LowLatency::PresentEnd(latency_id);
    }
    return true;
}

Frame* Presenter::GetRenderFrame() {
    // Wait for free presentation frames
    Frame* frame;
    {
        std::unique_lock lock{free_mutex};
        free_cv.wait(lock, [this] { return !free_queue.empty(); });
        LOG_DEBUG(Render_Vulkan, "Got render frame, remaining {}", free_queue.size() - 1);

        // Take the frame from the queue
        frame = free_queue.front();
        free_queue.pop();
    }

    const vk::Device device = instance.GetDevice();
    vk::Result result{};

    const auto wait = [&]() {
        result = device.waitForFences(frame->present_done, false, std::numeric_limits<u64>::max());
        return result;
    };

    // Wait for the presentation to be finished so all frame resources are free
    while (wait() != vk::Result::eSuccess) {
        if (result == vk::Result::eErrorDeviceLost) {
            instance.ReportDeviceLost("waiting for a frame");
        }
        ASSERT_MSG(result != vk::Result::eErrorDeviceLost,
                   "Device lost during waiting for a frame");
        // Retry if the waiting times out
        if (result == vk::Result::eTimeout) {
            continue;
        }
    }

    if (frame->width != expected_frame_width || frame->height != expected_frame_height ||
        frame->is_hdr != swapchain.GetHDR()) {
        RecreateFrame(frame, expected_frame_width, expected_frame_height);
    }

    return frame;
}

void Presenter::SetExpectedGameSize(s32 width, s32 height) {
    if (width <= 0 || height <= 0) {
        return; // no surface (minimized window): keep the last frame size
    }
    const float ratio = (float)width / (float)height;

    s32 frame_width = width, frame_height = height;
    if (ratio > expected_ratio) {
        frame_width = static_cast<s32>(height * expected_ratio);
    } else {
        frame_height = static_cast<s32>(width / expected_ratio);
    }
    if (frame_width <= 0 || frame_height <= 0) {
        return; // lbppc (#114): 1 x 1 gives 1 x 0, an image no driver makes: as above
    }
    expected_frame_width = frame_width;
    expected_frame_height = frame_height;
}

} // namespace Vulkan
