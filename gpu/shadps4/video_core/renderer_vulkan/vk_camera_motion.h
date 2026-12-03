// SPDX-License-Identifier: GPL-2.0-or-later
// lbp3: camera motion vectors for temporal upscaling (docs/upscaler.md). The scene constants
// give the camera of each frame; the previous one is kept here. LBP3_DEBUG_MOTION=1 blends the
// motion vectors as colors into the frame before it is copied to the display.

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/texture_cache/image.h"

namespace VideoCore {
class TextureCache;
}

namespace Vulkan {

class Instance;
class Scheduler;
class Runtime;
class ObjectMotion;

class CameraMotion {
public:
    CameraMotion(const Instance& instance, Scheduler& scheduler,
                 VideoCore::TextureCache& texture_cache, Runtime& runtime);
    ~CameraMotion();
    void InvalidateHistory() {
        current.valid = previous.valid = false;
        vp_current.valid = vp_previous.valid = false;
    }
    void SetObjectMotion(ObjectMotion* motion) noexcept {
        object_motion = motion;
    }
    /// This frame's object motion image (after RecordMotion), for the debug view; or null.
    vk::ImageView ObjectMotionView() const noexcept;
    vk::Image ObjectMotionImage(u32 width, u32 height) const noexcept;

    void SetJitter(std::array<float, 2> value) noexcept {
        previous_jitter = jitter;
        jitter = value;
    }
    /// This frame's scene jitter in render pixels (zero without temporal AA).
    [[nodiscard]] std::array<float, 2> CurrentJitter() const noexcept {
        return jitter;
    }
    /// lbp3 frame generation: the current camera's position and unit right/up/forward axes in
    /// world space (view-projection profiles); false without a camera.
    bool CameraBasis(std::array<float, 3>& position, std::array<float, 3>& right,
                     std::array<float, 3>& up, std::array<float, 3>& forward) const noexcept;

    [[nodiscard]] bool Enabled() const noexcept {
        return debug_overlay || for_upscaler;
    }

    /// Both cameras and the scene depth of the current frame are known.
    [[nodiscard]] bool Ready() const noexcept {
        if (vp_mode) return vp_current.valid && vp_previous.valid && depth_id;
        return current.valid && previous.valid && depth_id;
    }

    // Profiles with one world-to-clip matrix (scene_profile.h, LittleBigPlanet 3).

    [[nodiscard]] bool ViewProjectionMode() const noexcept {
        return vp_mode;
    }
    /// lbppc (M-R13): the profile's camera vertex shaders name the scene colour and depth (OnSceneDraw), in
    /// vp_mode and also with LBPPC's camera (SetCamera) for the temporal upscalers (SceneProfile::UpscaleProfile).
    [[nodiscard]] bool ProfileTargets() const noexcept {
        return profile_targets;
    }
    /// lbppc (M-R13): LBPPC's camera (SetCamera) moved by `move` world units and turned by `turn` degrees since the
    /// previous frame; false without two cameras (or in vp_mode).
    bool FrameStep(float& move, float& turn) const noexcept;
    /// A draw with a camera vertex shader (`role` 1 main scene, 2 same camera, own depth) into
    /// `color`/`depth`: remembers the frame's scene depth. True when its constants may hold
    /// the camera (OnViewProjection).
    bool OnSceneDraw(int role, VideoCore::ImageId color, VideoCore::ImageId depth);
    /// The first 16 floats of the camera draw's constants (row-major world to clip).
    void OnViewProjection(const float* data);
    /// LBP3_CAMERA_LOG_ALL=1: log every distinct perspective camera of the camera vertex shaders per frame.
    static bool LogAllViewProjections();
    void LogViewProjection(const float* data, u64 vs_hash);
    /// A depth target the scene geometry is drawn with (jittered draws).
    [[nodiscard]] bool SceneDepth(VideoCore::ImageId depth) const noexcept {
        return depth && (depth == depth_id || (profile_targets && depth == aux_depth_id));
    }
    /// vp_mode: this frame's camera equals the previous frame's (static view).
    [[nodiscard]] bool CameraStatic() const noexcept {
        if (!vp_mode || !vp_current.valid || !vp_previous.valid) return false;
        for (size_t i = 0; i < vp_current.m.size(); ++i) {
            const float a = vp_current.m[i], b = vp_previous.m[i];
            if (!(std::abs(a - b) <= 1e-6f * std::max(1.0f, std::abs(b)))) return false;
        }
        return true;
    }
    /// Largest relative change of the camera matrix since the previous frame (diagnostics).
    [[nodiscard]] float CameraDelta() const noexcept {
        if (!vp_mode || !vp_current.valid || !vp_previous.valid) return -1.0f;
        float d = 0.0f;
        for (size_t i = 0; i < vp_current.m.size(); ++i) {
            const float a = vp_current.m[i], b = vp_previous.m[i];
            d = std::max(d, std::abs(a - b) / std::max(1.0f, std::abs(b)));
        }
        return d;
    }
    /// The main scene colour of this frame (vp_mode), or null.
    [[nodiscard]] VideoCore::ImageId SceneColor() const noexcept {
        return color_id;
    }
    [[nodiscard]] float Far() const noexcept;
    [[nodiscard]] VideoCore::ImageId Depth() const noexcept {
        return depth_id;
    }
    [[nodiscard]] VideoCore::ImageId LastDepth() const noexcept { // lbp3 B5-CULL trace
        return last_depth_id;
    }
    /// The render size in the scene constants (the game's viewport; its targets may be
    /// allocated larger, e.g. 1916x1080 for a 1916x1078 scene), or zero before the first camera.
    [[nodiscard]] std::array<u32, 2> RenderSize() const noexcept {
        return render_size;
    }
    /// Vertical field of view and near/far planes of the current camera.
    [[nodiscard]] float VerticalFov() const noexcept;
    [[nodiscard]] float Near() const noexcept;
    /// The far plane of the current camera, or `fallback` for an infinite or unknown one.
    [[nodiscard]] float FarPlane(float fallback) const noexcept;
    bool WorldCamera(std::array<float, 12>& inverse_view) const noexcept;
    /// Frame generation (DLSS): row-vector matrices of D3D clip space (y up, depth 0 near):
    /// the projection, current clip to previous clip, and back. False before two cameras.
    bool ClipTransforms(std::array<float, 16>& view_to_clip,
                        std::array<float, 16>& clip_to_prev_clip,
                        std::array<float, 16>& prev_clip_to_clip) const noexcept;
    // Current projection, previous projection, and row Z of previous-view * inverse-view.
    [[nodiscard]] std::array<std::array<float, 4>, 3> TaaDepthParameters() const noexcept;

