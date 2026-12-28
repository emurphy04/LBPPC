// SPDX-License-Identifier: GPL-2.0-or-later
// lbp3 (merge M-R7): the menu's Button mapping on input.ini (bbport_input_map.h).
#include "bbport_input_map.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <SDL3/SDL.h>

namespace BbInputMap {

namespace {

// input.ini's keyboard names (src/runtime_input_config.c kKeyNames), by SDL keycode.
struct KeyEntry {
    const char* name;
    SDL_Keycode key;
};
const KeyEntry KeyNames[] = {
    {"f1", SDLK_F1}, {"f2", SDLK_F2}, {"f3", SDLK_F3}, {"f4", SDLK_F4}, {"f5", SDLK_F5}, {"f6", SDLK_F6},
    {"f7", SDLK_F7}, {"f8", SDLK_F8}, {"f9", SDLK_F9}, {"f10", SDLK_F10}, {"f11", SDLK_F11}, {"f12", SDLK_F12},
    {"escape", SDLK_ESCAPE}, {"backspace", SDLK_BACKSPACE}, {"delete", SDLK_DELETE}, {"insert", SDLK_INSERT},
    {"home", SDLK_HOME}, {"end", SDLK_END}, {"pgup", SDLK_PAGEUP}, {"pgdown", SDLK_PAGEDOWN},
    {"tab", SDLK_TAB}, {"capslock", SDLK_CAPSLOCK}, {"enter", SDLK_RETURN},
    {"lshift", SDLK_LSHIFT}, {"rshift", SDLK_RSHIFT}, {"lctrl", SDLK_LCTRL}, {"rctrl", SDLK_RCTRL},
    {"lalt", SDLK_LALT}, {"ralt", SDLK_RALT}, {"lmeta", SDLK_LGUI}, {"rmeta", SDLK_RGUI},
    {"space", SDLK_SPACE}, {"up", SDLK_UP}, {"down", SDLK_DOWN}, {"left", SDLK_LEFT}, {"right", SDLK_RIGHT},
    {"kp0", SDLK_KP_0}, {"kp1", SDLK_KP_1}, {"kp2", SDLK_KP_2}, {"kp3", SDLK_KP_3}, {"kp4", SDLK_KP_4},
    {"kp5", SDLK_KP_5}, {"kp6", SDLK_KP_6}, {"kp7", SDLK_KP_7}, {"kp8", SDLK_KP_8}, {"kp9", SDLK_KP_9},
    {"kpperiod", SDLK_KP_PERIOD}, {"kpcomma", SDLK_KP_COMMA}, {"kpslash", SDLK_KP_DIVIDE},
    {"kpasterisk", SDLK_KP_MULTIPLY}, {"kpminus", SDLK_KP_MINUS}, {"kpplus", SDLK_KP_PLUS},
    {"kpequals", SDLK_KP_EQUALS}, {"kpenter", SDLK_KP_ENTER},
    {"grave", SDLK_GRAVE}, {"minus", SDLK_MINUS}, {"equals", SDLK_EQUALS},
    {"lbracket", SDLK_LEFTBRACKET}, {"rbracket", SDLK_RIGHTBRACKET}, {"backslash", SDLK_BACKSLASH},
    {"semicolon", SDLK_SEMICOLON}, {"apostrophe", SDLK_APOSTROPHE},
    {"comma", SDLK_COMMA}, {"period", SDLK_PERIOD}, {"slash", SDLK_SLASH},
    {"printscreen", SDLK_PRINTSCREEN}, {"scrolllock", SDLK_SCROLLLOCK}, {"pausebreak", SDLK_PAUSE},
};
// Controller buttons (kCButtonNames), by SDL gamepad button.
struct PadEntry {
    const char* name;
    int button;
};
const PadEntry PadNames[] = {
    {"cross", SDL_GAMEPAD_BUTTON_SOUTH}, {"circle", SDL_GAMEPAD_BUTTON_EAST},
    {"square", SDL_GAMEPAD_BUTTON_WEST}, {"triangle", SDL_GAMEPAD_BUTTON_NORTH},
    {"l1", SDL_GAMEPAD_BUTTON_LEFT_SHOULDER}, {"r1", SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER},
    {"l3", SDL_GAMEPAD_BUTTON_LEFT_STICK}, {"r3", SDL_GAMEPAD_BUTTON_RIGHT_STICK},
    {"options", SDL_GAMEPAD_BUTTON_START}, {"back", SDL_GAMEPAD_BUTTON_BACK},
    {"pad_up", SDL_GAMEPAD_BUTTON_DPAD_UP}, {"pad_down", SDL_GAMEPAD_BUTTON_DPAD_DOWN},
    {"pad_left", SDL_GAMEPAD_BUTTON_DPAD_LEFT}, {"pad_right", SDL_GAMEPAD_BUTTON_DPAD_RIGHT},
    {"lpaddle_high", SDL_GAMEPAD_BUTTON_LEFT_PADDLE1}, {"lpaddle_low", SDL_GAMEPAD_BUTTON_LEFT_PADDLE2},
    {"rpaddle_high", SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1}, {"rpaddle_low", SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2},
    {"qam", SDL_GAMEPAD_BUTTON_MISC1},
};
// Other controller names a line may use for the same buttons (kCButtonNames aliases).
const char* const PadAliases[] = {"share", "l4", "l5", "r4", "r5"};

// The defaults' single-input lines for the mapped buttons (src/runtime_input_config.c DEFAULT_KEYBOARD /
// DEFAULT_CONTROLLER; l2 / r2 on a controller are triggers, not mapped here).
const char* const DefaultKeyboard[][2] = {
    {"cross", "space"}, {"circle", "lshift"}, {"square", "e"}, {"triangle", "v"}, {"l1", "1"}, {"r1", "3"},
    {"l2", "r"}, {"r2", "f"}, {"l3", "z"}, {"r3", "q"}, {"r3", "c"}, {"options", "enter"},
    {"pad_up", "i"}, {"pad_down", "k"}, {"pad_left", "j"}, {"pad_right", "l"},
    {"touchpad_left", "tab"}, {"touchpad_right", "backspace"}, {"chat", "t"},
};
const char* const DefaultController[][2] = {
    {"cross", "cross"}, {"circle", "circle"}, {"square", "square"}, {"triangle", "triangle"}, {"l1", "l1"},
    {"r1", "r1"}, {"l3", "l3"}, {"r3", "r3"}, {"options", "options"}, {"touchpad_left", "back"},
    {"pad_up", "pad_up"}, {"pad_down", "pad_down"}, {"pad_left", "pad_left"}, {"pad_right", "pad_right"},
};

std::string Lower(std::string text) {
    for (char& c : text) {
        c = char(std::tolower(static_cast<unsigned char>(c)));
    }
    return text;
}

// One line as the parser sees it (whitespace removed, '#' and after cut): "output=input", or "".
std::string Compact(const std::string& line) {
    std::string out;
    for (const char c : line) {
        if (c == '#') {
            break;
        }
        if (!std::isspace(static_cast<unsigned char>(c))) {
            out += c;
        }
    }
    return Lower(out);
}

std::vector<std::string> Lines(const std::string& text) {
    std::vector<std::string> lines;
    size_t start = 0;
    while (start < text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string::npos) {
            end = text.size();
        }
        std::string line = text.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        lines.push_back(std::move(line));
        start = end + 1;
    }
    return lines;
}

bool IsMapped(const std::string& output) {
    for (const Button& b : Buttons()) {
        if (output == b.output) {
            return true;
        }
    }
    return false;
}

// "output=input" of a single input of `kind` for a mapped button: fills both, true.
bool SingleOfKind(const std::string& line, bool keyboard, std::string& output, std::string& input) {
    const std::string compact = Compact(line);
    const size_t eq = compact.find('=');
    if (eq == std::string::npos || compact.find(',') != std::string::npos) {
        return false;
    }
    output = compact.substr(0, eq);
    input = compact.substr(eq + 1);
    // ':' suffixes are stripped by the parser (StripColonSuffix).
    if (const size_t colon = output.find(':'); colon != std::string::npos) {
        output.resize(colon);
    }
    if (const size_t colon = input.find(':'); colon != std::string::npos) {
        input.resize(colon);
    }
    if (!IsMapped(output) || input.empty()) {
        return false;
    }
    return keyboard ? IsKey(input) : IsPadButton(input);
}

// Whether a line has `input` on its right side, alone or in a combo.
bool HasInput(const std::string& line, const std::string& input) {
    const std::string compact = Compact(line);
    const size_t eq = compact.find('=');
    return eq != std::string::npos && ("," + compact.substr(eq + 1) + ",").find("," + input + ",") != std::string::npos;
}

// `text` with the chat key's line: the runtime takes T when the file has none and nothing else has T
// (runtime_input_config.c SettleChatKey).
std::string WithChatKey(const std::string& text) {
    for (const std::string& line : Lines(text)) {
        if (Compact(line).rfind("chat=", 0) == 0 || HasInput(line, "t")) {
            return text;
        }
    }
    return text + (text.empty() || text.back() == '\n' ? "" : "\n") + "chat = t\n";
}

std::string Join(const std::vector<std::string>& lines) {
    std::string out;
    for (const std::string& line : lines) {
        out += line;
        out += '\n';
    }
    return out;
}

} // namespace

