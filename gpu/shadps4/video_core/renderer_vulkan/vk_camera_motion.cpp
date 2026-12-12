// SPDX-License-Identifier: GPL-2.0-or-later
#include "video_core/renderer_vulkan/vk_camera_motion.h"

#include <cmath>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "lbp3_settings.h"
#include "lbp3_toggles.h"

#include "video_core/host_shaders/camera_motion_comp.h"
#include "video_core/host_shaders/camera_motion_debug_comp.h"
#include "video_core/host_shaders/camera_motion_vp_comp.h"
#include "video_core/host_shaders/camera_motion_vp_tex_comp.h"
#include "video_core/renderer_vulkan/lbp_camera.h"
#include "video_core/renderer_vulkan/scene_profile.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_object_motion.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "video_core/texture_cache/texture_cache.h"

namespace Vulkan {

namespace {

struct PushConstants {
    std::array<float, 12> reproject;
    std::array<float, 4> proj;
    std::array<float, 4> prev_proj;
    std::array<float, 2> size;
    std::array<float, 2> jitter;
    std::array<float, 2> previous_jitter;
    u32 mode;
};

/// a * b for 3x4 affine matrices (rows [R | t]).
std::array<float, 12> Multiply(const std::array<float, 12>& a, const std::array<float, 12>& b) {
    std::array<float, 12> out{};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 4; ++c) {
            float v = c == 3 ? a[r * 4 + 3] : 0.0f;
            for (int k = 0; k < 3; ++k) {
                v += a[r * 4 + k] * b[k * 4 + c];
            }
            out[r * 4 + c] = v;
        }
    }
    return out;
}

struct VpPushConstants {
    std::array<float, 16> reproject; ///< column-major (GLSL mat4)
    std::array<float, 2> size;
    std::array<float, 2> jitter;
    u32 mode;       ///< 1: object vectors (binding 2) valid
    float object_y; ///< sign of the object vectors' y
};

using Mat4 = std::array<float, 16>; // row-major

Mat4 Multiply4(const Mat4& a, const Mat4& b) {
    Mat4 out{};
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            double v = 0.0;
            for (int k = 0; k < 4; ++k) {
                v += double(a[r * 4 + k]) * double(b[k * 4 + c]);
            }
            out[r * 4 + c] = float(v);
        }
    }
    return out;
}

/// General 4x4 inverse (Gauss-Jordan, double precision); false when singular.
bool Invert4(const Mat4& m, Mat4& out) {
    double a[4][8];
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            a[r][c] = m[r * 4 + c];
            a[r][c + 4] = r == c ? 1.0 : 0.0;
        }
    }
    for (int col = 0; col < 4; ++col) {
        int pivot = col;
        for (int r = col + 1; r < 4; ++r) {
            if (std::abs(a[r][col]) > std::abs(a[pivot][col])) pivot = r;
        }
        if (std::abs(a[pivot][col]) < 1e-12) return false;
        if (pivot != col) {
            for (int c = 0; c < 8; ++c) std::swap(a[pivot][c], a[col][c]);
        }
        const double inv = 1.0 / a[col][col];
        for (int c = 0; c < 8; ++c) a[col][c] *= inv;
        for (int r = 0; r < 4; ++r) {
            if (r == col) continue;
            const double f = a[r][col];
            if (f == 0.0) continue;
            for (int c = 0; c < 8; ++c) a[r][c] -= f * a[col][c];
        }
    }
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) out[r * 4 + c] = float(a[r][c + 4]);
    }
    return true;
}

float Length3(const float* v) {
    return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

} // namespace

