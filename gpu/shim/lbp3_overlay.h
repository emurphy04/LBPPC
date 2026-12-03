// SPDX-License-Identifier: GPL-2.0-or-later
// lbppc (merge M-R6): LittleBigPlanet 3 PC's free camera, teleport and Create mouse modules (lbp3_freecam.cpp,
// lbp3_teleport.cpp, lbp3_mouse.cpp) ask their menu whether it holds the input. LBPPC's menu is bbport_overlay.h
// (their lbp3_overlay.cpp is not taken: its rows were ported into ours, docs/merge/G1-NOTES.md M-R6).
#pragma once

#include "bbport_overlay.h"

namespace Lbp3Overlay {
inline bool CapturesInput() {
    return BbOverlay::CapturesInput();
}
} // namespace Lbp3Overlay
