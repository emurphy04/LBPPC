// SPDX-FileCopyrightText: Copyright 2026 lbp3 contributors
// SPDX-License-Identifier: MIT
//
// lbp3_xess.dll: the only part of the project that uses the Intel XeSS SDK. Built with MSVC
// (libxess.lib is an MSVC import library); the port loads it at run time, next to Intel's
// libxess.dll. It implements the same C interface as lbp3_dlss.dll (gpu/dlss_bridge), so the
// port drives both through one loader (vk_dlss.cpp).

#include <algorithm>
#include <array>
#include <cstdio>
#include <string>
#include <vector>

#include "../dlss_bridge/lbp3_dlss_bridge.h" // Vulkan first: the XeSS headers expect its types

#include <xess/xess_vk.h>

namespace {

struct State {
    Lbp3DlssLogFn log{};
    std::vector<VkExtensionProperties> instance_extensions, device_extensions;
    VkInstance instance{};
    VkPhysicalDevice physical{};
    VkDevice device{};
    PFN_vkCmdPipelineBarrier cmd_pipeline_barrier{};
    xess_context_handle_t context{};
    Lbp3DlssFeature feature_desc{};
    bool configured{};
    bool feature{};
} state;

template <typename... Args>
void Log(int warning, const char* format, Args... args) {
    if (!state.log)
        return;
    std::array<char, 1024> text{};
    std::snprintf(text.data(), text.size(), format, args...);
    state.log(warning, text.data());
}

bool Check(const char* operation, xess_result_t result) {
    if (result < XESS_RESULT_SUCCESS) {
        Log(1, "%s failed: %d", operation, static_cast<int>(result));
        return false;
    }
    if (result > XESS_RESULT_SUCCESS) {
        Log(0, "%s: warning %d", operation, static_cast<int>(result));
    }
    return true;
}

void XessLog(const char* message, xess_logging_level_t level) {
    Log(level >= XESS_LOGGING_LEVEL_WARNING, "XeSS: %s", message ? message : "");
}

void ToProperties(uint32_t count, const char* const* names, std::vector<VkExtensionProperties>& out) {
    out.assign(count, VkExtensionProperties{});
    for (uint32_t i = 0; i < count; ++i) {
        std::snprintf(out[i].extensionName, sizeof(out[i].extensionName), "%s", names[i]);
    }
}

// The upscale ratio picks the XeSS 2 mode whose ratio is closest (1.0 is native anti-aliasing).
xess_quality_settings_t QualityForScale(float scale) {
    return scale >= 2.6f    ? XESS_QUALITY_SETTING_ULTRA_PERFORMANCE
           : scale >= 2.15f ? XESS_QUALITY_SETTING_PERFORMANCE
           : scale >= 1.85f ? XESS_QUALITY_SETTING_BALANCED
           : scale >= 1.6f  ? XESS_QUALITY_SETTING_QUALITY
           : scale >= 1.4f  ? XESS_QUALITY_SETTING_ULTRA_QUALITY
           : scale > 1.01f  ? XESS_QUALITY_SETTING_ULTRA_QUALITY_PLUS
                            : XESS_QUALITY_SETTING_AA;
}

int32_t Configure(const wchar_t*, const wchar_t*, Lbp3DlssLogFn log) {
    state.log = log;
    xess_version_t version{};
    if (!Check("Version query", xessGetVersion(&version)))
        return 0;
    Log(0, "Intel XeSS %u.%u.%u", version.major, version.minor, version.patch);
    state.configured = true;
    return 1;
}

int32_t InstanceExtensions(uint32_t* count, const VkExtensionProperties** extensions) {
    const char* const* names{};
    uint32_t api_version{};
    if (!state.configured ||
        !Check("Instance extension query",
               xessVKGetRequiredInstanceExtensions(count, &names, &api_version)))
        return 0;
    ToProperties(*count, names, state.instance_extensions);
    *extensions = state.instance_extensions.data();
    return 1;
}

int32_t DeviceExtensions(VkInstance instance, VkPhysicalDevice physical, uint32_t* count,
                         const VkExtensionProperties** extensions) {
    const char* const* names{};
    if (!state.configured ||
        !Check("Device extension query",
               xessVKGetRequiredDeviceExtensions(instance, physical, count, &names)))
        return 0;
    ToProperties(*count, names, state.device_extensions);
    *extensions = state.device_extensions.data();
    return 1;
}

int32_t Initialize(VkInstance instance, VkPhysicalDevice physical, VkDevice device,
                   PFN_vkGetInstanceProcAddr, PFN_vkGetDeviceProcAddr get_device_proc) {
    if (!state.configured || state.context)
        return 0;
    state.cmd_pipeline_barrier = reinterpret_cast<PFN_vkCmdPipelineBarrier>(
        get_device_proc(device, "vkCmdPipelineBarrier"));
    if (!state.cmd_pipeline_barrier ||
        !Check("Context creation", xessVKCreateContext(instance, physical, device, &state.context)))
        return 0;
    state.instance = instance;
    state.physical = physical;
    state.device = device;
    xessSetLoggingCallback(state.context, XESS_LOGGING_LEVEL_WARNING, XessLog);
    if (xessIsOptimalDriver(state.context) == XESS_RESULT_WARNING_OLD_DRIVER) {
        Log(1, "the GPU driver is older than XeSS recommends");
    }
    return 1;
}

uint32_t InitFlags(const Lbp3DlssFeature& desc) {
    return (desc.depth_inverted ? XESS_INIT_FLAG_INVERTED_DEPTH : 0) |
           (desc.hdr ? XESS_INIT_FLAG_ENABLE_AUTOEXPOSURE : XESS_INIT_FLAG_LDR_INPUT_COLOR);
}

void ReleaseFeature() {
    // XeSS has one context for the device; a new size or mode is a new xessVKInit on it.
    state.feature = false;
}

int32_t CreateFeature(VkCommandBuffer, const Lbp3DlssFeature* desc) {
    if (!state.context || !desc)
        return 0;
    state.feature = false;
    const float scale = float(desc->output_width) / float(std::max(desc->input_width, 1u));
    xess_vk_init_params_t parameters{};
    parameters.outputResolution = {desc->output_width, desc->output_height};
    parameters.qualitySetting = QualityForScale(scale);
    parameters.initFlags = InitFlags(*desc);
    if (!Check("XeSS initialization", xessVKInit(state.context, &parameters)))
        return 0;
    // Our motion vectors are render-resolution pixels, current to previous: XeSS's own units.
    xessSetVelocityScale(state.context, 1.0f, 1.0f);
    state.feature_desc = *desc;
    state.feature = true;
    Log(0, "XeSS %ux%u -> %ux%u, mode %d%s", desc->input_width, desc->input_height,
        desc->output_width, desc->output_height, static_cast<int>(parameters.qualitySetting),
        desc->hdr ? ", HDR input" : "");
    return 1;
}

xess_vk_image_view_info Wrap(const Lbp3DlssImage& image) {
    return {image.view, image.image, image.range, image.format, image.width, image.height};
}

// The port keeps its images in GENERAL; XeSS reads its inputs in SHADER_READ_ONLY_OPTIMAL.
void Transition(VkCommandBuffer command, const Lbp3DlssEvaluate& evaluate, bool to_read_only) {
    const VkImageLayout general = VK_IMAGE_LAYOUT_GENERAL;
    const VkImageLayout read_only = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    std::array<VkImageMemoryBarrier, 3> barriers{};
    const Lbp3DlssImage* images[] = {&evaluate.color, &evaluate.depth, &evaluate.motion};
    for (size_t i = 0; i < barriers.size(); ++i) {
        auto& b = barriers[i];
        b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT;
        b.dstAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT;
        b.oldLayout = to_read_only ? general : read_only;
        b.newLayout = to_read_only ? read_only : general;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = images[i]->image;
        b.subresourceRange = images[i]->range;
        // A combined depth/stencil image changes layout with both aspects.
        if (b.subresourceRange.aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT) {
            const VkFormat f = images[i]->format;
            if (f == VK_FORMAT_D32_SFLOAT_S8_UINT || f == VK_FORMAT_D24_UNORM_S8_UINT ||
                f == VK_FORMAT_D16_UNORM_S8_UINT) {
                b.subresourceRange.aspectMask |= VK_IMAGE_ASPECT_STENCIL_BIT;
            }
        }
    }
    state.cmd_pipeline_barrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                               VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr,
                               uint32_t(barriers.size()), barriers.data());
}

