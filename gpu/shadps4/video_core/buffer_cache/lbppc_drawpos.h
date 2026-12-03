// SPDX-License-Identifier: GPL-2.0-or-later
// lbppc (#71/#38 diagnostics): LBPPC_DRAWPOS=1, with LBPPC_POS_LOG=1. The drawn position against the simulated
// one. The runtime's world-step hook (src/probe.c) puts player 0's position at every step into a ring of the last
// 16 steps. Here the data the GPU reads for draws is searched for those positions (three floats in a row, or four
// floats apart as in a 3x4 matrix's translation column):
//   A: the small read-only constants stage A copies into the constant ring (what the GPU reads);
//   B: buffers stage B binds (BufferCache::ObtainBuffer), guest memory at bind time;
//   C: the deferred copies of those (RunGuestCopy): the bytes the GPU reads, compared with B at the same address.
// "stale": a B hit at an address whose pages the tracker holds clean, while the last copy there held another step
// (the GPU then reads old data). Each frame (counted at the flip packet) gets one "DrawPos:" line, printed two flips
// later: the simulated step when stage A reached the flip and the steps found in A and B (step:count). Steps equal
// to their neighbours' position are counted as ambiguous only. "DrawMesh:" lines: per frame the bound ranges with
// the most float rows within 64 units of the player (a CPU-skinned mesh: Sackboy is a 1 MiB vertex range), the mean
// of those rows, and for their 4 KiB pages whether the copy took what bind time saw and whether a page held clean
// had changed since its last copy (stale). LBPPC_DRAWPOS=2: only "DrawFlip:" and "DrawPresent:" timing lines (no
// searching, which slows frames). LBPPC_DRAWPOS_LOOSE=n prints the first n near rows; LBPPC_DRAWPOS_MAX caps lines.
// Off by default; nothing runs without the switch.
#pragma once

#include <cstddef>
#include <cstdint>

extern "C" {
struct LbppcDrawPosEntry {
    uint64_t step;
    float p[3];
};
/// Written by the runtime (probe.c position_log) at every world step: entry (step % 16), then the head.
extern LbppcDrawPosEntry lbppc_drawpos_ring[16];
extern uint64_t lbppc_drawpos_head;
}

namespace LbppcDrawPos {

bool Enabled();

/// Stage A, at the flip packet (decode order).
void FlipA();
/// Stage B, when the flip is signalled (in order with the draws); prints the frame two flips back.
void FlipB();

/// After each vkQueuePresentKHR: "DrawPresent:" with the time since the last one and the frames flipped so far.
void Presented();
/// Presenter::PresentImage stages (0 enter, 1 image acquired, 2 commands recorded, 3 submitted, 4 present lock
/// held); the next DrawPresent line shows the time each took.
void PresentStage(int stage);
/// The way from the flip (FlipB) to PresentImage, shown in the next DrawPresent line as ms after the flip: 1 the flip
/// IRQ handler entered, 2 its display buffer label seen, 3 the request queued for the VideoOut thread (PrepareFrame
/// done), 4 taken by the VideoOut thread (`how`: 0 at a vblank tick, 1 woken between ticks), 5 the swap thread
/// started the present, 6 Presenter::Present entered.
void FlipStage(int stage, int how = 0);
/// Milliseconds on the clock of the DrawFlip/DrawPresent lines (steady, from its first use).
double NowMs();

/// Stage A: `bytes` the GPU will read for a draw, copied from guest `address`.
void ScanA(uint64_t address, const void* data, size_t bytes);
/// Stage B: guest memory of a bound buffer at bind time, read with `read(context, address, out, bytes)` (4 KiB
/// pages not searched yet this frame only). `clean(context, addr, size)` tells whether the tracker holds the range
/// unmodified by the CPU (no upload will come); null: an upload always comes.
void ScanB(uint64_t address, size_t bytes, void (*read)(void*, uint64_t, void*, size_t),
           bool (*clean)(void*, uint64_t, uint64_t), void* context);
/// The deferred copy of guest `address` into `data`, just done.
void ScanC(uint64_t address, const void* data, size_t bytes);

} // namespace LbppcDrawPos
