// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: BB_WRITE_LOG=1 — a ring of the writes the GPU emulation makes to guest memory (fences,
// WriteData, buffer and image downloads), dumped when the guest faults: which of them landed
// where the guest's data got corrupted. Diagnostic only.
#pragma once

#include <cstdint>

namespace BbWriteLog {
enum Source : std::uint32_t { Backing, WriteData, Fence, FenceIntent, WriteDataIntent, EosIntent };
bool Enabled();
/// BB_WRITE_LOG=1: at the write itself (changes the timing of those writes).
void Note(std::uint64_t address, const void* data, std::uint64_t size, Source source);
/// BB_WRITE_LOG=2: where the GPU command thread decodes a fence or WriteData, off the write
/// path (the address and value it will write later).
void NoteIntent(std::uint64_t address, const void* data, std::uint64_t size, Source source);
}

extern "C" void bbgpu_dump_guest_writes(void* ucontext);

// lbppc: the pipelines the driver is compiling right now (vkCreate*Pipelines), printed when the
// game faults: a crash inside the driver's shader compiler (Intel igc64.dll, #66/#53) then names
// the shaders it was building. Always on; a few stores per pipeline build.
namespace BbCompileLog {
/// A slot holding `what` (copied, cut to fit) until End; -1 when every slot is taken.
int Begin(const char* kind, const char* what);
void End(int slot);
/// Runs fn(ctx), the driver's pipeline build. True when the driver's shader compiler faulted in it
/// (Windows: an access violation in igc64.dll, Intel HD 620/630, #66/#53) and the build was
/// abandoned: the loader's fault handler jumps back here (runtime_driver_fault_recover) and the
/// caller leaves that pipeline unbuilt, so its draws are skipped instead of the game ending. The
/// driver's own partial work is leaked. LBPPC_DRIVER_FAULT_GUARD=0 turns it off.
bool GuardedCompile(void (*fn)(void*), void* ctx);
/// build_result of a pipeline abandoned that way (not a VkResult): it is not made again.
constexpr int kCompilerFault = -0x10000;
/// Pipelines given up on after a compiler fault this run.
unsigned CompilerFaults();
/// Called on the faulted thread after such a fault, before GuardedCompile returns (bbport_intel_pipelines.cpp).
void SetFaultHook(void (*hook)());
}
extern "C" void bbgpu_report_compiles(void);
