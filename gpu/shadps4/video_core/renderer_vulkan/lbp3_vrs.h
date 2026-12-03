// SPDX-License-Identifier: GPL-2.0-or-later
// lbp3: F79 LBP3_VRS — coarse (variable-rate) shading for Sackboy's fabric/fuzz draws at
// render scale > 1 (default on, LBP3_VRS=0 off).
//
// At render scale 2 (3840x2160 internal) a camera close to Sackboy shades every visible fabric
// and fuzz layer at 4x the PS4's pixel count: the 8-MRT G-buffer pass (vs 95fc9845 ps 4bf69d6a)
// 72.7 M fragments / 3.9 ms, the blended fuzz shells (vs afab4dd4 ps 4299ba39) 197 M / 1.8 ms
// (Seth's earlyz_off-20261024-183518.log). F78 showed it is visible stacked layers, not hidden
// pixels. VK_KHR_fragment_shading_rate with a pipeline rate of 2x2 runs one invocation per 2x2
// pixel block (shading ~1080p) while depth, stencil, coverage and blending stay per pixel.
// NOT equivalent: texture detail, alpha-test (kill) edges and the motion vector are per block.
//
// The rate is a pipeline property (VkPipelineFragmentShadingRateStateCreateInfoKHR, combiner
// ops KEEP/KEEP, no attachment, no per-primitive rate). It lives in 2 spare bits of
// GraphicsPipelineKey (`vrs_rate`, 0 when off), so it is part of the pipeline cache key and
// pipeline-binary key; with VRS off the keys and the stored bytes are identical to before.
//
// LBP3_VRS: 1 on (default), 0 off (the extension is not even enabled).
// LBP3_VRS_RATE: 2x2 (default), 2x1, 1x2.
// LBP3_VRS_PS: comma-separated pixel shader hashes (full 16 hex digits or a prefix of at
//   least 8), default "4bf69d6ae231ecfd,4299ba393ac46b7d"; "*" = the structural rule alone
//   (every eligible scene draw, not only Sackboy; a measurement aid).
// LBP3_VRS_VS: comma-separated vertex shader hashes whose draws are coarse with any pixel
//   shader (default empty). The costume-independent rule is
//   "95fc9845f4fb945c,afab4dd4a4c2cf80": vs 95fc9845 = the skinned-creature G-buffer vertex
//   shader (in the Pod only Sackboy's material shaders use it: ps 4bf69d6a in Seth's save,
//   f2a4e2fb / bf334621 in the test plat save; sackbots and other creatures in levels would
//   match too), vs afab4dd4 = the fuzz shells (ps 4299ba39). vs 8af210a5 is the static scene
//   (117 pixel shaders in the Pod) and is not in the rule.
// LBP3_VRS_LOG=1: each eligible (vs, ps) pair once (first 300) with whether it was made
//   coarse, to find the pixel shaders of other costumes.
//
// Eligible (all must hold; this is what "*" matches):
//  - the device has pipelineFragmentShadingRate;
//  - a depth attachment with the depth test on (excludes UI, full-screen post passes, blits);
//  - at least one colour attachment (the colourless depth/stencil pass of ps 4bf69 stays full
//    rate: a 2x2 kill there would cut its alpha-test holes in 2x2 blocks in the depth buffer);
//  - the widest bound colour or depth target is at least 2560 pixels (render scale > 1; the
//    1920x1080 render and half-size buffers stay full rate);
//  - single-sampled;
//  - the pixel shader exports no depth, stencil or sample mask, has no stores or atomics, does
//    not read the sample ID/position/coverage and does not run per sample; DB_SHADER_CONTROL
//    has no z/stencil/mask export and no coverage-to-mask.
// Scene draws that match "*" in the Pod: the G-buffer materials (Sackboy, the Pod shell, props),
// the fuzz shells, the decals/glass drawn with depth. Sky, lighting and post passes do not.

#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

#include "shader_recompiler/info.h"
#include "video_core/amdgpu/regs.h"
#include "video_core/renderer_vulkan/vk_common.h"
#include "video_core/renderer_vulkan/vk_depth_stencil_state.h"
#include "video_core/renderer_vulkan/vk_graphics_pipeline.h"

