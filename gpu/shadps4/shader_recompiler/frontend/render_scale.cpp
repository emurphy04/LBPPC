// SPDX-License-Identifier: GPL-2.0-or-later
// lbp3: render size overrides for shaders that hard-code the 1080p pixel size (render_scale.h).

#include <bit>
#include <cmath>
#include <optional>

#include "common/logging/log.h"
#include "shader_recompiler/frontend/instruction.h"
#include "shader_recompiler/frontend/render_scale.h"

namespace Shader::RenderScale {

namespace {

/// The value of a 1080p size literal at `size`, or nullopt when `bits` is none: k/1920 and k/1080
/// for k = +-0.5 .. +-4 in steps of 0.5, and 1920.0 / 1080.0.
std::optional<u32> Rescale(u32 bits, Size size) {
    const float value = std::bit_cast<float>(bits);
    if (!std::isfinite(value) || value == 0.0f) {
        return std::nullopt;
    }
    if (bits == std::bit_cast<u32>(1920.0f)) {
        return std::bit_cast<u32>(float(size.width));
    }
    if (bits == std::bit_cast<u32>(1080.0f)) {
        return std::bit_cast<u32>(float(size.height));
    }
    for (int half = -8; half <= 8; ++half) {
        if (half == 0) {
            continue;
        }
        const double k = half * 0.5;
        if (bits == std::bit_cast<u32>(float(k / 1920.0))) {
            return std::bit_cast<u32>(float(k / size.width));
        }
        if (bits == std::bit_cast<u32>(float(k / 1080.0))) {
            return std::bit_cast<u32>(float(k / size.height));
        }
    }
    return std::nullopt;
}

} // namespace

u32 PatchLiterals(u64 key, std::span<Gcn::GcnInst> insts) {
    const Size size = Target();
    if (!size.width) {
        return 0;
    }
    // The key is the salted hash: find the program it was made from.
    const u64 salt = (u64(size.width) << 48 | u64(size.height) << 32 | 0x5ca1eu) * 0x9E3779B97F4A7C15ull;
    const u64 hash = key ^ salt;
    if (!Overridden(hash) || ProgramKey(hash) != key) {
        return 0;
    }
    u32 changed = 0;
    if (hash == PostCompositePs) {
        // B3-LINES SRC: only the dither literals (480 = 1920 / 4, 270 = 1080 / 4).
        for (auto& inst : insts) {
            for (auto& src : inst.src) {
                if (src.field != Gcn::OperandField::LiteralConst) {
                    continue;
                }
                if (src.code == std::bit_cast<u32>(480.0f)) {
                    src.code = std::bit_cast<u32>(float(size.width) / 4.0f);
                    ++changed;
                } else if (src.code == std::bit_cast<u32>(270.0f)) {
                    src.code = std::bit_cast<u32>(float(size.height) / 4.0f);
                    ++changed;
                }
            }
        }
        LOG_INFO(Render_Recompiler, "lbp3 B3-LINES: render size {}x{}: shader {:#018x} dither literals {} -> {} / {}",
                 size.width, size.height, hash, changed, size.width / 4.0f, size.height / 4.0f);
        return changed;
    }
    for (auto& inst : insts) {
        for (auto& src : inst.src) {
            if (src.field != Gcn::OperandField::LiteralConst) {
                continue;
            }
            if (const auto value = Rescale(src.code, size)) {
                src.code = *value;
                ++changed;
            }
        }
    }
    LOG_INFO(Render_Recompiler, "lbp3: render size {}x{}: shader {:#018x} has {} pixel-size literals rescaled",
             size.width, size.height, hash, changed);
    return changed;
}

} // namespace Shader::RenderScale
