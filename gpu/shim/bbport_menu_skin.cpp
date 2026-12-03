// SPDX-License-Identifier: GPL-2.0-or-later
// lbppc (M-R13): see bbport_menu_skin.h.
#include "bbport_menu_skin.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

#include "imgui_internal.h" // GImGui->NavCursorVisible (a focused switch or stepper shows its focus)
#include "lbp3_ui_style.h"

namespace MenuSkin {

namespace C = Lbp3Ui::Craft;

Layout LayoutFor(float width, float height) {
    Layout out{};
    out.scale = std::max(height / 1080.0f, 0.75f);
    const float k = out.scale;
    out.sheet = ImVec2(std::min(1240.0f * k, width * 0.95f), std::min(840.0f * k, height * 0.92f));
    out.body_px = std::max(Lbp3Ui::BodySize * k, MinTextPx);
    out.small_px = std::max(Lbp3Ui::SmallSize * k, MinTextPx);
    out.heading_px = std::max((Lbp3Ui::HeadingSize + 4.0f) * k, MinTextPx);
    out.icons_only = width / k < 1100.0f;
    out.sidebar_w = (out.icons_only ? 76.0f : 280.0f) * k;
    const float line = out.body_px * 1.3f;
    out.strip_h = line * 3.0f + out.small_px * 1.4f + 16.0f * k;
    // The page column: the sheet less its padding (16 each side), the sidebar and the page's padding (26 each side);
    // the strip pads its text by 14 each side.
    out.strip_text_w = out.sheet.x - 32.0f * k - out.sidebar_w - 52.0f * k - 28.0f * k;
    return out;
}

ImU32 StateColour(MenuRows::State state) {
    switch (state) {
    case MenuRows::State::Live: return Good;
    case MenuRows::State::AfterRestart: return Amber;
    case MenuRows::State::Greyed: return Greyed;
    default: return Muted;
    }
}

void PaintFelt(ImDrawList* draw, ImVec2 p0, ImVec2 p1, float k) {
    const float rounding = 22.0f * k;
    draw->AddRectFilled(p0, p1, Night, rounding);
    const ImVec2 size(p1.x - p0.x, p1.y - p0.y), mid(p0.x + size.x * 0.5f, p0.y + size.y * 0.5f);
    // The felt: a fine speckle, from a fixed seed so it is the same every frame (no flicker, no texture).
    draw->PushClipRect(p0, p1, true);
    C::Speckle(draw, mid, ImVec2(size.x - 8.0f * k, size.y - 8.0f * k), 0.0f, 22.0f * k, 0x1b9c);
    draw->PopClipRect();
    // A lime edge and the stitching set in from it.
    draw->AddRect(ImVec2(p0.x + 2.0f * k, p0.y + 2.0f * k), ImVec2(p1.x - 2.0f * k, p1.y - 2.0f * k),
                  IM_COL32(160, 210, 70, 90), rounding, 0, 2.0f * k);
    C::Stitch(draw, mid, size, 0.0f, rounding, 11.0f * k, Lime, 2.0f * k, 8.0f * k, 6.0f * k);
}

void PaintBlueprint(ImDrawList* draw, ImVec2 p0, ImVec2 p1, float k) {
    const ImVec2 size(p1.x - p0.x, p1.y - p0.y), mid(p0.x + size.x * 0.5f, p0.y + size.y * 0.5f);
    draw->PushClipRect(p0, p1, false);
    C::BlueprintGrid(draw, p0, p1, 24.0f * k, 0, 22.0f * k);
    draw->AddRect(ImVec2(p0.x + 3.0f * k, p0.y + 3.0f * k), ImVec2(p1.x - 3.0f * k, p1.y - 3.0f * k), C::White,
                  20.0f * k, 0, 6.0f * k);
    C::Stitch(draw, mid, size, 0.0f, 22.0f * k, 11.0f * k, IM_COL32(255, 255, 255, 120), 2.0f * k, 8.0f * k, 6.0f * k);
    draw->PopClipRect();
}

const Skin& Blueprint() {
    static const Skin skin{&PaintBlueprint,
                           "LittleBigPlanet 3",
                           "LBPPC settings",
                           Lbp3Ui::Rgb(8, 34, 96, 0.55f),
                           C::White,
                           C::DenimDark,
                           IM_COL32(207, 224, 255, 255),
                           C::Card,
                           C::Ink,
                           IM_COL32(219, 231, 255, 255),
                           C::White,
                           C::White,
                           C::DenimDark,
                           C::Paper,
                           C::DenimDark,
                           IM_COL32(219, 231, 255, 255),
                           false,
                           false};
    return skin;
}

const Skin& Stitched() {
    static const Skin skin{&PaintFelt,
                           "LBPPC",
                           "Settings",
                           ImVec4(14 / 255.0f, 18 / 255.0f, 30 / 255.0f, 210 / 255.0f),
                           Cream,
                           IM_COL32(0, 0, 0, 120),
                           Lime,
                           Card,
                           Ink,
                           Muted,
                           Cream,
                           Cream,
                           IM_COL32(0, 0, 0, 120),
                           IM_COL32(251, 246, 234, 255),
                           Ink,
                           Muted,
                           true,
                           true};
    return skin;
}

bool Switch(const char* id, bool* value, float k, bool stitched) {
    const float height = ImGui::GetFrameHeight() * 0.82f, width = height * 1.8f;
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float lift = (ImGui::GetFrameHeight() - height) * 0.5f;
    // M-R17: EnableNav: an InvisibleButton is left out of controller and keyboard navigation unless asked (ImGui), which
    // is why the switch rows (the whole Counter page) could not be reached with a controller or the arrow keys.
    const bool pressed =
        ImGui::InvisibleButton(id, ImVec2(width, ImGui::GetFrameHeight()), ImGuiButtonFlags_EnableNav);
    if (pressed) {
        *value = !*value;
    }
    const bool hot = ImGui::IsItemHovered() || ImGui::IsItemFocused();
    const bool disabled = (ImGui::GetItemFlags() & ImGuiItemFlags_Disabled) != 0;
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImVec2 a(pos.x, pos.y + lift), b(pos.x + width, pos.y + lift + height);
    ImVec4 track = ImGui::ColorConvertU32ToFloat4(*value ? (stitched ? Orange : C::Orange)
                                                         : (stitched ? Groove : IM_COL32(12, 40, 104, 255)));
    if (hot) {
        track = ImVec4(std::min(track.x * 1.1f + 0.03f, 1.0f), std::min(track.y * 1.1f + 0.03f, 1.0f),
                       std::min(track.z * 1.1f + 0.03f, 1.0f), 1.0f);
    }
    const float alpha = disabled ? 0.45f : 1.0f;
    track.w *= alpha;
    draw->AddRectFilled(a, b, ImGui::GetColorU32(track), height * 0.5f);
    const ImU32 edge = stitched ? (hot ? Orange : IM_COL32(160, 210, 70, int(150 * alpha)))
                                : ImGui::GetColorU32(ImVec4(1, 1, 1, 0.35f * alpha));
    draw->AddRect(a, b, edge, height * 0.5f, 0, (hot && stitched ? 2.5f : 1.5f) * k);
    const float knob = height * 0.5f - 3.0f * k;
    const float knob_x = *value ? b.x - height * 0.5f : a.x + height * 0.5f;
    draw->AddCircleFilled(ImVec2(knob_x, a.y + height * 0.5f + 2.0f * k), knob,
                          ImGui::GetColorU32(ImVec4(0, 0, 0, 0.3f * alpha)));
    draw->AddCircleFilled(ImVec2(knob_x, a.y + height * 0.5f), knob,
                          ImGui::GetColorU32(stitched ? ImGui::ColorConvertU32ToFloat4(Cream) : ImVec4(1, 1, 1, alpha)));
    return pressed;
}

bool Stepper(const char* id, int* index, const char* const* labels, int count, float width, float k) {
    ImGui::PushID(id);
    const float h = ImGui::GetFrameHeight();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    // One navigable item the size of the whole stepper: left / right on it step, a click on an arrow steps.
    // M-R17: EnableNav (see Switch); while it has the focus, left / right belong to it, not to the navigation (which
    // would otherwise move the focus to whatever lies left or right of it).
    ImGui::InvisibleButton("##stepper", ImVec2(width, h), ImGuiButtonFlags_EnableNav);
    const bool hot = ImGui::IsItemHovered() || ImGui::IsItemFocused();
    const bool focused = ImGui::IsItemFocused();
    const bool disabled = (ImGui::GetItemFlags() & ImGuiItemFlags_Disabled) != 0;
    int step = 0;
    if (focused && !disabled) {
        const ImGuiID item = ImGui::GetItemID();
        for (ImGuiKey key : {ImGuiKey_LeftArrow, ImGuiKey_RightArrow, ImGuiKey_GamepadDpadLeft,
                             ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickLeft, ImGuiKey_GamepadLStickRight}) {
            ImGui::SetKeyOwner(key, item);
        }
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft)) {
            step = -1;
        } else if (ImGui::IsKeyPressed(ImGuiKey_RightArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight)) {
            step = 1;
        }
    }
    if (ImGui::IsItemClicked() && !disabled) {
        const float x = ImGui::GetIO().MousePos.x - pos.x;
        step = x < h * 1.2f ? -1 : x > width - h * 1.2f ? 1 : 0;
    }
    const int before = std::clamp(*index, 0, std::max(count - 1, 0));
    const int after = MenuRows::StepIndex(before, count, step);
    *index = after;
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const float alpha = disabled ? 0.45f : 1.0f;
    const ImVec2 b(pos.x + width, pos.y + h);
    draw->AddRectFilled(pos, b, IM_COL32(36, 42, 62, int(255 * alpha)), h * 0.5f);
    draw->AddRect(pos, b, hot ? Orange : IM_COL32(160, 210, 70, int(140 * alpha)), h * 0.5f, 0, (hot ? 2.5f : 1.5f) * k);
    ImFont* font = ImGui::GetFont();
    const float size = ImGui::GetFontSize();
    const ImU32 text = ImGui::GetColorU32(ImVec4(1.0f, 0.99f, 0.96f, alpha));
    const ImU32 arrow_on = hot ? Orange : Cream, arrow_off = IM_COL32(118, 126, 148, int(160 * alpha));
    const char* label = count > 0 ? labels[after] : "";
    const ImVec2 label_size = font->CalcTextSizeA(size, FLT_MAX, 0.0f, label);
    draw->AddText(font, size, ImVec2(pos.x + (width - label_size.x) * 0.5f, pos.y + (h - label_size.y) * 0.5f), text,
                  label);
    // Arrows as triangles (no glyph needed): dim at the ends.
    const float ay = pos.y + h * 0.5f, aw = h * 0.18f;
    const float lx = pos.x + h * 0.55f, rx = b.x - h * 0.55f;
    draw->AddTriangleFilled(ImVec2(lx - aw, ay), ImVec2(lx + aw, ay - aw * 1.3f), ImVec2(lx + aw, ay + aw * 1.3f),
                            after > 0 ? arrow_on : arrow_off);
    draw->AddTriangleFilled(ImVec2(rx + aw, ay), ImVec2(rx - aw, ay - aw * 1.3f), ImVec2(rx - aw, ay + aw * 1.3f),
                            after < count - 1 ? arrow_on : arrow_off);
    ImGui::PopID();
    return after != before;
}