namespace Vulkan::Lbp3Vrs {

/// Rate codes stored in GraphicsPipelineKey::vrs_rate.
enum : u32 { RateOff = 0, Rate2x2 = 1, Rate2x1 = 2, Rate1x2 = 3 };

inline const char* RateName(u32 rate) {
    switch (rate) {
    case Rate2x2: return "2x2";
    case Rate2x1: return "2x1";
    case Rate1x2: return "1x2";
    default: return "1x1";
    }
}

/// Fragment size (width x height) for a rate code.
inline vk::Extent2D FragmentSize(u32 rate) {
    switch (rate) {
    case Rate2x2: return {2, 2};
    case Rate2x1: return {2, 1};
    case Rate1x2: return {1, 2};
    default: return {1, 1};
    }
}

/// On unless LBP3_VRS=0 (the device decides whether it is supported). Default on since
/// 2026-10-24 (Seth: same look, 60 fps in the Sackboy close-up).
inline bool Wanted() {
    static const bool wanted = [] {
        const char* env = std::getenv("LBP3_VRS");
        return !env || !env[0] || env[0] != '0';
    }();
    return wanted;
}

struct HashPattern {
    u64 value;
    u32 bits; ///< leading bits that must match (prefix of the 16 hex digits)
};

struct Config {
    u32 rate = RateOff;
    bool all = false; ///< "*": the structural rule alone
    std::vector<HashPattern> ps;
    std::vector<HashPattern> vs;
    bool log = false;
};

inline std::vector<HashPattern> ParseHashes(const char* text, bool* all) {
    std::vector<HashPattern> out;
    std::string s = text ? text : "";
    size_t pos = 0;
    while (pos <= s.size()) {
        size_t end = s.find(',', pos);
        if (end == std::string::npos) end = s.size();
        std::string item = s.substr(pos, end - pos);
        item.erase(std::remove_if(item.begin(), item.end(),
                                  [](char c) { return c == ' ' || c == '\t'; }),
                   item.end());
        if (item.size() > 2 && item[0] == '0' && (item[1] == 'x' || item[1] == 'X')) {
            item = item.substr(2);
        }
        if (item == "*") {
            if (all) *all = true;
        } else if (item.size() >= 8 && item.size() <= 16 &&
                   item.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos) {
            const u32 bits = u32(item.size()) * 4;
            const u64 v = std::strtoull(item.c_str(), nullptr, 16);
            out.push_back({bits == 64 ? v : v << (64 - bits), bits});
        } else if (!item.empty()) {
            std::printf("VRS (F79): ignored hash \"%s\" (8-16 hex digits or *)\n", item.c_str());
        }
        pos = end + 1;
    }
    return out;
}

inline bool Matches(const std::vector<HashPattern>& list, u64 hash) {
    return std::ranges::any_of(list, [hash](const HashPattern& p) {
        return p.bits >= 64 ? hash == p.value : (hash >> (64 - p.bits)) == (p.value >> (64 - p.bits));
    });
}

/// Settings, read once. rate == RateOff when VRS is off or the device lacks the feature.
inline const Config& Settings(bool device_supported) {
    static const Config config = [device_supported] {
        Config c;
        if (!Wanted()) {
            return c;
        }
        if (!device_supported) {
            std::printf("VRS (F79): LBP3_VRS set but pipelineFragmentShadingRate is not "
                        "supported; off\n");
            return c;
        }
        c.rate = Rate2x2;
        if (const char* r = std::getenv("LBP3_VRS_RATE"); r && r[0]) {
            if (!std::strcmp(r, "2x1")) c.rate = Rate2x1;
            else if (!std::strcmp(r, "1x2")) c.rate = Rate1x2;
            else if (std::strcmp(r, "2x2")) {
                std::printf("VRS (F79): LBP3_VRS_RATE \"%s\" unknown, using 2x2\n", r);
            }
        }
        const char* ps = std::getenv("LBP3_VRS_PS");
        c.ps = ParseHashes(ps ? ps : "4bf69d6ae231ecfd,4299ba393ac46b7d", &c.all);
        c.vs = ParseHashes(std::getenv("LBP3_VRS_VS"), nullptr);
        const char* lg = std::getenv("LBP3_VRS_LOG");
        c.log = lg && lg[0] == '1';
        std::printf("VRS (F79): on, rate %s, %s%zu ps hashes, %zu vs hashes (render targets >= "
                    "2560 wide with depth and colour only)\n",
                    RateName(c.rate), c.all ? "all eligible scene draws (*), " : "", c.ps.size(),
                    c.vs.size());
        return c;
    }();
    return config;
}

struct Stats {
    std::atomic<u64> draws{0};    ///< keys built with a coarse rate
    std::atomic<u64> eligible{0}; ///< keys that passed the structural rule
    std::mutex mutex;
    std::unordered_set<u64> pairs; ///< distinct coarse (vs, ps) pairs
    std::unordered_set<u64> logged;
    std::atomic<long long> last_report{0};
};

inline Stats& GetStats() {
    static Stats stats;
    return stats;
}

inline bool ShaderEligible(const Shader::Info& ps) {
    using Shader::IR::Attribute;
    const bool side_effects =
        ps.has_storage_images || ps.uses_buffer_atomic_float_min_max ||
        ps.uses_image_atomic_float_min_max || ps.uses_buffer_int64_atomics ||
        std::ranges::any_of(ps.buffers, [](const auto& b) { return b.is_written; }) ||
        std::ranges::any_of(ps.images, [](const auto& i) { return i.is_written || i.is_atomic; });
    const bool exports = ps.stores.Get(Attribute::Depth) || ps.stores.Get(Attribute::StencilRef) ||
                         ps.stores.Get(Attribute::SampleMask);
    return !side_effects && !exports;
}

/// Sets key.vrs_rate for an eligible draw (RefreshGraphicsKey, after the stages and targets).
inline void Apply(GraphicsPipelineKey& key, const AmdGpu::Regs& regs, const Shader::Info* vs,
                  const Shader::Info* ps, bool device_supported) {
    const Config& cfg = Settings(device_supported);
    if (cfg.rate == RateOff || !ps) {
        return;
    }
    // Structural rule (see the header comment).
    if (key.z_format == AmdGpu::DepthBuffer::ZFormat::Invalid || key.num_color_attachments == 0 ||
        key.mrt_mask == 0 || key.num_samples > 1) {
        return;
    }
    const auto effective = GetEffectiveDepthStencilState(regs);
    if (!effective.depth_test_enable) {
        return;
    }
    // The colourless pass keeps the pixel shader's 8 MRT slots with nothing bound ("[- - - - - -
    // - -]" in the GPU profile), so count the targets really written.
    if (regs.color_control.mode == AmdGpu::ColorControl::OperationMode::Disable) {
        return;
    }
    u32 width = regs.depth_buffer.Pitch();
    u32 bound = 0;
    for (u32 cb = 0; cb < key.num_color_attachments && cb < AmdGpu::NUM_COLOR_BUFFERS; ++cb) {
        if ((key.mrt_mask & (1u << cb)) && regs.color_buffers[cb] &&
            regs.color_target_mask.GetMask(cb) && key.write_masks[cb]) {
            width = std::max(width, regs.color_buffers[cb].Pitch());
            ++bound;
        }
    }
    if (bound == 0 || width < 2560) {
        return;
    }
    const auto& dsc = regs.depth_shader_control;
    if (dsc.z_export_enable || dsc.stencil_test_val_export_enable ||
        dsc.stencil_op_val_export_enable || dsc.mask_export_enable ||
        dsc.coverage_to_mask_enable) {
        return;
    }
    const auto& in = regs.ps_input_ena;
    if (in.persp_sample_ena || in.linear_sample_ena || in.ancillary_ena ||
        in.sample_coverage_ena) {
        return;
    }
    if (!ShaderEligible(*ps)) {
        return;
    }
    Stats& stats = GetStats();
    stats.eligible.fetch_add(1, std::memory_order_relaxed);
    const u64 vs_hash = vs ? vs->pgm_hash : 0;
    const bool on = cfg.all || Matches(cfg.ps, ps->pgm_hash) || Matches(cfg.vs, vs_hash);
    if (on) {
        key.vrs_rate = cfg.rate;
        stats.draws.fetch_add(1, std::memory_order_relaxed);
    }
    const u64 pair = vs_hash * 0x9e3779b97f4a7c15ull ^ ps->pgm_hash;
    {
        std::scoped_lock lock{stats.mutex};
        if (on && stats.pairs.insert(pair).second && stats.pairs.size() <= 64) {
            std::printf("VRS (F79): rate %s for vs %016llx ps %016llx (%ux, %u targets)\n",
                        RateName(cfg.rate), (unsigned long long)vs_hash,
                        (unsigned long long)ps->pgm_hash, width, bound);
        }
        if (cfg.log && stats.logged.size() < 300 && stats.logged.insert(pair).second) {
            std::printf("VRS (F79): eligible vs %016llx ps %016llx %s (%ux, %u targets, blend %d, "
                        "depth write %d, kill %d)\n",
                        (unsigned long long)vs_hash, (unsigned long long)ps->pgm_hash,
                        on ? "COARSE" : "full", width, bound,
                        int(key.blend_controls[0].enable), int(effective.depth_write_enable),
                        int(ps->has_discard));
        }
    }
    // Every 5 s: how many draws the toggle touched.
    const long long now = std::chrono::duration_cast<std::chrono::seconds>(
                              std::chrono::steady_clock::now().time_since_epoch())
                              .count();
    long long last = stats.last_report.load(std::memory_order_relaxed);
    if (last == 0) {
        stats.last_report.compare_exchange_strong(last, now);
    } else if (now - last >= 5 && stats.last_report.compare_exchange_strong(last, now)) {
        size_t pairs;
        {
            std::scoped_lock lock{stats.mutex};
            pairs = stats.pairs.size();
        }
        std::printf("VRS (F79): last %llds: %llu coarse draws of %llu eligible; %zu (vs, ps) "
                    "pipelines coarse so far\n",
                    now - last, (unsigned long long)stats.draws.exchange(0),
                    (unsigned long long)stats.eligible.exchange(0), pairs);
    }
}

} // namespace Vulkan::Lbp3Vrs
