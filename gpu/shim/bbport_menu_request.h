// SPDX-License-Identifier: GPL-2.0-or-later
// lbppc (M-R13, settings overlay design step 2): a request to open or close the in-game menu, made on any thread (the
// game's Settings screen button on the game's thread, the menu file on the window thread) and carried out by the
// present thread on its next frame, under the overlay's ImGui lock. No ImGui here, so tests link it alone.
#pragma once

#include <string>

namespace BbMenuRequest {

/// No request waiting (Take's answer).
constexpr int None = -2;

/// The overlay is ready to draw the menu (BbOverlay::Init, once). Before that, requests are dropped. `openers`: what
/// opens the menu, as the overlay names it ("Insert / L3+R3"), or empty when nothing but the launcher does.
void SetReady(const std::string& openers);
/// Whether SetReady was called.
bool Ready();

/// Any thread. 1 opens the menu, 0 closes it, -1 toggles. The last request before the present thread takes it wins;
/// two toggles cancel out. `source` names who asked, for the log ("game menu"; a string literal). False: no overlay,
/// the request was dropped (logged once).
bool Request(int open, const char* source = nullptr);
/// A request is waiting (BbOverlay::Visible: the present thread must draw to take it).
bool Waiting();
/// Present thread: the waiting request resolved against the menu's state now (`open_now`): 1 open, 0 close, or None.
/// `source` (optional) receives the request's source (nullptr when none was given).
int Take(bool open_now, const char** source = nullptr);

/// What opens the menu, for texts such as the Settings screen's description: the overlay's names once it is ready,
/// else built from BB_MENU_KEY / BB_MENU_PAD as the launcher sets them. Empty: only the launcher opens it.
std::string Openers();

/// Tests: back to the state at start.
void ResetForTest();

} // namespace BbMenuRequest
