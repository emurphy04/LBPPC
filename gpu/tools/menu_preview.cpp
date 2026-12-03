// SPDX-License-Identifier: GPL-2.0-or-later
// lbppc (M-R13, settings overlay design step 7; M-R17): menu-preview runs the in-game menu's sheet layout
// (bbport_menu_sheet.cpp, the code the overlay runs: top tab bar, rows, description strip, footer) off screen, without
// the game, a window or a GPU, with the style and scale the game uses (MenuSheet::ScaleFor / ThemeStyle / ScaleStyle,
// the menu font at Lbp3Ui::BodySize). Every page is laid out from the row table (bbport_menu_rows.cpp) with each row's
// widget (switch, stepper, list, slider, button, text) and made-up values, at the sizes players use (720p to 4K,
// ultrawide, odd window sizes). ImGui's draw lists are rasterized here on the CPU and written as PNGs (miniz) of our own
// menu on plain grey, so a person (or the worker) may look at them.
//
// Checks (exit 1 when one fails):
//  - layout: the sheet inside the window; the tab bar, body, strip and footer inside the sheet; every tab, its text, the
//    page glyphs and the close button inside the bar; every row's label, control and value inside the body's content
//    column (a label cut with "..." fails); every prompt and button inside the footer, the prompts left of the
//    buttons; every description within the strip's three lines and every status within one line; the body at least
//    three rows high; no text under 15 px. (M-R13's preview drew its own copy of the layout and skipped rows that did
//    not fit, so it could not see what the game clipped: the footer's height left out ImGui's item spacing, and the
//    game's rows are ImGui widgets at the scaled style, not the preview's hand-drawn ones.)
//  - controller: on every page, Down from the first row reaches every row that takes input, and Cross (or left /
//    right on a stepper, Cross + right + Cross on a slider, Cross + Down + Cross on a list) changes each one.
//
//   ninja -C out/gpu menu-preview && out/gpu/menu-preview.exe <folder for the PNGs>   (no folder: checks only)
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "imgui.h"
#include "imgui_internal.h"
#include "miniz.h"

#include "bbport_menu_rows.h"
#include "bbport_menu_sheet.h"
#include "bbport_menu_skin.h"
#include "lbp3_ui_style.h"