const std::vector<Button>& Buttons() {
    static const std::vector<Button> buttons = {
        {"cross", "Cross"},       {"circle", "Circle"},        {"square", "Square"},
        {"triangle", "Triangle"}, {"l1", "L1"},                {"r1", "R1"},
        {"l2", "L2"},             {"r2", "R2"},                {"l3", "L3"},
        {"r3", "R3"},             {"options", "Options"},      {"touchpad_left", "Touchpad (left)"},
        {"touchpad_right", "Touchpad (right)"}, {"pad_up", "D-pad up"}, {"pad_down", "D-pad down"},
        {"pad_left", "D-pad left"}, {"pad_right", "D-pad right"},
        {"chat", "Chat"},
    };
    return buttons;
}

bool IsKey(const std::string& input) {
    const std::string name = Lower(input);
    if (name.size() == 1 && std::isalnum(static_cast<unsigned char>(name[0]))) {
        return true;
    }
    for (const KeyEntry& k : KeyNames) {
        if (name == k.name) {
            return true;
        }
    }
    return name == "lwin" || name == "rwin";
}

bool IsPadButton(const std::string& input) {
    const std::string name = Lower(input);
    for (const PadEntry& p : PadNames) {
        if (name == p.name) {
            return true;
        }
    }
    for (const char* alias : PadAliases) {
        if (name == alias) {
            return true;
        }
    }
    return false;
}

