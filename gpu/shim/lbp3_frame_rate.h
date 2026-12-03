// SPDX-License-Identifier: GPL-2.0-or-later
// lbp3: F119 (playtest 2): the frame rate limit for the menu, the launcher's settings and the runtime.
//
// The setting is lbp3.ini frame_rate_limit (Lbp3Settings::Values::frame_rate_limit; Lbp3Settings::FrameRateLimit() and
// SetFrameRateLimit() read and set it):
//   30        the original game (no extra frames)
//   31..1000  a cap in presents per second
//   0         Match display: the refresh rate of the monitor the window is on (fractional rates such as 143.9 too)
//   -1        Unlimited (VSync on: the refresh rate; VSync off: no cap)
// The runtime (src/runtime_lbp3_60fps.c) reads it every 30 Hz game step: a change applies within a step, no restart,
// as long as the extra-frame hooks were installed at startup (any value but 30). Leaving 30 needs a restart.
//
// For the menu (MENU agent): call Get() once per menu frame for the status line; MenuRates() for the choices.
#pragma once

#include <vector>

namespace Lbp3FrameRate {

enum class State {
    Original,         ///< 30: the game's own frame rate
    OriginalNow,      ///< 30 now (live); the untouched original path after a restart
    RestartNeeded,    ///< a rate above 30 was chosen in a session started at 30: applies at the next start
    Active,           ///< reaching the target
    LimitedByPc,      ///< the rate controller runs below the target: this PC (GPU or CPU) cannot draw more in this scene
    LimitedByDisplay, ///< the limit is above the display's refresh with VSync on: the refresh rate is the cap
    Waiting,          ///< menus, loading screens, movies: the game presents at 30 there
    Fallback,         ///< a heavy moment: 30 for a moment
    FrameGeneration,  ///< frame generation is on instead (never both)
};

struct Status {
    int limit = 60;              ///< the setting (30, 31..1000, 0 Match display, -1 Unlimited)
    double target_fps = 60.0;    ///< the cap in effect now (after Match display / Unlimited / the VSync clamp); 0 = no cap
    double controller_fps = 0.0; ///< what the runtime's rate controller aims for right now (<= target; 0 = not reported yet)
    double measured_fps = 0.0;   ///< swapchain presents per second over the last second (0 = not measured yet)
    double display_hz = 60.0;    ///< refresh rate of the window's monitor (LBP3_TEST_REFRESH overrides it)
    bool vsync = true;
    bool live = false;           ///< limit changes apply at once (else at the next start)
    State state = State::Original;
    const char* state_text = ""; ///< a short status line ("Active", "Limited by this PC (GPU or CPU)", ...)
};

/// The status for the menu's status line. Cheap (atomics; the measured rate is a 1 s window shared by all callers).
Status Get();

/// The display's refresh rate in Hz (the window's monitor; LBP3_TEST_REFRESH=<Hz> overrides for tests). 60 when unknown.
double DisplayRefreshHz();

/// The cap a limit means on this display: Match display -> the refresh rate; Unlimited -> the refresh rate with VSync on,
/// else 0 (no cap); N -> N, at most the refresh rate with VSync on. 30 -> 30.
double EffectiveTarget(int limit, double display_hz, bool vsync);

/// The rates the menu offers between 60 and "Match display": the common ones (72, 75, 90, 100, 120, 144, 165, 170, 180,
/// 200, 240, 280, 300, 360) up to the display's rate, and the display's own rate (rounded down when fractional: 143.9 -> 143).
/// With VSync off, also the common ones above the display's rate (up to 360).
std::vector<int> MenuRates(double display_hz, bool vsync);

/// Window thread (window.cpp): the refresh rate of the window's monitor changed (or at startup).
void PublishDisplayRefresh(double hz);
/// Swapchain (vk_swapchain.cpp): a present was accepted (pacing statistics, LBP3_FR_STATS=1).
void NotePresent();

} // namespace Lbp3FrameRate

// The runtime's side (src/runtime_lbp3_60fps.c, C).
extern "C" {
double lbp3gpu_display_refresh_hz(void);
int lbp3gpu_frame_rate_limit(void);
int lbp3gpu_vsync(void);
/// The runtime's rate: target and controller in presents per second; live = 1 when limit changes apply at once.
void lbp3gpu_frame_rate_report(double target_fps, double controller_fps, int live);
}
