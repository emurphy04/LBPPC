// SPDX-License-Identifier: GPL-2.0-or-later
// lbppc: the PC keyboard for LBP3's chat bar (gpu/shim/bbport_chat.cpp): SDL events in, the game's key events out.
#include <cstdio>
#include <cstdlib>
#include <string>
#include <SDL3/SDL.h>
#include "bbport_chat.h"

#define CHECK(expr)                                                                \
    do {                                                                           \
        if (!(expr)) {                                                             \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr);           \
            std::exit(1);                                                          \
        }                                                                          \
    } while (0)

namespace {
using BbChat::Bar;
SDL_Event Key(SDL_Scancode code, bool repeat = false, bool down = true) {
    SDL_Event e{};
    e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    e.key.scancode = code;
    e.key.down = down;
    e.key.repeat = repeat;
    return e;
}
SDL_Event Text(const char* text) {
    SDL_Event e{};
    e.type = SDL_EVENT_TEXT_INPUT;
    e.text.text = text;
    return e;
}
// One keyboard update of the game: the typed characters, then "<key>" per key event.
std::string Update(Bar& bar, bool open, uint64_t now) {
    Lbp3ChatKey keys[16];
    std::string out;
    const int n = bar.Take(open, now, keys, 16);
    for (int i = 0; i < n; ++i) {
        if (keys[i].event == BbChat::Connected) out += "<on>";
        else if (keys[i].event == BbChat::Disconnected) out += "<off>";
        else if (keys[i].ch) out += keys[i].ch < 128 ? std::string(1, char(keys[i].ch)) : "<" + std::to_string(keys[i].ch) + ">";
        else out += (keys[i].event == BbChat::KeyRepeat ? "<r" : "<") + std::to_string(keys[i].key) + ">";
    }
    return out;
}
// A bar with T as the chat key, opened with it.
Bar Opened() {
    Bar bar;
    bar.SetKeys({SDL_SCANCODE_T});
    CHECK(Update(bar, false, 1000) == "<on>");
    CHECK(bar.Event(Key(SDL_SCANCODE_T), true, 1010));
    CHECK(Update(bar, false, 1033) == "<23>");
    CHECK(Update(bar, true, 1066).empty());
    CHECK(bar.Event(Key(SDL_SCANCODE_T, false, false), true, 1070) == false);
    return bar;
}
} // namespace

