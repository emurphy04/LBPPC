// SPDX-License-Identifier: GPL-2.0-or-later
// lbppc (M-R13, settings overlay design steps 7-8): the sheet layout's skins. Look 3 (LittleBigPlanet 3 PC's sidebar
// layout: blueprint paper, white stitching) and look 4, the LBPPC look, in the launcher's own palette
// (launcher/lbppc_theme.py: night felt, lime stitching, cardboard tags, cream text, orange for what is on or focused,
// amber for "after a restart"), with Fredoka for headings and tags and Inter for rows and descriptions. Everything is
// drawn by code with ImGui draw lists (lbp3_ui_style.h Craft helpers); no image file, nothing from the game.
// ImGui and lbp3_ui_style only, so the menu-preview tool draws it without the game or a GPU.
#pragma once

#include "imgui.h"
#include "bbport_menu_rows.h"

namespace MenuSkin {

// launcher/lbppc_theme.py, as the launcher draws it.
constexpr ImU32 Night = IM_COL32(22, 26, 42, 240);       // NIGHT at ~94 %: the game shows faintly at the edges
constexpr ImU32 NightLight = IM_COL32(34, 40, 62, 250);  // the description strip: a slightly lighter felt
constexpr ImU32 Panel = IM_COL32(14, 18, 30, 210);       // PANEL_FILL: the sidebar
constexpr ImU32 Lime = IM_COL32(160, 210, 70, 255);      // LIME: stitching, borders
constexpr ImU32 Card = IM_COL32(217, 183, 126, 255);     // the open page's cardboard tag
constexpr ImU32 Cream = IM_COL32(255, 252, 245, 255);    // CREAM: text
constexpr ImU32 Orange = IM_COL32(242, 140, 40, 255);    // ORANGE: focused row, switches that are on
constexpr ImU32 Amber = IM_COL32(242, 163, 58, 255);     // WARN: after a restart
constexpr ImU32 Muted = IM_COL32(170, 178, 196, 255);    // MUTED: descriptions, idle sidebar entries
constexpr ImU32 Greyed = IM_COL32(118, 126, 148, 255);   // greyed rows (muted blue-grey)
constexpr ImU32 Good = IM_COL32(156, 204, 101, 255);     // GOOD
constexpr ImU32 Ink = IM_COL32(43, 29, 16, 255);         // text on cardboard and paper
constexpr ImU32 Groove = IM_COL32(36, 42, 62, 255);      // FIELD: a switch that is off

/// The sizes of the LBPPC look in a window (the menu scales with the window's height; design D, "Readable from 720p
/// to 4K"). Pure arithmetic: the menu-preview tool checks it at 720p, 1080p and 4K.
struct Layout {
    float scale;      ///< max(height / 1080, 0.75)
    ImVec2 sheet;     ///< at most 1240 x 840 at scale 1, never more than 95 % x 92 % of the window
    float body_px;    ///< rows and descriptions (Inter)
    float small_px;   ///< prompts, status line: never under MinTextPx
    float heading_px; ///< the page's name (Fredoka Bold)
    float sidebar_w;  ///< the sidebar: names, or icons only in a narrow window
    bool icons_only;  ///< the window is narrower than 1100 px at scale 1
    float strip_h;    ///< the description strip: three lines of description and the status line
    float strip_text_w; ///< the strip's text width (the page column, less its padding)
};
constexpr float MinTextPx = 15.0f;
Layout LayoutFor(float width, float height);

/// A row's state as a colour (the status line, a greyed label).
ImU32 StateColour(MenuRows::State state);

/// The look-4 sheet: rounded night felt, a fine speckle (fixed seed: the same every frame), the lime stitched border
/// set in from the edge.
void PaintFelt(ImDrawList* draw, ImVec2 p0, ImVec2 p1, float k);
/// The look-3 sheet: their blueprint paper with a white edge and white stitching.
void PaintBlueprint(ImDrawList* draw, ImVec2 p0, ImVec2 p1, float k);

/// What differs between the two sheet looks; BeginSheet / EndSheet (bbport_overlay.cpp) draw the same layout with it.
struct Skin {
    void (*paint)(ImDrawList*, ImVec2, ImVec2, float);
    const char* title;    ///< the sidebar's title
    const char* subtitle; ///< under it
    ImVec4 sidebar_bg;
    ImU32 title_colour, title_shadow, subtitle_colour;
    ImU32 tag_fill, tag_text; ///< the open page's tag
    ImU32 idle_text, hot_text;
    ImU32 heading, heading_shadow; ///< the page's name
    ImU32 prompt_fill, prompt_text, prompt_label;
    bool strip;      ///< the description strip above the footer (look 4; look 3 keeps its "(?)" tooltips)
    bool controller; ///< look 4's controller rules: focus on the first row, Triangle = Apply and restart
};
const Skin& Blueprint(); // look 3
const Skin& Stitched();  // look 4

/// A pill switch (keyboard / controller navigable like a button). Orange when on, the felt groove when off.
bool Switch(const char* id, bool* value, float k, bool stitched);
/// A stepper for a short choice: "<  value  >"; left / right (or a click on an arrow) change it, stopping at the ends.
/// The value is right-aligned in `width` from the cursor. True when the index changed.
bool Stepper(const char* id, int* index, const char* const* labels, int count, float width, float k);
/// A small paper sticker as a section label.
void SectionSticker(ImDrawList* draw, ImVec2 pos, const char* title, float k, ImVec2* size_out);
/// A paper pill with a button's name in it (the footer's prompts); returns its width.
float PromptPill(ImDrawList* draw, ImVec2 pos, float height, float k, const char* text, const Skin& skin);
/// The description strip: the row's description (up to three lines, wrapped) and its status line in the state's colour.
void Strip(ImDrawList* draw, ImVec2 p0, ImVec2 p1, float k, const char* description, const MenuRows::Status& status);

} // namespace MenuSkin