int32_t Evaluate(VkCommandBuffer command, const Lbp3DlssEvaluate* evaluate) {
    if (!state.feature || !evaluate)
        return 0;
    xess_vk_execute_params_t parameters{};
    parameters.colorTexture = Wrap(evaluate->color);
    parameters.depthTexture = Wrap(evaluate->depth);
    parameters.velocityTexture = Wrap(evaluate->motion);
    parameters.outputTexture = Wrap(evaluate->output);
    parameters.jitterOffsetX = evaluate->jitter_x;
    parameters.jitterOffsetY = evaluate->jitter_y;
    parameters.exposureScale = 1.0f;
    parameters.resetHistory = evaluate->reset ? 1 : 0;
    parameters.inputWidth = state.feature_desc.input_width;
    parameters.inputHeight = state.feature_desc.input_height;
    Transition(command, *evaluate, true);
    const bool ok = Check("XeSS execution", xessVKExecute(state.context, command, &parameters));
    Transition(command, *evaluate, false);
    return ok ? 1 : 0;
}

void Shutdown() {
    state.feature = false;
    if (state.context) {
        xessDestroyContext(state.context);
        state.context = nullptr;
    }
}

const Lbp3DlssApi api{LBP3_DLSS_BRIDGE_ABI, Configure,      InstanceExtensions, DeviceExtensions,
                      Initialize,           CreateFeature,  Evaluate,           ReleaseFeature,
                      Shutdown};

} // namespace

extern "C" __declspec(dllexport) const Lbp3DlssApi* Lbp3XessGetApi() {
    return &api;
}

// Optional, outside the shared interface: XeSS's own chain of the device feature structures it
// needs (owned by libxess). The port enables those of them the GPU supports.
extern "C" __declspec(dllexport) const void* Lbp3XessRequiredDeviceFeatures(VkInstance instance,
                                                                           VkPhysicalDevice physical) {
    void* features{};
    return Check("Device feature query",
                 xessVKGetRequiredDeviceFeatures(instance, physical, &features))
               ? features
               : nullptr;
}
