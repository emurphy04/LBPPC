// SPDX-License-Identifier: GPL-2.0-or-later
// lbp3: render size overrides for shaders that hard-code the 1080p pixel size.
//
// LittleBigPlanet 3 renders above 1080p through eboot patches (patches/LittleBigPlanet3.xml, run.py
// sets LBP3_RENDER_SIZE=WxH). Most of its shaders read the render size from constants the CPU
// computes, but a few (SMAA and one screen-space pass) carry 1/1920, 1/1080, 1920.0 and 1080.0 as
// literal constants. Those programs get their literals rescaled at decode time and a cache key of
// their own, so binaries built for another size are never reused.

#pragma once

#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <span>

#include "common/types.h"

namespace Shader::Gcn {
struct GcnInst;
}

namespace Shader::RenderScale {

struct Size {
    u32 width;
    u32 height;
};

/// lbppc (merge step G4): one render-size mechanism. The game renders at LBPPC_RENDER_RES (src/probe.c patches its
/// video setup in memory; their eboot patch file is not used), and one of the two shader-constant rescalers follows
/// it, never both: LBPPC_SHADER_SCALE=theirs is this decode-time rescale; anything else (the default, until launch
/// A5 decides) is ours, ScaleScreenConstants on SPIR-V (vk_pipeline_cache.cpp, LBPPC_SCREEN_CONSTANTS).
inline bool TheirsSelected() {
    static const bool theirs = [] {
        const char* env = std::getenv("LBPPC_SHADER_SCALE");
        return env && std::strcmp(env, "theirs") == 0;
    }();
    return theirs;
}

/// The render size from LBPPC_RENDER_RES while this rescaler is selected, or {0, 0} (not selected, unset or
/// 1920x1080).
inline Size Target() {
    static const Size size = [] {
        const char* env = TheirsSelected() ? std::getenv("LBPPC_RENDER_RES") : nullptr;
        unsigned w = 0, h = 0;
        if (!env || std::sscanf(env, "%ux%u", &w, &h) != 2 || w < 640 || h < 360 || w > 16384 ||
            h > 16384 || (w == 1920 && h == 1080)) {
            return Size{0, 0};
        }
        return Size{w, h};
    }();
    return size;
}

/// lbp3 B1-RENDER BLOOMAA: the bloom blur (ps 104fa781, 9 taps, H then V into 480x270).
constexpr u64 BloomBlurPs = 0x104fa78112661c30ull;

/// LBP3_B1RENDER_BLOOMAA (default 1, 0 = old): below/above 1080p the bloom's horizontal pass
/// samples each tap as 8 sub-samples over one bloom texel (see EmitImageSampleImplicitLod).
inline bool BloomAaEnabled() {
    static const bool on = [] {
        const char* env = std::getenv("LBP3_B1RENDER_BLOOMAA");
        return !(env && env[0] == '0');
    }();
    return on;
}

/// lbp3 B3-LINES: the post composite / bloom source (ps 33c89263). It dithers the volumetric
/// light's ray start with fract(480 u) + fract(270 v) / 2 + 1/16 (u, v = screen UV): a ramp with
/// a period of 4x4 pixels at 1920x1080. At other render sizes the literals 480 / 270 put the ramp
/// off the pixel grid (period 3.55 px at 1704x960: the sampled pattern only repeats every 71 px)
/// and the bloom blur turns that into the Introduction's vertical lines.
constexpr u64 PostCompositePs = 0x33c89263dcb0a389ull;

/// LBP3_B3LINES_SRC (default 1, 0 = old): off 1080p, ps 33c89263's dither literals become
/// render_w / 4 and render_h / 4, so the ramp is 4x4 render pixels at any render size.
inline bool B3LinesSrcEnabled() {
    static const bool on = [] {
        const char* env = std::getenv("LBP3_B3LINES_SRC");
        return !(env && env[0] == '0');
    }();
    return on;
}

/// LBP3_B3LINES_WIN (default 1, 0 = B1 BLOOMAA's 8 sub-samples over one bloom texel): off 1080p,
/// each tap of the bloom's horizontal pass is the mean of a 4x4 lattice of samples one source
/// texel apart, i.e. exactly one period of the (pixel-locked) dither: the sum of bilinear samples
/// at one lattice offset over a whole period equals the sum of the period's texels, whatever the
/// tap position, so every bloom column sees the same dither mean.
inline bool B3LinesWinEnabled() {
    static const bool on = [] {
        const char* env = std::getenv("LBP3_B3LINES_WIN");
        return !(env && env[0] == '0');
    }();
    return on;
}

/// True for the programs whose 1080p literals are rescaled (guest shader hash). LittleBigPlanet 3
/// (gamedata_orbis/shaders/smaa_*): edge detection VS, blend weights VS/PS, neighbourhood
/// blending VS/PS, and a scene pass that turns FragCoord into a screen UV.
inline bool Overridden(u64 shader_hash) {
    switch (shader_hash) {
    case 0x0b2a33469cd0355aull: // vs: SMAA edge detection (+-1, 2 pixels)
    case 0xc9311bbdd52ae955ull: // vs: SMAA blend weights (1920.0, 1080.0)
    case 0x3a0615bd0d8d3a5eull: // ps: SMAA blend weights (pixel steps, RT metrics)
    case 0x2949baf9d0b695fdull: // vs: SMAA neighbourhood blending
    case 0x8e1db4f9563309a5ull: // ps: SMAA neighbourhood blending
    case 0xfdf2b5d50f5db65dull: // ps: FragCoord x (1/1920, 1/1080) -> screen UV
        return true;
    case BloomBlurPs: // ps: bloom blur (B1-RENDER BLOOMAA / B3-LINES WIN: own binary per render size)
        return BloomAaEnabled() || B3LinesWinEnabled();
    case PostCompositePs: // ps: bloom source dither 480 / 270 (B3-LINES SRC)
        return B3LinesSrcEnabled();
    default:
        return false;
    }
}

/// The hash the caches use for a program: the guest's, salted with the render size for an
/// overridden program while a render size is set.
inline u64 ProgramKey(u64 shader_hash) {
    const Size size = Target();
    if (!size.width || !Overridden(shader_hash)) {
        return shader_hash;
    }
    return shader_hash ^ ((u64(size.width) << 48 | u64(size.height) << 32 | 0x5ca1eu) * 0x9E3779B97F4A7C15ull);
}

/// Rescales the 1080p literals of an overridden program (`key` = ProgramKey of its hash).
/// Returns the number of literals changed.
u32 PatchLiterals(u64 key, std::span<Gcn::GcnInst> insts);

} // namespace Shader::RenderScale