int main() {
    { // Playing: the game gets no key, and nobody loses one.
        Bar bar;
        bar.SetKeys({SDL_SCANCODE_T});
        CHECK(Update(bar, false, 1000) == "<on>");
        CHECK(!bar.Event(Key(SDL_SCANCODE_W), true, 1010));
        CHECK(!bar.Event(Text("w"), true, 1010));
        CHECK(Update(bar, false, 1033).empty());
        CHECK(!bar.Captures(1033));
    }
    { // The chat key opens the bar without its own letter, also when it is held down.
        Bar bar;
        bar.SetKeys({SDL_SCANCODE_T});
        Update(bar, false, 1000);
        CHECK(bar.Event(Key(SDL_SCANCODE_T), true, 1010));
        CHECK(bar.Captures(1010));
        CHECK(bar.Event(Text("t"), true, 1011));
        CHECK(bar.Event(Key(SDL_SCANCODE_T, true), true, 1500));
        CHECK(bar.Event(Text("t"), true, 1501));
        CHECK(Update(bar, false, 1510) == "<23>");
        CHECK(Update(bar, true, 1543).empty());
        // A next key pressed before T is up types.
        CHECK(bar.Event(Key(SDL_SCANCODE_H), true, 1550) && bar.Event(Text("h"), true, 1550));
        CHECK(Update(bar, true, 1576) == "h");
    }
    { // What is typed before the bar is up is not lost.
        Bar bar;
        bar.SetKeys({SDL_SCANCODE_T});
        Update(bar, false, 1000);
        bar.Event(Key(SDL_SCANCODE_T), true, 1010);
        bar.Event(Key(SDL_SCANCODE_T, false, false), true, 1015);
        bar.Event(Text("hi"), true, 1020);
        CHECK(Update(bar, false, 1033) == "<23>");
        CHECK(Update(bar, false, 1066).empty());
        CHECK(Update(bar, true, 1100) == "hi");
    }
    { // Typing, Enter and more typing arrive in that order: the text after Enter waits for the next update.
        Bar bar = Opened();
        bar.Event(Text("t"), true, 1080);
        bar.Event(Text("\xC3\xA9"), true, 1080); // e acute
        bar.Event(Key(SDL_SCANCODE_RETURN), true, 1081);
        bar.Event(Text("x"), true, 1082);
        CHECK(Update(bar, true, 1100) == "t<233><40>");
        CHECK(Update(bar, true, 1133) == "x");
        CHECK(bar.Captures(1133)); // the bar stays open after sending
    }
    { // The keypad's Enter sends too; a held Backspace repeats, a held Enter does not; a control never gets through.
        Bar bar = Opened();
        CHECK(bar.Event(Key(SDL_SCANCODE_KP_ENTER), true, 1080));
        CHECK(bar.Event(Key(SDL_SCANCODE_RETURN, true), true, 1081));
        CHECK(bar.Event(Key(SDL_SCANCODE_BACKSPACE, true), true, 1082));
        CHECK(bar.Event(Key(SDL_SCANCODE_LSHIFT), true, 1083));
        CHECK(Update(bar, true, 1100) == "<40>");
        CHECK(Update(bar, true, 1133) == "<r42>");
        CHECK(Update(bar, true, 1166).empty());
    }
    { // A long paste of characters comes 16 an update (the game's buffer), none lost.
        Bar bar = Opened();
        bar.Event(Text("abcdefghijklmnopqrstuvwxyz"), true, 1080);
        CHECK(Update(bar, true, 1100) == "abcdefghijklmnop");
        CHECK(Update(bar, true, 1133) == "qrstuvwxyz");
    }
    { // The game closes its bar: the keys are the controls again and nothing typed is left over.
        Bar bar = Opened();
        bar.Event(Text("late"), true, 1090);
        CHECK(Update(bar, false, 1100).empty());
        CHECK(!bar.Captures(1100));
        CHECK(!bar.Event(Key(SDL_SCANCODE_W), true, 1110));
        CHECK(bar.Event(Key(SDL_SCANCODE_T), true, 1200)); // and it opens again
        CHECK(Update(bar, false, 1233) == "<23>");
    }
    { // The game doesn't open its bar (a menu, chat not allowed): the controls come back.
        Bar bar;
        bar.SetKeys({SDL_SCANCODE_T});
        Update(bar, false, 1000);
        bar.Event(Key(SDL_SCANCODE_T), true, 1010);
        for (uint64_t now = 1033; now < 2100; now += 33) Update(bar, false, now);
        CHECK(!bar.Captures(2100));
        CHECK(!bar.Event(Key(SDL_SCANCODE_W), true, 2110));
    }
    { // A stall right after the chat key: the bar doesn't open by itself later, without the keyboard.
        Bar bar;
        bar.SetKeys({SDL_SCANCODE_T});
        Update(bar, false, 1000);
        bar.Event(Key(SDL_SCANCODE_T), true, 1010);
        CHECK(Update(bar, false, 2500).empty());
        CHECK(!bar.Captures(2500));
        // A shorter one: the bar gets its full time to open from the key the game was given.
        bar.Event(Key(SDL_SCANCODE_T, false, false), true, 2510);
        bar.Event(Key(SDL_SCANCODE_T), true, 2520);
        CHECK(Update(bar, false, 3500) == "<23>");
        CHECK(Update(bar, false, 3533).empty() && bar.Captures(3533));
        CHECK(Update(bar, true, 3566).empty() && bar.Captures(3566));
    }
    { // The game stops reading the keyboard (a loading screen): the controls are never locked.
        Bar bar = Opened();
        CHECK(bar.Captures(1100));
        CHECK(!bar.Captures(4000));
        CHECK(!bar.Event(Key(SDL_SCANCODE_W), true, 4000));
        CHECK(!bar.Event(Key(SDL_SCANCODE_T), true, 4000)); // nor can chat open then
    }
    { // Something else has the keyboard: T is not chat's. A held T neither, once that is over.
        Bar bar;
        bar.SetKeys({SDL_SCANCODE_T});
        Update(bar, false, 1000);
        CHECK(!bar.Event(Key(SDL_SCANCODE_T), false, 1010));
        CHECK(!bar.Event(Key(SDL_SCANCODE_T, true), true, 1020));
        CHECK(!bar.Captures(1020));
    }
    { // While the bar is open the recording and report keys (F9 to F12) still work; the teleport's F2 doesn't.
        Bar bar = Opened();
        CHECK(!bar.Event(Key(SDL_SCANCODE_F9), true, 1080));
        CHECK(!bar.Event(Key(SDL_SCANCODE_F12), true, 1080));
        CHECK(bar.Event(Key(SDL_SCANCODE_F2), true, 1080));
    }
    { // No chat key: no keyboard, as before chat; another key: that one opens it.
        Bar bar;
        bar.SetKeys({});
        CHECK(Update(bar, false, 1000).empty());
        CHECK(!bar.Event(Key(SDL_SCANCODE_T), true, 1010));
        bar.SetKeys({SDL_SCANCODE_Y});
        CHECK(Update(bar, false, 1033) == "<on>");
        CHECK(!bar.Event(Key(SDL_SCANCODE_T), true, 1040));
        CHECK(bar.Event(Key(SDL_SCANCODE_Y), true, 1050));
        bar.SetKeys({});
        CHECK(!bar.Captures(1060));
        CHECK(Update(bar, false, 1066) == "<off>");
    }
    std::printf("chat-test: all checks passed\n");
    return 0;
}
