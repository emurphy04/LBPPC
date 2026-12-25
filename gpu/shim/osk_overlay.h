// SPDX-License-Identifier: GPL-2.0-or-later
// The on-screen keyboard (GLOSSARY.md): a PS4-style text-entry panel the game's text dialog (sceImeDialog,
// src/runtime_services.c) puts over the game, played with the typing player's controller, the mouse or the PC
// keyboard. From lbp3-recompiled (runtime/src/ui/osk_overlay.*), copied, not shared; LBPPC's in-game overlay
// (bbport_overlay.cpp) is its host: it draws inside the overlay's ImGui frame, under the menu's windows.
//
// Threads: Show, Close and Visible may be called from any thread (Visible takes no lock: the pad thread asks it under
// its own lock). Everything under `layer` and the answer callback run with the overlay's imgui_mutex held (the present
// thread, or the window thread for Event), so the callback must not call game code.
//
// Controls (the PS4's, as shadPS4's keyboard lays them out): d-pad or left stick = move, Cross or a touch-pad click =
// press the key, Circle = cancel, R2 = done, Square = backspace, Triangle = space, L2 = shift, L2+Triangle = symbols,
// L3 = accents, L1/R1 = move the text cursor, right stick = move the keyboard (the mouse drags it by the title row).
// Word suggestions (osk_words.h) fill the prediction bar: up from the top row goes into it, R3 (or Tab) picks the
// first, a click picks any. PC keys: typing, Backspace, Delete, Left/Right, Home/End, Tab, Enter = done, Esc = cancel.
// Buttons, sticks and keys already held when the keyboard opens are ignored until released.
#pragma once
#include <cstdint>
#include <functional>
#include <string>

#include <imgui.h>

union SDL_Event;

namespace ui::osk {

struct Request {
    std::u16string title;        // the game's title
    std::u16string text;         // prefill
    std::u16string placeholder;  // shown greyed while the text is empty
    uint32_t maxLength = 0;      // UTF-16 units, 1..2048
    bool multiline = false;      // NewLine key and Enter insert a line break
    bool password = false;       // draw the text as dots
    uint32_t enterLabel = 0;     // SceImeEnterLabel: 0 default ("Done"), 1 "Send", 2 "Search", 3 "Go"
    int player = 0;              // the typing player (0..3): whose controller types
};

struct Answer {
    bool confirmed = false;  // false = cancelled (Circle, Esc, the close button)
    std::u16string text;     // the confirmed text, at most maxLength units
};

// Runs at most once, when the player confirms or cancels. Not for a keyboard already closed or replaced; but a Close
// that races the player's answer can return just before this runs, so a caller that closed must ignore a late answer.
using AnswerFn = std::function<void(const Answer&)>;

// Puts the keyboard up. One at a time: a second Show replaces the first without answering it. Returns an id for
// Close (never 0).
uint64_t Show(Request request, AnswerFn onAnswer);
// Takes the keyboard down without answering (the game aborted). A stale id is ignored.
void Close(uint64_t id);
// True while a keyboard is up (or asked for). No lock.
bool Visible();

// The PS4 pad as the keyboard reads it: the button bits runtime_pad.c gives the game, sticks 0..255 (128 centred).
enum : uint32_t {
    PAD_L3 = 0x2, PAD_R3 = 0x4, PAD_OPTIONS = 0x8, PAD_UP = 0x10, PAD_RIGHT = 0x20, PAD_DOWN = 0x40, PAD_LEFT = 0x80,
    PAD_L2 = 0x100, PAD_R2 = 0x200, PAD_L1 = 0x400, PAD_R1 = 0x800, PAD_TRIANGLE = 0x1000, PAD_CIRCLE = 0x2000,
    PAD_CROSS = 0x4000, PAD_SQUARE = 0x8000, PAD_TOUCH_PAD = 0x100000,
};
struct Pad {
    uint32_t buttons = 0;
    uint8_t lx = 128, ly = 128, rx = 128, ry = 128;
};

// What the keyboard needs from its host (bbport_overlay.cpp in the game; osk-test has its own). imgui_mutex held.
namespace host {
ImFont* Font();     // the text: Inter Regular with DejaVu Sans behind it
ImFont* KeyFont();  // the keys: Inter SemiBold
bool ReadPad(int player, Pad& out);  // the player's controller now; false = none
bool KeyHeld(bool enter);            // Enter (true) or Esc (false) held down now
void ReleaseMouse();                 // a click that answered: its release goes to ImGui, not the game
std::string WordList();              // the word list's text, empty without one (a file read: not under the lock)
std::string LearnedWords();          // the learned words' text, empty without (as above)
bool SuggestionsOn();                // the "Word suggestions" setting
bool LoadPlace(float& x, float& y);  // the keyboard's last place (0..1 each), false = none kept
}  // namespace host

// The host's calls, imgui_mutex held. Sync picks up Show and Close from other threads (true while one is up); Poll
// reads the pad once a frame before ImGui's frame (`top`: no menu over it); Event takes window events while it is on
// top (true = used); Frame draws it inside ImGui's frame on the background draw list (the mouse if on top).
namespace layer {
bool Wanted();
bool Sync();
void Poll(bool top);
bool Event(const SDL_Event& e);
void Frame(bool top, ImVec2 display);
// What to write once imgui_mutex is let go: the learned words' new text, and the place to keep.
struct Writes {
    bool learned = false, place = false;
    std::string learnedText;
    float x = 0.5f, y = 0.5f;
};
Writes TakeWrites();
}  // namespace layer

}  // namespace ui::osk
