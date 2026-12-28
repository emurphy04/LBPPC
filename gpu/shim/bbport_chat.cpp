// SPDX-License-Identifier: GPL-2.0-or-later
// lbppc: the PC keyboard for the game's own chat bar (bbport_chat.h).
#include "bbport_chat.h"

#include <algorithm>
#include <cstdio>
#include <mutex>
#include <SDL3/SDL.h>

namespace BbChat {

namespace {
constexpr uint64_t OpenTimeoutMs = 1000; // the game opens its bar within a few frames, or not at all
constexpr uint64_t AliveMs = 2000;       // no keyboard update for this long: the game isn't reading it
constexpr int CharsPerUpdate = 16;       // the game's buffer for typed characters

// The keys the bar itself reads. The others only type, which comes as text.
uint16_t BarKey(SDL_Scancode code) {
    switch (code) {
    case SDL_SCANCODE_KP_ENTER:
        return SDL_SCANCODE_RETURN;
    case SDL_SCANCODE_RETURN:
    case SDL_SCANCODE_ESCAPE:
    case SDL_SCANCODE_BACKSPACE:
    case SDL_SCANCODE_TAB:
    case SDL_SCANCODE_HOME:
    case SDL_SCANCODE_DELETE:
    case SDL_SCANCODE_END:
    case SDL_SCANCODE_RIGHT:
    case SDL_SCANCODE_LEFT:
        return uint16_t(code); // SDL's scancodes are the USB HID codes
    default:
        return 0;
    }
}

// Enter, Esc and Tab act once a press; held, they must not act again.
bool Repeats(uint16_t key) {
    return key != SDL_SCANCODE_RETURN && key != SDL_SCANCODE_ESCAPE && key != SDL_SCANCODE_TAB;
}
} // namespace

void Bar::Close() {
    state = State::Closed;
    queue.clear();
    opener = 0;
}

void Bar::SetKeys(std::vector<int32_t> scancodes) {
    keys = std::move(scancodes);
    if (keys.empty()) {
        Close();
    }
}

bool Bar::Captures(uint64_t now) const {
    return state != State::Closed && now < last_take + AliveMs;
}

bool Bar::Event(const SDL_Event& event, bool may_open, uint64_t now) {
    if (event.type == SDL_EVENT_KEY_UP) {
        if (event.key.scancode == opener) {
            opener = 0;
        }
        return false;
    }
    if (event.type != SDL_EVENT_KEY_DOWN && event.type != SDL_EVENT_TEXT_INPUT) {
        return false;
    }
    if (!Captures(now)) {
        if (event.type != SDL_EVENT_KEY_DOWN || event.key.repeat || !may_open || !last_take ||
            now >= last_take + AliveMs || std::find(keys.begin(), keys.end(), event.key.scancode) == keys.end()) {
            return false;
        }
        Close();
        state = State::Opening;
        open_sent = false;
        opening_since = now;
        opener = event.key.scancode;
        return true;
    }
    if (event.type == SDL_EVENT_TEXT_INPUT) {
        if (opener) {
            return true; // the chat key's own letter
        }
        const char* text = event.text.text;
        while (const Uint32 c = SDL_StepUTF8(&text, nullptr)) {
            if (c < 0x10000) { // the game's font has nothing beyond
                queue.push_back({KeyDown, 0, uint16_t(c)});
            }
        }
        return true;
    }
    if (event.key.scancode >= SDL_SCANCODE_F9 && event.key.scancode <= SDL_SCANCODE_F12) {
        return false; // recording, the bug report, Steam's screenshot
    }
    if (!event.key.repeat) {
        opener = 0;
    }
    if (const uint16_t key = BarKey(event.key.scancode); key && (!event.key.repeat || Repeats(key))) {
        queue.push_back({event.key.repeat ? KeyRepeat : KeyDown, key, 0});
    }
    return true;
}

int Bar::Take(bool open, uint64_t now, Lbp3ChatKey* out, int max) {
    last_take = now;
    int count = 0;
    if (told_connected == keys.empty()) {
        told_connected = !keys.empty();
        out[count++] = {told_connected ? Connected : Disconnected, 0, 0};
    }
    if (state == State::Opening) {
        if (!open_sent) {
            if (now >= opening_since + OpenTimeoutMs) {
                Close(); // the game stalled since the key: it must not open a bar later by itself
                return count;
            }
            // Any key opens the bar, with the character it brings: T without one.
            open_sent = true;
            opening_since = now;
            out[count++] = {KeyDown, SDL_SCANCODE_T, 0};
            return count;
        }
        if (open) {
            state = State::Open;
        } else {
            if (now >= opening_since + OpenTimeoutMs) {
                Close();
            }
            return count;
        }
    } else if (state == State::Open && !open) {
        Close();
    }
    // One key an update, after the text typed before it: the game reads an update's text first, then its keys.
    const int limit = std::min(max, count + CharsPerUpdate);
    while (count < limit && !queue.empty()) {
        out[count++] = queue.front();
        queue.pop_front();
        if (!out[count - 1].ch) {
            break;
        }
    }
    return count;
}

namespace {
std::mutex mutex;
Bar bar;
} // namespace

bool HandleEvent(const SDL_Event& event, bool may_open) {
    std::scoped_lock lock{mutex};
    return bar.Event(event, may_open, SDL_GetTicks());
}

bool Captures() {
    std::scoped_lock lock{mutex};
    return bar.Captures(SDL_GetTicks());
}

} // namespace BbChat

extern "C" void lbp3gpu_chat_keys(const int32_t* scancodes, int count) {
    std::scoped_lock lock{BbChat::mutex};
    BbChat::bar.SetKeys({scancodes, scancodes + count});
}

extern "C" int lbp3gpu_chat_take(int bar_open, Lbp3ChatKey* out, int max) {
    std::scoped_lock lock{BbChat::mutex};
    static int was_open = 0;
    if (bar_open != was_open) {
        was_open = bar_open;
        std::printf("Chat: the game's chat bar %s\n", bar_open ? "opened" : "closed");
        std::fflush(stdout);
    }
    return BbChat::bar.Take(bar_open != 0, SDL_GetTicks(), out, max);
}

extern "C" int lbp3gpu_chat_captures(void) {
    return BbChat::Captures() ? 1 : 0;
}
