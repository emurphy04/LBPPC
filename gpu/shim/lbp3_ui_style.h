// SPDX-License-Identifier: GPL-2.0-or-later
// The look shared by the in-game F1 menu (lbp3_overlay.cpp) and the launcher (launcher/native):
// Inter and Tabler Icons (third_party/fonts), sizes at 1080p, one dark theme with one accent colour;
// the craft look (Fredoka, Patrick Hand, stickers and stitching drawn by code, no pictures).
#pragma once

#include "imgui.h"

// Tabler Icons code points (third_party/fonts/tabler-icons.ttf, merged into both text fonts).
#define ICON_DISPLAY ""
#define ICON_GRAPHICS "" // photo
#define ICON_CAMERA ""   // camera
#define ICON_PERFORMANCE ""
#define ICON_OVERLAY ""
#define ICON_RECORDING ""
#define ICON_CONTROLS ""
#define ICON_GAME ""
#define ICON_TROPHIES ""
#define ICON_COOP ""
#define ICON_ABOUT ""
#define ICON_CHEVRON_RIGHT ""
#define ICON_CHEVRON_DOWN ""
#define ICON_RESTART ""
#define ICON_CLOSE ""
#define ICON_CIRCLE "" // the Circle button
#define ICON_POWER ""
#define ICON_HOME ""
#define ICON_FOLDER ""
#define ICON_SETTINGS ""
#define ICON_HELP ""
#define ICON_PLAY ""
#define ICON_CHECK ""
#define ICON_WARNING ""

