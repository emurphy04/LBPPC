// SPDX-License-Identifier: GPL-2.0-or-later
// lbp3 (merge step G1): LittleBigPlanet 3 PC's renderer core calls into two diagnostics of their shim,
// the draw-difference recorder (lbp3_drawdiff.h, F75) and the constant scan (lbp3_f83_scan.h, F83).
// The constant scan stays off: no scan starts. Header is theirs.
// merge M-R8: the draw-difference recorder is theirs now (lbp3_drawdiff.cpp; off unless the menu's effect capture,
// F10, is turned on and used: lbppc.ini effect_capture, off by default).

#include "lbp3_f83_scan.h"

namespace Lbp3F83 {
void StartScan(const float*, u32, uintptr_t) {}
} // namespace Lbp3F83
