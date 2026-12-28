// SPDX-License-Identifier: GPL-2.0-or-later
// lbp3 (merge M-R7): the in-game menu's Button mapping (LittleBigPlanet 3 PC's F1 > Controllers > Button mapping), on
// LBPPC's input.ini (PLAN row 29: ours; src/runtime_input_config.c parses it, F8 reloads it). Their rule: pick a
// button, press the new key or controller button; a button that had it takes the old one (a swap). Only single-input
// lines of one kind are touched: combos, sticks, triggers, mouse and comment lines are kept as they are.
#pragma once

#include <string>
#include <vector>

namespace BbInputMap {

/// What the menu maps (input.ini output names) and its labels: the PS4 buttons, and the chat key (keyboard only).
struct Button {
    const char* output;
    const char* label;
};
const std::vector<Button>& Buttons();

/// The single inputs of `kind` bound to `output` in `text` (input.ini syntax), in file order. keyboard: keys;
/// otherwise controller buttons.
std::vector<std::string> Bindings(const std::string& text, const char* output, bool keyboard);

/// Whether a line this page doesn't change (a stick, a combo, a hotkey) uses `input`.
bool UsedElsewhere(const std::string& text, const std::string& input);

/// `text` with `output` bound to `input` (of `kind`) instead of its own inputs of that kind; a mapped button that had
/// `input` gets `output`'s first old input of that kind (the swap). Other lines are kept.
std::string Assign(const std::string& text, const char* output, bool keyboard, const std::string& input);

/// `text` without any single-input line of `kind` for the mapped buttons, then the defaults' lines of that kind for
/// them (a copy of src/runtime_input_config.c DEFAULT_KEYBOARD / DEFAULT_CONTROLLER; tests/test_input_map.cpp).
std::string Reset(const std::string& text, bool keyboard);

/// input.ini's name of an SDL keycode ("space", "a", "f5", "kp4"), or "" for a key input.ini has no name for.
std::string KeyName(int sdl_keycode);
/// input.ini's name of an SDL gamepad button ("cross", "pad_up", "back"), or "".
std::string PadButtonName(int sdl_gamepad_button);
/// Whether `input` is a keyboard key name (else a controller button, mouse or axis name).
bool IsKey(const std::string& input);
/// Whether `input` is a controller button name.
bool IsPadButton(const std::string& input);

/// input.ini's path (BB_INPUT_CONFIG, else next to lbppc.ini: src/runtime_input_config.c input_config_path).
std::string Path();
std::string Read(const std::string& path);
bool Write(const std::string& path, const std::string& text);

} // namespace BbInputMap
