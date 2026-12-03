// SPDX-License-Identifier: GPL-2.0-or-later
// lbppc: the PC settings button in LBP3's own Settings screen (scripts/settings_menu.py adds it to the game's script;
// the game draws it like its own lines). Every text it shows and its press reach us as a LAMS.Translate key (probe.c,
// quit_menu_translate): the section's title, the button's label, a press of it and its description (the pane beside
// the list, while the button or the heading is under the cursor).
//
// M-R13 (settings overlay design, step 3): PR #31's fourteen lines are replaced by one button, "PC settings", that
// opens LBPPC's own menu (the overlay: Insert / L3+R3), where every PC setting is described and says when it applies.
// The press only asks for the menu (BbMenuRequest, any thread): the present thread opens it on its next frame, and
// while it is open the game gets neutral input (runtime_pad.c), so the game's Settings screen stays where it was.
// The lines are fixed in the script (settings_menu.py LINES): change both together.
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>

#include "../bbgpu.h"
#include "bbport_menu_request.h"

namespace {

constexpr int32_t Title = 0x4C425053;       // 'LBPS'
constexpr int32_t Label = 0x4C424C00;       // 'LBL' + line
constexpr int32_t Action = 0x4C424100;      // 'LBA' + line
constexpr int32_t Description = 0x4C424400; // 'LBD' + line; + Lines: the heading's

// M-R17 (Ethan): the PC Settings button of the pause menu, after Quit Game (scripts/quit_menu.py pause_edit; the
// Settings screen's button above is only used with LBPPC_GAME_SETTINGS=settings).
constexpr int32_t PauseLabel = 0x4C42504D;  // 'LBPM'
constexpr int32_t PauseAction = 0x4C42504E; // 'LBPN'
constexpr const char* PauseButtonLabel = "PC Settings";

constexpr int Lines = 1;
static_assert(Lines == 1, "settings_menu.py LINES has one button: PC settings");
constexpr const char* ButtonLabel = "PC settings";

std::mutex mutex;
std::u16string texts[2]; // what the last label and description returned (the game copies them at once)
bool logged_shown = false; // under `mutex`
bool logged_pause_shown = false; // under `mutex`
int described = -1;        // under `mutex`: the line the description pane showed last

std::u16string Utf16(const std::string& text) {
    return std::u16string(text.begin(), text.end()); // ASCII
}

// The button's description: what the menu holds, and what else opens it (never a key that is switched off).
std::string ButtonDescription() {
    std::string text = "Frame rate, frame generation, the window, controllers, the stats and more. "
                       "Opens LBPPC's own menu";
    const std::string openers = BbMenuRequest::Openers();
    if (!openers.empty()) {
        text += "; it also opens at any time with " + openers;
    }
    return text + ".";
}

constexpr const char* HeadingDescription =
    "Settings of the PC version. The button below opens LBPPC's own menu, where each one is described.";

void LogOnce(bool& done, const char* line) {
    if (!done) {
        done = true;
        std::printf("%s\n", line);
        std::fflush(stdout);
    }
}

const uint16_t* Returned(int slot, std::u16string text) {
    texts[slot] = std::move(text);
    return reinterpret_cast<const uint16_t*>(texts[slot].c_str());
}

} // namespace

extern "C" const uint16_t* bbgpu_settings_menu_text(int32_t key) {
    static const char16_t title[] = u"PC", empty[] = u"";
    // Every LAMS.Translate of the game comes here first (probe.c): keys that are not ours go back without the lock.
    const bool ours = key == Title || (key >= Label && key < Label + Lines) || (key >= Action && key < Action + Lines) ||
                      (key >= Description && key <= Description + Lines) || key == PauseLabel || key == PauseAction;
    if (!ours) return nullptr;
    std::scoped_lock lock{mutex};
    if (key == PauseLabel) {
        LogOnce(logged_pause_shown, "PC Settings (pause menu): button shown");
        return Returned(0, Utf16(PauseButtonLabel));
    }
    if (key == PauseAction) { // open, never toggle (as the Settings screen's button)
        if (BbMenuRequest::Request(1, "pause menu")) {
            std::printf("PC Settings (pause menu): pressed, menu asked to open\n");
        } else {
            std::printf("PC Settings (pause menu): pressed, but the menu is not ready\n");
        }
        std::fflush(stdout);
        return reinterpret_cast<const uint16_t*>(empty);
    }
    if (key == Title) {
        return reinterpret_cast<const uint16_t*>(title);
    }
    if (key >= Label && key < Label + Lines) {
        // Once a session: the button is drawn, so the script edit reached the game. (The screen asks for its texts
        // when it lays itself out after a change, not every frame: openings cannot be counted from here.)
        LogOnce(logged_shown, "PC settings (game menu): button shown");
        return Returned(0, Utf16(ButtonLabel));
    }
    if (key >= Action && key < Action + Lines) {
        // Open, never toggle: a press seen twice cannot open and close the menu.
        if (BbMenuRequest::Request(1, "game menu")) {
            std::printf("PC settings (game menu): pressed, menu asked to open\n");
        } else {
            std::printf("PC settings (game menu): pressed, but the menu is not ready\n");
        }
        std::fflush(stdout);
        return reinterpret_cast<const uint16_t*>(empty);
    }
    const int line = key - Description;
    if (line != described) { // the description pane follows the cursor: one log line per move onto ours
        described = line;
        std::printf("PC settings (game menu): cursor on %s\n", line < Lines ? ButtonLabel : "the PC heading");
        std::fflush(stdout);
    }
    return Returned(1, Utf16(line < Lines ? ButtonDescription() : HeadingDescription));
}
