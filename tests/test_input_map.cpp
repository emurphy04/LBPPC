// SPDX-License-Identifier: GPL-2.0-or-later
// lbp3 (merge M-R7): the in-game menu's Button mapping on input.ini (gpu/shim/bbport_input_map.cpp), checked with
// the runtime's own parser (src/runtime_input_config.c). Synthetic input.ini text only.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <SDL3/SDL.h>
#include "bbport_input_map.h"
extern "C" {
#include "runtime_input_config.h"
}

#define CHECK(expr)                                                                \
    do {                                                                           \
        if (!(expr)) {                                                             \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr);           \
            std::exit(1);                                                          \
        }                                                                          \
    } while (0)

namespace {
InputConfig Parse(const std::string& text) {
    static InputConfig config; // large: not on the stack
    input_config_parse(&config, text.c_str());
    return config;
}
// Whether `out` has a binding of `kind` with `value`.
bool Has(const InputConfig& c, InputOutput out, InputKind kind, int32_t value) {
    for (int i = 0; i < c.table.binding_count[out]; ++i) {
        const InputBinding& b = c.table.bindings[out][i];
        if (b.kind == kind && b.value == value && b.extra_count == 0) {
            return true;
        }
    }
    return false;
}
int Count(const InputConfig& c, InputOutput out, InputKind kind) {
    int n = 0;
    for (int i = 0; i < c.table.binding_count[out]; ++i) {
        n += c.table.bindings[out][i].kind == kind;
    }
    return n;
}
int32_t Scan(SDL_Keycode key) {
    return int32_t(SDL_GetScancodeFromKey(key, nullptr));
}
} // namespace

