// SPDX-License-Identifier: GPL-2.0-or-later
// lbp3: LittleBigPlanet 3 free camera (research\R17_freecam.md). The settings and the mouse input live
// here (window thread); the runtime (src/runtime_lbp3_60fps.c, main game thread) polls them once per
// present through lbp3gpu_freecam_poll and moves the render camera.

#pragma once

#include <atomic>
#include <string>

union SDL_Event;
struct SDL_Window;

namespace Lbp3Freecam {

struct State {
    std::atomic<bool> active{false};      ///< F7 or F1 > Display > Free camera
    std::atomic<bool> pause{false};       ///< freeze the game's simulation while active
    std::atomic<bool> hide_ui{false};     ///< F6: skip the HUD / Popit / frontend UI draws (free camera on or off)
    std::atomic<bool> pad{true};          ///< the controller flies the camera (else it plays the game)
    std::atomic<bool> lock{false};        ///< F8: camera held where it is, all input goes to the game
    std::atomic<float> fov{0.0f};         ///< vertical field of view in degrees, 0 = the game's
    std::atomic<float> speed{600.0f};     ///< units per second
    std::atomic<float> look{1.0f};        ///< look sensitivity multiplier
    std::atomic<unsigned> reset{0};       ///< ++ = back to the game camera
    std::atomic<int> supported{0};        ///< set by the runtime when its hooks are in
    std::atomic<float> game_fov{0.0f};    ///< reported by the runtime
    std::atomic<float> pos[3]{};          ///< reported by the runtime
};

State& Get();

/// Window thread: F7 toggles; while active (menu closed) the right mouse button captures the mouse
/// for looking and the wheel changes the speed. true = event consumed.
bool HandleEvent(SDL_Window* window, const SDL_Event& event);

/// LBP3_MENU_FILE commands (tests): freecam=0/1, freecam_lock=0/1, freecam_pause=0/1, freecam_hide_ui=0/1 (or hide_ui=0/1), freecam_pad=0/1,
/// freecam_fov=<deg>, freecam_speed=<u/s>, freecam_reset, freecam_mouse=<dx>,<dy> (look as if dragged). true = handled.
bool MenuCommand(const std::string& text);

} // namespace Lbp3Freecam
