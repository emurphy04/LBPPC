// SPDX-License-Identifier: GPL-2.0-or-later
// lbppc (#114): pipeline builds on Intel's Windows driver (HD 620/630, igc64.dll faults of #66, #53, #92, #114).
//
// The pipeline it faults in (vs 461c4e6d9a93c15b, a rect list without a pixel shader) gets our own
// tessellation stages, and those pass the inputs of a pixel shader on. Without one they are made from
// the pixel shader of an earlier draw (runtime_infos keeps it), so they read locations the vertex shader
// does not write. Vulkan does not allow that. The same pipeline with other leftover inputs builds.
//
// The place to fix that is vk_graphics_pipeline.cpp, but a change there (or in any file of the shader build
// fingerprint, gpu/CMakeLists.txt) throws away every player's pipeline cache. So the two Vulkan entry points
// are wrapped instead, on Intel's Windows driver only: other drivers keep their own function pointers.
// - a pipeline with our tessellation stages and no pixel shader gets ones that pass positions only;
// - a pipeline the driver's compiler faulted in does not enter the driver again in this run (the cache's one
//   retry of an empty pipeline, #68, held the only build thread for 25 s and faulted again).
#pragma once

#include <cstdint>
#include <vector>
#include <vulkan/vulkan_core.h>

namespace BbIntelPipelines {
enum class Aux : std::uint32_t { None, RectTcs, QuadTcs, Tes };

/// SPIR-V of our tessellation stage without any pixel shader input.
using EmitFn = std::vector<std::uint32_t> (*)(Aux kind);

/// Replaces the two entry points with the wrappers. LBPPC_INTEL_PIPELINES=0 leaves them alone and =1 wraps
/// them on any driver (tests); returns whether they were wrapped.
bool Install(bool intel_windows, EmitFn emit, PFN_vkCreateShaderModule& create_module,
             PFN_vkCreateGraphicsPipelines& create_pipelines);

/// Pipelines given position-only stages / refused because the compiler faulted in them before.
unsigned Replaced();
unsigned Refused();
} // namespace BbIntelPipelines
