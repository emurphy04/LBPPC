// SPDX-FileCopyrightText: Copyright 2026 LBPPC
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

// lbppc: the fire, gas and smoke simulation's compute steps on the CPU (LBPPC_FLUID_CPU,
// lbppc_fluid_cpu.cpp).

#include <span>

#include "common/types.h"

namespace AmdGpu {
struct ComputeProgram;
}

namespace Shader {
struct Info;
}

namespace VideoCore {
struct Buffer;
}

namespace Vulkan {

class Rasterizer;
class Runtime;
class Scheduler;

namespace FluidCpu {

/// One of the fluid steps, run on the CPU: true when it ran there (the dispatch is done). False
/// for any other shader, with LBPPC_FLUID_CPU=0, or in check mode (the GPU runs it).
bool Run(const Shader::Info& cs, const AmdGpu::ComputeProgram& program, Rasterizer& rasterizer);

/// The simulation stepped within the last second, wherever its steps run.
bool Active();

/// Check mode (LBPPC_FLUID_CPU=check) and a fluid step: the dispatch's written buffers are wanted
/// after it (CheckAfterDispatch).
bool CheckWanted(u64 pgm_hash);

/// A buffer the dispatch wrote: its guest address and where the GPU holds it.
struct WrittenBinding {
    VAddr address;
    const VideoCore::Buffer* buffer;
    u64 offset;
    u64 size;
};

/// Check mode, after the dispatch was recorded: copies its written buffers back to the host in
/// GPU order and, once they land, compares them with the values the CPU computed (Run).
void CheckAfterDispatch(Runtime& runtime, Scheduler& scheduler,
                        std::span<const WrittenBinding> written);

} // namespace FluidCpu
} // namespace Vulkan