std::string KeyName(int sdl_keycode) {
    const SDL_Keycode key = SDL_Keycode(sdl_keycode);
    if ((key >= SDLK_A && key <= SDLK_Z) || (key >= SDLK_0 && key <= SDLK_9)) {
        return std::string(1, char(key));
    }
    for (const KeyEntry& k : KeyNames) {
        if (k.key == key) {
            return k.name;
        }
    }
    return {};
}

std::string PadButtonName(int sdl_gamepad_button) {
    for (const PadEntry& p : PadNames) {
        if (p.button == sdl_gamepad_button) {
            return p.name;
        }
    }
    return {};
}

std::vector<std::string> Bindings(const std::string& text, const char* output, bool keyboard) {
    std::vector<std::string> found;
    for (const std::string& line : Lines(WithChatKey(text))) {
        std::string out, in;
        if (SingleOfKind(line, keyboard, out, in) && out == output &&
            std::find(found.begin(), found.end(), in) == found.end()) {
            found.push_back(in);
        }
    }
    return found;
}

bool UsedElsewhere(const std::string& text, const std::string& input) {
    for (const std::string& line : Lines(text)) {
        std::string out, in;
        if (HasInput(line, input) && !SingleOfKind(line, true, out, in)) {
            return true;
        }
    }
    return false;
}

