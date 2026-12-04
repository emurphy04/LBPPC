// SPDX-License-Identifier: GPL-2.0-or-later
// Test hooks into the on-screen keyboard overlay (osk-test only; nothing in the game uses them). The layer's rules
// apply: call them from the thread that calls the layer.
#pragma once
#include <cstdint>
#include <functional>
#include <string_view>

#include "osk_model.h"
#include "osk_overlay.h"

namespace ui::osk::testing {

// Runs fn on the keyboard that is up. False if none is (Sync once after Show first).
bool WithKeyboard(const std::function<void(Keyboard&)>& fn);
// The pad the overlay reads instead of host::ReadPad, until cleared with nullptr.
void SetPad(const Pad* pad);
// A millisecond clock for repeats and the caret blink instead of SDL_GetTicks (nullptr = real).
void SetClock(uint64_t (*nowMs)());
// Off: the host is never asked for the kept place, the learned words or the word list, and nothing is handed to it to
// write. On by default, as in the game.
void UseFiles(bool on);
// The next keyboard asks the host again, as at the start of a run.
void ForgetFiles();
// Where the panel is: 0..1 across the room it has to move in (0.5 = centred).
void GetPlace(float& x, float& y);
void SetPlace(float x, float y);
// A word list ("word<TAB>count" lines) instead of the host's, loaded at once, which also turns suggestions on with
// UseFiles(false); nullptr goes back to the host's. Learned words start empty again.
void SetWordList(const char* utf8);
uint32_t LearnedCount(std::u16string_view word);
// The word list and the learned words are in (they load on a thread of their own without SetWordList).
bool WordsReady();
// The centre of a suggestion in the prediction bar as last drawn; false if there's none.
bool SuggestionCentre(size_t index, float& x, float& y);

}  // namespace ui::osk::testing
