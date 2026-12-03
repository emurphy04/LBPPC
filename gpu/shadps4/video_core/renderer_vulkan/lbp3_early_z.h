// SPDX-License-Identifier: GPL-2.0-or-later
// lbp3: F78 LBP3_EARLYZ — EarlyFragmentTests for pixel shaders whose result cannot depend on
// when the depth/stencil tests run (default off).
//
// shadPS4 (upstream #5264) adds EarlyFragmentTests only for DB_SHADER_CONTROL.DEPTH_BEFORE_SHADER
// and leaves everything else to the Vulkan driver. LBP3's scene draws use Z_ORDER =
// EARLY_Z_THEN_LATE_Z with KILL_ENABLE, depth write and stencil REPLACE (DB_SHADER_CONTROL 0x50,
// DB_DEPTH_CONTROL 0x637): the PS4 DB tests early and writes late. Vulkan has no such mode on
// NVIDIA (VK_AMD_shader_early_and_late_fragment_tests is AMD only), and EarlyFragmentTests
// would also write depth/stencil for killed pixels.
//
// Mode 1 (equivalent): the hint is set when the draw cannot export depth/stencil/mask, does not
// ask the shader to run for failing pixels (EXEC_ON_HIER_FAIL/EXEC_ON_NOOP). `early_z_kill` is set only when the draw also cannot write depth or stencil, so
// a killed pixel's early test has no effect. The emitter (emit_spirv.cpp) adds the mode only for
// shaders without depth export and without buffer/image stores or atomics, and with a kill only
// under `early_z_kill`. Under these rules the image is the same as with late tests.
//
// Mode 2 (diagnostic, NOT equivalent): `early_z_kill` also for Z_ORDER EARLY_Z_* draws that write
// depth/stencil. Killed pixels then write depth/stencil (alpha-cut holes occlude); only for
// measuring what late Z costs (GPU profile pass ms), never for play.

#pragma once

#include <cstdio>
#include <cstdlib>

#include "video_core/amdgpu/regs.h"
#include "video_core/renderer_vulkan/vk_depth_stencil_state.h"

namespace Vulkan::Lbp3EarlyZ {

/// LBP3_EARLYZ: 0 off (default), 1 equivalent cases, 2 diagnostic (see above).
inline int Mode() {
    static const int mode = [] {
        const char* env = std::getenv("LBP3_EARLYZ");
        const int m = env ? std::atoi(env) : 0;
        if (m == 1 || m == 2) {
            std::printf("EARLYZ (F78): mode %d (%s)\n", m,
                        m == 1 ? "early tests where equivalent"
                               : "DIAGNOSTIC: early tests also for kill + depth/stencil writes, "
                                 "not equivalent");
            return m;
        }
        return 0;
    }();
    return mode;
}

struct Hint {
    bool early_z;      ///< the draw state allows early tests for a shader without side effects
    bool early_z_kill; ///< ... also for a shader that kills
};

[[nodiscard]] inline Hint FromRegs(const AmdGpu::Regs& regs) {
    const int mode = Mode();
    if (mode == 0) {
        return {};
    }
    const auto& dsc = regs.depth_shader_control;
    if (dsc.depth_before_shader) {
        return {}; // already EarlyFragmentTests (upstream path)
    }
    if (dsc.z_export_enable || dsc.stencil_test_val_export_enable ||
        dsc.stencil_op_val_export_enable || dsc.mask_export_enable ||
        dsc.coverage_to_mask_enable || dsc.exec_on_hier_fail || dsc.exec_on_noop) {
        return {};
    }
    // DB_ALPHA_TO_MASK is not emulated (no alpha-to-coverage in the Vulkan pipelines), so it
    // cannot make early tests differ from the current late ones.
    // Writes as the Vulkan state will do them (vk_rasterizer UpdateDepthStencilState), counted
    // conservatively: any face with a non-KEEP op and a non-zero write mask writes stencil.
    const auto effective = GetEffectiveDepthStencilState(regs);
    if (!effective.needs_attachment) {
        return {}; // no depth/stencil tests to move (and no extra permutation)
    }
    const auto stencil_op_writes = [](AmdGpu::StencilFunc fail, AmdGpu::StencilFunc zpass,
                                      AmdGpu::StencilFunc zfail, u8 write_mask) {
        return write_mask != 0 &&
               (fail != AmdGpu::StencilFunc::Keep || zpass != AmdGpu::StencilFunc::Keep ||
                zfail != AmdGpu::StencilFunc::Keep);
    };
    const auto& sc = regs.stencil_control;
    const bool stencil_writes =
        effective.stencil_test_enable &&
        (stencil_op_writes(sc.stencil_fail_front, sc.stencil_zpass_front, sc.stencil_zfail_front,
                           regs.stencil_ref_front.stencil_write_mask) ||
         stencil_op_writes(sc.stencil_fail_back, sc.stencil_zpass_back, sc.stencil_zfail_back,
                           regs.stencil_ref_back.stencil_write_mask));
    const bool writes = effective.depth_write_enable || stencil_writes;
    const bool guest_early = dsc.z_order == AmdGpu::ZOrder::EarlyZLateZ ||
                             dsc.z_order == AmdGpu::ZOrder::EarlyZReZ;
    return {
        .early_z = true,
        .early_z_kill = !writes || (mode == 2 && guest_early),
    };
}

} // namespace Vulkan::Lbp3EarlyZ
