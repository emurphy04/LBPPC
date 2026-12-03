// SPDX-License-Identifier: GPL-2.0-or-later
// lbp3: per-game inputs of the temporal upscaler (docs/upscaler.md, LBP3 section).
// Without a profile the upscaler keeps the Bloodborne/God of War III detection (864-byte scene
// constants, 5+ target G-buffer, HDR scene colour, compute trigger).
//
// LittleBigPlanet 3 (LBP3_UPSCALER_PROFILE=lbp3, set by run.py for CUSA00473), from frame
// captures (work/runs/*-capture, research R10_upscalers.md):
// * main geometry: vertex shader 8af210a5e06f1b3e, constants slot 0 (400 bytes), floats 0-15 =
//   world-to-clip matrix (row-major, D3D depth 0..1, near ~20, far ~1e5); the vertices are in
//   world space. Its colour target (RGBA8 unorm) is the scene colour, its depth the scene depth.
// * normal/depth pre-pass: vertex shader ed24e10192a32704 (144 bytes, same matrix) into its own
//   depth (read by the AO and post passes): jittered like the scene so they stay aligned.
// * orthographic draws of the same shaders (row 3 = 0 0 0 1) are not the camera.
// * SMAA 1x (edge ps 8b720f447f83ca28, weights 3a0615bd0d8d3a5e, blend 8e1db4f9563309a5, copy back)
//   then the post composite (vs 8957ec95b3dec552, ps 33c89263dcb0a389: depth of field, bloom,
//   grading) into another RGBA8 target; the UI is drawn into the display buffer afterwards.
//   The upscaler runs right before the post composite, on the anti-aliased scene colour.

#pragma once

#include <cstdlib>
#include <cstring>

#include "common/types.h"
#include "shader_recompiler/frontend/render_scale.h"