int main() {
    namespace M = BbInputMap;
    const std::string defaults = input_config_default_text();

    // The menu reads what the parser reads.
    CHECK(M::Bindings(defaults, "cross", true) == std::vector<std::string>{"space"});
    CHECK((M::Bindings(defaults, "r3", true) == std::vector<std::string>{"q", "c"}));
    CHECK(M::Bindings(defaults, "cross", false) == std::vector<std::string>{"cross"});
    CHECK(M::Bindings(defaults, "l2", false).empty()); // a trigger axis, not a button

    // Their swap rule: cross takes E, square (which had E) takes cross's old Space.
    const std::string swapped = M::Assign(defaults, "cross", true, "e");
    {
        const InputConfig c = Parse(swapped);
        CHECK(Has(c, OUT_CROSS, IN_KEY, Scan(SDLK_E)));
        CHECK(!Has(c, OUT_CROSS, IN_KEY, Scan(SDLK_SPACE)));
        CHECK(Has(c, OUT_SQUARE, IN_KEY, Scan(SDLK_SPACE)));
        CHECK(!Has(c, OUT_SQUARE, IN_KEY, Scan(SDLK_E)));
        CHECK(c.warnings == 0);
        // The controller, mouse and stick lines are untouched.
        CHECK(Has(c, OUT_CROSS, IN_CBUTTON, SDL_GAMEPAD_BUTTON_SOUTH));
        CHECK(Count(c, OUT_R1, IN_MOUSE_BUTTON) == 1);
        CHECK(Count(c, OUT_AXIS_LEFT_X_MINUS, IN_KEY) == 1);
        CHECK(c.mouse.speed == Parse(defaults).mouse.speed);
    }
    // A controller button: circle on Cross's button, cross on Circle's.
    {
        const InputConfig c = Parse(M::Assign(defaults, "circle", false, "cross"));
        CHECK(Has(c, OUT_CIRCLE, IN_CBUTTON, SDL_GAMEPAD_BUTTON_SOUTH));
        CHECK(Has(c, OUT_CROSS, IN_CBUTTON, SDL_GAMEPAD_BUTTON_EAST));
        CHECK(Count(c, OUT_CIRCLE, IN_CBUTTON) == 1 && Count(c, OUT_CROSS, IN_CBUTTON) == 1);
        CHECK(Has(c, OUT_CROSS, IN_KEY, Scan(SDLK_SPACE))); // the keyboard is untouched
        CHECK(c.warnings == 0);
    }
    // A combo line and a comment survive; a key nobody had is just added.
    {
        const std::string text = "# mine\ncross = space\nsquare = lctrl, e\n";
        const std::string out = M::Assign(text, "cross", true, "kp5");
        CHECK(out.find("# mine") != std::string::npos);
        CHECK(out.find("square = lctrl, e") != std::string::npos);
        const InputConfig c = Parse(out);
        CHECK(Has(c, OUT_CROSS, IN_KEY, Scan(SDLK_KP_5)));
        CHECK(!Has(c, OUT_CROSS, IN_KEY, Scan(SDLK_SPACE)));
    }
    // The chat key: shown and swapped like a button, also for a file from before it, where it is T without a line.
    {
        const std::string old = "cross = space\nsquare = e\naxis_left_y_minus = w\n";
        CHECK(M::Bindings(old, "chat", true) == std::vector<std::string>{"t"});
        CHECK(M::Bindings("square = t\n", "chat", true).empty());        // T is a control's
        CHECK(M::Bindings("square = lctrl, t\n", "chat", true).empty()); // also in a combo
        CHECK(M::Bindings("chat = unmapped\n", "chat", true).empty());
        InputConfig c = Parse(M::Assign(old, "chat", true, "e")); // chat takes E, square gets chat's T
        CHECK(Has(c, OUT_CHAT, IN_KEY, Scan(SDLK_E)) && Count(c, OUT_CHAT, IN_KEY) == 1);
        CHECK(Has(c, OUT_SQUARE, IN_KEY, Scan(SDLK_T)) && c.warnings == 0);
        c = Parse(M::Assign(old, "cross", true, "t")); // and the other way round
        CHECK(Has(c, OUT_CROSS, IN_KEY, Scan(SDLK_T)) && Has(c, OUT_CHAT, IN_KEY, Scan(SDLK_SPACE)));
        c = Parse(M::Assign("chat = unmapped\n", "chat", true, "y"));
        CHECK(Has(c, OUT_CHAT, IN_KEY, Scan(SDLK_Y)) && Count(c, OUT_CHAT, IN_KEY) == 1);
        // Chat without a key keeps none when the control that had it moves away.
        c = Parse(M::Assign("square = t\n", "square", true, "e"));
        CHECK(Count(c, OUT_CHAT, IN_KEY) == 0);
        c = Parse(M::Assign("chat = y\n", "cross", true, "y"));
        CHECK(Has(c, OUT_CROSS, IN_KEY, Scan(SDLK_Y)) && Count(c, OUT_CHAT, IN_KEY) == 0);
        // A key of a line this page doesn't change (a stick, a combo) can't be chat's: it would stay the control's.
        CHECK(M::UsedElsewhere(old, "w") && !M::UsedElsewhere(old, "e") && !M::UsedElsewhere(old, "y"));
        CHECK(M::UsedElsewhere("square = lctrl, y\n", "y"));
    }
    // Reset gives the defaults' bindings back for the mapped buttons (the copy in the menu matches the runtime's).
    {
        const std::string reset = M::Reset(M::Reset(swapped, true), false);
        const InputConfig a = Parse(reset), b = Parse(defaults);
        for (const M::Button& button : M::Buttons()) {
            InputOutput out;
            CHECK(input_output_from_name(button.output, &out));
            for (const InputKind kind : {IN_KEY, IN_CBUTTON}) {
                CHECK(Count(a, out, kind) == Count(b, out, kind));
                for (int i = 0; i < b.table.binding_count[out]; ++i) {
                    const InputBinding& want = b.table.bindings[out][i];
                    if (want.kind == kind && want.extra_count == 0) {
                        CHECK(Has(a, out, kind, want.value));
                    }
                }
            }
        }
        CHECK(a.warnings == 0);
    }
    // Names of what a player presses.
    CHECK(M::KeyName(SDLK_SPACE) == "space" && M::KeyName(SDLK_Q) == "q" && M::KeyName(SDLK_KP_4) == "kp4");
    CHECK(M::PadButtonName(SDL_GAMEPAD_BUTTON_DPAD_UP) == "pad_up" && M::PadButtonName(SDL_GAMEPAD_BUTTON_BACK) == "back");
    CHECK(M::IsKey("f5") && !M::IsKey("cross") && M::IsPadButton("share") && !M::IsPadButton("leftbutton"));
    std::printf("input-map-test: all checks passed\n");
    return 0;
}
