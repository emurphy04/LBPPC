// SPDX-License-Identifier: GPL-2.0-or-later
// lbppc (M-R17): see bbport_menu_sheet.h.
#include "bbport_menu_sheet.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "imgui_internal.h"
#include "lbp3_ui_style.h"

namespace MenuSheet {

namespace C = Lbp3Ui::Craft;

namespace {

Geometry last;
Tracker tracker = nullptr;
void* tracker_user = nullptr;
int clicked_page = -1;   // a tab or an end glyph clicked: the page on the next frame
bool row_hot = false;    // the row being drawn: its label or control is hovered or focused
bool was_busy = false;   // the last frame ended with a list (or a question) open or a control being changed
float row_right = 0.0f;  // the row's right edge (screen x), set by RowLabel

ImVec2 Min(const ImVec4& r) {
    return ImVec2(r.x, r.y);
}
ImVec2 Max(const ImVec4& r) {
    return ImVec2(r.z, r.w);
}
ImVec2 Size(const ImVec4& r) {
    return ImVec2(r.z - r.x, r.w - r.y);
}

ImFont* Display() {
    return Lbp3Ui::Display() ? Lbp3Ui::Display() : ImGui::GetFont();
}
ImFont* Regular() {
    return Lbp3Ui::Regular() ? Lbp3Ui::Regular() : ImGui::GetFont();
}

void Report(const char* kind, const std::string& text, const ImVec4& rect, const ImVec4& panel, bool cut = false,
            unsigned id = 0) {
    if (tracker) {
        tracker(Item{kind, text, rect, panel, cut, id}, tracker_user);
    }
}

const char* PageIcon(int page) {
    static constexpr const char* icons[MenuRows::PageCount] = {ICON_PERFORMANCE, ICON_DISPLAY, ICON_CONTROLS,
                                                               ICON_OVERLAY,     ICON_GAME,    ICON_RECORDING,
                                                               ICON_ABOUT};
    return icons[std::clamp(page, 0, MenuRows::PageCount - 1)];
}

// The page keys shown at the bar's ends, the prompts' buttons.
const char* LeftGlyph(const Frame& f) {
    return f.pad ? "L1" : "Q";
}
const char* RightGlyph(const Frame& f) {
    return f.pad ? "R1" : "E";
}

float TabPx(float k) {
    return std::max((Lbp3Ui::BodySize + 1.0f) * k, MenuSkin::MinTextPx);
}
float SmallPx(float k) {
    return std::max(Lbp3Ui::SmallSize * k, MenuSkin::MinTextPx);
}
float BodyPx(float k) {
    return std::max(Lbp3Ui::BodySize * k, MenuSkin::MinTextPx);
}
// A paper pill's width (MenuSkin::PromptPill draws it).
float PillWidth(const char* text, float height, float k) {
    return std::max(C::TextSize(Display(), SmallPx(k), text).x + 18.0f * k, height);
}

std::string TabLabel(int page, bool name) {
    return name ? std::string(PageIcon(page)) + "  " + MenuRows::PageName(page) : std::string(PageIcon(page));
}

// The footer's second line: the frame rate, then what waits for a restart and the online line (amber when something
// waits), on the same line when it fits, else wrapped below. Returns its height; `note_at` where the note starts.
std::string FooterNote(const Frame& f) {
    std::string text = f.note.empty() ? std::string() : f.note + ".";
    if (f.online) {
        text += (text.empty() ? "" : " ") + std::string("Online: the game keeps running while this menu is open.");
    }
    return text;
}
float FooterLine(const Frame& f, float width, float k, ImVec2* note_at, float* note_wrap) {
    const float px = SmallPx(k);
    const float line = Regular()->CalcTextSizeA(px, FLT_MAX, 0.0f, "Ag").y;
    const std::string note = FooterNote(f);
    const float fps_w = f.fps.empty() ? 0.0f : Regular()->CalcTextSizeA(px, FLT_MAX, 0.0f, f.fps.c_str()).x;
    if (note.empty()) {
        *note_at = ImVec2(0.0f, 0.0f);
        *note_wrap = 0.0f;
        return f.fps.empty() ? 0.0f : line;
    }
    const float gap = fps_w > 0.0f ? 16.0f * k : 0.0f;
    const float note_w = Regular()->CalcTextSizeA(px, FLT_MAX, 0.0f, note.c_str()).x;
    if (fps_w + gap + note_w <= width) {
        *note_at = ImVec2(fps_w + gap, 0.0f);
        *note_wrap = width - fps_w - gap;
        return line;
    }
    const float below = fps_w > 0.0f ? line : 0.0f;
    *note_at = ImVec2(0.0f, below);
    *note_wrap = width;
    return below + Regular()->CalcTextSizeA(px, FLT_MAX, width, note.c_str()).y;
}

} // namespace

float ScaleFor(float height) {
    return std::max(height / 1080.0f, 0.75f);
}

void ThemeStyle(ImGuiStyle& style) {
    Lbp3Ui::ApplyTheme(style);
    style.Colors[ImGuiCol_TabSelected] = Lbp3Ui::ColorAccentSoft;
    style.Colors[ImGuiCol_TabSelectedOverline] = Lbp3Ui::ColorAccent;
    style.WindowPadding = ImVec2(14.0f, 12.0f);
}

void ScaleStyle(ImGuiStyle& style, float k) {
    style.ScaleAllSizes(k);
    style.FontScaleMain = k;
}

Geometry Layout(float width, float height, float k, const MenuSkin::Skin& skin, const Frame& frame) {
    Geometry g;
    g.k = k;
    g.screen = ImVec2(width, height);
    const ImGuiStyle& style = ImGui::GetStyle();
    const float frame_h = Lbp3Ui::BodySize * k + style.FramePadding.y * 2.0f; // ImGui's frame at the menu's font
    const float pad = 24.0f * k; // clear of the stitching (11 in from the edge)
    // M-R17: as tall as the window allows (92 %; M-R13 stopped at 840 at 1080p scale), so fewer pages scroll.
    const ImVec2 sheet(std::min(1240.0f * k, width * 0.95f), height * 0.92f);
    const ImVec2 at(std::floor((width - sheet.x) * 0.5f), std::floor((height - sheet.y) * 0.5f));
    g.sheet = ImVec4(at.x, at.y, at.x + sheet.x, at.y + sheet.y);
    g.inner = ImVec4(g.sheet.x + pad, g.sheet.y + pad, g.sheet.z - pad, g.sheet.w - pad);

    // The tab bar: [L1] tabs [R1] [x].
    const float bar_h = frame_h + 12.0f * k;
    g.bar = ImVec4(g.inner.x, g.inner.y, g.inner.z, g.inner.y + bar_h);
    const float pill_h = frame_h * 0.86f, mid = g.bar.y + bar_h * 0.5f;
    g.close = ImVec4(g.bar.z - 6.0f * k - frame_h, mid - frame_h * 0.5f, g.bar.z - 6.0f * k, mid + frame_h * 0.5f);
    const float lw = PillWidth(LeftGlyph(frame), pill_h, k), rw = PillWidth(RightGlyph(frame), pill_h, k);
    g.left_glyph = ImVec4(g.bar.x + 8.0f * k, mid - pill_h * 0.5f, g.bar.x + 8.0f * k + lw, mid + pill_h * 0.5f);
    g.right_glyph = ImVec4(g.close.x - 12.0f * k - rw, mid - pill_h * 0.5f, g.close.x - 12.0f * k, mid + pill_h * 0.5f);
    const float tabs0 = g.left_glyph.z + 10.0f * k, tabs1 = g.right_glyph.x - 10.0f * k;
    const float avail = tabs1 - tabs0, gap = 4.0f * k, padx = 14.0f * k, px = TabPx(k);
    float need[3] = {};
    float widths[3][MenuRows::PageCount] = {};
    for (int mode = 0; mode < 3; ++mode) {
        for (int i = 0; i < MenuRows::PageCount; ++i) {
            const bool name = mode == 0 || (mode == 1 && i == frame.page);
            widths[mode][i] = C::TextSize(Display(), px, TabLabel(i, name).c_str()).x + padx * 2.0f;
            need[mode] += widths[mode][i] + (i ? gap : 0.0f);
        }
    }
    g.tab_mode = need[0] <= avail ? 0 : need[1] <= avail ? 1 : 2;
    const float extra = (avail - need[g.tab_mode]) / float(MenuRows::PageCount); // negative: they do not fit (a check fails)
    float x = tabs0;
    for (int i = 0; i < MenuRows::PageCount; ++i) {
        const float w = widths[g.tab_mode][i] + extra;
        g.tabs[i] = ImVec4(x, g.bar.y + 4.0f * k, x + w, g.bar.w - 4.0f * k);
        x += w + gap;
    }

    // The footer: a separator, the prompts and buttons, the line under them.
    ImVec2 note_at;
    float note_wrap = 0.0f;
    const float line_b = FooterLine(frame, g.inner.z - g.inner.x, k, &note_at, &note_wrap);
    const float footer_h = 9.0f * k + frame_h + (line_b > 0.0f ? 6.0f * k + line_b : 0.0f);
    g.footer = ImVec4(g.inner.x, g.inner.w - footer_h, g.inner.z, g.inner.w);
    // The description strip (look 4): three lines of description and the status line, as MenuSkin::Strip draws them.
    float strip_h = 0.0f;
    if (skin.strip) {
        const float three = Regular()->CalcTextSizeA(BodyPx(k), FLT_MAX, 0.0f, "Ag\nAg\nAg").y;
        const float status = Regular()->CalcTextSizeA(SmallPx(k), FLT_MAX, 0.0f, "Ag").y;
        strip_h = 8.0f * k + three + 6.0f * k + status + 8.0f * k;
    }
    g.strip = skin.strip ? ImVec4(g.inner.x, g.footer.y - 8.0f * k - strip_h, g.inner.z, g.footer.y - 8.0f * k)
                         : ImVec4(g.inner.x, g.footer.y, g.inner.z, g.footer.y);
    g.body = ImVec4(g.inner.x, g.bar.w + 8.0f * k, g.inner.z, (skin.strip ? g.strip.y : g.footer.y) - 8.0f * k);
    g.row_h = frame_h + style.ItemSpacing.y;
    const float body_w = g.body.z - g.body.x - 2.0f * 12.0f * k - style.ScrollbarSize;
    g.control_w = std::min(300.0f * k, body_w * 0.45f);
    return g;
}

const Geometry& Last() {
    return last;
}

void SetTracker(Tracker t, void* user) {
    tracker = t;
    tracker_user = user;
}

bool Begin(const MenuSkin::Skin& skin, float k, Frame& frame, Actions& out) {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    // The page: L1 / R1 or Q / E, or a tab clicked last frame.
    int page = frame.page;
    if (frame.key_input) {
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false) || ImGui::IsKeyPressed(ImGuiKey_E, false)) {
            page = (page + 1) % MenuRows::PageCount;
        } else if (ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false) || ImGui::IsKeyPressed(ImGuiKey_Q, false)) {
            page = (page + MenuRows::PageCount - 1) % MenuRows::PageCount;
        }
        // Circle closes the menu, as on a console; with a list open it closes the list.
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) &&
            !was_busy && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId) && !ImGui::IsAnyItemActive()) {
            // (was_busy: by now ImGui's NewFrame has closed the list with this same press.)
            out.close = true;
        }
    }
    if (clicked_page >= 0) {
        page = clicked_page;
        clicked_page = -1;
    }
    if (page != frame.page) {
        frame.page = page;
        out.page_changed = true;
    }

    Geometry g = Layout(viewport->WorkSize.x, viewport->WorkSize.y, k, skin, frame);
    const ImVec2 off = viewport->WorkPos;
    for (ImVec4* r : {&g.sheet, &g.inner, &g.bar, &g.left_glyph, &g.right_glyph, &g.close, &g.body, &g.strip,
                      &g.footer}) {
        *r = ImVec4(r->x + off.x, r->y + off.y, r->z + off.x, r->w + off.y);
    }
    for (ImVec4& r : g.tabs) {
        r = ImVec4(r.x + off.x, r.y + off.y, r.z + off.x, r.w + off.y);
    }
    last = g;

    ImGui::SetNextWindowPos(Min(g.sheet), ImGuiCond_Always);
    ImGui::SetNextWindowSize(Size(g.sheet), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 22.0f * k);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    const bool shown = ImGui::Begin("###settings", nullptr,
                                    ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
                                        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                                        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoResize |
                                        ImGuiWindowFlags_NoMove);
    ImGui::PopStyleVar(3);
    if (!shown) {
        ImGui::End();
        return false;
    }
    ImDrawList* draw = ImGui::GetWindowDrawList();
    skin.paint(draw, Min(g.sheet), Max(g.sheet), k);
    const ImVec4 screen(off.x, off.y, off.x + g.screen.x, off.y + g.screen.y);
    Report("sheet", "", g.sheet, screen);

    // The tab bar.
    draw->AddRectFilled(Min(g.bar), Max(g.bar), ImGui::GetColorU32(skin.sidebar_bg), 14.0f * k);
    Report("bar", "", g.bar, g.inner);
    const float pill_h = g.left_glyph.w - g.left_glyph.y;
    const auto glyph = [&](const char* id, const char* text, const ImVec4& r, int step) {
        ImGui::SetCursorScreenPos(Min(r));
        ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true); // the pad presses L1 / R1 itself
        if (ImGui::InvisibleButton(id, Size(r))) {
            clicked_page = (frame.page + step + MenuRows::PageCount) % MenuRows::PageCount;
        }
        ImGui::PopItemFlag();
        MenuSkin::PromptPill(draw, Min(r), pill_h, k, text, skin);
        Report("glyph", text, r, g.bar);
    };
    glyph("##page_left", LeftGlyph(frame), g.left_glyph, -1);
    glyph("##page_right", RightGlyph(frame), g.right_glyph, 1);
    const float px = TabPx(k);
    for (int i = 0; i < MenuRows::PageCount; ++i) {
        const ImVec4& r = g.tabs[i];
        const bool selected = i == frame.page;
        const bool name = g.tab_mode == 0 || (g.tab_mode == 1 && selected);
        const std::string label = TabLabel(i, name);
        ImGui::SetCursorScreenPos(Min(r));
        ImGui::PushID(i);
        ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true); // the pages are for the mouse; the pad uses L1 / R1
        if (ImGui::InvisibleButton("##tab", ImVec2(std::max(r.z - r.x, 1.0f), r.w - r.y)) && !selected) {
            clicked_page = i;
        }
        ImGui::PopItemFlag();
        const bool hot = ImGui::IsItemHovered();
        if (hot && !name) {
            ImGui::SetTooltip("%s", MenuRows::PageName(i));
        }
        ImGui::PopID();
        const ImVec2 center((r.x + r.z) * 0.5f, (r.y + r.w) * 0.5f);
        const ImVec2 size(r.z - r.x, r.w - r.y);
        if (selected) {
            C::Sticker(draw, center, ImVec2(size.x - 4.0f * k, size.y - 2.0f * k), 0.0f, 10.0f * k, skin.tag_fill,
                       C::White, 2.0f * k, ImVec2(2.0f * k, 3.0f * k), IM_COL32(0, 0, 0, 80));
        } else if (hot) {
            C::Sticker(draw, center, ImVec2(size.x - 4.0f * k, size.y - 2.0f * k), 0.0f, 10.0f * k,
                       IM_COL32(255, 255, 255, 30));
        }
        const ImVec2 text = C::TextSize(Display(), px, label.c_str());
        const ImVec2 text_at(center.x - text.x * 0.5f, center.y - text.y * 0.5f);
        draw->AddText(Display(), px, text_at, selected ? skin.tag_text : hot ? skin.hot_text : skin.idle_text,
                      label.c_str());
        Report("tab", MenuRows::PageName(i), r, g.bar);
        Report("tab text", label, ImVec4(text_at.x, text_at.y, text_at.x + text.x, text_at.y + text.y), r);
    }
    // The close button (the pad closes with Circle and never travels to it).
    ImGui::SetCursorScreenPos(Min(g.close));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
    if (ImGui::Button(ICON_CLOSE "##close", Size(g.close))) {
        out.close = true;
    }
    ImGui::PopItemFlag();
    ImGui::PopStyleColor();
    Report("button", "close", g.close, g.bar);

    // The page's rows: one scrolling body per page, so each opens at its top.
    char body_id[24];
    std::snprintf(body_id, sizeof(body_id), "##body%d", frame.page);
    ImGui::SetCursorScreenPos(Min(g.body));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f * k, 6.0f * k));
    ImGui::BeginChild(body_id, Size(g.body), ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleVar();
    ImGui::PushItemWidth(g.control_w);
    ImGui::PushTextWrapPos(0.0f); // text lines wrap at the body's edge instead of running past it
    Report("body", "", g.body, g.inner);
    row_hot = false;
    return true;
}

