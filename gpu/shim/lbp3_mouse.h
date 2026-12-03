// SPDX-License-Identifier: GPL-2.0-or-later
// lbp3: LittleBigPlanet 3 native mouse in Create mode (research\R18_mouse.md). The window thread tracks
// the pointer, buttons and wheel here; the runtime (src/runtime_lbp3_mouse.c, main game thread) polls them
// once per simulation step through lbp3gpu_mouse_poll and places the Popit cursor under the pointer.

#pragma once

#include <string>

union SDL_Event;
struct SDL_Window;

namespace Lbp3Mouse {

/// Window thread: records pointer position / buttons / wheel. Never consumes the event.
void HandleEvent(SDL_Window* window, const SDL_Event& event);

/// Window thread, once per event-loop pass: hides and captures the pointer (relative mode) while the runtime
/// asks for it (Popit cursor mode) and nothing else (F1 menu, free camera, lost focus) needs the pointer.
void Tick(SDL_Window* window);

/// LBP3_MENU_FILE commands (tests; they push real SDL events into the window's queue):
/// mouse_move=<u>,<v> (0..1 of the window), mouse_down=<1 left|2 middle|3 right|4 back|5 forward>,
/// mouse_up=<n>, mouse_wheel=<notches>, mouse_rel=<dx>,<dy> (pixels). true = handled.
bool MenuCommand(SDL_Window* window, const std::string& text);

} // namespace Lbp3Mouse