namespace {

// ---- textures (ImGui 1.92: the backend creates and updates them) and a CPU rasterizer ----
struct Texture {
    int w = 0, h = 0;
    std::vector<unsigned char> rgba;
};
std::vector<Texture> textures(1);

void UpdateTextures(ImDrawData* data) {
    if (!data->Textures) {
        return;
    }
    for (ImTextureData* tex : *data->Textures) {
        if (tex->Status == ImTextureStatus_OK || tex->Status == ImTextureStatus_Destroyed) {
            continue;
        }
        if (tex->Status == ImTextureStatus_WantDestroy) {
            tex->SetTexID(ImTextureID_Invalid);
            tex->BackendUserData = nullptr;
            tex->SetStatus(ImTextureStatus_Destroyed);
            continue;
        }
        if (tex->Status == ImTextureStatus_WantCreate) {
            textures.emplace_back();
            tex->SetTexID(ImTextureID(textures.size() - 1));
        }
        Texture& t = textures[size_t(tex->GetTexID())];
        t.w = tex->Width;
        t.h = tex->Height;
        t.rgba.assign(size_t(t.w) * t.h * 4, 0);
        const unsigned char* pixels = static_cast<const unsigned char*>(tex->GetPixels());
        for (int i = 0; i < t.w * t.h; ++i) {
            if (tex->Format == ImTextureFormat_Alpha8) {
                t.rgba[i * 4 + 0] = t.rgba[i * 4 + 1] = t.rgba[i * 4 + 2] = 255;
                t.rgba[i * 4 + 3] = pixels[i];
            } else {
                std::memcpy(&t.rgba[i * 4], pixels + i * 4, 4);
            }
        }
        tex->SetStatus(ImTextureStatus_OK);
    }
}

struct Canvas {
    int w, h;
    std::vector<float> rgb; // linear blend in 0..1 sRGB values (as the swapchain blends them)
};

void Sample(const Texture& t, float u, float v, float out[4]) {
    if (t.w == 0) {
        out[0] = out[1] = out[2] = out[3] = 1.0f;
        return;
    }
    const float x = u * t.w - 0.5f, y = v * t.h - 0.5f;
    const int x0 = int(std::floor(x)), y0 = int(std::floor(y));
    const float fx = x - x0, fy = y - y0;
    float acc[4] = {};
    for (int dy = 0; dy < 2; ++dy) {
        for (int dx = 0; dx < 2; ++dx) {
            const int px = std::clamp(x0 + dx, 0, t.w - 1), py = std::clamp(y0 + dy, 0, t.h - 1);
            const float wgt = (dx ? fx : 1.0f - fx) * (dy ? fy : 1.0f - fy);
            const unsigned char* p = &t.rgba[(size_t(py) * t.w + px) * 4];
            for (int c = 0; c < 4; ++c) {
                acc[c] += wgt * p[c] / 255.0f;
            }
        }
    }
    std::memcpy(out, acc, sizeof(acc));
}

void Rasterize(Canvas& canvas, ImDrawData* data) {
    for (const ImDrawList* list : data->CmdLists) {
        for (const ImDrawCmd& cmd : list->CmdBuffer) {
            if (cmd.UserCallback) {
                continue;
            }
            const Texture& tex = textures[std::min<size_t>(size_t(cmd.GetTexID()), textures.size() - 1)];
            const int cx0 = std::max(0, int(cmd.ClipRect.x)), cy0 = std::max(0, int(cmd.ClipRect.y));
            const int cx1 = std::min(canvas.w, int(std::ceil(cmd.ClipRect.z)));
            const int cy1 = std::min(canvas.h, int(std::ceil(cmd.ClipRect.w)));
            for (unsigned i = 0; i + 2 < cmd.ElemCount; i += 3) {
                const ImDrawVert* v[3];
                for (int k = 0; k < 3; ++k) {
                    v[k] = &list->VtxBuffer[int(cmd.VtxOffset + list->IdxBuffer[int(cmd.IdxOffset + i + k)])];
                }
                const float area = (v[1]->pos.x - v[0]->pos.x) * (v[2]->pos.y - v[0]->pos.y) -
                                   (v[2]->pos.x - v[0]->pos.x) * (v[1]->pos.y - v[0]->pos.y);
                if (std::fabs(area) < 1e-6f) {
                    continue;
                }
                const int x0 = std::max(cx0, int(std::floor(std::min({v[0]->pos.x, v[1]->pos.x, v[2]->pos.x}))));
                const int x1 = std::min(cx1, int(std::ceil(std::max({v[0]->pos.x, v[1]->pos.x, v[2]->pos.x}))));
                const int y0 = std::max(cy0, int(std::floor(std::min({v[0]->pos.y, v[1]->pos.y, v[2]->pos.y}))));
                const int y1 = std::min(cy1, int(std::ceil(std::max({v[0]->pos.y, v[1]->pos.y, v[2]->pos.y}))));
                for (int y = y0; y < y1; ++y) {
                    for (int x = x0; x < x1; ++x) {
                        const float px = x + 0.5f, py = y + 0.5f;
                        float b[3];
                        for (int k = 0; k < 3; ++k) {
                            const ImDrawVert* a = v[(k + 1) % 3];
                            const ImDrawVert* c = v[(k + 2) % 3];
                            b[k] = ((c->pos.x - a->pos.x) * (py - a->pos.y) - (px - a->pos.x) * (c->pos.y - a->pos.y)) /
                                   area;
                        }
                        if (b[0] < 0 || b[1] < 0 || b[2] < 0) {
                            continue;
                        }
                        float color[4] = {}, uv[2] = {};
                        for (int k = 0; k < 3; ++k) {
                            const ImU32 c = v[k]->col;
                            color[0] += b[k] * ((c >> IM_COL32_R_SHIFT) & 0xff) / 255.0f;
                            color[1] += b[k] * ((c >> IM_COL32_G_SHIFT) & 0xff) / 255.0f;
                            color[2] += b[k] * ((c >> IM_COL32_B_SHIFT) & 0xff) / 255.0f;
                            color[3] += b[k] * ((c >> IM_COL32_A_SHIFT) & 0xff) / 255.0f;
                            uv[0] += b[k] * v[k]->uv.x;
                            uv[1] += b[k] * v[k]->uv.y;
                        }
                        float texel[4];
                        Sample(tex, uv[0], uv[1], texel);
                        const float alpha = color[3] * texel[3];
                        float* dst = &canvas.rgb[(size_t(y) * canvas.w + x) * 3];
                        for (int c = 0; c < 3; ++c) {
                            dst[c] = dst[c] * (1.0f - alpha) + color[c] * texel[c] * alpha;
                        }
                    }
                }
            }
        }
    }
}

bool WritePng(const Canvas& canvas, const std::string& path) {
    std::vector<unsigned char> pixels(size_t(canvas.w) * canvas.h * 3);
    for (size_t i = 0; i < pixels.size(); ++i) {
        pixels[i] = (unsigned char)std::clamp(int(canvas.rgb[i] * 255.0f + 0.5f), 0, 255);
    }
    size_t size = 0;
    void* png = tdefl_write_image_to_png_file_in_memory(pixels.data(), canvas.w, canvas.h, 3, &size);
    if (!png) {
        return false;
    }
    FILE* file = std::fopen(path.c_str(), "wb");
    const bool ok = file && std::fwrite(png, 1, size, file) == size;
    if (file) {
        std::fclose(file);
    }
    mz_free(png);
    return ok;
}

// ---- checks ----
int failures = 0;
std::set<std::string> failed_once; // one line per distinct failure
void Fail(const std::string& what) {
    ++failures;
    if (failed_once.insert(what).second) {
        std::printf("FAIL %s\n", what.c_str());
    }
}

// ---- the pages, laid out as the overlay lays them (its row helpers are MenuSheet's) ----
enum Kind { Switch, Stepper, Combo, Slider, Button, Text };

struct Choices {
    const char* const* labels;
    int count;
};
const char* const DisplayModes[] = {"Windowed", "Borderless", "Exclusive fullscreen"};
const char* const Corners[] = {"Top left", "Top right", "Bottom left", "Bottom right"};
const char* const Layouts[] = {"One line", "One item per line"};
const char* const Looks[] = {"LBPPC", "Blueprint", "Plain", "Craft"};
const char* const FrameRates[] = {"30 (original)", "60", "120", "Match display (240)", "Unlimited", "Custom"};
const char* const FrameGens[] = {"Off", "FSR 3.1 (any GPU)", "DLSS (NVIDIA RTX 40/50)"};
const char* const Players[] = {"Automatic", "Controller 1 (DualSense)", "Controller 2 (Xbox Wireless Controller)"};
const char* const Codecs[] = {"H.264 (most compatible)", "HEVC / H.265", "AV1"};
const char* const Containers[] = {"MP4", "MKV (kept if the game crashes)"};
const char* const Markers[] = {"Touchpad click", "R1", "L1", "R3 (right stick click)", "L3 (left stick click)",
                               "Keyboard key only"};

Kind KindOf(MenuRows::Id id) {
    using namespace MenuRows;
    switch (id) {
    case FrameRate: case FrameGen: case WindowSize: case Monitor: case ExclusiveMode: case PlayerController:
    case KeyboardPlayer: case RecordingSettings:
        return Combo;
    case CustomLimit: case Multiplier: case MotionSensitivity: case MouseCreateSpeed: case CounterSize:
    case CounterOpacity:
        return Slider;
    case DisplayMode: case CounterCorner: case CounterLayout: case MenuLook:
        return Stepper;
    case ButtonMapping: case ResetMapping: case TrophyList: case EffectCapture: case BugReport:
        return Button;
    case DrawnAt: case Version:
        return Text;
    default:
        return Switch;
    }
}

Choices ChoicesOf(MenuRows::Id id) {
    using namespace MenuRows;
    switch (id) {
    case DisplayMode: return {DisplayModes, 3};
    case CounterCorner: return {Corners, 4};
    case CounterLayout: return {Layouts, 2};
    case MenuLook: return {Looks, 4};
    case FrameRate: return {FrameRates, 6};
    case FrameGen: return {FrameGens, 3};
    case PlayerController: case KeyboardPlayer: return {Players, 3};
    default: return {Codecs, 3};
    }
}

struct State {
    std::map<std::string, bool> on;
    std::map<std::string, int> index;
    std::map<std::string, float> value;
    std::map<std::string, int> presses;
    // The row the strip describes (the overlay's Describe: the row under the pointer or the controller's focus).
    std::string description = "Move the cursor or the controller's focus onto a setting: what it does and when it "
                              "applies show here.";
    MenuRows::Status status{MenuRows::State::Info, ""};
    bool focus_first = false;
};
std::vector<MenuSheet::Item>* recording = nullptr;

void Record(const MenuSheet::Item& item, void*) {
    if (recording) {
        recording->push_back(item);
    }
}

bool Enabled() {
    return (ImGui::GetItemFlags() & ImGuiItemFlags_Disabled) == 0;
}

void Section(const char* title, float k) { // the overlay's PageSection in the LBPPC look
    ImGui::Dummy(ImVec2(0.0f, 12.0f * k));
    ImVec2 size;
    MenuSkin::SectionSticker(ImGui::GetWindowDrawList(), ImGui::GetCursorScreenPos(), title, k, &size);
    ImGui::Dummy(ImVec2(size.x + 8.0f * k, size.y + 6.0f * k));
    MenuSheet::TrackLast("section", title, false);
}

void FocusFirst(State& st) {
    if (st.focus_first) {
        st.focus_first = false;
        ImGui::SetKeyboardFocusHere();
        ImGui::SetNavCursorVisible(true); // as BeginPage: the first Cross acts, not only shows the focus
    }
}

void Describe(State& st, const MenuRows::Row& row, const MenuRows::Values& values, bool hot) {
    if (hot) {
        st.description = row.description;
        st.status = row.status(values);
    }
}

void DrawRow(State& st, const MenuRows::Row& row, const MenuRows::Values& values) {
    const MenuRows::Status status = row.status(values);
    ImGui::BeginDisabled(status.state == MenuRows::State::Greyed);
    const std::string key = row.label;
    switch (KindOf(row.id)) {
    case Switch: {
        FocusFirst(st);
        bool v = st.on[key];
        if (MenuSheet::SwitchRow(row.label, &v)) {
            st.on[key] = v;
        }
        Describe(st, row, values, MenuSheet::RowHot());
        break;
    }
    case Stepper: {
        const Choices c = ChoicesOf(row.id);
        int v = st.index[key];
        FocusFirst(st);
        if (MenuSheet::StepperRow(row.label, &v, c.labels, c.count)) {
            st.index[key] = v;
        }
        Describe(st, row, values, MenuSheet::RowHot());
        break;
    }
    case Combo: {
        const Choices c = ChoicesOf(row.id);
        int& v = st.index[key];
        FocusFirst(st);
        if (ImGui::BeginCombo(row.label, c.labels[std::clamp(v, 0, c.count - 1)])) {
            for (int i = 0; i < c.count; ++i) {
                if (ImGui::Selectable(c.labels[i], i == v)) {
                    v = i;
                }
                if (i == v) {
                    ImGui::SetItemDefaultFocus();
                }
            }
            ImGui::EndCombo();
        }
        MenuSheet::TrackLast("list", row.label, Enabled());
        Describe(st, row, values, ImGui::IsItemHovered() || ImGui::IsItemFocused());
        break;
    }
    case Slider: {
        float& v = st.value[key];
        FocusFirst(st);
        ImGui::SliderFloat(row.label, &v, 0.0f, 100.0f, "%.0f%%");
        MenuSheet::TrackLast("slider", row.label, Enabled());
        Describe(st, row, values, ImGui::IsItemHovered() || ImGui::IsItemFocused());
        break;
    }
    case Button:
        FocusFirst(st);
        if (ImGui::Button(row.label)) {
            ++st.presses[key];
        }
        MenuSheet::TrackLast("button", row.label, Enabled());
        Describe(st, row, values, ImGui::IsItemHovered() || ImGui::IsItemFocused());
        break;
    case Text:
        ImGui::TextDisabled("%s: %s", row.label, row.description);
        MenuSheet::TrackLast("text", row.label, false);
        break;
    }
    ImGui::EndDisabled();
}

// The overlay's own long lines and rows beside the table's (the longest of each page), so they are checked too.
void PageExtras(State& st, int page, float k) {
    switch (page) {
    case MenuRows::PageFrameRate:
        ImGui::TextDisabled("Now 4x on a 240 Hz display; V-Sync (FIFO) caps the game at 60 FPS");
        MenuSheet::TrackLast("text", "frame generation status", false);
        break;
    case MenuRows::PageCapture: {
        Section("Video settings", k);
        int& codec = st.index["Codec"];
        MenuSheet::StepperRow("Codec", &codec, Codecs, 3);
        int& container = st.index["File type"];
        MenuSheet::StepperRow("File type", &container, Containers, 2);
        int& marker = st.index["Marker button"];
        MenuSheet::StepperRow("Marker button", &marker, Markers, 6);
        bool& inputs = st.on["Save controller inputs next to the video"];
        ImGui::Checkbox("Save controller inputs next to the video", &inputs);
        MenuSheet::TrackLast("checkbox", "Save controller inputs next to the video", true);
        Section("Free camera", k);
        bool& pause = st.on["Pause the game"];
        ImGui::Checkbox("Pause the game", &pause);
        MenuSheet::TrackLast("checkbox", "Pause the game", true);
        ImGui::TextDisabled("Off online: pausing would stop your game while the other players' goes on.");
        MenuSheet::TrackLast("text", "pause online", false);
        break;
    }
    default:
        break;
    }
}

void DrawPage(State& st, int page, float k) {
    MenuRows::Values values; // made up: started at 60, FSR 3.1 frame generation
    values.frame_gen = 1;
    values.create_hooks = true;
    if (page == MenuRows::PageAbout) {
        Section("LBPPC", k);
        ImGui::Text("Version %s", "0.2.0");
        MenuSheet::TrackLast("text", "version", false);
        for (int i = 0; i < MenuRows::AboutCount(); ++i) {
            const MenuRows::AboutBlock& block = MenuRows::About(i);
            if (block.heading) {
                Section(block.heading, k);
            } else if (i > 0) {
                ImGui::Spacing();
            }
            if (block.dim) {
                ImGui::TextDisabled("%s", block.text);
            } else {
                ImGui::TextUnformatted(block.text);
            }
            MenuSheet::TrackLast("text", block.heading ? block.heading : "about", false);
        }
        return;
    }
    Section(MenuRows::PageName(page), k);
    for (int i = 0; i < MenuRows::RowCount; ++i) {
        const MenuRows::Row& row = MenuRows::All()[i];
        if (row.page != page) {
            continue;
        }
        if (row.id == MenuRows::GraphGameFrames) { // "More readouts", open in the preview so its rows are checked
            ImGui::SetNextItemOpen(true, ImGuiCond_Always);
            ImGui::CollapsingHeader("More readouts");
            MenuSheet::TrackLast("header", "More readouts", false);
        }
        if (row.id == MenuRows::CounterCorner) {
            Section("Appearance", k);
        }
        DrawRow(st, row, values);
    }
    PageExtras(st, page, k);
}

// The worst footer: a controller (L1 / R1, Circle, Triangle), a restart waiting with two notes, online.
MenuSheet::Frame WorstFrame(int page, bool pad) {
    MenuSheet::Frame f;
    f.page = page;
    f.pad = pad;
    f.fps = "240 FPS (game 60, frame gen 4x)";
    f.restart = true;
    f.note = "Frame rate: after a restart; Mouse in Create mode: after a restart; Upscaling: after a restart";
    f.online = true;
    return f;
}

void SetStyle(float k) {
    ImGuiStyle style;
    MenuSheet::ThemeStyle(style);
    // The LBPPC look's colours (bbport_overlay.cpp StitchedColors): the window clear, the skin paints the felt.
    style.Colors[ImGuiCol_WindowBg] = ImVec4(0, 0, 0, 0);
    style.Colors[ImGuiCol_FrameBg] = ImVec4(36 / 255.0f, 42 / 255.0f, 62 / 255.0f, 1.0f);
    style.Colors[ImGuiCol_Button] = ImVec4(36 / 255.0f, 42 / 255.0f, 62 / 255.0f, 1.0f);
    style.Colors[ImGuiCol_Header] = ImVec4(242 / 255.0f, 140 / 255.0f, 40 / 255.0f, 0.35f);
    style.Colors[ImGuiCol_PopupBg] = ImVec4(22 / 255.0f, 26 / 255.0f, 42 / 255.0f, 0.99f);
    style.Colors[ImGuiCol_ScrollbarGrab] = ImVec4(160 / 255.0f, 210 / 255.0f, 70 / 255.0f, 0.6f);
    MenuSheet::ScaleStyle(style, k);
    ImGui::GetStyle() = style;
}

// One frame of the menu at a window size, its items recorded.
std::vector<MenuSheet::Item> Frame(State& st, float w, float h, MenuSheet::Frame frame, int page) {
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(w, h);
    io.DeltaTime = 1.0f / 60.0f;
    std::vector<MenuSheet::Item> items;
    recording = &items;
    ImGui::NewFrame();
    ImGui::PushFont(Lbp3Ui::Regular(), Lbp3Ui::BodySize); // as Render(): the look's font at its base size
    if (ImGui::GetFontSize() < MenuSkin::MinTextPx - 0.01f) {
        char what[96];
        std::snprintf(what, sizeof(what), "%.0fx%.0f: the rows' text is %.1f px (under %.0f)", w, h,
                      ImGui::GetFontSize(), MenuSkin::MinTextPx);
        Fail(what);
    }
    const float k = MenuSheet::ScaleFor(h);
    MenuSheet::Actions out;
    frame.page = page;
    if (MenuSheet::Begin(MenuSkin::Stitched(), k, frame, out)) {
        DrawPage(st, page, k);
        MenuSheet::End(MenuSkin::Stitched(), k, frame, out, st.description.c_str(), st.status);
    }
    ImGui::PopFont();
    ImGui::Render();
    UpdateTextures(ImGui::GetDrawData());
    recording = nullptr;
    return items;
}

bool Inside(const ImVec4& r, const ImVec4& p) {
    constexpr float eps = 0.75f;
    return r.x >= p.x - eps && r.y >= p.y - eps && r.z <= p.z + eps && r.w <= p.w + eps;
}

std::string Rect(const ImVec4& r) {
    char text[96];
    std::snprintf(text, sizeof(text), "(%.0f,%.0f)-(%.0f,%.0f)", r.x, r.y, r.z, r.w);
    return text;
}

void CheckItems(const std::vector<MenuSheet::Item>& items, float w, float h, int page, const char* variant) {
    char where[96];
    std::snprintf(where, sizeof(where), "%.0fx%.0f %s page %s", w, h, variant, MenuRows::PageKey(page));
    for (const MenuSheet::Item& item : items) {
        ImVec4 panel = item.panel;
        if (std::strcmp(item.kind, "header") == 0) { // ImGui draws a header's frame into half the window's padding
            const float half = ImGui::GetStyle().WindowPadding.x; // >= the body's 12 px padding at 1080p, halved
            panel = ImVec4(panel.x - half, panel.y, panel.z + half, panel.w);
        }
        if (!Inside(item.rect, panel)) {
            Fail(std::string(where) + ": " + item.kind + " \"" + item.text + "\" " + Rect(item.rect) +
                 " outside its panel " + Rect(item.panel));
        }
        if (item.cut) {
            Fail(std::string(where) + ": " + item.kind + " \"" + item.text + "\" cut with \"...\"");
        }
    }
    const MenuSheet::Geometry& g = MenuSheet::Last();
    if (g.body.w - g.body.y < g.row_h * 3.0f) {
        Fail(std::string(where) + ": the rows' area is under three rows high");
    }
    if (g.tab_mode == 2) {
        // Icons only: fine, but each must still fit its tab (checked above as "tab text").
    }
}

// Every row's words in the strip at this size: the description within three lines, every status within one.
void CheckStrip(float w, float h) {
    const MenuSheet::Geometry& g = MenuSheet::Last();
    const float k = g.k;
    const float wrap = (g.strip.z - g.strip.x) - 28.0f * k; // MenuSkin::Strip pads 14 each side
    const float body = std::max(Lbp3Ui::BodySize * k, MenuSkin::MinTextPx);
    const float small = std::max(Lbp3Ui::SmallSize * k, MenuSkin::MinTextPx);
    ImFont* font = Lbp3Ui::Regular();
    const float three = font->CalcTextSizeA(body, FLT_MAX, 0.0f, "Ag\nAg\nAg").y;
    MenuRows::Values variants[4];
    variants[1].started_at_30 = variants[1].mouse_create = variants[1].trophies_forced_off = true;
    variants[1].motion_sensors_off = variants[1].recording_active = variants[1].local_players_fixed = true;
    variants[2].frame_rate_fixed_online = variants[2].online = variants[2].mouse_freecam_offline_only = true;
    variants[3].frame_rate_restart = true;
    variants[3].frame_gen = 2;
    variants[3].dlssg_max_multiplier = 4;
    variants[3].create_hooks = true;
    char what[320];
    for (int i = 0; i < MenuRows::RowCount; ++i) {
        const MenuRows::Row& row = MenuRows::All()[i];
        const ImVec2 text = font->CalcTextSizeA(body, FLT_MAX, wrap, row.description);
        if (text.y > three + 0.5f) {
            std::snprintf(what, sizeof(what), "%.0fx%.0f: \"%s\" description takes more than three strip lines", w, h,
                          row.label);
            Fail(what);
        }
        for (const MenuRows::Values& v : variants) {
            const MenuRows::Status status = row.status(v);
            const float width = font->CalcTextSizeA(small, FLT_MAX, 0.0f, status.text.c_str()).x;
            if (width > wrap) {
                std::snprintf(what, sizeof(what), "%.0fx%.0f: \"%s\" status \"%s\" is wider than the strip", w, h,
                              row.label, status.text.c_str());
                Fail(what);
            }
        }
    }
}

// ---- the controller walk ----
void Press(State& st, float w, float h, const MenuSheet::Frame& frame, int page, ImGuiKey key) {
    ImGuiIO& io = ImGui::GetIO();
    io.AddKeyEvent(key, true);
    Frame(st, w, h, frame, page);
    io.AddKeyEvent(key, false);
    Frame(st, w, h, frame, page);
    Frame(st, w, h, frame, page);
}

ImGuiID Focused() {
    return GImGui->NavId;
}

// What a row's value is now (to see a press change it).
std::string ValueOf(const State& st, const MenuSheet::Item& item) {
    const std::string key = item.text;
    char text[64];
    const auto find = [&](const auto& map, auto fallback) {
        const auto it = map.find(key);
        return it == map.end() ? fallback : it->second;
    };
    std::snprintf(text, sizeof(text), "%d/%d/%.3f/%d", int(find(st.on, false)), find(st.index, 0),
                  double(find(st.value, 0.0f)), find(st.presses, 0));
    return text;
}

void NavWalk(float w, float h, int page) {
    State st;
    const MenuSheet::Frame frame = WorstFrame(page, true);
    st.focus_first = true;
    Frame(st, w, h, frame, page);
    std::vector<MenuSheet::Item> items = Frame(st, w, h, frame, page);
    std::map<ImGuiID, MenuSheet::Item> focusable;
    for (const MenuSheet::Item& item : items) {
        if (item.id) {
            focusable[item.id] = item;
        }
    }
    char where[96];
    std::snprintf(where, sizeof(where), "%.0fx%.0f page %s", w, h, MenuRows::PageKey(page));
    std::set<ImGuiID> visited;
    ImGuiID at = Focused();
    static const bool trace = std::getenv("MENU_PREVIEW_TRACE") != nullptr;
    for (int step = 0; step < 200 && at; ++step) {
        visited.insert(at);
        const auto it = focusable.find(at);
        if (trace) {
            std::printf("  %s: focus %08x %s \"%s\"\n", where, at, it != focusable.end() ? it->second.kind : "?",
                        it != focusable.end() ? it->second.text.c_str() : "");
        }
        if (it != focusable.end()) {
            const MenuSheet::Item item = it->second;
            const std::string kind = item.kind, before = ValueOf(st, item);
            if (kind == "switch" || kind == "checkbox" || kind == "button") {
                Press(st, w, h, frame, page, ImGuiKey_GamepadFaceDown);
            } else if (kind == "stepper") {
                Press(st, w, h, frame, page, ImGuiKey_GamepadDpadRight);
                if (ValueOf(st, item) == before) {
                    Press(st, w, h, frame, page, ImGuiKey_GamepadDpadLeft);
                }
            } else if (kind == "slider") {
                Press(st, w, h, frame, page, ImGuiKey_GamepadFaceDown);
                Press(st, w, h, frame, page, ImGuiKey_GamepadDpadRight);
                Press(st, w, h, frame, page, ImGuiKey_GamepadDpadRight);
                Press(st, w, h, frame, page, ImGuiKey_GamepadFaceDown);
            } else if (kind == "list") {
                Press(st, w, h, frame, page, ImGuiKey_GamepadFaceDown);
                for (int i = 0; i < 4; ++i) { // a list's first opening sizes itself before it takes the focus
                    Frame(st, w, h, frame, page);
                }
                Press(st, w, h, frame, page, ImGuiKey_GamepadDpadDown);
                Press(st, w, h, frame, page, ImGuiKey_GamepadFaceDown);
            }
            if (ValueOf(st, item) == before) {
                Fail(std::string(where) + ": the controller cannot change " + kind + " \"" + item.text + "\"");
            }
            if (Focused() != at) {
                Fail(std::string(where) + ": the focus left " + kind + " \"" + item.text + "\" when it was changed");
            }
        }
        Press(st, w, h, frame, page, ImGuiKey_GamepadDpadDown);
        const ImGuiID next = Focused();
        if (next == at || visited.count(next)) {
            break;
        }
        at = next;
    }
    for (const auto& [id, item] : focusable) {
        if (!visited.count(id)) {
            Fail(std::string(where) + ": the controller never reaches " + item.kind + " \"" + item.text + "\"");
        }
    }
    if (focusable.empty() && page != MenuRows::PageAbout) {
        Fail(std::string(where) + ": no row takes input");
    }
}

} // namespace