CameraMotion::CameraMotion(const Instance& instance_, Scheduler& scheduler_,
                           VideoCore::TextureCache& texture_cache_, Runtime& runtime_)
    : instance{instance_}, scheduler{scheduler_}, texture_cache{texture_cache_}, runtime{runtime_} {
    const char* env = std::getenv("LBP3_DEBUG_MOTION");
    debug_overlay = env && env[0] == '1';
    const char* upscaler = std::getenv("LBP3_UPSCALER");
    // The upscaler can be switched on from the menu at any time: the camera is always tracked
    // unless LBP3_UPSCALER=none.
    for_upscaler = !(upscaler && std::strcmp(upscaler, "none") == 0);
    // lbppc (merge G1): their camera from the scene profile's world-to-clip matrix only when our
    // LbpCamera is off (LBPPC_LBP_CAMERA=0; run.py turns ours on). A7 decides the default.
    vp_mode = SceneProfile::Current() != SceneProfile::Game::None && !LbpCamera::Enabled();
    // lbppc (M-R13): with a temporal upscaler (LBPPC_UPSCALE_PROFILE=lbp3) the profile's shaders name the scene
    // colour and depth (the draws the jitter applies to) while the camera stays LbpCamera's.
    profile_targets = vp_mode || SceneProfile::UpscaleProfile();
    std::printf("Camera motion: %s%s\n", vp_mode ? "scene profile camera (LittleBigPlanet 3 PC's)"
                                                  : "LbpCamera or scene constants (LBPPC's)",
                profile_targets && !vp_mode ? ", scene targets by the LBP3 profile (temporal upscaler)" : "");
    const auto device = instance.GetDevice();
    if (for_upscaler && vp_mode) {
        const std::array<vk::DescriptorSetLayoutBinding, 3> vp_bindings = {{
            {.binding = 0,
             .descriptorType = vk::DescriptorType::eSampledImage,
             .descriptorCount = 1,
             .stageFlags = vk::ShaderStageFlagBits::eCompute},
            {.binding = 1,
             .descriptorType = vk::DescriptorType::eStorageImage,
             .descriptorCount = 1,
             .stageFlags = vk::ShaderStageFlagBits::eCompute},
            {.binding = 2,
             .descriptorType = vk::DescriptorType::eStorageImage,
             .descriptorCount = 1,
             .stageFlags = vk::ShaderStageFlagBits::eCompute},
        }};
        vp_dummy = VideoCore::UniqueImage(device, instance.GetAllocator());
        vp_dummy.Create(vk::ImageCreateInfo{
            .imageType = vk::ImageType::e2D,
            .format = vk::Format::eR32G32B32A32Sfloat,
            .extent = {1, 1, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = vk::SampleCountFlagBits::e1,
            .tiling = vk::ImageTiling::eOptimal,
            .usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled,
            .initialLayout = vk::ImageLayout::eUndefined,
        });
        vp_dummy_view = Check(device.createImageViewUnique({
            .image = vk::Image(vp_dummy),
            .viewType = vk::ImageViewType::e2D,
            .format = vk::Format::eR32G32B32A32Sfloat,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        }));
        vp_desc_layout = Check(device.createDescriptorSetLayoutUnique({
            .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
            .bindingCount = static_cast<u32>(vp_bindings.size()),
            .pBindings = vp_bindings.data(),
        }));
        const vk::PushConstantRange vp_range{.stageFlags = vk::ShaderStageFlagBits::eCompute,
                                             .offset = 0,
                                             .size = sizeof(VpPushConstants)};
        vp_pipeline_layout = Check(device.createPipelineLayoutUnique({
            .setLayoutCount = 1,
            .pSetLayouts = &*vp_desc_layout,
            .pushConstantRangeCount = 1,
            .pPushConstantRanges = &vp_range,
        }));
        const auto vp_module = CompileSPV(CAMERA_MOTION_VP_COMP, device);
        vp_pipeline = Check(device.createComputePipelineUnique(
            {}, vk::ComputePipelineCreateInfo{
                    .stage = {.stage = vk::ShaderStageFlagBits::eCompute,
                              .module = vp_module,
                              .pName = "main"},
                    .layout = *vp_pipeline_layout,
                }));
        device.destroyShaderModule(vp_module);
        {   // lbp3 F113 MVTEX: the same pass with the object image sampled (read-only).
            auto tex_bindings = vp_bindings;
            tex_bindings[2].descriptorType = vk::DescriptorType::eSampledImage;
            vp_tex_desc_layout = Check(device.createDescriptorSetLayoutUnique({
                .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
                .bindingCount = static_cast<u32>(tex_bindings.size()),
                .pBindings = tex_bindings.data(),
            }));
            vp_tex_pipeline_layout = Check(device.createPipelineLayoutUnique({
                .setLayoutCount = 1,
                .pSetLayouts = &*vp_tex_desc_layout,
                .pushConstantRangeCount = 1,
                .pPushConstantRanges = &vp_range,
            }));
            const auto tex_module = CompileSPV(CAMERA_MOTION_VP_TEX_COMP, device);
            vp_tex_pipeline = Check(device.createComputePipelineUnique(
                {}, vk::ComputePipelineCreateInfo{
                        .stage = {.stage = vk::ShaderStageFlagBits::eCompute,
                                  .module = tex_module,
                                  .pName = "main"},
                        .layout = *vp_tex_pipeline_layout,
                    }));
            device.destroyShaderModule(tex_module);
        }
        std::printf("Camera motion: view-projection profile (scene_profile.h)\n");
    }
    if (for_upscaler) {
        const std::array<vk::DescriptorSetLayoutBinding, 3> motion_bindings = {{
            {.binding = 0,
             .descriptorType = vk::DescriptorType::eSampledImage,
             .descriptorCount = 1,
             .stageFlags = vk::ShaderStageFlagBits::eCompute},
            {.binding = 1,
             .descriptorType = vk::DescriptorType::eStorageImage,
             .descriptorCount = 1,
             .stageFlags = vk::ShaderStageFlagBits::eCompute},
            {.binding = 2,
             .descriptorType = vk::DescriptorType::eSampledImage,
             .descriptorCount = 1,
             .stageFlags = vk::ShaderStageFlagBits::eCompute},
        }};
        motion_desc_layout = Check(device.createDescriptorSetLayoutUnique({
            .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
            .bindingCount = static_cast<u32>(motion_bindings.size()),
            .pBindings = motion_bindings.data(),
        }));
        const vk::PushConstantRange range{.stageFlags = vk::ShaderStageFlagBits::eCompute,
                                          .offset = 0,
                                          .size = sizeof(PushConstants)};
        motion_pipeline_layout = Check(device.createPipelineLayoutUnique({
            .setLayoutCount = 1,
            .pSetLayouts = &*motion_desc_layout,
            .pushConstantRangeCount = 1,
            .pPushConstantRanges = &range,
        }));
        const auto motion_module = CompileSPV(CAMERA_MOTION_COMP, device);
        motion_pipeline = Check(device.createComputePipelineUnique(
            {}, vk::ComputePipelineCreateInfo{
                    .stage = {.stage = vk::ShaderStageFlagBits::eCompute,
                              .module = motion_module,
                              .pName = "main"},
                    .layout = *motion_pipeline_layout,
                }));
        device.destroyShaderModule(motion_module);
    }
    if (!debug_overlay) {
        return;
    }
    const std::array<vk::DescriptorSetLayoutBinding, 4> bindings = {{
        {.binding = 0,
         .descriptorType = vk::DescriptorType::eSampledImage,
         .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
        {.binding = 1,
         .descriptorType = vk::DescriptorType::eStorageImage,
         .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
        {.binding = 2,
         .descriptorType = vk::DescriptorType::eStorageBuffer,
         .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
        {.binding = 3,
         .descriptorType = vk::DescriptorType::eStorageBuffer,
         .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
    }};
    desc_layout = Check(device.createDescriptorSetLayoutUnique({
        .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
        .bindingCount = static_cast<u32>(bindings.size()),
        .pBindings = bindings.data(),
    }));
    const vk::PushConstantRange push_range{
        .stageFlags = vk::ShaderStageFlagBits::eCompute,
        .offset = 0,
        .size = sizeof(PushConstants),
    };
    pipeline_layout = Check(device.createPipelineLayoutUnique({
        .setLayoutCount = 1,
        .pSetLayouts = &*desc_layout,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &push_range,
    }));
    const auto module = CompileSPV(CAMERA_MOTION_DEBUG_COMP, device);
    overlay_pipeline = Check(device.createComputePipelineUnique(
        {}, vk::ComputePipelineCreateInfo{
                .stage = {.stage = vk::ShaderStageFlagBits::eCompute,
                          .module = module,
                          .pName = "main"},
                .layout = *pipeline_layout,
            }));
    device.destroyShaderModule(module);
    for (auto& frame : frames) {
        frame = std::make_unique<VideoCore::Buffer>(instance, 0, 3840ull * 2160 * 4,
                                                    VideoCore::MemoryType::DeviceLocal);
    }
    std::printf("GPU: camera motion debug overlay on\n");
}

CameraMotion::~CameraMotion() = default;

float CameraMotion::VerticalFov() const noexcept {
    if (vp_mode) {
        // Row 1 = y scale * camera up axis, row 3 = view direction (unit length).
        const float* m = vp_current.m.data();
        const float w = Length3(m + 12);
        const float y = Length3(m + 4);
        return w > 0.0f && y > 0.0f ? 2.0f * std::atan(w / y) : 1.0f;
    }
    return 2.0f * std::atan(1.0f / current.proj[1]);
}

float CameraMotion::Far() const noexcept {
    if (vp_mode) {
        // Clip z = k * w + c (D3D depth): z/w = 1 at the far plane.
        const float* m = vp_current.m.data();
        const float w = Length3(m + 12);
        const float k = w > 0.0f ? Length3(m + 8) / w : 0.0f;
        const float c = m[11] - k * m[15];
        const float far = std::abs(1.0f - k) > 1e-7f ? c / (1.0f - k) : 0.0f;
        return far > Near() ? far : 100000.0f;
    }
    return 3000.0f;
}

float CameraMotion::Near() const noexcept {
    if (vp_mode) {
        const float* m = vp_current.m.data();
        const float w = Length3(m + 12);
        const float k = w > 0.0f ? Length3(m + 8) / w : 0.0f;
        const float c = m[11] - k * m[15];
        const float near = k > 0.0f ? -c / k : 0.0f;
        return near > 0.0f ? near : 1.0f;
    }
    // depth = zs + zo / z is 0 at the near plane.
    return -current.proj[3] / current.proj[2];
}

bool CameraMotion::CameraBasis(std::array<float, 3>& position, std::array<float, 3>& right,
                               std::array<float, 3>& up,
                               std::array<float, 3>& forward) const noexcept {
    if (!vp_mode || !vp_current.valid) {
        return false;
    }
    const float* m = vp_current.m.data();
    const auto unit = [](const float* row, std::array<float, 3>& out) {
        const float length = Length3(row);
        if (length <= 0.0f) return false;
        out = {row[0] / length, row[1] / length, row[2] / length};
        return true;
    };
    // Rows of world-to-clip: x (right * x scale), y (up * y scale), w (view direction).
    if (!unit(m + 0, right) || !unit(m + 4, up) || !unit(m + 12, forward)) {
        return false;
    }
    // The eye: clip x = y = w = 0. Solve the 3x3 system of rows 0, 1 and 3 (Cramer).
    const float a[3][3] = {{m[0], m[1], m[2]}, {m[4], m[5], m[6]}, {m[12], m[13], m[14]}};
    const float b[3] = {-m[3], -m[7], -m[15]};
    const auto det3 = [](const float k[3][3]) {
        return k[0][0] * (k[1][1] * k[2][2] - k[1][2] * k[2][1]) -
               k[0][1] * (k[1][0] * k[2][2] - k[1][2] * k[2][0]) +
               k[0][2] * (k[1][0] * k[2][1] - k[1][1] * k[2][0]);
    };
    const float det = det3(a);
    if (std::abs(det) < 1e-12f) {
        position = {0.0f, 0.0f, 0.0f};
        return true;
    }
    for (int c = 0; c < 3; ++c) {
        float k[3][3];
        for (int r = 0; r < 3; ++r) {
            for (int j = 0; j < 3; ++j) k[r][j] = j == c ? b[r] : a[r][j];
        }
        position[c] = det3(k) / det;
    }
    return true;
}

float CameraMotion::FarPlane(float fallback) const noexcept {
    // depth = zs + zo / z is 1 at the far plane; zs = 1 is an infinite one.
    const float zs = current.proj[2], zo = current.proj[3];
    // lbppc: LBP3's zs is slightly above 1 (near 20, far 100000); zo / (1 - zs) holds as well.
    const float far_z = zs != 1.0f ? zo / (1.0f - zs) : 0.0f;
    return far_z > Near() && far_z < 1e7f ? far_z : fallback;
}

// bbport / lbppc (merge G1: their tree removed these; our DLSS frame generation and lbp_camera use them).
bool CameraMotion::WorldCamera(std::array<float, 12>& inverse_view) const noexcept {
    if (!current.valid) {
        return false;
    }
    for (float v : current.inv_view) {
        if (!std::isfinite(v)) {
            return false;
        }
    }
    inverse_view = current.inv_view;
    return true;
}

namespace {
using RowMatrix4 = std::array<float, 16>;

/// Row vectors (v * m): the camera's projection, clip = (xs x, ys y, zs z + zo, z).
RowMatrix4 ProjectionRows(const std::array<float, 4>& p) {
    return {p[0], 0, 0, 0, 0, p[1], 0, 0, 0, 0, p[2], 1, 0, 0, p[3], 0};
}

RowMatrix4 InverseProjectionRows(const std::array<float, 4>& p) {
    return {1 / p[0], 0, 0, 0, 0, 1 / p[1], 0, 0, 0, 0, 0, 1 / p[3], 0, 0, 1, -p[2] / p[3]};
}

/// A 3x4 affine matrix (rows [R | t], column vectors) as row vectors.
RowMatrix4 RowVectors(const std::array<float, 12>& a) {
    return {a[0], a[4], a[8], 0, a[1], a[5], a[9], 0, a[2], a[6], a[10], 0, a[3], a[7], a[11], 1};
}

RowMatrix4 MultiplyRows(const RowMatrix4& a, const RowMatrix4& b) {
    RowMatrix4 out{};
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            float v = 0.0f;
            for (int k = 0; k < 4; ++k) {
                v += a[r * 4 + k] * b[k * 4 + c];
            }
            out[r * 4 + c] = v;
        }
    }
    return out;
}
} // namespace

bool CameraMotion::ClipTransforms(std::array<float, 16>& view_to_clip,
                                  std::array<float, 16>& clip_to_prev_clip,
                                  std::array<float, 16>& prev_clip_to_clip) const noexcept {
    if (!current.valid || !previous.valid || current.proj[0] == 0.0f ||
        current.proj[1] == 0.0f || current.proj[3] == 0.0f || previous.proj[0] == 0.0f ||
        previous.proj[1] == 0.0f || previous.proj[3] == 0.0f) {
        return false;
    }
    view_to_clip = ProjectionRows(current.proj);
    // Current clip -> current view -> world -> previous view -> previous clip, and back.
    clip_to_prev_clip = MultiplyRows(
        MultiplyRows(InverseProjectionRows(current.proj),
                     RowVectors(Multiply(previous.view, current.inv_view))),
        ProjectionRows(previous.proj));
    prev_clip_to_clip = MultiplyRows(
        MultiplyRows(InverseProjectionRows(previous.proj),
                     RowVectors(Multiply(current.view, previous.inv_view))),
        ProjectionRows(current.proj));
    return true;
}

std::array<std::array<float, 4>, 3> CameraMotion::TaaDepthParameters() const noexcept {
    const auto transform = Multiply(previous.view, current.inv_view);
    return {current.proj, previous.proj,
            {transform[8], transform[9], transform[10], transform[11]}};
}

vk::ImageView CameraMotion::ObjectMotionView() const noexcept {
    return object_motion && object_motion->Enabled() ? object_motion->View() : vk::ImageView{};
}

vk::Image CameraMotion::ObjectMotionImage(u32 width, u32 height) const noexcept {
    return object_motion && object_motion->Enabled() ? object_motion->Image(width, height)
                                                      : vk::Image{};
}

void CameraMotion::RecordMotion(vk::CommandBuffer cmdbuf, vk::ImageView depth_view,
                                vk::ImageView motion_view, u32 width, u32 height,
                                bool normalized) {
    // merge (M-R3): `normalized` (beta 4, DLSS Frame Generation) is only honoured by our camera
    // path below; their scene-profile path (vp_mode, LBPPC_LBP_CAMERA=0 only) writes pixels.
    if (vp_mode) {
        // previous clip = previous VP * inverse(current VP) * current clip.
        Mat4 inverse{};
        Mat4 reproject{};
        if (Invert4(vp_current.m, inverse)) {
            reproject = Multiply4(vp_previous.m, inverse);
        } else {
            reproject = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        }
        VpPushConstants push{};
        for (int r = 0; r < 4; ++r) {
            for (int c = 0; c < 4; ++c) push.reproject[c * 4 + r] = reproject[r * 4 + c];
        }
        push.size = {float(width), float(height)};
        push.jitter = jitter;
        // lbp3 LBP3 object motion (LBP3_OBJ_MV): this frame's per-vertex vectors, if any.
        bool object_valid = false;
        vk::ImageView object_view = object_motion && object_motion->Enabled()
            ? object_motion->PrepareRead(cmdbuf, width, height, object_valid) : vk::ImageView{};
        if (!object_valid || !Lbp3Settings::Get().object_motion) {
            object_valid = false;
            object_view = *vp_dummy_view;
            if (!vp_dummy_ready) {
                const vk::ImageMemoryBarrier2 barrier{
                    .srcStageMask = vk::PipelineStageFlagBits2::eNone,
                    .srcAccessMask = vk::AccessFlagBits2::eNone,
                    .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
                    .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
                    .oldLayout = vk::ImageLayout::eUndefined,
                    .newLayout = vk::ImageLayout::eGeneral,
                    .image = vk::Image(vp_dummy),
                    .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
                };
                cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1,
                                         .pImageMemoryBarriers = &barrier});
                vp_dummy_ready = true;
            }
        }
        static const float object_y = [] {
            const char* env = std::getenv("LBP3_OBJ_MV_FLIPY");
            return env && env[0] == '1' ? -1.0f : 1.0f;
        }();
        push.mode = object_valid && !Lbp3Toggle::Disabled(1u << 29) ? 1u : 0u;
        // lbp3 F103 MVSKIP: the shader's write-back of the object mark serves only the motion
        // debug view and image dumps. lbppc: on by default, as LittleBigPlanet 3 PC 0.1.1's runner set it
        // (LBP3_F103_MVSKIP=1; LBPPC's run.py never did); LBPPC_F103_MVSKIP=0 always writes.
        static const bool mv_store_always = [] {
            const char* e = std::getenv("LBPPC_F103_MVSKIP");
            const bool dumps = std::getenv("BB_DUMP_TRIGGER") || std::getenv("BB_DUMP_FRAMES");
            const bool skip = !(e && e[0] == '0') && !dumps;
            std::printf("F103 MVSKIP: %s (LBPPC_F103_MVSKIP)\n", skip ? "on" : "off");
            return !skip;
        }();
        if (push.mode && (mv_store_always ||
                          Lbp3Settings::Get().debug_view == Lbp3Settings::DebugMotion)) {
            push.mode |= 2u;
        }
        push.object_y = object_y;
        const vk::DescriptorImageInfo depth_info{.imageView = depth_view,
                                                 .imageLayout = vk::ImageLayout::eGeneral};
        const vk::DescriptorImageInfo motion_info{.imageView = motion_view,
                                                  .imageLayout = vk::ImageLayout::eGeneral};
        const vk::DescriptorImageInfo object_info{.imageView = object_view,
                                                  .imageLayout = vk::ImageLayout::eGeneral};
        const std::array<vk::WriteDescriptorSet, 3> writes = {{
            {.dstBinding = 0,
             .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eSampledImage,
             .pImageInfo = &depth_info},
            {.dstBinding = 1,
             .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eStorageImage,
             .pImageInfo = &motion_info},
            {.dstBinding = 2,
             .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eStorageImage,
             .pImageInfo = &object_info},
        }};
        // lbp3 F113 MVTEX (LBP3_F113_MVTEX=1, on in play_f113): without the write-back the object image is
        // only read: bound as a sampled texture (the same fp32 texels through texelFetch).
        static const bool mv_tex = [] {
            const char* e = std::getenv("LBP3_F113_MVTEX");
            const bool on = e && e[0] == '1';
            std::printf("F113 MVTEX: %s (LBP3_F113_MVTEX)\n", on ? "on" : "off");
            return on;
        }();
        const bool tex = mv_tex && (push.mode & 2u) == 0u && vp_tex_pipeline;
        auto tex_writes = writes;
        tex_writes[2].descriptorType = vk::DescriptorType::eSampledImage;
        const auto layout = tex ? *vp_tex_pipeline_layout : *vp_pipeline_layout;
        cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, tex ? *vp_tex_pipeline : *vp_pipeline);
        cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, layout, 0,
                                    tex ? tex_writes : writes);
        cmdbuf.pushConstants(layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(push), &push);
        cmdbuf.dispatch((width + 7) / 8, (height + 7) / 8, 1);
        return;
    }
    bool object_valid = false;
    const vk::ImageView object_view = object_motion && object_motion->Enabled()
        ? object_motion->PrepareRead(cmdbuf, width, height, object_valid) : depth_view;
    const PushConstants push{
        .reproject = Multiply(previous.view, current.inv_view),
        .proj = current.proj,
        .prev_proj = previous.proj,
        .size = {float(width), float(height)},
        .jitter = jitter,
        .previous_jitter = previous_jitter,
        // Toggle 1 << 29 (tests, as in the profile's path above): the camera vectors alone.
        .mode = (object_valid && !Lbp3Toggle::Disabled(1u << 29) ? 1u : 0u) | (normalized ? 2u : 0u),
    };
    const vk::DescriptorImageInfo depth_info{.imageView = depth_view,
                                             .imageLayout = vk::ImageLayout::eGeneral};
    const vk::DescriptorImageInfo motion_info{.imageView = motion_view,
                                              .imageLayout = vk::ImageLayout::eGeneral};
    const vk::DescriptorImageInfo object_info{.imageView = object_view,
                                              .imageLayout = vk::ImageLayout::eGeneral};
    const std::array<vk::WriteDescriptorSet, 3> writes = {{
        {.dstBinding = 0,
         .descriptorCount = 1,
         .descriptorType = vk::DescriptorType::eSampledImage,
         .pImageInfo = &depth_info},
        {.dstBinding = 1,
         .descriptorCount = 1,
         .descriptorType = vk::DescriptorType::eStorageImage,
         .pImageInfo = &motion_info},
        {.dstBinding = 2,
         .descriptorCount = 1,
         .descriptorType = vk::DescriptorType::eSampledImage,
         .pImageInfo = &object_info},
    }};
    cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, *motion_pipeline);
    cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, *motion_pipeline_layout, 0,
                                writes);
    cmdbuf.pushConstants(*motion_pipeline_layout, vk::ShaderStageFlagBits::eCompute, 0,
                         sizeof(push), &push);
    cmdbuf.dispatch((width + 7) / 8, (height + 7) / 8, 1);
}

