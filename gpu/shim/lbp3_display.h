// SPDX-License-Identifier: GPL-2.0-or-later
// lbp3: the monitors and their fullscreen modes, for the in-game menu's Display tab. The window
// thread (window.cpp, SDL) publishes them; the menu (present thread) reads a copy.
#pragma once

#include <string>
#include <vector>

namespace Lbp3Display {

struct Mode {
    int width = 0, height = 0;
    int refresh_mhz = 0; ///< refresh rate in millihertz (165000 = 165 Hz)
};

struct Monitor {
    std::string name;
    int x = 0, y = 0, width = 0, height = 0;    ///< desktop bounds (pixels)
    int usable_width = 0, usable_height = 0;     ///< without the task bar
    /// lbp3: PT3B-CLAMP: the biggest windowed client size here (Lbp3WindowFit: work area minus the window frame).
    int fit_width = 0, fit_height = 0;
    int refresh_mhz = 0;                         ///< desktop refresh rate
    bool primary = false;
    std::vector<Mode> modes;                     ///< exclusive fullscreen modes, largest first
};

struct State {
    std::vector<Monitor> monitors;
    int window_monitor = 0;  ///< the monitor the window is on now
    int window_width = 0, window_height = 0; ///< client size in pixels
    int mode_width = 0, mode_height = 0, mode_refresh_mhz = 0; ///< current mode of that monitor
};

void Publish(State state);
State Snapshot();

// lbp3: PT3B-CLAMP: the window sizes the menu offers are Lbp3Options::WindowSizeOptions (shared with the launcher).

} // namespace Lbp3Display
