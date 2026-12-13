// SPDX-License-Identifier: GPL-2.0-or-later
#include "lbp3_ui_style.h"

#include "imgui_internal.h" // ShadeVertsLinearColorGradientKeepAlpha, ImCos / ImSin

// Embedded fonts (third_party/fonts): Inter regular and semibold (SIL OFL 1.1, Latin / Cyrillic /
// Greek) for the text, Tabler Icons (MIT) merged in for the menu's icons.
#ifdef _WIN32
#define LBP3_FONT_SECTION ".section .rdata,\"dr\"\n"
#define LBP3_FONT_HIDE(name) ""
#define LBP3_FONT_END ".text\n"
#else
#define LBP3_FONT_SECTION ".section .rodata\n"
#define LBP3_FONT_HIDE(name) ".hidden " name "\n"
#define LBP3_FONT_END ".previous\n"
#endif
// `sym` .. `sym`_end: the bytes of third_party/fonts/`file`.
#define LBP3_EMBED_FONT(sym, file)                                                                     \
    asm(LBP3_FONT_SECTION ".balign 16\n" LBP3_FONT_HIDE(#sym) LBP3_FONT_HIDE(#sym "_end")               \
        ".global " #sym "\n" #sym ":\n.incbin \"" LBP3_FONT_DIR "/" file "\"\n"                         \
        ".global " #sym "_end\n" #sym "_end:\n" LBP3_FONT_END);                                         \
    extern "C" const unsigned char sym[];                                                              \
    extern "C" const unsigned char sym##_end[];
LBP3_EMBED_FONT(lbp3_font_regular, "Inter-Regular.ttf")
LBP3_EMBED_FONT(lbp3_font_semibold, "Inter-SemiBold.ttf")
LBP3_EMBED_FONT(lbp3_font_icons, "tabler-icons.ttf")
// The craft look: Fredoka (semibold and bold, static instances of the variable font) and Patrick
// Hand, both SIL OFL 1.1 (third_party/fonts/LICENSE-Fredoka.txt, LICENSE-PatrickHand.txt).
LBP3_EMBED_FONT(lbp3_font_display, "Fredoka-SemiBold.ttf")
LBP3_EMBED_FONT(lbp3_font_display_bold, "Fredoka-Bold.ttf")
LBP3_EMBED_FONT(lbp3_font_hand, "PatrickHand-Regular.ttf")
#undef LBP3_EMBED_FONT

namespace Lbp3Ui {

namespace {
ImFont* font_regular = nullptr;
ImFont* font_semibold = nullptr;
ImFont* font_display = nullptr;
ImFont* font_display_bold = nullptr;
ImFont* font_hand = nullptr;
ImFont* font_keyboard_text = nullptr;
} // namespace

// Dark, flat and rounded, with one accent colour: not ImGui's default debug look.
void ApplyTheme(ImGuiStyle& style) {
    style.WindowRounding = 12.0f;
    style.ChildRounding = 10.0f;
    style.FrameRounding = 7.0f;
    style.PopupRounding = 8.0f;
    style.GrabRounding = 7.0f;
    style.ScrollbarRounding = 8.0f;
    style.TabRounding = 7.0f;
    style.WindowBorderSize = 1.0f;
    style.ChildBorderSize = 0.0f;
    style.FrameBorderSize = 0.0f;
    style.PopupBorderSize = 1.0f;
    style.WindowPadding = ImVec2(0.0f, 0.0f);
    style.FramePadding = ImVec2(12.0f, 7.0f);
    style.ItemSpacing = ImVec2(12.0f, 9.0f);
    style.ItemInnerSpacing = ImVec2(8.0f, 6.0f);
    style.CellPadding = ImVec2(6.0f, 9.0f);
    style.ScrollbarSize = 10.0f;
    style.GrabMinSize = 14.0f;
    style.SeparatorTextBorderSize = 1.0f;
    ImVec4* c = style.Colors;
    c[ImGuiCol_Text] = ColorText;
    c[ImGuiCol_TextDisabled] = ColorTextDim;
    c[ImGuiCol_WindowBg] = Rgb(22, 23, 27, 0.97f);
    c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_PopupBg] = Rgb(31, 33, 38, 0.99f);
    c[ImGuiCol_Border] = Rgb(48, 51, 59);
    c[ImGuiCol_FrameBg] = Rgb(38, 41, 48);
    c[ImGuiCol_FrameBgHovered] = Rgb(47, 51, 60);
    c[ImGuiCol_FrameBgActive] = Rgb(54, 59, 69);
    c[ImGuiCol_Button] = Rgb(42, 46, 54);
    c[ImGuiCol_ButtonHovered] = Rgb(53, 58, 69);
    c[ImGuiCol_ButtonActive] = Rgb(62, 68, 81);
    c[ImGuiCol_Header] = Rgb(42, 46, 54);
    c[ImGuiCol_HeaderHovered] = Rgb(50, 55, 65);
    c[ImGuiCol_HeaderActive] = ColorAccentSoft;
    c[ImGuiCol_CheckMark] = ColorAccent;
    c[ImGuiCol_SliderGrab] = ColorAccent;
    c[ImGuiCol_SliderGrabActive] = Rgb(255, 184, 110);
    c[ImGuiCol_Separator] = Rgb(44, 47, 55);
    c[ImGuiCol_SeparatorHovered] = Rgb(70, 75, 88);
    c[ImGuiCol_SeparatorActive] = ColorAccent;
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = Rgb(52, 56, 65);
    c[ImGuiCol_ScrollbarGrabHovered] = Rgb(66, 71, 82);
    c[ImGuiCol_ScrollbarGrabActive] = Rgb(80, 86, 99);
    c[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TableBorderLight] = Rgb(40, 43, 50);
    c[ImGuiCol_TableBorderStrong] = Rgb(40, 43, 50);
    c[ImGuiCol_NavCursor] = ColorAccent;
    c[ImGuiCol_TextSelectedBg] = Rgb(240, 160, 75, 0.35f);
    c[ImGuiCol_ResizeGrip] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ResizeGripHovered] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ResizeGripActive] = ImVec4(0, 0, 0, 0);
}

