// SPDX-License-Identifier: GPL-2.0-or-later
// lbp3 (lbp3 F75 DRAWDIFF): diagnostic that records a compact signature of every draw and dispatch
// per present (shader pair, render targets, blend, counts, bound texture addresses) and reports
// draw classes whose presence or count differs systematically between the 60 fps extra and real
// frames, or that alternate between consecutive presents (also with 60 fps off: ping-pong /
// frame-parity effects). LBP3_DRAWDIFF=1 turns it on; off it costs one predicted branch per draw.
// LBP3_DRAWDIFF_SKIP=<hex,...> (or the file named by LBP3_DRAWDIFF_SKIPFILE, re-read every second)
// drops the draws of those pixel/compute shader hashes or class ids, to see what a class draws.

#pragma once

#include <cstdint>
#include <string>

namespace Lbp3DrawDiff {

bool Enabled();

/// F75 capture tool (F10 / F1 > Recording > "Capture effect diagnostics"): the next CaptureCount
/// presents' draw lists, a half-size PNG of each presented image and timings go to
/// <data>/user/captures/drawdiff_<time>/ (works with or without LBP3_DRAWDIFF).
void RequestCapture();
bool CaptureActive();
/// Capture index of the present NotePresent just counted (-1 when not capturing).
int LastPresentCaptureIndex();
/// Folder of the running capture ("" when none).
std::string CaptureDir();
/// Status for the menu: "" or the last saved folder / progress.
std::string CaptureStatus();

/// One draw (GPU thread, in submission order). Returns true when the draw should be skipped.
#include <string>
void NoteExtra(const std::string& text); // lbp3 F49b: appended to the next NoteDraw line
void NoteVerts(uint64_t vh, uint64_t vb0, uint32_t nverts); // lbp3 F49b: vertex hash of the next NoteDraw
bool NoteDraw(uint64_t vs, uint64_t ps, uint64_t rt0, uint64_t rt1, uint64_t depth, uint32_t blend0,
              uint32_t mrt_mask, uint32_t count, uint32_t instances, uint64_t tex, bool indirect,
              uint64_t cb = 0);
/// One compute dispatch. Returns true when it should be skipped.
bool NoteDispatch(uint64_t cs, uint32_t x, uint32_t y, uint32_t z, uint64_t tex, bool indirect, uint64_t cb = 0);
/// A present (flip submitted on the GPU thread); kind = 'E' extra, 'R' real, 'S' single, 'O' other, 0 = 60 fps off.
void NotePresent(int kind);

} // namespace Lbp3DrawDiff