void End(const MenuSkin::Skin& skin, float k, const Frame& frame, Actions& out, const char* description,
         const MenuRows::Status& status) {
    const Geometry& g = last;
    ImGui::Dummy(ImVec2(0.0f, 8.0f * k));
    ImGui::PopTextWrapPos();
    ImGui::PopItemWidth();
    ImGui::EndChild(); // body
    ImDrawList* draw = ImGui::GetWindowDrawList();
    if (skin.strip) {
        MenuSkin::Strip(draw, Min(g.strip), Max(g.strip), k, description ? description : "", status);
        Report("strip", "", g.strip, g.inner);
    }
    // The footer: a separator, the prompts (left) and the buttons (right), the frame rate and the note under them.
    draw->AddLine(ImVec2(g.footer.x, g.footer.y + 4.0f * k), ImVec2(g.footer.z, g.footer.y + 4.0f * k),
                  ImGui::GetColorU32(ImGuiCol_Separator), std::max(1.0f, k));
    const float frame_h = ImGui::GetFrameHeight();
    const float line_y = g.footer.y + 9.0f * k;
    const float pill_h = frame_h * 0.86f, pill_y = line_y + (frame_h - pill_h) * 0.5f;
    const float small = SmallPx(k);
    // The buttons first (right to left), so the prompts know where to stop.
    const ImGuiStyle& style = ImGui::GetStyle();
    const auto button_w = [&](const char* text) {
        return ImGui::CalcTextSize(text, nullptr, true).x + style.FramePadding.x * 2.0f;
    };
    const char* quit = ICON_POWER "  Quit game";
    const char* apply = ICON_RESTART "  Apply and restart";
    struct Prompt {
        const char* buttons[2];
        const char* action;
    };
    Prompt prompts[3] = {{{LeftGlyph(frame), RightGlyph(frame)}, "Page"},
                         {{frame.pad ? ICON_CIRCLE : "Esc", nullptr}, "Close"},
                         {{frame.pad ? "Triangle" : "Enter", nullptr}, "Apply and restart"}};
    int prompt_count = skin.controller && frame.restart ? 3 : 2;
    const auto prompts_w = [&](int count) {
        float w = 0.0f;
        for (int i = 0; i < count; ++i) {
            for (const char* b : prompts[i].buttons) {
                if (b) {
                    w += PillWidth(b, pill_h, k) + 7.0f * k;
                }
            }
            w += 4.0f * k + C::TextSize(Display(), small, prompts[i].action).x + 30.0f * k;
        }
        return w;
    };
    float right = g.footer.z;
    float quit_w = button_w(quit), apply_w = frame.restart ? button_w(apply) : 0.0f;
    const float width = g.footer.z - g.footer.x;
    if (prompts_w(prompt_count) + apply_w + quit_w + 16.0f * k > width && prompt_count == 3) {
        prompt_count = 2; // the Apply and restart button says it already
    }
    if (prompts_w(prompt_count) + apply_w + quit_w + 16.0f * k > width) {
        quit = ICON_POWER "  Quit";
        apply = ICON_RESTART "  Restart";
        quit_w = button_w(quit);
        apply_w = frame.restart ? button_w(apply) : 0.0f;
    }
    // Quit game: mouse only in the LBPPC look (the game's own pause menu quits too), after one confirmation.
    right -= quit_w;
    ImGui::SetCursorScreenPos(ImVec2(right, line_y));
    ImGui::PushItemFlag(ImGuiItemFlags_NoNav, skin.controller);
    ImGui::PushStyleColor(ImGuiCol_Button, Lbp3Ui::Rgb(200, 70, 60));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Lbp3Ui::Rgb(220, 85, 75));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, Lbp3Ui::Rgb(180, 60, 50));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
    if (ImGui::Button(quit, ImVec2(quit_w, frame_h))) {
        ImGui::OpenPopup("Quit game?");
    }
    ImGui::PopStyleColor(4);
    ImGui::PopItemFlag();
    Report("button", quit, ImVec4(right, line_y, right + quit_w, line_y + frame_h), g.footer);
    if (frame.restart) {
        right -= 10.0f * k + apply_w;
        ImGui::SetCursorScreenPos(ImVec2(right, line_y));
        ImGui::PushStyleColor(ImGuiCol_Button, Lbp3Ui::ColorAccent);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Lbp3Ui::Rgb(255, 178, 100));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, Lbp3Ui::Rgb(225, 140, 60));
        ImGui::PushStyleColor(ImGuiCol_Text, Lbp3Ui::Rgb(30, 22, 12));
        if (ImGui::Button(apply, ImVec2(apply_w, frame_h))) {
            ImGui::OpenPopup("Apply and restart?");
        }
        ImGui::PopStyleColor(4);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Changes will apply after restarting the game. Unsaved progress is lost.");
        }
        Report("button", apply, ImVec4(right, line_y, right + apply_w, line_y + frame_h), g.footer);
    }
    // Button prompts like a console menu: each button a little paper pill, what it does beside it.
    float x = g.footer.x;
    const ImVec4 prompt_panel(g.footer.x, g.footer.y, right - 8.0f * k, g.footer.w);
    for (int i = 0; i < prompt_count; ++i) {
        const float x0 = x;
        for (const char* b : prompts[i].buttons) {
            if (b) {
                x += MenuSkin::PromptPill(draw, ImVec2(x, pill_y), pill_h, k, b, skin) + 7.0f * k;
            }
        }
        const ImVec2 size = C::TextSize(Display(), small, prompts[i].action);
        draw->AddText(Display(), small, ImVec2(x + 4.0f * k, pill_y + (pill_h - size.y) * 0.5f), skin.prompt_label,
                      prompts[i].action);
        x += 4.0f * k + size.x;
        Report("prompt", prompts[i].action, ImVec4(x0, pill_y, x, pill_y + pill_h), prompt_panel);
        x += 30.0f * k;
    }
    if (skin.controller && frame.restart && ImGui::IsKeyPressed(ImGuiKey_GamepadFaceUp, false) &&
        !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
        ImGui::OpenPopup("Apply and restart?");
    }
    // The line under them.
    ImVec2 note_at;
    float note_wrap = 0.0f;
    const float line_b = FooterLine(frame, width, k, &note_at, &note_wrap);
    if (line_b > 0.0f) {
        const float y = line_y + frame_h + 6.0f * k;
        ImFont* font = Regular();
        if (!frame.fps.empty()) {
            const ImVec2 size = font->CalcTextSizeA(small, FLT_MAX, 0.0f, frame.fps.c_str());
            draw->AddText(font, small, ImVec2(g.footer.x, y), ImGui::GetColorU32(Lbp3Ui::ColorTextDim),
                          frame.fps.c_str());
            Report("fps", frame.fps, ImVec4(g.footer.x, y, g.footer.x + size.x, y + size.y), g.footer);
        }
        const std::string note = FooterNote(frame);
        if (!note.empty()) {
            const ImVec2 at(g.footer.x + note_at.x, y + note_at.y);
            const ImVec2 size = font->CalcTextSizeA(small, FLT_MAX, note_wrap, note.c_str());
            draw->AddText(font, small, at, frame.note.empty() ? MenuSkin::Muted : MenuSkin::Amber, note.c_str(),
                          nullptr, note_wrap);
            Report("note", note, ImVec4(at.x, at.y, at.x + size.x, at.y + size.y), g.footer);
        }
    }
    Report("footer", "", g.footer, g.inner);

    // The confirmations.
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24.0f * k, 20.0f * k));
    if (ImGui::BeginPopupModal("Quit game?", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar |
                                   ImGuiWindowFlags_NoMove)) {
        ImGui::TextUnformatted("Quit the game?");
        ImGui::TextColored(Lbp3Ui::ColorTextDim, "Anything the game hasn't saved yet will be lost.");
        ImGui::Dummy(ImVec2(0.0f, 8.0f * k));
        const float w = 150.0f * k;
        if (ImGui::Button("Quit", ImVec2(w, 0.0f))) {
            out.quit = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(w, 0.0f)) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) ||
            ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::SetItemDefaultFocus();
        ImGui::EndPopup();
    }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("Apply and restart?", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar |
                                   ImGuiWindowFlags_NoMove)) {
        ImGui::TextUnformatted("Restart the game now to apply the changes?");
        ImGui::TextColored(Lbp3Ui::ColorTextDim, "Unsaved progress is lost.");
        const float w = 170.0f * k;
        if (ImGui::Button("Restart", ImVec2(w, 0.0f))) {
            out.restart = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(w, 0.0f)) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) ||
            ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::SetItemDefaultFocus();
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();
    was_busy = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup) || ImGui::IsAnyItemActive();
    ImGui::End();
}