void LoadFonts(ImGuiIO& io, const unsigned char* fallback, int fallback_size) {
    // Inter for the text (regular; semibold for headings), each with Tabler's icons merged in.
    // ImGui 1.92 renders glyphs at any size on demand, so one font covers every text size.
    auto add_font = [&](const unsigned char* data, const unsigned char* end, bool icons = true) {
        ImFontConfig text_config;
        text_config.FontDataOwnedByAtlas = false;
        ImFont* font = io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(data), int(end - data),
                                                      BodySize, &text_config);
        if (!icons) return font;
        ImFontConfig icon_config;
        icon_config.FontDataOwnedByAtlas = false;
        icon_config.MergeMode = true;
        icon_config.GlyphOffset.y = 2.0f; // Tabler's icons sit a little high next to Inter
        io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(lbp3_font_icons),
                                       int(lbp3_font_icons_end - lbp3_font_icons), BodySize, &icon_config);
        return font;
    };
    font_regular = add_font(lbp3_font_regular, lbp3_font_regular_end);
    font_semibold = add_font(lbp3_font_semibold, lbp3_font_semibold_end);
    font_display = add_font(lbp3_font_display, lbp3_font_display_end);
    font_display_bold = add_font(lbp3_font_display_bold, lbp3_font_display_bold_end);
    font_hand = add_font(lbp3_font_hand, lbp3_font_hand_end, false);
    // The on-screen keyboard's text holds whatever is typed: what Inter lacks comes from the fallback (DejaVu Sans).
    font_keyboard_text = add_font(lbp3_font_regular, lbp3_font_regular_end, false);
    if (fallback && fallback_size > 0) {
        ImFontConfig merge;
        merge.FontDataOwnedByAtlas = false;
        merge.MergeMode = true;
        io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(fallback), fallback_size, BodySize, &merge);
    }
}

ImFont* Regular() {
    return font_regular;
}

ImFont* Semibold() {
    return font_semibold;
}
ImFont* KeyboardText() {
    return font_keyboard_text;
}

ImFont* Display() {
    return font_display;
}

ImFont* DisplayBold() {
    return font_display_bold;
}

ImFont* Hand() {
    return font_hand;
}

