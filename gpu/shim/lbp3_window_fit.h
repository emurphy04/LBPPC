// SPDX-License-Identifier: GPL-2.0-or-later
// lbp3: PT3B-CLAMP: the biggest windowed client size a monitor allows (Lbp3Options::WindowFit of its work area and the
// window frame at its DPI). Used by the game window (window.cpp), the F1 window size list and the launcher; run.py does
// the same with ctypes (scripts/graphics_options.py window_fit). Windows only: {0, 0} (unknown) elsewhere.
#pragma once

#include "lbp3_menu_options.h"

namespace Lbp3WindowFit {

/// The monitor lbp3.ini monitor= names (SDL's order: the primary first, then the other attached displays).
Lbp3Options::Size ForMonitorIndex(int index);
/// The monitor a window (HWND) is on.
Lbp3Options::Size ForWindow(void* hwnd);
/// Moves a window (HWND) to the middle of its monitor's work area, its title bar on screen. False if it can't.
bool CenterInWorkArea(void* hwnd);
/// The monitor holding the point (x, y) in desktop pixels (the nearest one).
Lbp3Options::Size ForPoint(int x, int y);

} // namespace Lbp3WindowFit