// ---- rows ----

bool RowLabel(const char* label) {
    ImGui::AlignTextToFramePadding();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    row_right = at.x + ImGui::GetContentRegionAvail().x;
    const float end = row_right - last.control_w - ImGui::GetStyle().ItemSpacing.x;
    const char* text_end = std::strstr(label, "##");
    const ImVec2 size = ImGui::CalcTextSize(label, text_end, false);
    const float frame_h = ImGui::GetFrameHeight();
    const float w = std::max(end - at.x, 1.0f);
    ImGui::PushID(label);
    // NoNav: the row's control takes the controller's focus; a click on the label works like one on the control.
    const bool clicked = ImGui::InvisibleButton("##label", ImVec2(w, frame_h));
    ImGui::PopID();
    row_hot = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
    const float text_y = at.y + (frame_h - size.y) * 0.5f;
    const bool cut = at.x + size.x > end;
    ImDrawList* draw = ImGui::GetWindowDrawList();
    if (cut) {
        ImGui::RenderTextEllipsis(draw, ImVec2(at.x, text_y), ImVec2(end, text_y + size.y), end, label, text_end,
                                  &size);
    } else {
        draw->AddText(ImVec2(at.x, text_y), ImGui::GetColorU32(ImGuiCol_Text), label, text_end);
    }
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    const ImVec4 panel(window->InnerRect.Min.x + window->WindowPadding.x, window->Pos.y,
                       window->InnerRect.Max.x - window->WindowPadding.x, FLT_MAX);
    Report("label", std::string(label, text_end ? text_end : label + std::strlen(label)),
           ImVec4(at.x, text_y, at.x + std::min(size.x, end - at.x), text_y + size.y),
           ImVec4(panel.x, panel.y, end, panel.w), cut);
    return clicked;
}