namespace Vulkan::SceneProfile {

enum class Game { None, Lbp3 };

inline Game Current() {
    static const Game game = [] {
        const char* env = std::getenv("LBP3_UPSCALER_PROFILE");
        return env && std::strcmp(env, "lbp3") == 0 ? Game::Lbp3 : Game::None;
    }();
    return game;
}

inline bool Lbp3() {
    return Current() == Game::Lbp3;
}

/// lbppc (0.2.0, M-R13): the LBP3 profile's scene targets, trigger and jitter for the temporal upscalers alone
/// (LBPPC_UPSCALE_PROFILE=lbp3, run.py sets it with a temporal upscaler; docs/merge/G1-NOTES.md "Temporal upscalers").
/// The camera stays LBPPC's (lbp_camera.h, frame generation's), and LittleBigPlanet 3 PC's object motion stays off
/// (Lbp3() false): only their profile (LBP3_UPSCALER_PROFILE=lbp3) turns those on.
inline bool UpscaleProfile() {
    static const bool on = [] {
        const char* env = std::getenv("LBPPC_UPSCALE_PROFILE");
        return Lbp3() || (env && std::strcmp(env, "lbp3") == 0);
    }();
    return on;
}

/// lbppc (blur/smear fix, 0.2.0): LittleBigPlanet 3 PC's object motion with LBPPC's camera. LBP3 deforms its things and
/// characters on the CPU into world-space vertices, so the camera vectors (the only ones before: the 5-target G-buffer
/// rule of the shared object motion never matched an LBP3 draw) say nothing about Sackboy's animation or a moving
/// thing (grass and cloth swaying, Sackboy): the temporal upscalers reprojected them along the camera. The scene
/// shaders (ObjectMotionVs) now store their clip positions per vertex, as their profile did; the camera stays ours.
/// Measured (G1-NOTES "Smear in motion and Sackboy idle blur"): DLSS's output changes half as much after motion
/// compensation (0.26 vs 0.49 grey). On by default with a temporal upscaler (UpscaleProfile, set by run.py);
/// LBPPC_LBP3_OBJECT_MOTION=0: off (camera vectors only, as before); =1: also without one (frame generation alone:
/// no measured gain on Sackboy's idle). Their profile turns it on as before.
inline bool Lbp3ObjectMotion() {
    static const bool on = [] {
        const char* env = std::getenv("LBPPC_LBP3_OBJECT_MOTION");
        const char* lbp = std::getenv("LBPPC_LBP_CAMERA"); // run.py: LittleBigPlanet 3
        if (Lbp3()) return true;
        if (!(lbp && lbp[0] == '1') || (env && env[0] == '0')) return false;
        return UpscaleProfile() || (env && env[0] == '1');
    }();
    return on;
}

namespace Lbp3Hashes {
constexpr u64 MainVs = 0x8af210a5e06f1b3eull;
constexpr u64 PrepassVs = 0xed24e10192a32704ull;
constexpr u64 SmaaEdgePs = 0x8b720f447f83ca28ull;
constexpr u64 PostCompositePs = 0x33c89263dcb0a389ull;
} // namespace Lbp3Hashes

/// The pixel shader whose first draw of a frame runs the upscaler (before it).
/// LBP3_UPSCALE_BEFORE_PS=<hex> moves it, e.g. to the SMAA edge pass (8b720f447f83ca28).
inline u64 TriggerPs() {
    static const u64 hash = [] {
        if (const char* env = std::getenv("LBP3_UPSCALE_BEFORE_PS"); env && env[0]) {
            return u64(std::strtoull(env, nullptr, 16));
        }
        // B3-LINES SRC: the composite's program key is salted with the render size.
        return UpscaleProfile() ? Shader::RenderScale::ProgramKey(Lbp3Hashes::PostCompositePs) : u64(0);
    }();
    return hash;
}

/// Which camera role a vertex shader has: 1 = main scene (scene colour and depth), 2 = a pass
/// with the same camera and its own depth (jittered too), 0 = none.
/// LBP3_CAMERA_VS=<hex>[,<hex>...] adds main-scene vertex shaders.
inline int CameraRole(u64 vs_hash) {
    if (!UpscaleProfile()) return 0;
    if (vs_hash == Lbp3Hashes::MainVs) return 1;
    if (vs_hash == Lbp3Hashes::PrepassVs) return 2;
    static const char* extra = std::getenv("LBP3_CAMERA_VS");
    for (const char* p = extra; p && *p;) {
        char* end = nullptr;
        const u64 value = std::strtoull(p, &end, 16);
        if (end == p) break;
        if (value == vs_hash) return 1;
        p = *end == ',' ? end + 1 : end;
    }
    return 0;
}

/// lbp3 object motion (LBP3_OBJ_MV): vertex shaders whose scene draws keep per-vertex clip
/// positions. Level 1 census (work/proposals/motion_vectors.md): 8af210a5 (characters, things;
/// camera constants only), 9d4e1cf1 (most level geometry; its own world-to-clip constants, so the
/// depth reprojection with 8af210a5's camera is wrong there), 95fc9845 (depth only), 4766a35e.
/// LBP3_OBJ_MV_VS=<hex>[,<hex>...] adds shaders.
inline bool ObjectMotionVs(u64 vs_hash) {
    // lbppc: also names the world-space shaders the small-draw jitter takes
    if (!UpscaleProfile() && !Lbp3ObjectMotion()) return false;
    switch (vs_hash) {
    case Lbp3Hashes::MainVs:
    case 0x9d4e1cf1010b7667ull:
    case 0x95fc9845f4fb945cull:
    case 0x4766a35e7ed50812ull:
        return true;
    default:
        break;
    }
    static const char* extra = std::getenv("LBP3_OBJ_MV_VS");
    for (const char* p = extra; p && *p;) {
        char* end = nullptr;
        const u64 value = std::strtoull(p, &end, 16);
        if (end == p) break;
        if (value == vs_hash) return true;
        p = *end == ',' ? end + 1 : end;
    }
    return CameraRole(vs_hash) == 1;
}

} // namespace Vulkan::SceneProfile