void SectionSticker(ImDrawList* draw, ImVec2 pos, const char* title, float k, ImVec2* size_out) {
    const float font_size = std::max((Lbp3Ui::SmallSize + 2.0f) * k, MinTextPx);
    const ImVec2 text = C::TextSize(Lbp3Ui::Display(), font_size, title);
    const ImVec2 size(text.x + 26.0f * k, text.y + 10.0f * k);
    const ImVec2 center(pos.x + size.x * 0.5f + 4.0f * k, pos.y + size.y * 0.5f);
    constexpr float tilt = -1.5f * 3.14159265f / 180.0f;
    C::Sticker(draw, center, size, tilt, 8.0f * k, C::Paper, C::White, 2.5f * k, ImVec2(3.0f * k, 4.0f * k),
               IM_COL32(0, 0, 0, 70));
    C::TextTurned(draw, Lbp3Ui::Display(), font_size, center, Ink, title, tilt);
    if (size_out) {
        *size_out = size;
    }
}

float PromptPill(ImDrawList* draw, ImVec2 pos, float height, float k, const char* text, const Skin& skin) {
    const float font_size = std::max(Lbp3Ui::SmallSize * k, MinTextPx);
    const ImVec2 size = C::TextSize(Lbp3Ui::Display(), font_size, text);
    const float w = std::max(size.x + 18.0f * k, height);
    const ImVec2 center(pos.x + w * 0.5f, pos.y + height * 0.5f);
    C::Sticker(draw, center, ImVec2(w, height), 0.0f, height * 0.5f, skin.prompt_fill, C::White, 2.0f * k,
               ImVec2(2.0f * k, 3.0f * k), IM_COL32(0, 0, 0, 70));
    C::TextTurned(draw, Lbp3Ui::Display(), font_size, center, skin.prompt_text, text, 0.0f);
    return w;
}