namespace Lbp3Ui {

// Readable from the couch at 1080p; callers scale with the output height.
constexpr float BodySize = 21.0f, SmallSize = 17.0f, HeadingSize = 30.0f, TitleSize = 23.0f;

inline ImVec4 Rgb(int r, int g, int b, float a = 1.0f) {
    return ImVec4(r / 255.0f, g / 255.0f, b / 255.0f, a);
}
inline const ImVec4 ColorAccent{0.95f, 0.63f, 0.30f, 1.0f};     // warm orange: switches, selection
inline const ImVec4 ColorAccentSoft{0.95f, 0.63f, 0.30f, 0.16f}; // selected sidebar entry
inline const ImVec4 ColorText{0.93f, 0.93f, 0.94f, 1.0f};
inline const ImVec4 ColorTextDim{0.74f, 0.81f, 0.93f, 1.0f}; // descriptions, hints (light blueprint blue)
inline const ImVec4 ColorSidebar{0.105f, 0.11f, 0.13f, 1.0f};
inline const ImVec4 ColorWarning{0.95f, 0.76f, 0.40f, 1.0f};
inline const ImVec4 ColorGood{0.45f, 0.80f, 0.55f, 1.0f};
inline const ImVec4 ColorBad{0.92f, 0.47f, 0.43f, 1.0f};

// Dark, flat and rounded, with one accent colour (sizes at 1080p: ScaleAllSizes a copy).
void ApplyTheme(ImGuiStyle& style);
// The craft look (LittleBigPlanet's paper, cardboard and stickers): ink on paper, cardboard
// buttons, white sticker edges. The launcher's pages use it.
void ApplyCraftTheme(ImGuiStyle& style);

// Adds Inter regular (the default font) and semibold, each with Tabler's icons merged in, then
// Fredoka semibold and bold (icons merged too) and Patrick Hand for the craft look. `fallback` (a TTF's bytes, kept by
// the caller; may be null) goes behind a third Inter regular, the on-screen keyboard's text font, for other scripts.
void LoadFonts(ImGuiIO& io, const unsigned char* fallback = nullptr, int fallback_size = 0);
ImFont* Regular();
ImFont* Semibold();
ImFont* KeyboardText(); // the on-screen keyboard's text (osk_overlay): Inter regular with `fallback` behind it
ImFont* Display();     // Fredoka SemiBold: tabs, section titles, stickers
ImFont* DisplayBold(); // Fredoka Bold: big titles, PLAY
ImFont* Hand();        // Patrick Hand: handwritten notes and tips

// ---- the craft look, drawn by code (no pictures): stickers, stitching, cardboard, blueprint ----
namespace Craft {

constexpr ImU32 Orange = IM_COL32(243, 154, 43, 255);
constexpr ImU32 OrangeLight = IM_COL32(255, 182, 84, 255);
constexpr ImU32 OrangeDark = IM_COL32(200, 111, 14, 255);
constexpr ImU32 OrangeDeep = IM_COL32(143, 76, 5, 255);
constexpr ImU32 Card = IM_COL32(217, 183, 126, 255); // cardboard
constexpr ImU32 CardDark = IM_COL32(184, 146, 90, 255);
constexpr ImU32 Paper = IM_COL32(251, 246, 234, 255);
constexpr ImU32 Denim = IM_COL32(29, 63, 122, 255);
constexpr ImU32 DenimDark = IM_COL32(19, 43, 85, 255);
constexpr ImU32 Ink = IM_COL32(43, 29, 16, 255);
constexpr ImU32 InkSoft = IM_COL32(112, 92, 66, 255);
constexpr ImU32 Blueprint = IM_COL32(22, 70, 170, 255);
constexpr ImU32 Red = IM_COL32(216, 69, 47, 255);
constexpr ImU32 RedDeep = IM_COL32(140, 36, 20, 255);
constexpr ImU32 Green = IM_COL32(63, 191, 74, 255);
constexpr ImU32 Grey = IM_COL32(170, 160, 142, 255);
constexpr ImU32 White = IM_COL32(255, 255, 255, 255);

// A rounded rectangle centred on `center`, turned by `angle` (radians), with an optional white
// sticker edge and a hard drop shadow (offset in pixels; colour 0 for none).
void Sticker(ImDrawList* draw, ImVec2 center, ImVec2 size, float angle, float rounding, ImU32 fill,
             ImU32 edge = 0, float edge_width = 0.0f, ImVec2 shadow = ImVec2(0, 0), ImU32 shadow_color = 0);
// The same shape with a top-to-bottom colour gradient (buttons).
void StickerGradient(ImDrawList* draw, ImVec2 center, ImVec2 size, float angle, float rounding, ImU32 top,
                     ImU32 bottom, ImU32 edge, float edge_width, ImVec2 shadow, ImU32 shadow_color);
// A dashed stitch line just inside such a shape (`inset` pixels in).
void Stitch(ImDrawList* draw, ImVec2 center, ImVec2 size, float angle, float rounding, float inset, ImU32 color,
            float thickness, float dash, float gap);
// A dashed straight line.
void DashedLine(ImDrawList* draw, ImVec2 a, ImVec2 b, ImU32 color, float thickness, float dash, float gap);
// Cardboard fibres: small light and dark dots, the same every frame (`seed`).
void Speckle(ImDrawList* draw, ImVec2 center, ImVec2 size, float angle, float spacing, unsigned seed);
// Text centred on `center`, turned by `angle`; a hard shadow below when shadow_color is not 0.
void TextTurned(ImDrawList* draw, ImFont* font, float size, ImVec2 center, ImU32 color, const char* text,
                float angle, ImU32 shadow_color = 0, ImVec2 shadow = ImVec2(0, 0));
ImVec2 TextSize(ImFont* font, float size, const char* text);
// The blueprint paper: fine and bold grid lines over a blue fill.
void BlueprintGrid(ImDrawList* draw, ImVec2 a, ImVec2 b, float cell, ImU32 fill, float rounding = 0.0f);
// One score bubble (a soap-bubble ring with a highlight).
void Bubble(ImDrawList* draw, ImVec2 center, float radius, float alpha);

// Score bubbles drifting up through an area.
class Bubbles {
public:
    void Update(float dt, ImVec2 a, ImVec2 b, float scale);
    void Draw(ImDrawList* draw) const;

private:
    struct One {
        float x, y, radius, speed, phase, alpha;
    };
    One items[24]{};
    int count = 0;
    float spawn = 0.0f;
    unsigned rng = 12345u;
    float Random(float lo, float hi);
};

} // namespace Craft

} // namespace Lbp3Ui