void CameraMotion::OnConstants(const float* data) {
    // Scene constants: far plane 3000, 1/far, and the render size.
    if (data[0] != 3000.0f || data[4] < 64.0f || data[5] < 64.0f ||
        std::abs(data[1] * data[0] - 1.0f) > 1e-3f) {
        return;
    }
    if (frame_has_camera) {
        return; // the first one of a frame is the main camera
    }
    previous = current;
    std::memcpy(current.view.data(), data + 8, 12 * sizeof(float));
    std::memcpy(current.inv_view.data(), data + 180, 12 * sizeof(float));
    // bbport: BB_CAMERA_LOG=<file>: one line per frame, "seconds x y z" of the main camera (the
    // inverse view's translation), for measuring movement speed against the frame rate.
    static FILE* camera_log = [] {
        const char* path = std::getenv("BB_CAMERA_LOG");
        return path && *path ? std::fopen(path, "w") : nullptr;
    }();
    if (camera_log) {
        const auto now = std::chrono::steady_clock::now().time_since_epoch();
        std::fprintf(camera_log, "%.6f %.4f %.4f %.4f\n",
                     std::chrono::duration<double>(now).count(), current.inv_view[3],
                     current.inv_view[7], current.inv_view[11]);
        std::fflush(camera_log);
    }
    current.proj = {data[52], data[57], data[62], data[63]};
    current.valid = current.proj[0] != 0.0f && current.proj[1] != 0.0f;
    const std::array<u32, 2> size{u32(data[4]), u32(data[5])};
    if (size != render_size) {
        std::printf("Camera motion: scene render size %ux%u\n", size[0], size[1]);
        render_size = size;
    }
    frame_has_camera = true;
}

