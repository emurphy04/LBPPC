// lbppc (M-R13, settings overlay design steps 2-3): the PC settings button of LBP3's own Settings screen
// (gpu/shim/bbport_game_menu.cpp), driven through the keys scripts/settings_menu.py makes the game ask for: the title,
// the button's label and description (with the menu's openers), a press asks the in-game menu to open (once, never a
// toggle), keys that are not ours go back untouched. And the open request itself (gpu/shim/bbport_menu_request.cpp):
// open twice is one open, open then close is closed, toggles, a request before the overlay is ready is dropped.
// Synthetic data only; no ImGui, no window.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include "../gpu/bbgpu.h"
#include "bbport_menu_request.h"

static void SetEnv(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value);
#else
    if (*value) setenv(name, value, 1); else unsetenv(name);
#endif
}

constexpr int32_t Title = 0x4C425053, Label = 0x4C424C00, Action = 0x4C424100, Description = 0x4C424400;
constexpr int Lines = 1;

static std::string Text(int32_t key) {
    const uint16_t* t = bbgpu_settings_menu_text(key);
    assert(t);
    std::string out;
    for (; *t; ++t) out.push_back(char(*t));
    return out;
}

static bool Contains(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

static void RequestTests() {
    namespace R = BbMenuRequest;
    // Before the overlay is ready: dropped, nothing waits.
    R::ResetForTest();
    assert(!R::Request(1, "test") && !R::Waiting() && R::Take(false) == R::None);
    R::SetReady("Insert / L3+R3");
    assert(R::Ready() && R::Openers() == "Insert / L3+R3");
    // Open twice: one open.
    assert(R::Request(1, "a") && R::Request(1, "b") && R::Waiting());
    const char* source = nullptr;
    assert(R::Take(false, &source) == 1 && std::string(source) == "b");
    assert(!R::Waiting() && R::Take(true) == R::None);
    // Open, then close before the frame: closed.
    R::Request(1);
    R::Request(0);
    assert(R::Take(false) == 0);
    // Open while already open: stays open (asked open, never toggled).
    R::Request(1);
    assert(R::Take(true) == 1);
    // Toggle: against the state at the frame; two toggles cancel; a toggle on a waiting open closes.
    R::Request(-1);
    assert(R::Take(false) == 1);
    R::Request(-1);
    assert(R::Take(true) == 0);
    R::Request(-1);
    R::Request(-1);
    assert(!R::Waiting() && R::Take(false) == R::None);
    R::Request(1);
    R::Request(-1);
    assert(R::Take(false) == 0);
    // Openers before the overlay is ready: from the launcher's environment.
    R::ResetForTest();
    SetEnv("BB_MENU_KEY", "");
    SetEnv("BB_MENU_PAD", "");
    assert(R::Openers() == "Insert / L3+R3");
    SetEnv("BB_MENU_KEY", "f10");
    SetEnv("BB_MENU_PAD", "back+start");
    assert(R::Openers() == "F10 / Select+Start");
    SetEnv("BB_MENU_KEY", "none");
    SetEnv("BB_MENU_PAD", "off");
    assert(R::Openers().empty());
    // The overlay's own names, once it is ready (empty: only the launcher opens it).
    R::SetReady("");
    assert(R::Openers().empty());
    SetEnv("BB_MENU_KEY", "");
    SetEnv("BB_MENU_PAD", "");
    R::ResetForTest();
}

int main() {
    RequestTests();
    namespace R = BbMenuRequest;

    // Title, label, descriptions.
    assert(Text(Title) == "PC");
    assert(Text(Label + 0) == "PC settings");
    const std::string pane = Text(Description + 0);
    assert(Contains(pane, "Frame rate, frame generation") && Contains(pane, "Opens LBPPC's own menu"));
    assert(Contains(pane, "it also opens at any time with Insert / L3+R3."));
    assert(!Text(Description + Lines).empty()); // the heading's pane
    assert(pane.size() >= 20 && pane.size() <= 200);
    // A key switched off is never named.
    R::SetReady("");
    assert(!Contains(Text(Description + 0), "at any time") && Contains(Text(Description + 0), "own menu."));
    R::ResetForTest();
    R::SetReady("F10");
    assert(Contains(Text(Description + 0), "at any time with F10."));

    // A press: an empty text back, the menu asked to open once; pressed twice it is still one open.
    assert(!R::Waiting());
    assert(Text(Action + 0).empty());
    assert(R::Waiting());
    assert(Text(Action + 0).empty());
    const char* source = nullptr;
    assert(R::Take(false, &source) == 1 && std::string(source) == "game menu");
    assert(Text(Action + 0).empty());
    assert(R::Take(true) == 1); // already open: stays open
    // Before the overlay is ready the press asks for nothing.
    R::ResetForTest();
    assert(Text(Action + 0).empty() && !R::Waiting());

    // M-R17: the pause menu's PC Settings button (scripts/quit_menu.py PC_LABEL / PC_ACTION): its label, and a press
    // asks the menu to open once, from "pause menu".
    R::SetReady("Insert");
    assert(Text(0x4C42504D) == "PC Settings");
    assert(!R::Waiting());
    assert(Text(0x4C42504E).empty());
    assert(Text(0x4C42504E).empty());
    source = nullptr;
    assert(R::Take(false, &source) == 1 && std::string(source) == "pause menu");
    R::ResetForTest();

    // Not ours: the game's own lookups go on (PR #31's fourteen lines and check boxes are gone).
    for (int32_t key : {0, -912847811, Title + 1, Label + Lines, Label + 2, Action + Lines, Action + 13,
                        Description + Lines + 1, 0x4C424300 /* the old check boxes' */, 0x4C425051 /* Quit Game's */}) {
        assert(bbgpu_settings_menu_text(key) == nullptr);
    }
    std::printf("game-menu-test: all passed\n");
    return 0;
}