// Ink on paper, cardboard buttons with white sticker edges, orange for what is on.
void ApplyCraftTheme(ImGuiStyle& style) {
    ApplyTheme(style);
    style.FrameRounding = 10.0f;
    style.PopupRounding = 10.0f;
    style.GrabRounding = 10.0f;
    style.WindowBorderSize = 0.0f;
    style.FrameBorderSize = 2.0f;
    style.PopupBorderSize = 3.0f;
    style.FramePadding = ImVec2(14.0f, 8.0f);
    style.ItemSpacing = ImVec2(12.0f, 10.0f);
    ImVec4* c = style.Colors;
    c[ImGuiCol_Text] = Rgb(43, 29, 16);
    c[ImGuiCol_TextDisabled] = Rgb(112, 92, 66);
    c[ImGuiCol_WindowBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_PopupBg] = Rgb(251, 246, 234);
    c[ImGuiCol_Border] = Rgb(255, 255, 255);
    c[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_FrameBg] = Rgb(238, 226, 200);
    c[ImGuiCol_FrameBgHovered] = Rgb(232, 216, 184);
    c[ImGuiCol_FrameBgActive] = Rgb(224, 204, 168);
    c[ImGuiCol_Button] = Rgb(217, 183, 126);
    c[ImGuiCol_ButtonHovered] = Rgb(230, 199, 146);
    c[ImGuiCol_ButtonActive] = Rgb(196, 158, 102);
    c[ImGuiCol_Header] = Rgb(238, 220, 186);
    c[ImGuiCol_HeaderHovered] = Rgb(243, 214, 166);
    c[ImGuiCol_HeaderActive] = Rgb(243, 190, 120);
    c[ImGuiCol_CheckMark] = Rgb(200, 111, 14);
    c[ImGuiCol_SliderGrab] = Rgb(243, 154, 43);
    c[ImGuiCol_SliderGrabActive] = Rgb(200, 111, 14);
    c[ImGuiCol_Separator] = Rgb(220, 204, 172);
    c[ImGuiCol_ScrollbarGrab] = Rgb(206, 182, 140);
    c[ImGuiCol_ScrollbarGrabHovered] = Rgb(190, 162, 116);
    c[ImGuiCol_ScrollbarGrabActive] = Rgb(170, 140, 94);
    c[ImGuiCol_NavCursor] = Rgb(243, 154, 43);
    c[ImGuiCol_TextSelectedBg] = Rgb(243, 154, 43, 0.35f);
    c[ImGuiCol_ModalWindowDimBg] = Rgb(10, 20, 50, 0.45f);
}

