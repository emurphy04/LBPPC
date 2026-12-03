// SPDX-License-Identifier: GPL-2.0-or-later
// lbp3: LittleBigPlanet 3 teleport for testing (F86). Keys, the per-level
// position slots (<data>/teleport.json), LBP3_TELEPORT / LBP3_TELEPORT_LEVEL / LBP3_TELEPORT_LOG and the
// LBP3_MENU_FILE commands live here (window thread); the runtime (src/runtime_lbp3_60fps.c, main game thread)
// reports player 1 every sim step (lbp3gpu_teleport_report) and carries out the requests (lbp3gpu_teleport_take)
// at a safe point (before the sim step, never while paused, in menus or loading).

#pragma once

#include <string>
#include <vector>

union SDL_Event;
struct SDL_Window;

namespace Lbp3Teleport {

constexpr int KeySlots = 4; ///< F2..F5 load slots "1".."4"; Shift+F2..F5 (or Ctrl) save them

/// What the runtime last reported.
struct Info {
    bool supported = false;    ///< the runtime's hooks are in (LittleBigPlanet 3 1.28)
    bool valid = false;        ///< player 1's Sackboy found in a loaded level
    bool controllable = false; ///< playing: not paused, no Popit, not loading
    bool freecam = false;      ///< free camera on (T teleports to it)
    float x = 0, y = 0, z = 0; ///< player 1's position (sync state)
    std::string level;         ///< key in teleport.json (story level name, "Pod", "My Moon", "Level <id>")
    std::string status;        ///< last teleport result
};
Info GetInfo();

struct Slot {
    std::string name;
    float x = 0, y = 0, z = 0;
};
/// The current level's saved slots (key slots first, then named ones).
std::vector<Slot> Slots();

void Load(const std::string& slot);   ///< teleport to a saved slot of the current level
void Save(const std::string& slot);   ///< save player 1's position to a slot of the current level
void Clear(const std::string& slot);  ///< forget a slot of the current level
void ToCamera();                      ///< free camera on: to the point it looks at, on Sackboy's layer
void ToPosition(float x, float y, float z, bool has_z, const std::string& what);
void LogNow();                        ///< one "Teleport: pos ..." line (for copying spots)

/// Window thread: T (free camera on), F2..F5 load, Shift / Ctrl + F2..F5 save. true = event consumed.
bool HandleEvent(SDL_Window* window, const SDL_Event& event);

/// LBP3_MENU_FILE commands (tests / agents): teleport=<slot | x,y,z | x,y | camera>, teleport_save=<slot>,
/// teleport_clear=<slot>, teleport_log. true = handled.
bool MenuCommand(const std::string& text);

} // namespace Lbp3Teleport