    /// Records the motion vector pass (both modes): `depth_view` (depth aspect, General layout) into
    /// `motion_view` (RG16F storage, General), pixels, previous minus current; with `normalized`
    /// divided by the size (screen fractions, for DLSS Frame Generation).
    void RecordMotion(vk::CommandBuffer cmdbuf, vk::ImageView depth_view, vk::ImageView motion_view,
                      u32 width, u32 height, bool normalized = false);

    /// A bound constant buffer of 864 bytes: checks the scene constant signature.
    void OnConstants(const float* data);

    /// lbppc: a camera found another way (LbpCamera): world to view and back (3x4 rows), the
    /// projection (x scale, y scale, z scale, z offset), and whether it continues the previous
    /// frame's camera (false: a cut, no motion this frame).
    void SetCamera(const std::array<float, 12>& view, const std::array<float, 12>& inv_view,
                   const std::array<float, 4>& proj, std::array<u32, 2> size, bool continuous);

    /// The G-buffer pass (5+ color targets): its depth is the scene depth.
    void OnGBufferPass(VideoCore::ImageId depth);

    /// The pass copying the finished frame (`frame`, the last target drawn) to the display: the
    /// frame's depth and camera are complete. Records the debug overlay, starts a new frame.
    void OnDisplayPass(VideoCore::ImageId frame);

private:
    struct Camera {
        std::array<float, 12> view{};     ///< world to view, 3x4 rows
        std::array<float, 12> inv_view{}; ///< view to world, 3x4 rows
        std::array<float, 4> proj{};      ///< x scale, y scale, z scale, z offset
        bool valid = false;
    };

    void Overlay(VideoCore::ImageId frame);

    const Instance& instance;
    Scheduler& scheduler;
    VideoCore::TextureCache& texture_cache;
    Runtime& runtime;
    bool debug_overlay = false;
    bool for_upscaler = false;
    vk::UniqueDescriptorSetLayout motion_desc_layout;
    vk::UniquePipelineLayout motion_pipeline_layout;
    vk::UniquePipeline motion_pipeline;

    ObjectMotion* object_motion = nullptr;
    Camera current, previous;
    struct ViewProjection {
        std::array<float, 16> m{}; ///< row-major world to clip
        bool valid = false;
    };
    bool vp_mode = false;
    bool profile_targets = false; ///< lbppc (M-R13): vp_mode or SceneProfile::UpscaleProfile()
    ViewProjection vp_current, vp_previous;
    VideoCore::ImageId aux_depth_id{};
    VideoCore::ImageId color_id{};
    vk::UniqueDescriptorSetLayout vp_desc_layout;
    vk::UniquePipelineLayout vp_pipeline_layout;
    vk::UniquePipeline vp_pipeline;
    /// lbp3 F113 MVTEX: binding 2 sampled (no write-back), LBP3_F113_MVTEX=0 off.
    vk::UniqueDescriptorSetLayout vp_tex_desc_layout;
    vk::UniquePipelineLayout vp_tex_pipeline_layout;
    vk::UniquePipeline vp_tex_pipeline;
    /// Bound as the object image when there is none (1x1 RGBA32F storage, General).
    VideoCore::UniqueImage vp_dummy;
    vk::UniqueImageView vp_dummy_view;
    bool vp_dummy_ready = false;
    bool frame_has_camera = false;
    std::array<float, 2> jitter{}, previous_jitter{};
    std::array<u32, 2> render_size{};
    VideoCore::ImageId depth_id{};
    VideoCore::ImageId last_depth_id{}; ///< lbp3 B2-SMOKE DEPTHJITTER: the previous frame's scene depth

    vk::UniqueDescriptorSetLayout desc_layout;
    vk::UniquePipelineLayout pipeline_layout;
    vk::UniquePipeline overlay_pipeline;
    /// Debug: the last two finished frames (RGBA8 packed), for the reprojection check.
    std::unique_ptr<VideoCore::Buffer> frames[2];
    u32 frame_index = 0;
};

} // namespace Vulkan