void CameraMotion::SetCamera(const std::array<float, 12>& view,
                             const std::array<float, 12>& inv_view,
                             const std::array<float, 4>& proj, std::array<u32, 2> size,
                             bool continuous) {
    previous = current;
    if (!continuous) {
        previous.valid = false;
    }
    current.view = view;
    current.inv_view = inv_view;
    current.proj = proj;
    current.valid = proj[0] != 0.0f && proj[1] != 0.0f;
    if (size != render_size) {
        std::printf("Camera motion: scene render size %ux%u\n", size[0], size[1]);
        render_size = size;
    }
    frame_has_camera = true;
}

bool CameraMotion::OnSceneDraw(int role, VideoCore::ImageId color, VideoCore::ImageId depth) {
    // lbp3 B2-SMOKE DEPTHJITTER (LBP3_B2SMOKE_DEPTHJITTER, default 1; 0 = old): LBP3 draws some
    // objects depth-only first with the main scene shader (no colour target: e.g. burning
    // material, vs 8af210a5, colour mask 0) and then paints them with another vertex shader
    // (a0199dbc) and depth test EQUAL. The scene depth was only recognised by the first main-
    // shader draw WITH a colour target, so the depth-only draws before it went unjittered while
    // the EQUAL pass was jittered: with DLSS/FSR the EQUAL test failed and the block showed the
    // clear colour with the smoke behind it ("smoke in a box / one corner", flickering with the
    // jitter phase). A depth-only main-shader draw into last frame's scene depth is now a scene
    // draw too, so both get the same jitter.
    static const bool depth_only_scene = [] {
        const char* env = std::getenv("LBP3_B2SMOKE_DEPTHJITTER");
        const bool on = !(env && env[0] == '0');
        std::printf("B2-SMOKE DEPTHJITTER: %s (LBP3_B2SMOKE_DEPTHJITTER): depth-only scene draws "
                    "into the scene depth are jittered like the colour pass\n",
                    on ? "on" : "off");
        return on;
    }();
    if (profile_targets && role == 1 && depth && !color && depth_only_scene && depth == last_depth_id) {
        if (!depth_id) {
            depth_id = depth;
        }
        return false;
    }
    if (!profile_targets || role == 0 || !depth || !color) {
        return false;
    }
    const auto& depth_image = texture_cache.GetImage(depth);
    const auto& color_image = texture_cache.GetImage(color);
    // Full-size scene targets only (not the 512x256 bake passes).
    if (depth_image.info.size.width < 640 || depth_image.info.size.height < 360 ||
        color_image.info.size.width != depth_image.info.size.width ||
        color_image.info.size.height != depth_image.info.size.height) {
        return false;
    }
    if (role == 1) {
        if (!depth_id) {
            depth_id = depth;
            color_id = color;
        } else if (!color_id && depth == depth_id) {
            // lbp3 B2-SMOKE: the depth-only branch above set depth_id first; the scene colour
            // is the first main colour draw into that depth (the upscaler needs SceneColor()).
            color_id = color;
        }
    } else if (!aux_depth_id && depth != depth_id) {
        aux_depth_id = depth;
    }
    // Only their camera is read from these draws' constants (LbpCamera's comes from all draws' matrices).
    return vp_mode && !frame_has_camera;
}

