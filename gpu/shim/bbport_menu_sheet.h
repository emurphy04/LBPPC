// SPDX-License-Identifier: GPL-2.0-or-later
// lbppc (M-R17, Ethan's menu feedback): the sheet layout of the in-game menu (look 3, LittleBigPlanet 3 PC's blueprint,
// and look 4, the LBPPC look), in one place that the overlay (bbport_overlay.cpp) and the menu-preview tool both run:
//  - a top tab bar with the seven pages (L1 / R1 and Q / E change page, their glyphs at the bar's ends; a click on a
//    tab or an end glyph works too), the page's rows below it at full width, the description strip (look 4) and the
//    footer (button prompts, Apply and restart, Quit game, the frame rate and the restart / online note);
//  - every rectangle computed from the window size and the scaled style before anything is drawn, so nothing is laid
//    out past the sheet (M-R13's sheet stacked its footer with item spacing it had not counted, and its preview drew
//    its own copy of the layout, which never clipped);
//  - the row widgets of the LBPPC look (label left, control right in a fixed control column; a label that does not fit
//    is cut with "..." and reported), all reachable with a controller and the keyboard;
//  - a tracker: each item drawn reports its rectangle and the panel it must stay inside (menu-preview's checks, tests).
// ImGui, the skin and the row table only: no game, no GPU, no settings.
#pragma once

#include <string>

#include "imgui.h"
#include "bbport_menu_rows.h"
#include "bbport_menu_skin.h"

namespace MenuSheet {

/// The menu's scale in a window of this height (1080 = 1, never under 0.75). Render() and menu-preview use this one.
float ScaleFor(float height);
/// The sheet looks' style at 1080p (Lbp3Ui::ApplyTheme and the sheet's window padding); ScaleStyle scales it.
void ThemeStyle(ImGuiStyle& style);
/// The style at scale k: sizes and the font scale (as Render() and UpdateStyle() set it).
void ScaleStyle(ImGuiStyle& style, float k);

/// What the frame's sheet shows (the overlay fills it from the settings and the session).
struct Frame {
    int page = 0;              ///< the open page (in: last frame's; Begin applies L1 / R1, Q / E and clicks)
    bool pad = false;          ///< a controller is connected: its glyphs (L1 / R1, Circle, Triangle), else the keys
    std::string fps;           ///< "60 FPS"
    bool restart = false;      ///< a change waits for a restart (Apply and restart)
    std::string note;          ///< what waits ("Frame rate: after a restart"), empty when nothing
    bool online = false;       ///< an online session: the footer says the game keeps running
    bool key_input = true;     ///< false while a text field takes the keys (Q / E type, they do not change page)
};
/// What the player asked for this frame.
struct Actions {
    bool page_changed = false; ///< Frame::page is a new page (L1 / R1, Q / E, a tab clicked last frame)
    bool close = false;        ///< Circle, the close button
    bool quit = false;         ///< Quit game, confirmed
    bool restart = false;      ///< Apply and restart, confirmed
};

/// The layout of a sheet in a window: every rectangle, computed before drawing (screen coordinates).
struct Geometry {
    float k = 1.0f;
    ImVec2 screen;             ///< the window
    ImVec4 sheet, inner;       ///< the sheet, and inside its padding
    ImVec4 bar;                ///< the tab bar
    ImVec4 left_glyph, right_glyph, close; ///< L1 / Q, R1 / E, the close button
    ImVec4 tabs[MenuRows::PageCount];
    int tab_mode = 0;          ///< 0: icon and name on every tab; 1: the open one's name, icons on the rest; 2: icons
    ImVec4 body;               ///< the rows (scrolling)
    ImVec4 strip;              ///< the description strip (look 4; zero size in look 3)
    ImVec4 footer;             ///< prompts, buttons, the line under them
    float row_h = 0.0f;        ///< a row: the frame height and the spacing under it
    float control_w = 0.0f;   ///< the control column of a row (switches, steppers, combos, sliders)
};
/// Pure arithmetic from the window size and the scaled style (ImGui context needed for the fonts' sizes).
Geometry Layout(float width, float height, float k, const MenuSkin::Skin& skin, const Frame& frame);

/// The sheet window, its tab bar and the page's scrolling body; false when nothing was begun (End is not called then).
bool Begin(const MenuSkin::Skin& skin, float k, Frame& frame, Actions& out);
/// The strip (look 4: the row's description and its status), the footer, the two confirmations, the window's end.
void End(const MenuSkin::Skin& skin, float k, const Frame& frame, Actions& out, const char* description,
         const MenuRows::Status& status);
/// The geometry the last Begin used.
const Geometry& Last();

// ---- rows of the LBPPC look (call between Begin and End) ----
/// The label of a row, left, in the row's label column (cut with "..." when it would run under the control).
/// True when it was clicked (a switch row flips then, as on a click on the switch).
bool RowLabel(const char* label);
/// Moves the cursor to the control column, for a control `width` wide (<= Last().control_w), on the label's line.
void ToControl(float width);
/// A switch row: label left, switch right. True when pressed (value flipped).
bool SwitchRow(const char* label, bool* value);
/// A stepper row (short choices): label left, "< value >" right. True when the index changed.
bool StepperRow(const char* label, int* index, const char* const* labels, int count);
/// True when the last row's label or control is under the pointer or has the controller's focus.
bool RowHot();

// ---- the tracker (menu-preview's checks, tests) ----
struct Item {
    const char* kind;   ///< "tab", "glyph", "switch", "stepper", "label", "prompt", "button", "strip", "row", ...
    std::string text;   ///< its label or text
    ImVec4 rect;        ///< where it was drawn
    ImVec4 panel;       ///< the panel it must stay inside (the body's content column, the bar, the footer, ...)
    bool cut = false;   ///< its text did not fit and was cut with "..."
    unsigned id = 0;    ///< its ImGui ID when it can take the focus (0: it cannot)
};
using Tracker = void (*)(const Item& item, void* user);
void SetTracker(Tracker tracker, void* user);
/// Reports the last item (ImGui's last item rectangle) inside the body's content column.
void TrackLast(const char* kind, const char* text, bool focusable);

} // namespace MenuSheet