// ---- the craft look ----
namespace Craft {

namespace {

// The outline of a rounded rectangle (centre, half size), turned by `angle`, into `out`.
void Outline(ImVector<ImVec2>& out, ImVec2 center, ImVec2 half, float rounding, float angle) {
    out.resize(0);
    rounding = ImMin(rounding, ImMin(half.x, half.y));
    const float c = ImCos(angle), s = ImSin(angle);
    const int steps = 6; // per corner
    const ImVec2 corners[4] = {{half.x - rounding, -half.y + rounding},
                               {half.x - rounding, half.y - rounding},
                               {-half.x + rounding, half.y - rounding},
                               {-half.x + rounding, -half.y + rounding}};
    for (int i = 0; i < 4; ++i) {
        const float start = -IM_PI * 0.5f + i * IM_PI * 0.5f;
        for (int j = 0; j <= steps; ++j) {
            const float a = start + (IM_PI * 0.5f) * j / steps;
            const ImVec2 p(corners[i].x + ImCos(a) * rounding, corners[i].y + ImSin(a) * rounding);
            out.push_back(ImVec2(center.x + p.x * c - p.y * s, center.y + p.x * s + p.y * c));
        }
    }
}

thread_local ImVector<ImVec2> scratch;

ImU32 WithAlpha(ImU32 color, float alpha) {
    const unsigned a = unsigned(((color >> IM_COL32_A_SHIFT) & 0xFF) * ImClamp(alpha, 0.0f, 1.0f));
    return (color & ~IM_COL32_A_MASK) | (a << IM_COL32_A_SHIFT);
}

// Turns the vertices from `first` on around `center`.
void TurnVertices(ImDrawList* draw, int first, ImVec2 center, float angle) {
    const float c = ImCos(angle), s = ImSin(angle);
    for (int i = first; i < draw->VtxBuffer.Size; ++i) {
        ImVec2& p = draw->VtxBuffer[i].pos;
        const ImVec2 d(p.x - center.x, p.y - center.y);
        p = ImVec2(center.x + d.x * c - d.y * s, center.y + d.x * s + d.y * c);
    }
}

} // namespace

void Sticker(ImDrawList* draw, ImVec2 center, ImVec2 size, float angle, float rounding, ImU32 fill, ImU32 edge,
             float edge_width, ImVec2 shadow, ImU32 shadow_color) {
    const ImVec2 half(size.x * 0.5f, size.y * 0.5f);
    const ImVec2 outer(half.x + edge_width, half.y + edge_width);
    if (shadow_color) {
        Outline(scratch, ImVec2(center.x + shadow.x, center.y + shadow.y), outer, rounding + edge_width, angle);
        draw->AddConvexPolyFilled(scratch.Data, scratch.Size, shadow_color);
    }
    if (edge && edge_width > 0.0f) {
        Outline(scratch, center, outer, rounding + edge_width, angle);
        draw->AddConvexPolyFilled(scratch.Data, scratch.Size, edge);
    }
    Outline(scratch, center, half, rounding, angle);
    draw->AddConvexPolyFilled(scratch.Data, scratch.Size, fill);
}

void StickerGradient(ImDrawList* draw, ImVec2 center, ImVec2 size, float angle, float rounding, ImU32 top,
                     ImU32 bottom, ImU32 edge, float edge_width, ImVec2 shadow, ImU32 shadow_color) {
    Sticker(draw, center, size, angle, rounding, 0, edge, edge_width, shadow, shadow_color); // edge and shadow
    const int first = draw->VtxBuffer.Size;
    Outline(scratch, center, ImVec2(size.x * 0.5f, size.y * 0.5f), rounding, angle);
    draw->AddConvexPolyFilled(scratch.Data, scratch.Size, top);
    // The gradient runs along the sticker's own "down" (turned with it).
    const ImVec2 down(-ImSin(angle) * size.y * 0.5f, ImCos(angle) * size.y * 0.5f);
    ImGui::ShadeVertsLinearColorGradientKeepAlpha(draw, first, draw->VtxBuffer.Size,
                                                  ImVec2(center.x - down.x, center.y - down.y),
                                                  ImVec2(center.x + down.x, center.y + down.y), top, bottom);
}

void Stitch(ImDrawList* draw, ImVec2 center, ImVec2 size, float angle, float rounding, float inset, ImU32 color,
            float thickness, float dash, float gap) {
    Outline(scratch, center, ImVec2(size.x * 0.5f - inset, size.y * 0.5f - inset), ImMax(rounding - inset, 2.0f),
            angle);
    scratch.push_back(scratch[0]);
    float pos = 0.0f; // along one dash + gap period
    const float period = dash + gap;
    for (int i = 0; i + 1 < scratch.Size; ++i) {
        ImVec2 a = scratch[i];
        const ImVec2 b = scratch[i + 1];
        float length = ImSqrt((b.x - a.x) * (b.x - a.x) + (b.y - a.y) * (b.y - a.y));
        const ImVec2 dir = length > 0.0f ? ImVec2((b.x - a.x) / length, (b.y - a.y) / length) : ImVec2(0, 0);
        while (length > 0.0f) {
            const bool on = pos < dash;
            const float step = ImMin(length, on ? dash - pos : period - pos);
            const ImVec2 next(a.x + dir.x * step, a.y + dir.y * step);
            if (on) draw->AddLine(a, next, color, thickness);
            a = next;
            length -= step;
            pos += step;
            if (pos >= period) pos -= period;
        }
    }
}

void DashedLine(ImDrawList* draw, ImVec2 a, ImVec2 b, ImU32 color, float thickness, float dash, float gap) {
    const float length = ImSqrt((b.x - a.x) * (b.x - a.x) + (b.y - a.y) * (b.y - a.y));
    if (length <= 0.0f) return;
    const ImVec2 dir((b.x - a.x) / length, (b.y - a.y) / length);
    for (float t = 0.0f; t < length; t += dash + gap) {
        const float end = ImMin(t + dash, length);
        draw->AddLine(ImVec2(a.x + dir.x * t, a.y + dir.y * t), ImVec2(a.x + dir.x * end, a.y + dir.y * end), color,
                      thickness);
    }
}

void Speckle(ImDrawList* draw, ImVec2 center, ImVec2 size, float angle, float spacing, unsigned seed) {
    const float c = ImCos(angle), s = ImSin(angle);
    const int count = int((size.x * size.y) / (spacing * spacing));
    unsigned state = seed * 2654435761u + 1u;
    auto next = [&] {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return (state & 0xFFFFFF) / float(0xFFFFFF);
    };
    const float dot = ImMax(1.0f, spacing * 0.09f);
    for (int i = 0; i < count; ++i) {
        const ImVec2 p((next() - 0.5f) * (size.x - spacing), (next() - 0.5f) * (size.y - spacing));
        const bool dark = next() < 0.6f;
        draw->AddCircleFilled(ImVec2(center.x + p.x * c - p.y * s, center.y + p.x * s + p.y * c),
                              dot * (0.7f + next() * 0.6f),
                              dark ? IM_COL32(90, 60, 20, 46) : IM_COL32(255, 255, 255, 40), 6);
    }
}

ImVec2 TextSize(ImFont* font, float size, const char* text) {
    return font->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
}

void TextTurned(ImDrawList* draw, ImFont* font, float size, ImVec2 center, ImU32 color, const char* text, float angle,
                ImU32 shadow_color, ImVec2 shadow) {
    const ImVec2 extent = TextSize(font, size, text);
    const ImVec2 corner(ImFloor(center.x - extent.x * 0.5f), ImFloor(center.y - extent.y * 0.5f));
    const int first = draw->VtxBuffer.Size;
    if (shadow_color) draw->AddText(font, size, ImVec2(corner.x + shadow.x, corner.y + shadow.y), shadow_color, text);
    draw->AddText(font, size, corner, color, text);
    if (angle != 0.0f) TurnVertices(draw, first, center, angle);
}

void BlueprintGrid(ImDrawList* draw, ImVec2 a, ImVec2 b, float cell, ImU32 fill, float rounding) {
    draw->AddRectFilled(a, b, fill, rounding);
    draw->PushClipRect(ImVec2(a.x + rounding * 0.3f, a.y + rounding * 0.3f),
                       ImVec2(b.x - rounding * 0.3f, b.y - rounding * 0.3f), true);
    int n = 0;
    for (float x = a.x + cell; x < b.x; x += cell, ++n) {
        draw->AddLine(ImVec2(x, a.y), ImVec2(x, b.y), n % 5 == 4 ? IM_COL32(255, 255, 255, 34) : IM_COL32(255, 255, 255, 16),
                      n % 5 == 4 ? 1.5f : 1.0f);
    }
    n = 0;
    for (float y = a.y + cell; y < b.y; y += cell, ++n) {
        draw->AddLine(ImVec2(a.x, y), ImVec2(b.x, y), n % 5 == 4 ? IM_COL32(255, 255, 255, 34) : IM_COL32(255, 255, 255, 16),
                      n % 5 == 4 ? 1.5f : 1.0f);
    }
    draw->PopClipRect();
}

void Bubble(ImDrawList* draw, ImVec2 center, float radius, float alpha) {
    draw->AddCircleFilled(center, radius, WithAlpha(IM_COL32(150, 210, 255, 70), alpha), 32);
    draw->AddCircle(center, radius, WithAlpha(IM_COL32(255, 255, 255, 170), alpha), 32, ImMax(1.0f, radius * 0.09f));
    draw->AddCircleFilled(ImVec2(center.x - radius * 0.36f, center.y - radius * 0.38f), radius * 0.2f,
                          WithAlpha(IM_COL32(255, 255, 255, 230), alpha), 12);
    draw->PathArcTo(center, radius * 0.72f, IM_PI * 0.15f, IM_PI * 0.55f, 10);
    draw->PathStroke(WithAlpha(IM_COL32(255, 255, 255, 120), alpha), 0, ImMax(1.0f, radius * 0.07f));
}

float Bubbles::Random(float lo, float hi) {
    rng = rng * 1664525u + 1013904223u;
    return lo + (hi - lo) * ((rng >> 8) & 0xFFFF) / 65535.0f;
}

void Bubbles::Update(float dt, ImVec2 a, ImVec2 b, float scale) {
    dt = ImMin(dt, 0.1f);
    spawn -= dt;
    if (spawn <= 0.0f && count < IM_ARRAYSIZE(items)) {
        One& o = items[count++];
        o.radius = Random(7.0f, 22.0f) * scale;
        o.x = Random(a.x + o.radius, b.x - o.radius);
        o.y = b.y + o.radius;
        o.speed = Random(16.0f, 38.0f) * scale;
        o.phase = Random(0.0f, 6.28f);
        o.alpha = 0.0f;
        spawn = Random(0.5f, 1.3f);
    }
    for (int i = 0; i < count;) {
        One& o = items[i];
        o.y -= o.speed * dt;
        o.phase += dt * 1.3f;
        o.x += ImSin(o.phase) * 9.0f * scale * dt;
        // In over the first part of the climb, out near the top.
        const float t = (b.y - o.y) / ImMax(1.0f, b.y - a.y);
        o.alpha = ImClamp(ImMin(t * 6.0f, (1.0f - t) * 4.0f), 0.0f, 1.0f);
        if (o.y < a.y - o.radius) {
            items[i] = items[--count];
        } else {
            ++i;
        }
    }
}

void Bubbles::Draw(ImDrawList* draw) const {
    for (int i = 0; i < count; ++i) Bubble(draw, ImVec2(items[i].x, items[i].y), items[i].radius, items[i].alpha);
}

} // namespace Craft

} // namespace Lbp3Ui