bool CameraMotion::FrameStep(float& move, float& turn) const noexcept {
    if (vp_mode || !current.valid || !previous.valid) {
        return false;
    }
    // previous view * current view^-1: the rotation part's angle and the translation's length.
    const auto m = Multiply(previous.view, current.inv_view);
    const float trace = m[0] + m[5] + m[10];
    turn = std::acos(std::clamp((trace - 1.0f) * 0.5f, -1.0f, 1.0f)) * 57.29578f;
    move = std::sqrt(m[3] * m[3] + m[7] * m[7] + m[11] * m[11]);
    return std::isfinite(move) && std::isfinite(turn);
}

void CameraMotion::OnViewProjection(const float* data) {
    if (frame_has_camera) {
        return;
    }
    // A perspective camera: row 3 (clip w) depends on the position. Orthographic draws of the
    // same shaders (2D layers, bakes) have row 3 = 0 0 0 1.
    if (Length3(data + 12) < 1e-6f || !std::isfinite(data[0]) || !std::isfinite(data[15])) {
        return;
    }
    vp_previous = vp_current;
    std::memcpy(vp_current.m.data(), data, 16 * sizeof(float));
    vp_current.valid = true;
    frame_has_camera = true;
    static u32 log_counter = 0;
    // LBP3_CAMERA_LOG=n: log every n-th camera instead of every 600th (motion checks).
    static const u32 log_every = [] {
        const char* env = std::getenv("LBP3_CAMERA_LOG");
        const u32 n = env ? u32(std::strtoul(env, nullptr, 10)) : 0;
        return n ? n : 600u;
    }();
    if (++log_counter % log_every == 1 || log_every == 1) {
        const float* m = data;
        std::printf("Camera motion: VP %g %g %g %g | %g %g %g %g | %g %g %g %g | %g %g %g %g "
                    "(near %.3g far %.3g fov %.1f deg)\n",
                    m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], m[9], m[10], m[11],
                    m[12], m[13], m[14], m[15], Near(), Far(), VerticalFov() * 57.2958f);
    }
}