std::string Assign(const std::string& text, const char* output, bool keyboard, const std::string& input) {
    const std::string target{output};
    const std::string source = Lower(input);
    const std::vector<std::string> old = Bindings(text, output, keyboard);
    std::vector<std::string> kept;
    std::vector<std::pair<std::string, std::string>> moved; // other buttons that gave `source` up
    for (const std::string& line : Lines(WithChatKey(text))) {
        std::string out, in;
        if (!SingleOfKind(line, keyboard, out, in)) {
            kept.push_back(line);
            continue;
        }
        if (out == target) {
            continue; // replaced below
        }
        if (in == source) {
            if (!old.empty() && old.front() != source) {
                moved.emplace_back(out, old.front()); // the swap: it takes the target's old input
            }
            continue;
        }
        kept.push_back(line);
    }
    while (!kept.empty() && kept.back().empty()) {
        kept.pop_back();
    }
    std::vector<std::string> lines = std::move(kept);
    lines.push_back(target + " = " + source);
    for (const auto& [out, in] : moved) {
        lines.push_back(out + " = " + in);
    }
    if (std::none_of(lines.begin(), lines.end(),
                     [](const std::string& line) { return Compact(line).rfind("chat=", 0) == 0; })) {
        lines.push_back("chat = unmapped"); // without a line it would be T again once T is free
    }
    return Join(lines);
}

std::string Reset(const std::string& text, bool keyboard) {
    std::vector<std::string> lines;
    for (const std::string& line : Lines(text)) {
        std::string out, in;
        if (!SingleOfKind(line, keyboard, out, in)) {
            lines.push_back(line);
        }
    }
    while (!lines.empty() && lines.back().empty()) {
        lines.pop_back();
    }
    if (keyboard) {
        for (const auto& entry : DefaultKeyboard) {
            lines.push_back(std::string(entry[0]) + " = " + entry[1]);
        }
    } else {
        for (const auto& entry : DefaultController) {
            lines.push_back(std::string(entry[0]) + " = " + entry[1]);
        }
    }
    return Join(lines);
}

std::string Path() {
    if (const char* env = std::getenv("BB_INPUT_CONFIG"); env && *env) {
        return env;
    }
    const char* config = std::getenv("BB_CONFIG");
    std::string base = config && *config ? config : "lbppc.ini";
    const size_t slash = base.find_last_of("/\\");
    return slash == std::string::npos ? std::string("input.ini") : base.substr(0, slash) + "/input.ini";
}

std::string Read(const std::string& path) {
    std::string text;
    if (FILE* file = std::fopen(path.c_str(), "rb")) {
        char chunk[4096];
        size_t n;
        while ((n = std::fread(chunk, 1, sizeof(chunk), file)) > 0) {
            text.append(chunk, n);
        }
        std::fclose(file);
    }
    return text;
}

bool Write(const std::string& path, const std::string& text) {
    // Written next to the file, then moved over it: a crash mid-write leaves the old file.
    const std::string temp = path + ".tmp";
    FILE* file = std::fopen(temp.c_str(), "wb");
    if (!file) {
        return false;
    }
    const bool ok = std::fwrite(text.data(), 1, text.size(), file) == text.size();
    if (std::fclose(file) != 0 || !ok) {
        std::remove(temp.c_str());
        return false;
    }
#ifdef _WIN32
    std::remove(path.c_str());
#endif
    return std::rename(temp.c_str(), path.c_str()) == 0;
}

} // namespace BbInputMap
