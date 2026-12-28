// SPDX-License-Identifier: GPL-2.0-or-later
// lbppc: the PC keyboard for the game's own chat bar. LBP3 opens the bar on almost any key of a USB keyboard, and here
// the keys are the game's controls: so the game gets key events only after the chat key, and until its bar closes.
#pragma once

#include <cstdint>
#include <deque>
#include <vector>
#include "../lbp3gpu.h"

union SDL_Event;

namespace BbChat {

/// The key events' ids and codes as the game's keyboard handler reads them (OrbisImeEventId, USB HID codes).
enum : uint32_t { KeyDown = 0x101, KeyRepeat = 0x103, Connected = 0x104, Disconnected = 0x105 };

/// PC keys in, the game's key events out. Not thread safe (the functions below lock); times in milliseconds.
class Bar {
public:
    /// The chat keys (SDL scancodes); none: no keyboard for the game.
    void SetKeys(std::vector<int32_t> scancodes);
    /// An SDL event; may_open: nothing else has the keyboard now. True: taken, nobody else gets it.
    bool Event(const SDL_Event& event, bool may_open, uint64_t now);
    /// The game's next keyboard update: open = its bar is open. The events for it (at most max), in order.
    int Take(bool open, uint64_t now, Lbp3ChatKey* out, int max);
    /// Whether the PC keyboard and mouse are the bar's, not the game's controls.
    bool Captures(uint64_t now) const;

private:
    enum class State { Closed, Opening, Open };
    void Close();

    std::vector<int32_t> keys;
    std::deque<Lbp3ChatKey> queue;
    State state = State::Closed;
    bool told_connected = false;
    bool open_sent = false;
    int32_t opener = 0;      // the chat key that opened the bar while its own letter can still arrive, else 0
    uint64_t opening_since = 0;
    uint64_t last_take = 0; // 0: the game never read the keyboard
};

/// The window thread's side, on the game's one bar.
bool HandleEvent(const SDL_Event& event, bool may_open);
bool Captures();

} // namespace BbChat