void ToControl(float width) {
    ImGui::SameLine(0.0f, 0.0f);
    ImGui::SetCursorScreenPos(ImVec2(row_right - width, ImGui::GetCursorScreenPos().y));
}

void TrackLast(const char* kind, const char* text, bool focusable) {
    if (!tracker) {
        return;
    }
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    const ImVec4 panel(window->InnerRect.Min.x + window->WindowPadding.x, window->Pos.y,
                       window->InnerRect.Max.x - window->WindowPadding.x, FLT_MAX);
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    Report(kind, text ? text : "", ImVec4(a.x, a.y, b.x, b.y), panel, false, focusable ? ImGui::GetItemID() : 0);
}

bool SwitchRow(const char* label, bool* value) {
    ImGui::PushID(label);
    const bool label_clicked = RowLabel(label);
    const bool label_hot = row_hot;
    const float width = ImGui::GetFrameHeight() * 0.82f * 1.8f;
    ToControl(width);
    bool pressed = MenuSkin::Switch("##switch", value, last.k, true);
    TrackLast("switch", label, true);
    const bool disabled = (ImGui::GetItemFlags() & ImGuiItemFlags_Disabled) != 0;
    if (label_clicked && !disabled && !pressed) {
        *value = !*value;
        pressed = true;
    }
    row_hot = label_hot || ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) || ImGui::IsItemFocused();
    ImGui::PopID();
    return pressed;
}

bool StepperRow(const char* label, int* index, const char* const* labels, int count) {
    ImGui::PushID(label);
    RowLabel(label);
    const bool label_hot = row_hot;
    ToControl(last.control_w);
    const bool changed = MenuSkin::Stepper(label, index, labels, count, last.control_w, last.k);
    TrackLast("stepper", label, true);
    if (tracker && count > 0) { // the value inside the stepper, between its arrows
        const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        const float h = b.y - a.y;
        const char* value = labels[std::clamp(*index, 0, count - 1)];
        const ImVec2 size = ImGui::CalcTextSize(value);
        const float cx = (a.x + b.x) * 0.5f;
        Report("value", value, ImVec4(cx - size.x * 0.5f, a.y, cx + size.x * 0.5f, b.y),
               ImVec4(a.x + h * 0.8f, a.y, b.x - h * 0.8f, b.y));
    }
    row_hot = label_hot || ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) || ImGui::IsItemFocused();
    ImGui::PopID();
    return changed;
}

bool RowHot() {
    return row_hot;
}

} // namespace MenuSheet