namespace {
u32 vp_log_frame = 0;
u32 vp_log_count = 0;
float vp_log_seen[64][16];
} // namespace

bool CameraMotion::LogAllViewProjections() {
    static const bool on = [] {
        const char* env = std::getenv("LBP3_CAMERA_LOG_ALL");
        return env && env[0] == '1';
    }();
    return on;
}

void CameraMotion::LogViewProjection(const float* data, u64 vs_hash) {
    if (Length3(data + 12) < 1e-6f || !std::isfinite(data[0]) || !std::isfinite(data[15])) {
        return;
    }
    for (u32 i = 0; i < vp_log_count; ++i) {
        if (std::memcmp(vp_log_seen[i], data, 64) == 0) return;
    }
    if (vp_log_count < 64) std::memcpy(vp_log_seen[vp_log_count++], data, 64);
    const float* m = data;
    std::printf("VPALL %u %016llx %g %g %g %g | %g %g %g %g | %g %g %g %g | %g %g %g %g\n", vp_log_frame,
                (unsigned long long)vs_hash, m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8],
                m[9], m[10], m[11], m[12], m[13], m[14], m[15]);
}

void CameraMotion::OnGBufferPass(VideoCore::ImageId depth) {
    depth_id = depth;
}

void CameraMotion::OnDisplayPass(VideoCore::ImageId frame) {
    if (debug_overlay && frame && depth_id && current.valid && previous.valid) {
        Overlay(frame);
    }
    if (!frame_has_camera) InvalidateHistory();
    frame_has_camera = false;
    ++vp_log_frame;
    vp_log_count = 0;
    last_depth_id = depth_id; // lbp3 B2-SMOKE DEPTHJITTER
    depth_id = {};
    aux_depth_id = {};
    color_id = {};
}