int main(int argc, char** argv) {
    const std::string folder = argc > 1 ? argv[1] : "";
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_HasGamepad;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    Lbp3Ui::LoadFonts(io);
    MenuSheet::SetTracker(&Record, nullptr);
    struct Size {
        int w, h;
    };
    // Full screens players use, ultrawides, and windowed odd sizes (the menu scales with the window's height).
    const Size sizes[] = {{1280, 720},  {1920, 1080}, {2560, 1440}, {3440, 1440}, {3840, 2160}, {5120, 1440},
                          {2560, 1080}, {1366, 768},  {1600, 900},  {1024, 768},  {1000, 720},  {800, 600},
                          {640, 480},   {1173, 659},  {1917, 1033}, {2543, 1391}, {1280, 1024}};
    int written = 0;
    for (const Size& size : sizes) {
        const float w = float(size.w), h = float(size.h);
        SetStyle(MenuSheet::ScaleFor(h));
        for (int page = 0; page < MenuRows::PageCount; ++page) {
            for (const bool pad : {true, false}) {
                State st;
                Frame(st, w, h, WorstFrame(page, pad), page); // twice: ImGui sizes windows on their first frame
                const std::vector<MenuSheet::Item> items = Frame(st, w, h, WorstFrame(page, pad), page);
                CheckItems(items, w, h, page, pad ? "controller" : "keyboard");
            }
            if (page == 0) {
                CheckStrip(w, h);
            }
            if (folder.empty()) {
                continue;
            }
            State st;
            st.focus_first = true;
            Frame(st, w, h, WorstFrame(page, true), page);
            Frame(st, w, h, WorstFrame(page, true), page);
            const std::vector<MenuSheet::Item> items = Frame(st, w, h, WorstFrame(page, true), page);
            (void)items;
            Canvas canvas{size.w, size.h, std::vector<float>(size_t(size.w) * size.h * 3, 0.42f)}; // plain grey
            Rasterize(canvas, ImGui::GetDrawData());
            const std::string path = folder + "/menu-" + std::to_string(size.w) + "x" + std::to_string(size.h) + "-" +
                                     MenuRows::PageKey(page) + ".png";
            if (!WritePng(canvas, path)) {
                Fail("writing " + path);
            } else {
                ++written;
            }
        }
    }
    // The controller reaches and changes every row, on every page (the sizes whose bodies scroll most and least).
    for (const Size& size : {Size{1920, 1080}, Size{1280, 720}, Size{800, 600}}) {
        SetStyle(MenuSheet::ScaleFor(float(size.h)));
        for (int page = 0; page < MenuRows::PageCount; ++page) {
            NavWalk(float(size.w), float(size.h), page);
        }
    }
    ImGui::DestroyContext();
    std::printf("menu-preview: %d sizes, %d PNGs, %d check(s) failed\n", int(sizeof(sizes) / sizeof(*sizes)), written,
                failures);
    return failures ? 1 : 0;
}