void Strip(ImDrawList* draw, ImVec2 p0, ImVec2 p1, float k, const char* description, const MenuRows::Status& status) {
    draw->AddRectFilled(p0, p1, NightLight, 12.0f * k);
    draw->AddRect(p0, p1, IM_COL32(160, 210, 70, 70), 12.0f * k, 0, 1.5f * k);
    const float pad = 14.0f * k;
    ImFont* body = Lbp3Ui::Regular() ? Lbp3Ui::Regular() : ImGui::GetFont();
    const float body_px = std::max(Lbp3Ui::BodySize * k, MinTextPx);
    const float small_px = std::max(Lbp3Ui::SmallSize * k, MinTextPx);
    const float wrap = p1.x - p0.x - pad * 2.0f;
    const ImVec2 text_at(p0.x + pad, p0.y + 8.0f * k);
    const ImVec4 clip(p0.x, p0.y, p1.x, p1.y);
    draw->AddText(body, body_px, text_at, Cream, description, nullptr, wrap, &clip);
    if (!status.text.empty()) { // the row's own words say the state ("Applies at once.", "After a restart: ...")
        draw->AddText(body, small_px, ImVec2(p0.x + pad, p1.y - 8.0f * k - small_px), StateColour(status.state),
                      status.text.c_str(), nullptr, wrap, &clip);
    }
}

} // namespace MenuSkin