void CameraMotion::Overlay(VideoCore::ImageId frame) {
    auto& depth = texture_cache.GetImage(depth_id);
    auto& color = texture_cache.GetImage(frame);
    const auto depth_format = depth.info.pixel_format;
    if ((depth_format != vk::Format::eD32Sfloat && depth_format != vk::Format::eD32SfloatS8Uint) ||
        color.info.pixel_format != vk::Format::eR8G8B8A8Unorm ||
        !(color.usage_flags & vk::ImageUsageFlagBits::eStorage) ||
        color.info.size.width != depth.info.size.width ||
        color.info.size.height != depth.info.size.height) {
        static bool warned = false;
        if (!warned) {
            warned = true;
            std::printf("Camera motion: overlay skipped (depth %s, frame %s %ux%u)\n",
                        vk::to_string(depth_format).c_str(),
                        vk::to_string(color.info.pixel_format).c_str(), color.info.size.width,
                        color.info.size.height);
        }
        return;
    }
    const auto device = instance.GetDevice();
    const auto depth_view = Check(device.createImageView({
        .image = vk::Image(depth.backing->image),
        .viewType = vk::ImageViewType::e2D,
        .format = depth_format,
        .subresourceRange = {vk::ImageAspectFlagBits::eDepth, 0, 1, 0, 1},
    }));
    const auto color_view = Check(device.createImageView({
        .image = vk::Image(color.backing->image),
        .viewType = vk::ImageViewType::e2D,
        .format = vk::Format::eR8G8B8A8Unorm,
        .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
    }));

    scheduler.EndRendering();
    runtime.Transit(&depth, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eComputeShader,
                    vk::AccessFlagBits2::eShaderRead);
    runtime.Transit(&color, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eComputeShader,
                    vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite);
    runtime.FlushBarriers();

    const PushConstants push{
        .reproject = Multiply(previous.view, current.inv_view),
        .proj = current.proj,
        .prev_proj = previous.proj,
        .size = {float(color.info.size.width), float(color.info.size.height)},
        .jitter = jitter,
        .previous_jitter = previous_jitter,
        .mode = Lbp3Toggle::Disabled(1u << 20)   ? 1u
                : Lbp3Toggle::Disabled(1u << 21) ? 2u
                : Lbp3Toggle::Disabled(1u << 22) ? 3u
                : Lbp3Toggle::Disabled(1u << 23) ? 4u
                                               : 0u,
    };
    static u32 log_counter = 0;
    if (++log_counter % 200 == 0) {
        const auto& m = push.reproject;
        std::printf("Camera motion: proj %g %g %g %g prev %g %g %g %g\n"
                    "  view  %8.4f %8.4f %8.4f %9.3f | %8.4f %8.4f %8.4f %9.3f | %8.4f %8.4f %8.4f %9.3f\n"
                    "  reproj %8.4f %8.4f %8.4f %9.4f | %8.4f %8.4f %8.4f %9.4f | %8.4f %8.4f %8.4f %9.4f\n"
                    "  depth %s %ux%u, frame %ux%u\n",
                    push.proj[0], push.proj[1], push.proj[2], push.proj[3], push.prev_proj[0],
                    push.prev_proj[1], push.prev_proj[2], push.prev_proj[3], current.view[0],
                    current.view[1], current.view[2], current.view[3], current.view[4],
                    current.view[5], current.view[6], current.view[7], current.view[8],
                    current.view[9], current.view[10], current.view[11], m[0], m[1], m[2], m[3],
                    m[4], m[5], m[6], m[7], m[8], m[9], m[10], m[11],
                    vk::to_string(depth_format).c_str(), depth.info.size.width,
                    depth.info.size.height, color.info.size.width, color.info.size.height);
    }
    const vk::DescriptorImageInfo depth_info{.imageView = depth_view,
                                             .imageLayout = vk::ImageLayout::eGeneral};
    const vk::DescriptorImageInfo color_info{.imageView = color_view,
                                             .imageLayout = vk::ImageLayout::eGeneral};
    const auto& prev_frame = *frames[frame_index ^ 1];
    const auto& next_frame = *frames[frame_index];
    frame_index ^= 1;
    const vk::DescriptorBufferInfo prev_info{prev_frame.Handle(), 0, prev_frame.SizeBytes()};
    const vk::DescriptorBufferInfo next_info{next_frame.Handle(), 0, next_frame.SizeBytes()};
    const std::array<vk::WriteDescriptorSet, 4> writes = {{
        {.dstBinding = 0,
         .descriptorCount = 1,
         .descriptorType = vk::DescriptorType::eSampledImage,
         .pImageInfo = &depth_info},
        {.dstBinding = 1,
         .descriptorCount = 1,
         .descriptorType = vk::DescriptorType::eStorageImage,
         .pImageInfo = &color_info},
        {.dstBinding = 2,
         .descriptorCount = 1,
         .descriptorType = vk::DescriptorType::eStorageBuffer,
         .pBufferInfo = &prev_info},
        {.dstBinding = 3,
         .descriptorCount = 1,
         .descriptorType = vk::DescriptorType::eStorageBuffer,
         .pBufferInfo = &next_info},
    }};
    const auto cmdbuf = scheduler.CommandBuffer();
    cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, *overlay_pipeline);
    cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, *pipeline_layout, 0, writes);
    cmdbuf.pushConstants(*pipeline_layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(push),
                         &push);
    // The previous frame buffer was written by the last dispatch.
    const vk::MemoryBarrier2 frame_barrier{
        .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader,
        .srcAccessMask = vk::AccessFlagBits2::eShaderWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite,
    };
    cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &frame_barrier});
    cmdbuf.dispatch((color.info.size.width + 7) / 8, (color.info.size.height + 7) / 8, 1);

    scheduler.DeferOperation([device, depth_view, color_view] {
        device.destroyImageView(depth_view);
        device.destroyImageView(color_view);
    });
}

} // namespace Vulkan
