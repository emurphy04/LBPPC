// SPDX-License-Identifier: GPL-2.0-or-later
#include "bbport_overlay.h"
#include "bbport_invite.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cfloat>
#include <chrono>
#include <string>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <mutex>

#ifdef _WIN32
#include <windows.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <cwchar>
#include <map>
#include <thread>
#include <type_traits>
#include <vector>
#else
#include <unistd.h> // sysconf (merge M-R7: the PC's total RAM)
#endif

#include <ctime>
#include <deque>
#include <thread>
#include <vector>
#include <SDL3/SDL.h>
#include "bbport_input_map.h" // lbp3 (merge M-R7): Button mapping, Players, Trophies, Recording, About pages
#include "bbport_menu_request.h" // lbppc (M-R13): opening the menu from another thread (the game's Settings screen)
#include "lbp3_png.h"
#include "lbp3_record.h"
#include "lbp3_runtime.h"
#include "bbport_process_memory.h"
#include "bbport_settings.h"
#include "lbppc_upscaling.h"
#include "bbport_fsr41_ui.h"
#include "lbp3_frame_rate.h"   // lbp3 (merge M-R6): LittleBigPlanet 3 PC's frame rate status and choices
#include "lbp3_menu_options.h"
#include "lbp3_freecam.h"
#include "lbp3_teleport.h"
#include "bbport_bug_report.h" // lbp3 (merge M-R8): their bug report, LBPPC's rules
#include "lbp3_display.h"      // lbp3 (merge M-R8): monitors and exclusive modes
#include "lbp3_drawdiff.h"     // lbp3 (merge M-R8): effect capture (F10)
#include "lbp3_ui_style.h"     // lbp3 (merge M-R8): their menu look
#include "lbp3_perf_stats.h"   // lbp3 (merge M-R9): their perf-stats sampler (driver VRAM, 3D engine)
#include "lbp3_window_fit.h"   // lbp3 (merge M-R9): the Display page's window sizes that fit
#include <cstring>
#include <filesystem>
#include "imgui.h"
#include "imgui_internal.h" // ImGui::RegisterUserTexture (merge M-R7: trophy pictures)
#include "imgui_impl_vulkan.h"
#include "bbport_menu_rows.h" // lbppc (M-R13): every row's words and state; the seven pages
#include "bbport_menu_skin.h" // lbppc (M-R13): the sheet looks (LBPPC's felt, their blueprint)
#include "bbport_menu_sheet.h" // lbppc (M-R17): the sheet's layout (top tab bar), shared with menu-preview
#include "osk_overlay.h"       // lbppc (rexyness/LBPPC#11): the on-screen keyboard, hosted here
#include <fstream>
#include <iterator>
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"

// DejaVu Sans (Cyrillic), embedded (third_party/fonts, Bitstream Vera license).
#ifdef _WIN32
asm(".section .rdata,\"dr\"\n"
    ".balign 16\n"
    ".global bb_font_ttf\n"
    "bb_font_ttf:\n"
    ".incbin \"" BB_FONT_PATH "\"\n"
    ".global bb_font_ttf_end\n"
    "bb_font_ttf_end:\n"
    ".text\n");
#else
asm(".section .rodata\n"
    ".balign 16\n"
    ".hidden bb_font_ttf\n"
    ".global bb_font_ttf\n"
    "bb_font_ttf:\n"
    ".incbin \"" BB_FONT_PATH "\"\n"
    ".hidden bb_font_ttf_end\n"
    ".global bb_font_ttf_end\n"
    "bb_font_ttf_end:\n"
    ".previous\n");
#endif
extern "C" const unsigned char bb_font_ttf[];
extern "C" const unsigned char bb_font_ttf_end[];

extern "C" void runtime_restart(void); // LBPPC-Game (probe.c)

namespace BbOverlay {

namespace {

std::mutex imgui_mutex; // the ImGui context: window thread (input) and present thread
std::atomic<bool> initialized{false}; // read by any thread (Ready)
std::atomic<bool> menu_open{false};
bool l3_down = false, r3_down = false, back_down = false, start_down = false;

// What opens the menu (the launcher's Controls page): BB_MENU_KEY, a key's name ("Insert", the
// default, "F10", ...) or "none"; BB_MENU_PAD, "l3+r3" (the default), "back+start" or "off".
SDL_Keycode MenuKey() {
    static const SDL_Keycode key = [] {
        const char* name = std::getenv("BB_MENU_KEY");
        if (!name || !*name) return SDLK_INSERT;
        if (!SDL_strcasecmp(name, "none")) return SDLK_UNKNOWN;
        const SDL_Keycode found = SDL_GetKeyFromName(name);
        return found != SDLK_UNKNOWN ? found : SDLK_INSERT;
    }();
    return key;
}
enum class MenuPad { Off, L3R3, BackStart };
MenuPad MenuPadCombo() {
    static const MenuPad combo = [] {
        const char* name = std::getenv("BB_MENU_PAD");
        if (name && !SDL_strcasecmp(name, "off")) return MenuPad::Off;
        if (name && !SDL_strcasecmp(name, "back+start")) return MenuPad::BackStart;
        return MenuPad::L3R3;
    }();
    return combo;
}
// "Insert / L3+R3", as the window title and the log name it.
std::string MenuOpeners() {
    std::string text = MenuKey() != SDLK_UNKNOWN ? SDL_GetKeyName(MenuKey()) : "";
    const MenuPad pad = MenuPadCombo();
    if (pad != MenuPad::Off) {
        text += text.empty() ? "" : " / ";
        text += pad == MenuPad::L3R3 ? "L3+R3" : "Select+Start";
    }
    return text.empty() ? "the launcher only" : text;
}
bool dirty = false; // settings changed while open: saved on close
// The on-screen keyboard (osk_overlay.h): up as of the last frame drawn (the window thread asks it with no lock), the
// click that closed it (its release is not the Create mouse's), and Enter / Esc held (imgui_mutex: it ignores them
// until they are let go).
std::atomic<bool> keyboard_live{false};
std::atomic<bool> keyboard_click_out{false};
bool enter_down = false, esc_down = false;
// Video memory warning (BbOverlay::Warn): text from the GPU thread, read by the present thread.
std::mutex warn_mutex;
std::string warn_headline;
std::string warn_detail;
float warn_fraction = -1.0f; ///< memory in use over the limit, or negative for no bar
std::chrono::steady_clock::time_point warn_until{};

// Video memory readout (SetVramUsage): written by the GPU thread's collector, read by the present
// thread.
std::atomic<u64> vram_used{0};
std::atomic<u64> vram_limit{0};
std::atomic<u64> vram_pressure{0};
std::atomic<u64> vram_critical{0};
std::atomic<u64> vram_card_free{0};

// CPU, GPU and RAM for the counter, sampled at a few Hz (the readings are syscalls, and none of
// the numbers moves between two frames). Negative: not known (yet, or not available).
struct SystemLoad {
    std::atomic<float> cpu{-1.0f}; ///< this process, % of the machine (all cores = 100 %)
    std::atomic<float> gpu{-1.0f}; ///< this process, % of the busiest 3D engine
    std::atomic<u64> ram{0};       ///< this process's working set
    std::atomic<u64> ram_free{0};  ///< the machine's available physical memory, 0: not known
};
// Leaked on purpose: the GPU sampler thread reads it while the process is shutting down.
SystemLoad& Load() {
    static SystemLoad* load = new SystemLoad;
    return *load;
}

#ifdef _WIN32
// This process's CPU time over wall time, as a share of the whole machine.
void SampleCpu() {
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) {
        return;
    }
    const u64 ticks = (u64(kernel.dwHighDateTime) << 32 | kernel.dwLowDateTime) +
                      (u64(user.dwHighDateTime) << 32 | user.dwLowDateTime);
    static u64 last_ticks = 0;
    static std::chrono::steady_clock::time_point last_time{};
    const auto now = std::chrono::steady_clock::now();
    if (last_ticks != 0 && now > last_time) {
        const double wall_us = std::chrono::duration<double, std::micro>(now - last_time).count();
        const double cpu_us = double(ticks - last_ticks) / 10.0; // FILETIME: 100 ns ticks
        const unsigned cores = std::max(1u, std::thread::hardware_concurrency());
        Load().cpu.store(float(100.0 * cpu_us / (wall_us * cores)), std::memory_order_relaxed);
    }
    last_ticks = ticks;
    last_time = now;
}

// Windows' per-process GPU Engine counters (the number Task Manager shows): the busiest of the
// process's engines. Opening the query and enumerating the instances is not free, so this runs on
// its own thread once a second, never on the present thread.
float QueryGpuLoad() {
    static PDH_HQUERY query{};
    static PDH_HCOUNTER counter{};
    static const bool ready = [&] {
        return PdhOpenQueryW(nullptr, 0, &query) == ERROR_SUCCESS &&
               PdhAddEnglishCounterW(query, L"\\GPU Engine(*)\\Utilization Percentage", 0,
                                     &counter) == ERROR_SUCCESS;
    }();
    if (!ready || PdhCollectQueryData(query) != ERROR_SUCCESS) {
        return -1.0f;
    }
    constexpr DWORD format = PDH_FMT_DOUBLE | PDH_FMT_NOCAP100;
    DWORD bytes = 0, count = 0;
    if (PdhGetFormattedCounterArrayW(counter, format, &bytes, &count, nullptr) != PDH_MORE_DATA) {
        return -1.0f;
    }
    static std::vector<BYTE> buffer;
    buffer.resize(bytes);
    auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buffer.data());
    if (PdhGetFormattedCounterArrayW(counter, format, &bytes, &count, items) != ERROR_SUCCESS) {
        return -1.0f;
    }
    // lbppc: the busiest engine, as Task Manager's GPU column. Not the 3D engine alone: NVIDIA's
    // laptop drivers run Vulkan graphics on "Graphics_1" (or a compute engine), and the 3D engine
    // then reads 0% however busy the GPU is.
    const std::wstring mine = L"pid_" + std::to_wstring(GetCurrentProcessId()) + L"_";
    std::map<std::wstring, double> engines; // "luid_..._eng_N_engtype_X": its utilization
    for (DWORD i = 0; i < count; ++i) {
        if (!items[i].szName || std::wcsncmp(items[i].szName, mine.c_str(), mine.size()) != 0) {
            continue;
        }
        engines[items[i].szName + mine.size()] += items[i].FmtValue.doubleValue;
    }
    double load = 0.0;
    for (const auto& [name, value] : engines) {
        load = std::max(load, value);
    }
    return float(std::min(load, 100.0));
}

// The machine's available physical memory: what Task Manager's "Available" shows (free plus
// standby). The RAM row's process figure alone reads as a leak.
u64 AvailableMemory() {
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    return GlobalMemoryStatusEx(&status) ? status.ullAvailPhys : 0;
}
u64 TotalMemory() { // lbp3 (merge M-R7)
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    return GlobalMemoryStatusEx(&status) ? status.ullTotalPhys : 0;
}

void StartGpuSampler() {
    static std::once_flag once;
    std::call_once(once, [] {
        // shortcut: runs until the process exits (nothing joins it), upgrade if the overlay ever
        // needs an orderly shutdown. Idle while the readout is switched off, so it costs nothing
        // for players who never enable it.
        std::thread([] {
            for (;;) {
                if (BbSettings::Get().show_gpu) {
                    Load().gpu.store(QueryGpuLoad(), std::memory_order_relaxed);
                }
                std::this_thread::sleep_for(std::chrono::seconds(1));
            }
        }).detach();
    });
}
#else
void SampleCpu() {}
u64 AvailableMemory() {
    return 0;
}
u64 TotalMemory() { // lbp3 (merge M-R7)
    const long pages = sysconf(_SC_PHYS_PAGES), size = sysconf(_SC_PAGESIZE);
    return pages > 0 && size > 0 ? u64(pages) * u64(size) : 0;
}
void StartGpuSampler() {}
#endif

// lbp3 (merge M-R9): their perf-stats sampler (lbp3_perf_stats.cpp, its own thread, 2 Hz) for the show_vram_driver /
// show_gpu_3d rows and the bug report's "perf now" line. Started once, only when one of those is wanted (nothing runs
// for a player who never turns them on). The counter takes a copy at most 4 times a second, so a frame costs one clock
// read: no lock, no string copy, no getenv.
const Vulkan::Instance* perf_instance = nullptr; // Init
std::atomic<bool> perf_started{false};
void StartPerfStats() {
    if (!perf_started.load(std::memory_order_relaxed) && perf_instance) {
        perf_started = true;
        Lbp3PerfStats::Start(*perf_instance);
    }
}
const Lbp3PerfStats::Sample& PerfNow() { // present thread
    static Lbp3PerfStats::Sample sample;
    static std::chrono::steady_clock::time_point next{};
    StartPerfStats();
    if (const auto now = std::chrono::steady_clock::now(); now >= next) {
        next = now + std::chrono::milliseconds(250);
        sample = Lbp3PerfStats::Latest();
    }
    return sample;
}
// The bug report's line (BbBugReport::SetPerfLine): their GPU / CPU / RAM / VRAM items on one line.
// Called on the report's own thread: when bug_report was only just turned on, it waits (at most 1.5 s) for the
// sampler's second sample (the CPU figure needs two).
std::string PerfLine() {
    StartPerfStats();
    namespace P = Lbp3PerfStats;
    P::Sample sample = P::Latest();
    for (int i = 0; i < 30 && sample.cpu_percent < 0.0f; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        sample = P::Latest();
    }
    return P::Format(sample, P::Gpu | P::Cpu | P::Ram | P::Vram, true);
}

// The frame-time graph (NotePresent writes, FpsCounter reads, both on the present thread).
constexpr size_t FrameHistorySize = 240; ///< about four seconds at 60 Hz
std::array<float, FrameHistorySize> frame_history{};
size_t frame_history_count = 0;
size_t frame_history_next = 0;
// lbppc: the game's own frames for the graph (NoteGameFrame, on the GPU thread). Read by the present
// thread without a lock: a sample read while it is written is one point of a statistics graph.
std::array<float, FrameHistorySize> game_history{};
std::atomic<size_t> game_history_count{0};
std::atomic<size_t> game_history_next{0};
std::atomic<float> game_ms_avg{0.0f};

// The counter's values in plain grey when the player turned its colours off (counter_colors=0).
constexpr ImVec4 PlainValue{0.80f, 0.80f, 0.80f, 1.0f};
bool PlainCounter() {
    return !BbSettings::Get().counter_colors.load(std::memory_order_relaxed);
}

// Green while the frame rate can keep up with a display, amber down to the game's 30 FPS floor,
// red below it. The numbers mean the same thing however the game is capped.
ImVec4 PaceColor(float frame_ms) {
    if (PlainCounter()) {
        return PlainValue;
    }
    if (frame_ms <= 20.0f) {
        return ImVec4(0.55f, 0.95f, 0.55f, 1.0f);
    }
    if (frame_ms <= 33.5f) {
        return ImVec4(1.00f, 0.82f, 0.45f, 1.0f);
    }
    return ImVec4(1.00f, 0.45f, 0.40f, 1.0f);
}

// A load in percent: amber from `amber`, red from `red`.
ImVec4 LoadColor(float percent, float amber, float red) {
    if (PlainCounter()) {
        return PlainValue;
    }
    if (percent >= red) {
        return ImVec4(1.00f, 0.45f, 0.40f, 1.0f);
    }
    if (percent >= amber) {
        return ImVec4(1.00f, 0.82f, 0.45f, 1.0f);
    }
    return ImVec4(0.55f, 0.95f, 0.55f, 1.0f);
}

// Video memory against the collector's own marks: the colours then mean what the collector does
// (green: room, amber: evicting, red: evicting aggressively).
ImVec4 VramColor(u64 used, u64 pressure, u64 critical) {
    if (PlainCounter()) {
        return PlainValue;
    }
    if (critical != 0 && used >= critical) {
        return ImVec4(1.00f, 0.45f, 0.40f, 1.0f);
    }
    if (pressure != 0 && used >= pressure) {
        return ImVec4(1.00f, 0.82f, 0.45f, 1.0f);
    }
    return ImVec4(0.55f, 0.95f, 0.55f, 1.0f);
}
float base_scale = 1.0f;
// lbp3 (merge M-R6): the menu page selected on the next menu frame (opening the menu, the menu file's tab=), or -1.
std::atomic<int> wanted_page{-1};

// Present rate for the FPS counter.
std::chrono::steady_clock::time_point last_present{};
float frame_ms_avg = 0.0f, last_present_ms = 0.0f;

// imgui_mutex held (it touches ImGui's IO). `why`: who opened it, for the log (M-R13: "Menu: opened (game menu)").
void SetOpen(bool value, const char* why = nullptr) {
    if (menu_open.exchange(value) == value) {
        return;
    }
    if (value) {
        std::printf("Menu: opened (%s)\n", why ? why : "key");
    } else {
        std::printf("Menu: closed\n");
    }
    std::fflush(stdout);
    ImGui::GetIO().MouseDrawCursor = value;
    if (value && wanted_page < 0) {
        // lbp3 (merge M-R6): the last page; M-R13: of the seven (older builds' numbers mapped).
        wanted_page = MenuRows::PageFromSaved(BbSettings::Get().menu_tab.load());
    }
    if (!value && dirty) {
        dirty = false;
        BbSettings::Save();
    }
}

ImGuiKey KeyFromSdl(SDL_Keycode key) {
    switch (key) {
    case SDLK_TAB: return ImGuiKey_Tab;
    case SDLK_LEFT: return ImGuiKey_LeftArrow;
    case SDLK_RIGHT: return ImGuiKey_RightArrow;
    case SDLK_UP: return ImGuiKey_UpArrow;
    case SDLK_DOWN: return ImGuiKey_DownArrow;
    case SDLK_PAGEUP: return ImGuiKey_PageUp;
    case SDLK_PAGEDOWN: return ImGuiKey_PageDown;
    case SDLK_HOME: return ImGuiKey_Home;
    case SDLK_END: return ImGuiKey_End;
    case SDLK_DELETE: return ImGuiKey_Delete;
    case SDLK_BACKSPACE: return ImGuiKey_Backspace;
    case SDLK_SPACE: return ImGuiKey_Space;
    case SDLK_RETURN: return ImGuiKey_Enter;
    case SDLK_KP_ENTER: return ImGuiKey_KeypadEnter;
    case SDLK_ESCAPE: return ImGuiKey_Escape;
    case SDLK_LCTRL: return ImGuiKey_LeftCtrl;
    case SDLK_RCTRL: return ImGuiKey_RightCtrl;
    case SDLK_LSHIFT: return ImGuiKey_LeftShift;
    case SDLK_RSHIFT: return ImGuiKey_RightShift;
    case SDLK_LALT: return ImGuiKey_LeftAlt;
    case SDLK_RALT: return ImGuiKey_RightAlt;
    case SDLK_Q: return ImGuiKey_Q; // merge M-R9: their sheet layout's page keys (Q / E)
    case SDLK_E: return ImGuiKey_E;
    default: return ImGuiKey_None;
    }
}

ImGuiKey KeyFromGamepad(u8 button) {
    switch (button) {
    case SDL_GAMEPAD_BUTTON_SOUTH: return ImGuiKey_GamepadFaceDown;
    case SDL_GAMEPAD_BUTTON_EAST: return ImGuiKey_GamepadFaceRight;
    case SDL_GAMEPAD_BUTTON_WEST: return ImGuiKey_GamepadFaceLeft;
    case SDL_GAMEPAD_BUTTON_NORTH: return ImGuiKey_GamepadFaceUp;
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return ImGuiKey_GamepadDpadUp;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return ImGuiKey_GamepadDpadDown;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return ImGuiKey_GamepadDpadLeft;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return ImGuiKey_GamepadDpadRight;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return ImGuiKey_GamepadL1;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return ImGuiKey_GamepadR1;
    case SDL_GAMEPAD_BUTTON_START: return ImGuiKey_GamepadStart;
    case SDL_GAMEPAD_BUTTON_BACK: return ImGuiKey_GamepadBack;
    default: return ImGuiKey_None;
    }
}

float PixelDensity(SDL_WindowID id) {
    SDL_Window* window = SDL_GetWindowFromID(id);
    const float density = window ? SDL_GetWindowPixelDensity(window) : 1.0f;
    return density > 0.0f ? density : 1.0f;
}

// Marks the settings dirty when a widget changed them.
template <typename T>
void Store(std::atomic<T>& target, T value, bool changed) {
    if (changed) {
        target = value;
        dirty = true;
    }
}

// lbp3 (merge M-R9): LittleBigPlanet 3 PC's page layout (look "craft, sidebar", menu_style 3): Menu() sets this while
// it draws the pages in their sheet, and the helpers below then draw their widgets (switches, paper section labels).
bool sheet_active = false;
int sheet_page = 0; // the page the sidebar shows
bool stitched_active = false; // M-R13: the LBPPC look's sheet is being drawn (its widgets, the description strip)
bool focus_first_row = false; // M-R13: the LBPPC look puts the focus on the page's first row (MenuRows::FocusRule)

// M-R13: the LBPPC look's description strip shows the row under the pointer or the controller's focus: its
// description and status (Describe), or a Hint's text. Filled while the page is drawn, shown by EndSheet; the last one
// stays when nothing is under the cursor, so the strip does not flicker.
struct StripText {
    std::string description;
    MenuRows::Status status{MenuRows::State::Info, ""};
    bool set = false;
};
StripText strip_now, strip_shown;
bool last_widget_hot = false;   // the switch or stepper drawn last was hovered or focused (Describe / Hint follow it)
MenuRows::Values menu_values;   // this frame's (Menu): what the rows' states depend on
bool ItemHot() {
    const bool hot = last_widget_hot || ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) ||
                     ImGui::IsItemFocused();
    last_widget_hot = false;
    return hot;
}

// Their on/off switch (lbp3_overlay.cpp Toggle), keyboard / gamepad navigable like a button. M-R13: drawn by the skin
// (bbport_menu_skin.cpp), in the LBPPC look's colours while that look is drawn.
bool Toggle(const char* id, bool* value) {
    const bool pressed = MenuSkin::Switch(id, value, base_scale, stitched_active);
    last_widget_hot = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) || ImGui::IsItemFocused();
    return pressed;
}

// A section heading: their small paper label stuck on the blueprint in the sheet layout, LBPPC's separator otherwise.
void PageSection(const char* title) {
    if (!sheet_active) {
        ImGui::SeparatorText(title);
        return;
    }
    const float k = base_scale;
    if (stitched_active) { // M-R13: a small paper sticker on the felt
        ImGui::Dummy(ImVec2(0.0f, 12.0f * k));
        ImVec2 size;
        MenuSkin::SectionSticker(ImGui::GetWindowDrawList(), ImGui::GetCursorScreenPos(), title, k, &size);
        ImGui::Dummy(ImVec2(size.x + 8.0f * k, size.y + 6.0f * k));
        return;
    }
    ImGui::Dummy(ImVec2(0.0f, 12.0f * k));
    const float font_size = (Lbp3Ui::SmallSize + 2.0f) * k;
    const ImVec2 text = Lbp3Ui::Craft::TextSize(Lbp3Ui::Display(), font_size, title);
    const ImVec2 size(text.x + 26.0f * k, text.y + 10.0f * k);
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const ImVec2 center(pos.x + size.x * 0.5f + 4.0f * k, pos.y + size.y * 0.5f);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    constexpr float tilt = -1.5f * 3.14159265f / 180.0f;
    Lbp3Ui::Craft::Sticker(draw, center, size, tilt, 8.0f * k, Lbp3Ui::Craft::Paper, Lbp3Ui::Craft::White, 2.5f * k,
                           ImVec2(3.0f * k, 4.0f * k), IM_COL32(0, 0, 0, 70));
    Lbp3Ui::Craft::TextTurned(draw, Lbp3Ui::Display(), font_size, center, Lbp3Ui::Craft::DenimDark, title, tilt);
    ImGui::Dummy(ImVec2(size.x + 8.0f * k, size.y + 6.0f * k));
}

void Checkbox(const char* label, std::atomic<bool>& value) {
    bool v = value;
    bool changed = false;
    if (stitched_active) { // M-R13: one setting per line, the label left, the switch right (M-R17: MenuSheet's row)
        changed = MenuSheet::SwitchRow(label, &v);
        last_widget_hot = MenuSheet::RowHot();
    } else if (sheet_active) { // merge M-R9: their switch, the label after it
        ImGui::PushID(label);
        changed = Toggle("##switch", &v);
        ImGui::PopID();
        ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(label, std::strstr(label, "##"));
    } else {
        changed = ImGui::Checkbox(label, &v);
    }
    Store(value, v, changed);
}

void Slider(const char* label, std::atomic<float>& value, float lo, float hi) {
    float v = value;
    const bool changed = ImGui::SliderFloat(label, &v, lo, hi, "%.2f");
    Store(value, v, changed);
}

void Hint(const char* text) {
    if (stitched_active) { // M-R13: the description strip, not a "(?)" (a controller cannot point at one)
        if (ItemHot()) {
            strip_now = {text, {MenuRows::State::Info, ""}, true};
        }
        return;
    }
    last_widget_hot = false;
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::BeginItemTooltip()) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30.0f);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

// M-R13: a row of the table (bbport_menu_rows.cpp): its description and what its state is now ("Applies at once",
// "After a restart", why it is greyed), in the strip (LBPPC look) or the "(?)" tooltip (the other looks).
void Describe(MenuRows::Id id) {
    const MenuRows::Row& row = MenuRows::Get(id);
    MenuRows::Status status = row.status(menu_values);
    if (stitched_active) {
        if (ItemHot()) {
            strip_now = {row.description, std::move(status), true};
        }
        return;
    }
    std::string text = row.description;
    if (!status.text.empty()) {
        text += "\n\n" + status.text;
    }
    Hint(text.c_str());
}
// The strip only (LBPPC look): for items where the other looks show no "(?)" (table cells, button pairs).
void StripOnly(MenuRows::Id id) {
    if (stitched_active) {
        Describe(id);
    } else {
        last_widget_hot = false;
    }
}
// A switch row of the table: its label, its description; greyed when the table says it cannot change now.
void RowCheckbox(MenuRows::Id id, std::atomic<bool>& value) {
    const bool greyed = MenuRows::StatusOf(id, menu_values).state == MenuRows::State::Greyed;
    ImGui::BeginDisabled(greyed);
    Checkbox(MenuRows::Get(id).label, value);
    ImGui::EndDisabled();
    Describe(id);
}

/// The presented frame rate; with frame generation adding frames also the game's own rate,
/// which is what the GPU's load (resolution, upscaler) changes. The total follows the game's
/// FPS cap times the multiplier while the GPU keeps up.
extern u32 output_width, output_height; // the presented size (defined below)
// lbppc: the size LBP3 draws at (LBPPC_RENDER_RES, run.py; 1920x1080 without it) and whether FSR 1 scales it
// to the window (BB_FSR1: the launcher's Upscaling; only when the window is larger).
void GameSize(u32& w, u32& h) {
    static const auto size = [] {
        unsigned gw = 1920, gh = 1080;
        if (const char* spec = std::getenv("LBPPC_RENDER_RES")) std::sscanf(spec, "%ux%u", &gw, &gh);
        return std::pair<u32, u32>{gw, gh};
    }();
    w = size.first;
    h = size.second;
}
bool Fsr1On() {
    static const bool on = [] {
        const char* env = std::getenv("BB_FSR1");
        return env && env[0] == '1';
    }();
    return on;
}

std::string FpsText() {
    const auto& s = BbSettings::Get();
    const float shown = frame_ms_avg > 0.0f ? 1000.0f / frame_ms_avg : 0.0f;
    char text[96];
    const int generated = s.frame_gen != BbSettings::FrameGenOff ? s.frame_gen_now.load() : 0;
    if (generated > 0 && s.game_fps > 0.0f) {
        std::snprintf(text, sizeof(text), "%.0f FPS (game %.0f, frame gen %dx)", shown,
                      s.game_fps.load(), int(shown / s.game_fps + 0.5f));
    } else {
        std::snprintf(text, sizeof(text), "%.0f FPS", shown);
    }
    return text;
}

bool IsFsr41(int upscaler) {
    return upscaler == BbSettings::UpscalerFsr411 || upscaler == BbSettings::UpscalerFsr412;
}
struct Fsr41Route { int version, backend; const char* title; const char* method; int hint; };
static constexpr Fsr41Route Fsr41Routes[] = {
    {BbSettings::UpscalerFsr412, 0, "FSR 4.1.2 - AMD Vulkan", "AMD Vulkan", Fsr41Ui::Hint412Vk},
    {BbSettings::UpscalerFsr412, 1, "FSR 4.1.2 - AMD DX12", "AMD DX12", Fsr41Ui::Hint412Dx},
    {BbSettings::UpscalerFsr411, 1, "FSR 4.1.1 - AMD DX12", "AMD DX12", Fsr41Ui::Hint411Dx},
    {BbSettings::UpscalerFsr411, 0, "FSR 4.1.1 - Vulkan (fsr4vk)", "Vulkan (fsr4vk)", Fsr41Ui::Hint411Vk},
};
bool AnyFsr41() {
    const auto& s=BbSettings::Get();
    for(const auto& route:Fsr41Routes) if(s.FsrMethodSupported(route.version,route.backend)) return true;
    return false;
}
void Fsr41Settings() {
    auto& s=BbSettings::Get();
    const float max_width=std::max(300.f, ImGui::GetMainViewport()->WorkSize.x-60.f*base_scale);
    ImGui::SetNextWindowSize(ImVec2(std::min(420.f*base_scale,max_width),0), ImGuiCond_Appearing);
    const std::string title=std::string(Fsr41Ui::Text(Fsr41Ui::Settings))+"###FSR41Settings";
    if(!ImGui::BeginPopupModal(title.c_str(),nullptr,ImGuiWindowFlags_AlwaysAutoResize|ImGuiWindowFlags_NoTitleBar)) return;
    ImGui::TextUnformatted(Fsr41Ui::Text(Fsr41Ui::Settings));
    ImGui::Spacing();
    if(ImGui::BeginTable("FSR41Methods",2,ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Method",ImGuiTableColumnFlags_WidthStretch,1.1f);
        ImGui::TableSetupColumn("Support",ImGuiTableColumnFlags_WidthStretch,1.f);
        for(const auto& route:Fsr41Routes) {
            if ((route.backend==0 && route.version==BbSettings::UpscalerFsr412) ||
                (route.backend==1 && route.version==BbSettings::UpscalerFsr411)) {
                ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0);
                ImGui::TextDisabled("FSR %s",route.version==BbSettings::UpscalerFsr412 ? "4.1.2" : "4.1.1");
            }
            const bool ready=s.FsrMethodSupported(route.version,route.backend);
            const bool selected=s.upscaler==route.version && s.fsr411_backend==route.backend;
            int status=ready ? 0 : s.fsr41_status[route.version==BbSettings::UpscalerFsr412][route.backend].load();
            if(status<0 || status>8 || (!ready && status==0)) status=5;
            ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0);
            if(selected) ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0,IM_COL32(45,42,34,255));
            ImGui::BeginDisabled(!ready);
            const std::string label=std::string(route.method)+"###"+route.title;
            if(ImGui::RadioButton(label.c_str(),selected)) {
                Store(s.fsr41_version,route.version,true);
                Store(s.fsr411_backend,route.backend,true);
                Store(s.upscaler,route.version,true);
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::PushID(route.title);
            ImGui::SmallButton("(i)");
            if(ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal) || ImGui::IsItemFocused()) {
                ImGui::BeginTooltip();
                ImGui::PushTextWrapPos(ImGui::GetFontSize()*30.f);
                ImGui::TextUnformatted(Fsr41Ui::Text(route.hint));
                ImGui::PopTextWrapPos();
                ImGui::EndTooltip();
            }
            ImGui::PopID();
            ImGui::TableSetColumnIndex(1);
            const ImVec4 color=status==0 ? ImVec4(.47f,.74f,.57f,1) :
                status==1 ? ImVec4(.88f,.47f,.44f,1) :
                status==5 || status==6 || status==8 ? ImVec4(.54f,.55f,.56f,1) : ImVec4(.85f,.64f,.25f,1);
            ImGui::PushTextWrapPos();
            ImGui::TextColored(color,"%s",Fsr41Ui::Text(Fsr41Ui::Supported+status));
            ImGui::PopTextWrapPos();
        }
        ImGui::EndTable();
    }
    ImGui::Spacing();
    if(ImGui::Button(Fsr41Ui::Text(Fsr41Ui::Close))) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

// lbp3 (merge M-R6): the menu's pages. M-R13 (design D, decision 5): seven pages for every look (MenuRows): Frame
// rate, Display (with the old Picture page's rows), Controls (with Players), Counter, Game (Trophies, the save list,
// Discord, mute, the menu look), Capture (Recording, the free camera and teleport, bug hunting), About. lbppc.ini
// menu_tab holds MenuRows::SavedFromPage; older builds' ten page numbers open the page that holds their rows.
using MenuRows::PageCount;
using MenuRows::PageFrameRate;
using MenuRows::PageDisplay;
using MenuRows::PageControls;
using MenuRows::PageCounter;
using MenuRows::PageGame;
using MenuRows::PageCapture;
using MenuRows::PageAbout;
// The old Picture page's block in Menu() (the upscaler's rows) now ends the Display page: BeginPage(PagePicture) is
// the Display page, whose own rows (DisplayRows) BeginPage draws first.
constexpr int PagePicture = PageDisplay;
int CurrentPage() {
    return MenuRows::PageFromSaved(BbSettings::Get().menu_tab.load());
}

// lbp3 (merge M-R8): their tab icons (lbp3_ui_style.h) in front of the page names with their look.
const char* PageIcon(int page) {
    static constexpr const char* icons[PageCount] = {ICON_PERFORMANCE, ICON_DISPLAY,   ICON_CONTROLS, ICON_OVERLAY,
                                                     ICON_GAME,        ICON_RECORDING, ICON_ABOUT};
    return icons[std::clamp(page, 0, PageCount - 1)];
}
int applied_style_for_tabs(); // below (UpdateStyle's choice)
void DisplayRows();           // below

bool BeginPage(int page) {
    const int wanted = wanted_page.load();
    if (sheet_active) { // merge M-R9: their sidebar chose the page (Menu)
        if (page != sheet_page) {
            return false;
        }
    } else {
        // "###key": the same tab whichever look labels it. Frame rate leads (the Display page's block comes first in
        // Menu(), where the old Picture page was).
        const std::string label = (applied_style_for_tabs() > BbSettings::MenuStyleLbppc
                                       ? std::string(PageIcon(page)) + "  " + MenuRows::PageName(page)
                                       : std::string(MenuRows::PageName(page))) +
                                  "###" + MenuRows::PageKey(page);
        ImGuiTabItemFlags flags = wanted == page ? ImGuiTabItemFlags_SetSelected : 0;
        if (page == PageFrameRate) {
            flags |= ImGuiTabItemFlags_Leading;
        }
        if (!ImGui::BeginTabItem(label.c_str(), nullptr, flags)) {
            return false;
        }
    }
    auto& s = BbSettings::Get();
    if (wanted < 0 && CurrentPage() != page) {
        s.menu_tab = MenuRows::SavedFromPage(page);
        dirty = true;
    }
    static int logged = -1; // which page is shown, once per change (R2: every page opened)
    if (logged != page) {
        logged = page;
        std::printf("Menu: page %s\n", MenuRows::PageKey(page));
        std::fflush(stdout);
    }
    if (focus_first_row) { // M-R13: the first focusable row after this takes the controller's focus
        focus_first_row = false;
        ImGui::SetKeyboardFocusHere();
        // M-R17: the focus shows at once, and the first Cross presses the row (with the cursor hidden, ImGui spends
        // the first press on showing it: found by menu-preview's controller walk).
        ImGui::SetNavCursorVisible(true);
    }
    if (page == PageDisplay) {
        DisplayRows(); // the window first, then the Picture rows (Menu)
    }
    return true;
}
void EndPage() {
    if (!sheet_active) {
        ImGui::EndTabItem();
    }
}

// lbp3 F119 (merge M-R6; their FrameRateRows): THE frame rate setting, with their choices and status line.
void FrameRateRows() {
    namespace O = Lbp3Options;
    auto& s = BbSettings::Get();
    const Lbp3FrameRate::Status st = Lbp3FrameRate::Get();
    const double display_hz = std::max(st.display_hz, 1.0);
    const int limit = s.frame_rate_limit;
    PageSection("Frame rate");
    const bool online = BbSettings::FrameRateOnline();
    static bool custom_open = false;
    const std::vector<O::Option> options = O::FrameRateOptions(display_hz, st.vsync);
    int current = O::FrameRateIndex(options, limit);
    if (custom_open) {
        current = int(options.size()) - 1;
    }
    ImGui::BeginDisabled(online);
    // M-R13 (0.2.0): online runs the chosen rate by default; only LBPPC_60FPS_ONLINE=0 holds online sessions at 30.
    const std::string preview = online ? std::string("30 (online, LBPPC_60FPS_ONLINE=0)")
                                       : options[current].value == O::FrameRateCustom
                                             ? "Custom (" + std::to_string(limit) + ")"
                                             : options[current].label;
    if (ImGui::BeginCombo(O::FrameRateName, preview.c_str())) {
        for (int i = 0; i < int(options.size()); ++i) {
            if (ImGui::Selectable(options[i].label.c_str(), i == current) && i != current) {
                BbSettings::ForgetSlowStart(); // lbp3 (merge M-R7): the player's choice wins at the next start
                custom_open = options[i].value == O::FrameRateCustom;
                if (!custom_open) {
                    BbSettings::SetFrameRateLimit(options[i].value);
                } else if (limit <= 30) {
                    BbSettings::SetFrameRateLimit(std::min(72, std::max(int(display_hz + 0.5), 31)));
                }
                dirty = true;
            }
            if (i == current) {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }
    Describe(MenuRows::FrameRate); // M-R13 (was O::FrameRateHelp): with whether it applies now or after a restart
    if (!online && options[current].value == O::FrameRateCustom) {
        int edit = limit > 30 ? limit : 72;
        if (ImGui::InputInt(O::CustomLimitName, &edit, 1, 10, ImGuiInputTextFlags_EnterReturnsTrue)) {
            BbSettings::SetFrameRateLimit(std::clamp(edit, 31, 1000));
            dirty = true;
        }
        Describe(MenuRows::CustomLimit);
    }
    ImGui::EndDisabled();
    if (s.slow_start_30) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextDisabled("Started at 30: the last session with extra frames ran the game under 25 steps a second on "
                            "this PC. Choosing a frame rate here uses it from the next start.");
        ImGui::PopTextWrapPos();
    }
    if (online) {
        ImGui::TextDisabled("Online games are held at 30 by LBPPC_60FPS_ONLINE=0 (beta.env). Without it they run at the "
                            "frame rate chosen here.");
    } else if (BbSettings::FrameRateNeedsRestart()) {
        // merge M-R11: the session keeps the mode it started in (30, frame generation as it was) until the restart.
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "Restart the game to apply the new frame rate.");
        ImGui::TextDisabled(BbSettings::NeverBoth() && s.frame_gen != BbSettings::FrameGenOff
                                ? "Until then it stays at 30 fps with frame generation; frame generation is off "
                                  "after the restart."
                                : "Until then the game draws 30 fps.");
        ImGui::PopTextWrapPos();
    } else if (limit != BbSettings::FrameRateOriginal) {
        ImGui::TextDisabled("%s; %.0f fps now", st.state_text, st.measured_fps);
    }
    if (BbSettings::NeverBoth()) { // LBPPC_60FPS_WITH_FG=0
        ImGui::TextDisabled("Frame generation and the game's extra frames: choosing one turns the other off.");
    } else if (limit != BbSettings::FrameRateOriginal && s.frame_gen != BbSettings::FrameGenOff) {
        ImGui::TextDisabled("Frame generation adds its frames between the ones the game draws.");
    }
}

// lbp3 (merge M-R6; their Display tab, live part): the window mode and the windowed size, applied by the window thread.
void DisplayRows() {
    auto& s = BbSettings::Get();
    PageSection("Window");
    static constexpr const char* modes[] = {"Windowed", "Borderless (fullscreen window)", "Exclusive fullscreen"};
    int mode = std::clamp(s.display_mode.load(), 0, 2);
    if (ImGui::Combo("Display mode", &mode, modes, 3) && mode != s.display_mode) {
        s.display_mode = mode;
        ++s.display_request;
    }
    Describe(MenuRows::DisplayMode); // M-R13: "For this session" (not saved, by design)
    // lbp3: PT3B-CLAMP (merge M-R9; their window size list, Lbp3Options::WindowSizeOptions): the presets that fit the
    // window's monitor (work area minus the window frame, lbp3_window_fit), "Fits the screen" for the biggest, the
    // current size as "(custom)" when it is none of them. Pixels, as the window thread applies them.
    const Lbp3Display::State display = Lbp3Display::Snapshot();
    Lbp3Options::Size fit{};
    if (!display.monitors.empty()) {
        const auto& here = display.monitors[std::clamp(display.window_monitor, 0, int(display.monitors.size()) - 1)];
        fit = {here.fit_width, here.fit_height};
    }
    const bool sized = s.windowed_width > 0 && s.windowed_height > 0; // 0: started fullscreen, no windowed size yet
    const Lbp3Options::WindowSizeList sizes = Lbp3Options::WindowSizeOptions(
        fit, sized ? Lbp3Options::Size{s.windowed_width.load(), s.windowed_height.load()} : Lbp3Options::Size{1920, 1080});
    ImGui::BeginDisabled(mode != 0);
    if (ImGui::BeginCombo("Window size", sizes.labels[sizes.current].c_str())) {
        for (int i = 0; i < int(sizes.sizes.size()); ++i) {
            if (ImGui::Selectable(sizes.labels[i].c_str(), i == sizes.current) && i != sizes.current) {
                s.windowed_width = sizes.sizes[i].w;
                s.windowed_height = sizes.sizes[i].h;
                ++s.display_request;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    Describe(MenuRows::WindowSize);
    // lbp3 (merge M-R8; their Display tab): the monitor and the exclusive fullscreen mode, from the list the window
    // thread publishes (lbp3_display.h).
    if (!display.monitors.empty()) {
        const int shown = std::clamp(s.monitor >= 0 ? s.monitor.load() : display.window_monitor, 0,
                                     int(display.monitors.size()) - 1);
        const auto monitor_label = [](const Lbp3Display::Monitor& m, int index) {
            char label[160];
            std::snprintf(label, sizeof(label), "%d: %s (%d x %d, %.0f Hz)%s", index + 1, m.name.c_str(), m.width,
                          m.height, m.refresh_mhz / 1000.0, m.primary ? ", main" : "");
            return std::string(label);
        };
        if (ImGui::BeginCombo("Monitor", monitor_label(display.monitors[shown], shown).c_str())) {
            for (int i = 0; i < int(display.monitors.size()); ++i) {
                if (ImGui::Selectable(monitor_label(display.monitors[i], i).c_str(), i == shown) && i != shown) {
                    s.monitor = i;
                    s.fullscreen_width = s.fullscreen_height = s.fullscreen_refresh_mhz = 0; // that monitor's own
                    ++s.display_request;
                }
            }
            ImGui::EndCombo();
        }
        Describe(MenuRows::Monitor);
        const auto& modes_here = display.monitors[shown].modes;
        char mode_preview[64] = "Desktop mode";
        if (s.fullscreen_width > 0) {
            std::snprintf(mode_preview, sizeof(mode_preview), "%d x %d, %.2f Hz", s.fullscreen_width.load(),
                          s.fullscreen_height.load(), s.fullscreen_refresh_mhz / 1000.0);
        }
        ImGui::BeginDisabled(mode != 2);
        if (ImGui::BeginCombo("Exclusive mode", mode_preview)) {
            if (ImGui::Selectable("Desktop mode", s.fullscreen_width == 0)) {
                s.fullscreen_width = s.fullscreen_height = s.fullscreen_refresh_mhz = 0;
                ++s.display_request;
            }
            for (const Lbp3Display::Mode& m : modes_here) {
                char label[64];
                std::snprintf(label, sizeof(label), "%d x %d, %.2f Hz", m.width, m.height, m.refresh_mhz / 1000.0);
                const bool current = m.width == s.fullscreen_width && m.height == s.fullscreen_height &&
                                     m.refresh_mhz == s.fullscreen_refresh_mhz;
                if (ImGui::Selectable(label, current) && !current) {
                    s.fullscreen_width = m.width;
                    s.fullscreen_height = m.height;
                    s.fullscreen_refresh_mhz = m.refresh_mhz;
                    ++s.display_request;
                }
            }
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
        Describe(MenuRows::ExclusiveMode);
    }
    // lbppc: V-Sync (lbppc.ini vsync): the presenter recreates the swapchain with the new present mode on its next frame.
    // Greyed (and shown as it is) while VRR or BB_PRESENT_MODE decides.
    if (menu_values.vsync_fixed) {
        std::atomic<bool> shown{BbSettings::VsyncOn()};
        RowCheckbox(MenuRows::VSync, shown);
    } else {
        RowCheckbox(MenuRows::VSync, s.vsync);
    }
    ImGui::TextDisabled("Now: %s, shown at %u x %u", modes[std::clamp(s.display_applied.load(), 0, 2)], output_width,
                        output_height);
}

// lbppc: the fire sliders (lbppc.ini fire_*; lbppc_fluid_cpu.cpp applies them on the simulation's next step).
void FireRow(MenuRows::Id id, std::atomic<float>& value, float lo, float hi, const char* format) {
    float v = value;
    if (ImGui::SliderFloat(MenuRows::Get(id).label, &v, lo, hi, format, ImGuiSliderFlags_AlwaysClamp)) {
        Store(value, v, true);
    }
    Describe(id);
}
void FireRows() {
    auto& s = BbSettings::Get();
    PageSection("Fire and wind");
    RowCheckbox(MenuRows::FireTuning, s.fire_tuning);
    ImGui::BeginDisabled(!s.fire_tuning);
    FireRow(MenuRows::FireSpeed, s.fire_speed, 0.25f, 2.0f, "%.2fx");
    FireRow(MenuRows::FireWind, s.fire_wind, -2.0f, 2.0f, "%.2f");
    FireRow(MenuRows::FireRise, s.fire_rise, 0.0f, 2.0f, "%.2fx");
    FireRow(MenuRows::FireCooling, s.fire_cooling, 0.25f, 4.0f, "%.2fx");
    FireRow(MenuRows::FireLength, s.fire_length, 0.1f, 2.0f, "%.2fx");
    FireRow(MenuRows::FireAmount, s.fire_amount, 0.1f, 2.0f, "%.2fx");
    FireRow(MenuRows::FireBrightness, s.fire_brightness, 0.0f, 2.0f, "%.2fx");
    if (ImGui::Button("LBPPC's fire")) { // the defaults
        using D = std::remove_reference_t<decltype(s)>::FireDefaults;
        Store(s.fire_speed, D::speed, true);
        Store(s.fire_wind, D::wind, true);
        Store(s.fire_rise, D::rise, true);
        Store(s.fire_cooling, D::cooling, true);
        Store(s.fire_length, D::length, true);
        Store(s.fire_amount, D::amount, true);
        Store(s.fire_brightness, D::brightness, true);
    }
    ImGui::SameLine();
    if (ImGui::Button("The game's own fire")) {
        for (auto* v : {&s.fire_speed, &s.fire_rise, &s.fire_cooling, &s.fire_length, &s.fire_amount,
                        &s.fire_brightness}) {
            Store(*v, 1.0f, true);
        }
        Store(s.fire_wind, 0.0f, true);
    }
    ImGui::EndDisabled();
}

// lbp3 (merge M-R6; their FreecamRows, lbp3_freecam.h): needs their runtime hooks (LBPPC_FREECAM=1 or 60 fps).
void FreecamRows() {
    auto& f = Lbp3Freecam::Get();
    PageSection("Free camera");
    if (!f.supported) {
        ImGui::TextDisabled("Not on in this session (experimental: LBPPC_FREECAM=1 turns it on).");
        return;
    }
    {
        bool v = f.hide_ui;
        if (ImGui::Checkbox("Hide HUD (F6)", &v)) f.hide_ui = v;
        Hint("Hides the HUD, menus and button prompts, for clean screenshots and videos.");
        v = f.active;
        if (ImGui::Checkbox("Free camera (F7)", &v)) f.active = v;
        Hint("Fly the camera anywhere for screenshots. With the keyboard, WASD moves, Q and E go down and up, and holding "
             "the right mouse button (or the arrow keys) looks around. Shift is fast, Ctrl is slow, the mouse wheel sets "
             "the speed and R resets. With a controller, the sticks move and look, R2 and L2 go up and down, R1 is fast, "
             "L1 is slow and Triangle resets.");
        ImGui::BeginDisabled(!f.active);
        v = f.lock;
        if (ImGui::Checkbox("Lock camera and play", &v)) f.lock = v;
        Hint("Keeps the camera where it is while you play.");
        ImGui::EndDisabled();
        // M-R17: the free camera works online too, but never pauses there (the runtime ignores it online).
        ImGui::BeginDisabled(!f.active || menu_values.online);
        v = f.pause && !menu_values.online;
        if (ImGui::Checkbox("Pause the game", &v)) f.pause = v;
        ImGui::EndDisabled();
        if (menu_values.online) {
            Hint("Off online: pausing would stop your game while the other players' goes on.");
        }
        v = f.pad;
        if (ImGui::Checkbox("Controller flies the camera", &v)) f.pad = v;
        Hint("Off: the controller keeps playing as Sackboy, and the keyboard and mouse fly the camera.");
    }
    float fov = f.fov;
    char fmt[64];
    std::snprintf(fmt, sizeof(fmt), fov <= 0.0f ? "Game (%.0f deg)" : "%%.0f deg", f.game_fov.load());
    if (ImGui::SliderFloat("Field of view", &fov, 0.0f, 120.0f, fmt, ImGuiSliderFlags_AlwaysClamp)) {
        f.fov = fov < 10.0f ? 0.0f : fov;
    }
    float speed = f.speed;
    if (ImGui::SliderFloat("Speed", &speed, 20.0f, 20000.0f, "%.0f",
                           ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp)) {
        f.speed = speed;
    }
    float look = f.look;
    if (ImGui::SliderFloat("Look sensitivity", &look, 0.1f, 5.0f, "%.2fx",
                           ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp)) {
        f.look = look;
    }
    ImGui::BeginDisabled(!f.active);
    if (ImGui::Button("Back to the game camera")) {
        ++f.reset;
    }
    ImGui::EndDisabled();
    if (f.active) {
        ImGui::TextDisabled("Position %.0f, %.0f, %.0f", f.pos[0].load(), f.pos[1].load(), f.pos[2].load());
    }
}

// lbp3 (merge M-R6; their TeleportRows, lbp3_teleport.h): slots per level in teleport.json.
void TeleportRows() {
    const Lbp3Teleport::Info info = Lbp3Teleport::GetInfo();
    PageSection("Teleport");
    if (!info.supported) {
        ImGui::TextDisabled("Not on in this session (experimental: LBPPC_FREECAM=1 turns it on).");
        return;
    }
    ImGui::TextDisabled("F2 to F5 go to slots 1 to 4, Shift + F2 to F5 save them. T moves Sackboy to the free camera.");
    ImGui::Text("Level: %s", info.level.empty() ? "-" : info.level.c_str());
    if (info.valid) {
        ImGui::Text("Sackboy (player 1): %.1f, %.1f, %.1f%s", info.x, info.y, info.z,
                    info.controllable ? "" : " (paused / menu)");
    } else {
        ImGui::TextDisabled("No Sackboy in a level");
    }
    const auto slots = Lbp3Teleport::Slots();
    for (int k = 1; k <= Lbp3Teleport::KeySlots; ++k) {
        const std::string name = std::to_string(k);
        ImGui::PushID(k);
        ImGui::Text("Slot %d (F%d)", k, k + 1);
        ImGui::SameLine();
        const auto it = std::find_if(slots.begin(), slots.end(), [&](const auto& slot) { return slot.name == name; });
        ImGui::BeginDisabled(!info.valid || it == slots.end());
        if (ImGui::SmallButton("Go")) {
            Lbp3Teleport::Load(name);
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!info.valid);
        if (ImGui::SmallButton("Save here")) {
            Lbp3Teleport::Save(name);
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (it != slots.end()) {
            ImGui::TextDisabled("%.0f, %.0f, %.0f", it->x, it->y, it->z);
        } else {
            ImGui::TextDisabled("empty");
        }
        ImGui::PopID();
    }
    ImGui::BeginDisabled(!info.freecam || !info.valid);
    if (ImGui::Button("Teleport to the camera (T)")) {
        Lbp3Teleport::ToCamera();
    }
    ImGui::EndDisabled();
    if (!info.status.empty()) {
        ImGui::TextDisabled("Last teleport: %s", info.status.c_str());
    }
}

// lbp3 (merge M-R6; their Controllers tab, Create mouse rows, A8): LBP3's own mouse in Create mode.
void ControlsRows() {
    auto& s = BbSettings::Get();
    PageSection("Mouse in Create mode");
    // M-R13: what the row table says (live with the Create hooks; after a restart without them, as the start installs
    // them when mouse_create is on; off online), in amber when it waits for a restart.
    const MenuRows::Status status = MenuRows::StatusOf(MenuRows::MouseCreate, menu_values);
    if (status.state == MenuRows::State::AfterRestart) {
        ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "%s", status.text.c_str());
    } else if (status.state == MenuRows::State::Greyed) {
        ImGui::TextDisabled("%s", status.text.c_str());
    } else if (menu_values.online) { // 0.2.0-beta1: on online too, with the row table's note
        ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "%s", status.text.c_str());
    }
    RowCheckbox(MenuRows::MouseCreate, s.mouse_create);
    ImGui::BeginDisabled(!s.mouse_create);
    RowCheckbox(MenuRows::MouseCreateButtons, s.mouse_create_buttons);
    RowCheckbox(MenuRows::MouseCreateMenus, s.mouse_create_menus);
    float speed = s.mouse_create_speed;
    if (ImGui::SliderFloat("Cursor speed", &speed, 0.25f, 4.0f, "%.2fx", ImGuiSliderFlags_AlwaysClamp)) {
        Store(s.mouse_create_speed, speed, true);
    }
    Describe(MenuRows::MouseCreateSpeed);
    ImGui::EndDisabled();
    PageSection("On-screen keyboard"); // rexyness/LBPPC#11
    RowCheckbox(MenuRows::WordSuggestions, s.word_suggestions);
}

// ---- lbp3 (merge M-R7): LittleBigPlanet 3 PC's remaining menu tabs, as pages of ours ----

// Button mapping (their F1 > Controllers > Button mapping) on LBPPC's input.ini (bbport_input_map.h). The capture
// state is under imgui_mutex: HandleEvent fills `remap_caught`, the page applies it on its next frame.
int remap_capture = -1; // index into BbInputMap::Buttons(), -1 none
bool remap_keyboard = false;
std::string remap_caught;
std::string remap_status;
std::atomic<bool> input_reload{false};

std::string ShownBinding(bool keyboard, const std::string& name) {
    if (keyboard) {
        return name;
    }
    static const std::pair<const char*, const char*> labels[] = {
        {"cross", "Cross (A)"}, {"circle", "Circle (B)"}, {"square", "Square (X)"}, {"triangle", "Triangle (Y)"},
        {"l1", "L1 (LB)"}, {"r1", "R1 (RB)"}, {"l3", "L3"}, {"r3", "R3"}, {"options", "Options (Start)"},
        {"back", "Share (Back)"}, {"share", "Share (Back)"}, {"pad_up", "D-pad up"}, {"pad_down", "D-pad down"},
        {"pad_left", "D-pad left"}, {"pad_right", "D-pad right"}, {"qam", "Mute / extra"}};
    for (const auto& [ini, label] : labels) {
        if (name == ini) {
            return label;
        }
    }
    return name;
}

void ApplyMapping(const std::string& text, const char* what) {
    const std::string path = BbInputMap::Path();
    if (BbInputMap::Write(path, text)) {
        input_reload = true;
        remap_status = std::string(what) + " (input.ini saved, reloaded)";
        std::printf("Menu: button mapping %s\n", what);
    } else {
        remap_status = "Could not write " + path;
    }
    std::fflush(stdout);
}

void ButtonMappingRows() {
    namespace M = BbInputMap;
    PageSection("Button mapping");
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("Pick a button, then press the new key or controller button (Esc cancels). If another button "
                        "already had it, the two swap. Sticks and the controller's triggers can't be changed here; the "
                        "launcher's Controls page edits everything (input.ini).");
    ImGui::PopTextWrapPos();
    const std::string path = M::Path();
    const std::string text = M::Read(path);
    if (!remap_caught.empty() && remap_capture >= 0) {
        const auto& button = M::Buttons()[size_t(remap_capture)];
        ApplyMapping(M::Assign(text, button.output, remap_keyboard, remap_caught),
                     (std::string(button.output) + " = " + remap_caught).c_str());
        remap_capture = -1;
        remap_caught.clear();
        return; // the file is read again next frame
    }
    if (text.empty()) {
        ImGui::TextDisabled("input.ini not found (%s): the game writes it on start.", path.c_str());
        return;
    }
    if (ImGui::BeginTable("##mapping", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchSame)) {
        ImGui::TableSetupColumn("PS4 button");
        ImGui::TableSetupColumn("Controller");
        ImGui::TableSetupColumn("Keyboard");
        ImGui::TableHeadersRow();
        const auto& buttons = M::Buttons();
        for (int i = 0; i < int(buttons.size()); ++i) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(buttons[i].label);
            for (int keyboard = 0; keyboard < 2; ++keyboard) {
                ImGui::TableNextColumn();
                ImGui::PushID(i * 2 + keyboard);
                const bool trigger = !keyboard && (std::strcmp(buttons[i].output, "l2") == 0 ||
                                                   std::strcmp(buttons[i].output, "r2") == 0);
                std::string label;
                if (remap_capture == i && remap_keyboard == (keyboard != 0)) {
                    label = keyboard ? "Press a key..." : "Press a button...";
                } else if (trigger) {
                    label = "Trigger";
                } else {
                    for (const std::string& source : M::Bindings(text, buttons[i].output, keyboard != 0)) {
                        label += (label.empty() ? "" : " / ") + ShownBinding(keyboard != 0, source);
                    }
                    if (label.empty()) {
                        label = "(none)";
                    }
                }
                ImGui::BeginDisabled(trigger);
                if (ImGui::Button((label + "###bind").c_str(), ImVec2(-FLT_MIN, 0.0f))) {
                    remap_capture = i;
                    remap_keyboard = keyboard != 0;
                    remap_caught.clear();
                }
                StripOnly(MenuRows::ButtonMapping); // M-R13
                ImGui::EndDisabled();
                ImGui::PopID();
            }
        }
        ImGui::EndTable();
    }
    if (ImGui::Button("Reset controller buttons")) {
        ApplyMapping(M::Reset(text, false), "controller buttons reset");
    }
    StripOnly(MenuRows::ResetMapping); // M-R13
    ImGui::SameLine();
    if (ImGui::Button("Reset keyboard keys")) {
        ApplyMapping(M::Reset(text, true), "keyboard keys reset");
    }
    Describe(MenuRows::ResetMapping);
    if (!remap_status.empty()) {
        ImGui::TextDisabled("%s", remap_status.c_str());
    }
}

// HandleEvent while a mapping waits for a key / button: true when the event was taken. imgui_mutex held.
bool RemapEvent(const SDL_Event& event) {
    if (remap_capture < 0) {
        return false;
    }
    if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat) {
        if (event.key.key == SDLK_ESCAPE) {
            remap_capture = -1;
            return true;
        }
        if (remap_keyboard) {
            const std::string name = BbInputMap::KeyName(int(event.key.key));
            if (name.empty() || name == "f7" || name == "f8" || event.key.key == MenuKey()) {
                remap_status = name.empty() ? "That key has no input.ini name." : "That key is reserved (F7, F8, the menu key).";
            } else {
                remap_caught = name;
            }
        }
        return true;
    }
    if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
        if (!remap_keyboard) {
            const std::string name = BbInputMap::PadButtonName(event.gbutton.button);
            if (!name.empty()) {
                remap_caught = name;
            }
        } else if (event.gbutton.button == SDL_GAMEPAD_BUTTON_EAST) {
            remap_capture = -1; // Circle cancels a key capture
        }
        return true;
    }
    return event.type == SDL_EVENT_KEY_UP || event.type == SDL_EVENT_GAMEPAD_BUTTON_UP;
}

// lbp3 (merge M-R8; their Controllers tab): which controller each player uses ("auto" = LBPPC's assignment, the
// default; "none"; or "GUID|name|k", the k-th connected controller with that GUID, as their runtime_pad.c reads it),
// the keyboard's player, and input while the window is in the background. Mapped onto LBPPC's runtime_pad.c.
std::string PadChoiceLabel(const std::string& value) {
    if (value.empty() || value == "auto") {
        return "Automatic";
    }
    if (value == "none") {
        return "None";
    }
    const auto bar = value.find('|');
    const auto bar2 = bar == std::string::npos ? std::string::npos : value.find('|', bar + 1);
    return bar == std::string::npos ? value : value.substr(bar + 1, bar2 == std::string::npos ? std::string::npos
                                                                                               : bar2 - bar - 1);
}

void PlayerChoiceRows(int players) {
    auto& s = BbSettings::Get();
    PageSection("Controller choice");
    // The connected controllers as choices: "GUID|name|k" (k counts controllers with the same GUID).
    std::vector<std::pair<std::string, std::string>> pads; // value, label
    int count = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&count);
    for (int i = 0; ids && i < count; ++i) {
        char guid[64];
        SDL_GUIDToString(SDL_GetGamepadGUIDForID(ids[i]), guid, sizeof(guid));
        int nth = 0;
        for (int j = 0; j < i; ++j) {
            char other[64];
            SDL_GUIDToString(SDL_GetGamepadGUIDForID(ids[j]), other, sizeof(other));
            nth += std::strcmp(guid, other) == 0;
        }
        const char* name = SDL_GetGamepadNameForID(ids[i]);
        std::string label = name ? name : "Controller";
        for (char& c : label) {
            if (c == '|' || c == '\n') {
                c = ' ';
            }
        }
        if (nth) {
            label += " #" + std::to_string(nth + 1);
        }
        pads.emplace_back(std::string(guid) + "|" + label + "|" + std::to_string(nth), label);
    }
    SDL_free(ids);
    for (int p = 0; p < std::max(players, 1); ++p) {
        std::string current;
        {
            std::scoped_lock lock{s.players_mutex};
            current = s.player_pad[p];
        }
        char name[32];
        std::snprintf(name, sizeof(name), "Player %d controller", p + 1);
        std::string chosen = current;
        if (ImGui::BeginCombo(name, PadChoiceLabel(current).c_str())) {
            if (ImGui::Selectable("Automatic", current == "auto")) {
                chosen = "auto";
            }
            if (ImGui::Selectable("None", current == "none")) {
                chosen = "none";
            }
            for (const auto& [value, label] : pads) {
                if (ImGui::Selectable(label.c_str(), current == value)) {
                    chosen = value;
                }
            }
            ImGui::EndCombo();
        }
        StripOnly(MenuRows::PlayerController); // M-R13
        if (chosen != current) {
            std::scoped_lock lock{s.players_mutex};
            s.player_pad[p] = chosen;
            s.player_pad_version++;
            dirty = true;
        }
    }
    static const char* const keyboard[] = {"Nobody", "Player 1", "Player 2", "Player 3", "Player 4"};
    int kb = std::clamp(s.keyboard_player.load(), 0, 4);
    if (ImGui::Combo("Keyboard and mouse", &kb, keyboard, std::min(players, 4) + 1)) {
        Store(s.keyboard_player, kb, true);
    }
    Hint("Automatic is LBPPC's way: player 1 keeps the first controller used, the others join with theirs. With Local "
         "co-op off, player 1 takes the one used last. A chosen controller stays that player's. The keyboard and mouse belong to one player (player 1 by default).");
    RowCheckbox(MenuRows::PadBackground, s.pad_background); // M-R13: "Controllers in the background"
}

// Players (their F1 > Controllers): connected controllers, each local player's controller and light bar, motion.
void PlayersRows() {
    PageSection("Connected controllers");
    int count = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&count);
    if (!ids || count == 0) {
        ImGui::TextDisabled("No controller connected. The keyboard controls player 1.");
    }
    for (int i = 0; ids && i < count; ++i) {
        const char* name = SDL_GetGamepadNameForID(ids[i]);
        SDL_Gamepad* pad = SDL_GetGamepadFromID(ids[i]);
        const bool gyro = pad && SDL_GamepadHasSensor(pad, SDL_SENSOR_GYRO);
        ImGui::BulletText("%s%s", name ? name : "Controller", gyro ? "  (motion sensors)" : "");
    }
    SDL_free(ids);
    PageSection("Players");
    Lbp3PadPlayer player{};
    const int players = Lbp3Runtime::PadPlayer(0, &player);
    if (players == 0) {
        ImGui::TextDisabled("Not available in this session.");
        return;
    }
    { // lbppc: on / off, live (src/runtime_pad.c); saved only when changed here (SetLocalCoop)
        auto& coop = BbSettings::Get().local_coop;
        const bool before = coop;
        RowCheckbox(MenuRows::LocalCoop, coop);
        if (coop != before) {
            BbSettings::SetLocalCoop(coop);
        }
    }
    if (ImGui::BeginTable("##players", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        for (int p = 0; p < players; ++p) {
            Lbp3PadPlayer info{};
            Lbp3Runtime::PadPlayer(p, &info);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::Text("Player %d", p + 1);
            ImGui::TableNextColumn();
            if (info.connected) {
                ImGui::Text("%s%s%s", info.name, p == 0 ? " + keyboard" : "", info.motion ? " (motion)" : "");
            } else {
                ImGui::TextDisabled("%s", p == 0 ? "keyboard (no controller)" : "press Options / Start to join");
            }
            ImGui::TableNextColumn();
            if (info.light_set) {
                // The colour the game gave this player's light bar (I1: scePadSetLightBar).
                ImGui::ColorButton("##light", ImVec4(info.light[0] / 255.0f, info.light[1] / 255.0f,
                                                     info.light[2] / 255.0f, 1.0f),
                                   ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoPicker);
                ImGui::SameLine();
                ImGui::TextDisabled("light bar");
            }
        }
        ImGui::EndTable();
    }
    ImGui::PushTextWrapPos(0.0f);
    // Local co-op (2026-12-01): console-style joining, no count to choose (src/runtime_pad.c); LBPPC_LOCAL_PLAYERS
    // (a tester's switch) fixes the count instead.
    const char* fixed = std::getenv("LBPPC_LOCAL_PLAYERS");
    if ((!fixed || !fixed[0]) && !BbSettings::Get().local_coop) {
        ImGui::TextDisabled("Local co-op is off: one player. Any controller plays as player 1; nobody else can join.");
    } else if (!fixed || !fixed[0]) {
        ImGui::TextDisabled("Up to 4 players: press Options / Start (or PS / Guide) on another controller to join. "
                            "Player 1 keeps the keyboard and the first controller used; to change it, unplug it or "
                            "choose one below. A player whose controller is unplugged or turned off leaves after 5 "
                            "seconds, unless it comes back.");
    } else if (players == 1) {
        ImGui::TextDisabled("One player on this PC (LBPPC_LOCAL_PLAYERS=1): other controllers cannot join.");
    } else {
        ImGui::TextDisabled("%d players on this PC (LBPPC_LOCAL_PLAYERS): player 1 keeps the keyboard and the "
                            "controller it last used; the others take a further controller as it connects.", players);
    }
    ImGui::PopTextWrapPos();
    PlayerChoiceRows(players); // lbp3 (merge M-R8)
    PageSection("Motion");
    const char* sensors = std::getenv("LBPPC_MOTION_SENSORS");
    ImGui::TextDisabled("Motion controls: %s", sensors && sensors[0] == '0' ? "off (LBPPC_MOTION_SENSORS=0)"
                                                                            : "on for controllers that have them");
    Hint("Tilt controls with a DualShock 4, DualSense or another controller with motion sensors. Without one, "
         "input.ini's tilt_* keys tilt instead.");
    // lbp3 (merge M-R8; their gyro_sensitivity): scales the motion sensors' turning speed (1.00 = as read).
    auto& s = BbSettings::Get();
    float sensitivity = s.gyro_sensitivity;
    // M-R13: greyed, with the reason, while LBPPC_MOTION_SENSORS=0 turns the sensors off.
    ImGui::BeginDisabled(menu_values.motion_sensors_off);
    if (ImGui::SliderFloat("Motion sensitivity", &sensitivity, 0.0f, 4.0f, "%.2fx")) {
        Store(s.gyro_sensitivity, sensitivity, true);
    }
    ImGui::EndDisabled();
    Describe(MenuRows::MotionSensitivity);
}

// Trophies (their F1 > Trophies): the runtime's list (src/runtime_trophies.c) with progress, pictures, grades and
// unlock dates. Pictures are decoded on a thread the first time the page opens and become textures in Render.
std::mutex trophy_list_mutex;
std::atomic<int> trophy_list_state{0}; // 0 none, 1 decoding, 2 decoded (textures next frame), 3 textures
std::vector<Lbp3Png::Image> trophy_list_pictures;
std::vector<ImTextureData*> trophy_list_textures;

void TrophiesRows() {
    auto& s = BbSettings::Get();
    RowCheckbox(MenuRows::Trophies, s.trophies); // M-R13: greyed with LBPPC_TROPHIES=0, with the reason
    if (!BbSettings::TrophiesOn()) {
        ImGui::TextDisabled("Trophies are off. They don't unlock and no notices appear.");
        return;
    }
    ImGui::Separator();
    char title[128] = {};
    const int count = std::min(Lbp3Runtime::TrophyCount(title, sizeof(title)), 128);
    std::vector<RuntimeTrophy> list;
    for (int i = 0; i < count; ++i) {
        RuntimeTrophy entry{};
        if (Lbp3Runtime::TrophyGet(i, &entry)) {
            list.push_back(entry);
        }
    }
    if (list.empty()) {
        ImGui::TextDisabled("No trophy list found for this game.");
        return;
    }
    if (trophy_list_state == 0) {
        trophy_list_state = 1;
        std::vector<std::string> paths(static_cast<size_t>(count));
        for (const RuntimeTrophy& entry : list) {
            if (entry.id >= 0 && entry.id < count) {
                paths[size_t(entry.id)] = entry.icon;
            }
        }
        std::thread([paths = std::move(paths)] {
            std::vector<Lbp3Png::Image> pictures(paths.size());
            for (size_t i = 0; i < paths.size(); ++i) {
                if (!paths[i].empty()) {
                    Lbp3Png::LoadRgba(paths[i].c_str(), pictures[i]);
                }
            }
            std::scoped_lock lock{trophy_list_mutex};
            trophy_list_pictures = std::move(pictures);
            trophy_list_state = 2;
        }).detach();
    }
    // Progress weighted like the console's percentage (bronze 15, silver 30, gold 90, platinum 180).
    static const char* const grade_names[] = {"Trophy", "Platinum", "Gold", "Silver", "Bronze"};
    static const ImVec4 grade_colors[] = {{0.85f, 0.85f, 0.85f, 1.0f}, {0.75f, 0.85f, 1.0f, 1.0f}, {1.0f, 0.8f, 0.3f, 1.0f},
                                          {0.8f, 0.8f, 0.85f, 1.0f}, {0.85f, 0.55f, 0.3f, 1.0f}};
    const auto grade_of = [](char g) { return g == 'P' ? 1 : g == 'G' ? 2 : g == 'S' ? 3 : g == 'B' ? 4 : 0; };
    int unlocked = 0, by_grade[5] = {}, unlocked_by_grade[5] = {};
    float points = 0.0f, earned = 0.0f;
    bool named = false;
    for (const RuntimeTrophy& t : list) {
        static const float weight[] = {15.0f, 180.0f, 90.0f, 30.0f, 15.0f};
        const int g = grade_of(t.grade);
        by_grade[g]++;
        points += weight[g];
        named |= t.name[0] != 0;
        if (t.unlocked) {
            unlocked++;
            unlocked_by_grade[g]++;
            earned += weight[g];
        }
    }
    ImGui::TextUnformatted(title[0] ? title : "Trophies");
    char progress[64];
    std::snprintf(progress, sizeof(progress), "%d / %d unlocked (%d%%)", unlocked, int(list.size()),
                  points > 0.0f ? int(earned * 100.0f / points) : 0);
    ImGui::ProgressBar(points > 0.0f ? earned / points : 0.0f, ImVec2(-1.0f, 0.0f), progress);
    for (int g = 1; g <= 4; ++g) {
        if (by_grade[g]) {
            ImGui::TextColored(grade_colors[g], "%s %d/%d", grade_names[g], unlocked_by_grade[g], by_grade[g]);
            ImGui::SameLine(0.0f, 18.0f * base_scale);
        }
    }
    ImGui::NewLine();
    if (!named) {
        ImGui::TextDisabled("No names or grades: add the trophy key in the launcher to see them.");
    }
    const float icon = 48.0f * base_scale;
    if (!ImGui::BeginTable("##trophies", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_PadOuterX)) {
        return;
    }
    ImGui::TableSetupColumn("##icon", ImGuiTableColumnFlags_WidthFixed, icon);
    ImGui::TableSetupColumn("##text", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("##state", ImGuiTableColumnFlags_WidthFixed, 140.0f * base_scale);
    bool dlc_heading = false;
    for (const RuntimeTrophy& t : list) {
        if (!t.platinum_set && t.grade != 'P' && named && !dlc_heading) {
            dlc_heading = true; // the trophies outside the platinum: DLC packs
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TableNextColumn();
            ImGui::TextDisabled("Add-on trophies (not needed for the platinum)");
        }
        const bool open = t.unlocked != 0, secret = t.hidden && !open;
        const int g = grade_of(t.grade);
        ImGui::TableNextRow(0, icon + ImGui::GetStyle().CellPadding.y * 2.0f);
        ImGui::TableNextColumn();
        ImGui::PushID(t.id);
        // A selectable row: the controller's D-pad and the mouse wheel scroll through the list.
        const ImVec2 corner = ImGui::GetCursorScreenPos();
        ImGui::Selectable("##row", false, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap,
                          ImVec2(0.0f, icon));
        ImTextureData* tex = trophy_list_state == 3 && t.id >= 0 && t.id < int(trophy_list_textures.size())
                                 ? trophy_list_textures[size_t(t.id)]
                                 : nullptr;
        ImDrawList* draw = ImGui::GetWindowDrawList();
        if (tex && !secret) {
            const float shade = open ? 1.0f : 0.35f;
            draw->AddImage(tex->GetTexRef(), corner, ImVec2(corner.x + icon, corner.y + icon), ImVec2(0, 0), ImVec2(1, 1),
                           ImGui::GetColorU32(ImVec4(shade, shade, shade, 1.0f)));
        } else {
            draw->AddRectFilled(corner, ImVec2(corner.x + icon, corner.y + icon), IM_COL32(60, 60, 60, 255), 4.0f);
            const ImVec2 size = ImGui::CalcTextSize("?");
            draw->AddText(ImVec2(corner.x + (icon - size.x) * 0.5f, corner.y + (icon - size.y) * 0.5f),
                          IM_COL32(200, 200, 200, 255), "?");
        }
        ImGui::TableNextColumn();
        char fallback[32];
        std::snprintf(fallback, sizeof(fallback), "Trophy %d", t.id);
        const char* name = secret ? "Hidden trophy" : t.name[0] ? t.name : fallback;
        if (open) {
            ImGui::TextUnformatted(name);
        } else {
            ImGui::TextDisabled("%s", name);
        }
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextDisabled("%s", secret ? "Keep playing to find out." : t.description);
        ImGui::PopTextWrapPos();
        ImGui::TableNextColumn();
        ImGui::TextColored(grade_colors[g], "%s", grade_names[g]);
        if (open) {
            const std::time_t when = std::time_t(t.unlocked);
            char date[32] = "Unlocked";
            if (const std::tm* local = std::localtime(&when)) {
                std::strftime(date, sizeof(date), "%Y-%m-%d %H:%M", local);
            }
            ImGui::TextUnformatted(date);
        } else {
            ImGui::TextDisabled("Locked");
        }
        ImGui::PopID();
    }
    ImGui::EndTable();
}

// imgui_mutex held, before NewFrame: the Trophies page's decoded pictures become textures.
void UpdateTrophyListTextures() {
    if (trophy_list_state != 2) {
        return;
    }
    std::scoped_lock lock{trophy_list_mutex};
    trophy_list_textures.assign(trophy_list_pictures.size(), nullptr);
    for (size_t i = 0; i < trophy_list_pictures.size(); ++i) {
        const Lbp3Png::Image& picture = trophy_list_pictures[i];
        if (picture.rgba.empty()) {
            continue;
        }
        ImTextureData* tex = IM_NEW(ImTextureData)();
        tex->Create(ImTextureFormat_RGBA32, picture.width, picture.height);
        std::memcpy(tex->GetPixels(), picture.rgba.data(), picture.rgba.size());
        ImGui::RegisterUserTexture(tex);
        trophy_list_textures[i] = tex;
    }
    trophy_list_pictures.clear();
    trophy_list_state = 3;
}

// The trophy unlock notice (their TrophyNoticeBox, ShowTrophy): queued by any thread, shown in the corner.
struct TrophyNotice {
    std::string title; // lbppc (ShowNotice): the heading of a notice that is no trophy; empty for a trophy
    std::string name;
    int grade = 0;
    Lbp3Png::Image picture;
};
constexpr float TrophySeconds = 6.0f, TrophySlideIn = 0.35f, TrophySlideOut = 0.45f;
std::mutex trophy_queue_mutex;
std::deque<TrophyNotice> trophy_queue;
std::atomic<bool> trophy_pending{false};
TrophyNotice trophy_shown;              // imgui_mutex
float trophy_seconds = -1.0f;           // imgui_mutex: time into the shown notice, -1 none
ImTextureData* trophy_texture = nullptr; // imgui_mutex
std::vector<ImTextureData*> retired_textures;

// imgui_mutex held, before NewFrame.
void UpdateTrophyNotice(float seconds) {
    std::erase_if(retired_textures, [](ImTextureData* tex) {
        if (tex->Status != ImTextureStatus_Destroyed) {
            return false;
        }
        ImGui::UnregisterUserTexture(tex);
        IM_DELETE(tex);
        return true;
    });
    if (trophy_seconds >= 0.0f) {
        trophy_seconds += seconds;
        if (trophy_seconds < TrophySeconds) {
            return;
        }
        if (trophy_texture) {
            trophy_texture->WantDestroyNextFrame = true;
            retired_textures.push_back(trophy_texture);
            trophy_texture = nullptr;
        }
        trophy_seconds = -1.0f;
    }
    std::scoped_lock lock{trophy_queue_mutex};
    if (trophy_queue.empty()) {
        trophy_pending = !retired_textures.empty();
        return;
    }
    trophy_shown = std::move(trophy_queue.front());
    trophy_queue.pop_front();
    if (!trophy_shown.picture.rgba.empty()) {
        trophy_texture = IM_NEW(ImTextureData)();
        trophy_texture->Create(ImTextureFormat_RGBA32, trophy_shown.picture.width, trophy_shown.picture.height);
        std::memcpy(trophy_texture->GetPixels(), trophy_shown.picture.rgba.data(), trophy_shown.picture.rgba.size());
        ImGui::RegisterUserTexture(trophy_texture);
        trophy_shown.picture = {};
    }
    trophy_seconds = 0.0f;
}

void TrophyNoticeBox() {
    const float t = trophy_seconds;
    const auto ease_out = [](float x) { x = std::clamp(x, 0.0f, 1.0f); return 1.0f - (1.0f - x) * (1.0f - x) * (1.0f - x); };
    const auto ease_in = [](float x) { x = std::clamp(x, 0.0f, 1.0f); return x * x * x; };
    const float shown = t < TrophySlideIn ? ease_out(t / TrophySlideIn)
                                          : 1.0f - ease_in((t - (TrophySeconds - TrophySlideOut)) / TrophySlideOut);
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float pad = 24.0f * base_scale;
    static float card_width = 360.0f;
    const float offset = (1.0f - shown) * (card_width + pad);
    // Top left: the counter is top right.
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + pad - offset, viewport->WorkPos.y + pad), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.85f);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, std::max(shown, 0.0f));
    ImGui::Begin("##trophy", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing);
    const float size = 64.0f * base_scale;
    if (trophy_texture) {
        const ImVec2 corner = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddImage(trophy_texture->GetTexRef(), corner,
                                             ImVec2(corner.x + size, corner.y + size));
        ImGui::Dummy(ImVec2(size, size));
        ImGui::SameLine();
    }
    static const char* const grades[] = {"Trophy", "Platinum trophy", "Gold trophy", "Silver trophy", "Bronze trophy"};
    static const ImVec4 colors[] = {{0.85f, 0.85f, 0.85f, 1.0f}, {0.75f, 0.85f, 1.0f, 1.0f}, {1.0f, 0.8f, 0.3f, 1.0f},
                                    {0.8f, 0.8f, 0.85f, 1.0f}, {0.85f, 0.55f, 0.3f, 1.0f}};
    const int grade = trophy_shown.grade >= 0 && trophy_shown.grade <= 4 ? trophy_shown.grade : 0;
    ImGui::BeginGroup();
    ImGui::Dummy(ImVec2(0.0f, size * 0.12f));
    if (trophy_shown.title.empty()) {
        ImGui::TextColored(colors[grade], "%s unlocked", grades[grade]);
    } else {
        ImGui::TextColored(colors[0], "%s", trophy_shown.title.c_str());
    }
    ImGui::SetWindowFontScale(1.15f);
    ImGui::TextUnformatted(trophy_shown.name.empty() ? "(add the trophy key to see its name)" : trophy_shown.name.c_str());
    ImGui::SetWindowFontScale(1.0f);
    ImGui::EndGroup();
    card_width = ImGui::GetWindowWidth();
    ImGui::End();
    ImGui::PopStyleVar();
}

// ---- lbp3 (merge M-R8): LittleBigPlanet 3 PC's menu look as a choice (lbppc.ini menu_style; LBPPC's by default) ----
int applied_style = -1; // imgui_mutex

// The style at 1080p (unscaled) for a menu_style.
ImGuiStyle StyleFor(int style) {
    ImGuiStyle out;
    // merge M-R9: the sheet layout is their dark theme (their in-game menu's) under the blueprint colours Menu() pushes.
    if (style == BbSettings::MenuStyleLbp3 || style == BbSettings::MenuStyleCraft ||
        style == BbSettings::MenuStyleSheet || style == BbSettings::MenuStyleStitched) { // M-R13: the LBPPC look too
        if (style == BbSettings::MenuStyleCraft) {
            Lbp3Ui::ApplyCraftTheme(out);
            // Their craft pages draw their own paper under transparent windows; LBPPC's pages are plain windows.
            out.Colors[ImGuiCol_WindowBg] = Lbp3Ui::Rgb(251, 246, 234, 0.97f);
            out.Colors[ImGuiCol_Tab] = Lbp3Ui::Rgb(217, 183, 126);
            out.Colors[ImGuiCol_TabHovered] = Lbp3Ui::Rgb(243, 190, 120);
            out.Colors[ImGuiCol_TabSelected] = Lbp3Ui::Rgb(243, 154, 43);
            out.Colors[ImGuiCol_TitleBg] = out.Colors[ImGuiCol_TitleBgActive] = Lbp3Ui::Rgb(29, 63, 122);
        } else {
            MenuSheet::ThemeStyle(out); // M-R17: the one menu-preview draws with (Lbp3Ui::ApplyTheme, tab colours)
        }
        out.WindowPadding = ImVec2(14.0f, 12.0f); // their pages pad inside their own panes; ours lay rows in the window
    } else {
        ImGui::StyleColorsDark(&out); // LBPPC's look (Init's, before the merge)
        out.WindowRounding = 6.0f;
        out.FrameRounding = 4.0f;
        out.GrabRounding = 4.0f;
        out.Colors[ImGuiCol_WindowBg].w = 0.92f;
    }
    return out;
}

// imgui_mutex held, before NewFrame: the chosen look at the current scale.
void UpdateStyle() {
    int style = std::clamp(BbSettings::Get().menu_style.load(), 0, BbSettings::MenuStyleCount - 1);
    // M-R13: without the embedded fonts (Inter, Fredoka) every look falls back to Plain (look 0, the built-in font).
    if (style != BbSettings::MenuStyleLbppc && (!Lbp3Ui::Regular() || !Lbp3Ui::Display())) {
        static bool logged = false;
        if (!logged) {
            logged = true;
            std::printf("Overlay: the menu's fonts did not load; the Plain look is used\n");
        }
        style = BbSettings::MenuStyleLbppc;
    }
    if (style == applied_style) {
        return;
    }
    ImGuiStyle next = StyleFor(style);
    MenuSheet::ScaleStyle(next, base_scale);
    ImGui::GetStyle() = next;
    applied_style = style;
}

int applied_style_for_tabs() {
    return applied_style;
}

// Their look's text font (Inter with Tabler's icons), or null for LBPPC's (DejaVu Sans, the atlas default).
ImFont* StyleFont() {
    return applied_style > BbSettings::MenuStyleLbppc ? Lbp3Ui::Regular() : nullptr;
}

// ---- lbp3 (merge M-R8; their BeginChoice / ChoiceBox): a list to choose from, with pictures (the save list) ----
std::mutex choice_mutex;
std::atomic<bool> choice_active{false};
std::atomic<int> choice_result{-2};
std::string choice_title;                    // choice_mutex
std::vector<std::string> choice_items;       // choice_mutex
std::vector<Lbp3Png::Image> choice_pictures; // choice_mutex: decoded, waiting to become textures
bool choice_pictures_new = false;            // choice_mutex
int choice_index = 0;                        // choice_mutex
std::vector<ImTextureData*> choice_textures; // imgui_mutex

// imgui_mutex held, before NewFrame: a new list's pictures become textures; a closed list's are retired.
void UpdateChoiceTextures() {
    std::scoped_lock lock{choice_mutex};
    const bool replace = choice_pictures_new || (!choice_active && !choice_textures.empty());
    if (!replace) {
        return;
    }
    for (ImTextureData* tex : choice_textures) {
        if (tex) {
            tex->WantDestroyNextFrame = true;
            retired_textures.push_back(tex);
        }
    }
    choice_textures.clear();
    if (!retired_textures.empty()) {
        trophy_pending = true; // keeps the overlay drawing until the backend destroyed them (UpdateTrophyNotice)
    }
    if (choice_pictures_new) {
        choice_pictures_new = false;
        choice_textures.assign(choice_pictures.size(), nullptr);
        for (size_t i = 0; i < choice_pictures.size(); ++i) {
            const Lbp3Png::Image& picture = choice_pictures[i];
            if (picture.rgba.empty()) {
                continue;
            }
            ImTextureData* tex = IM_NEW(ImTextureData)();
            tex->Create(ImTextureFormat_RGBA32, picture.width, picture.height);
            std::memcpy(tex->GetPixels(), picture.rgba.data(), picture.rgba.size());
            ImGui::RegisterUserTexture(tex);
            choice_textures[i] = tex;
        }
        choice_pictures.clear();
    }
}

void ChoiceBox() {
    std::scoped_lock lock{choice_mutex};
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
                                   viewport->WorkPos.y + viewport->WorkSize.y * 0.5f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(viewport->WorkSize.x * 0.36f, 0.0f),
                                        ImVec2(viewport->WorkSize.x * 0.8f, viewport->WorkSize.y * 0.8f));
    ImGui::SetNextWindowBgAlpha(0.94f);
    ImGui::Begin("##choice", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::TextColored(ImVec4(0.85f, 0.72f, 0.45f, 1.0f), "%s", choice_title.c_str());
    ImGui::Separator();
    // Save pictures are 228x128; rows without one keep the text aligned when others have one.
    const bool pictures = std::any_of(choice_textures.begin(), choice_textures.end(),
                                      [](ImTextureData* tex) { return tex != nullptr; });
    const ImVec2 picture_size(228.0f * base_scale, 128.0f * base_scale);
    for (int i = 0; i < int(choice_items.size()); ++i) {
        const bool selected = i == choice_index;
        ImGui::BeginGroup();
        ImTextureData* tex = i < int(choice_textures.size()) ? choice_textures[i] : nullptr;
        if (tex) {
            ImGui::Image(tex->GetTexRef(), picture_size);
        } else if (pictures) {
            ImGui::Dummy(picture_size);
        }
        if (pictures) {
            ImGui::SameLine();
        }
        if (selected) {
            ImGui::TextColored(ImVec4(1.0f, 0.9f, 0.55f, 1.0f), "> %s", choice_items[i].c_str());
        } else {
            ImGui::Text("  %s", choice_items[i].c_str());
        }
        ImGui::EndGroup();
        if (selected) {
            if (pictures) {
                const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
                const float pad = 3.0f * base_scale;
                ImGui::GetWindowDrawList()->AddRect(ImVec2(min.x - pad, min.y - pad), ImVec2(max.x + pad, max.y + pad),
                                                    IM_COL32(255, 230, 140, 255), 0.0f, 0, 2.0f * base_scale);
            }
            ImGui::SetScrollHereY();
        }
    }
    ImGui::Separator();
    ImGui::TextDisabled("Choose with the arrow keys or D-pad. Enter or Cross (A) picks, Esc or Circle (B) cancels.");
    ImGui::End();
}

// Window thread (HandleEvent, imgui_mutex held): the list's keys. True when the event was the list's.
bool ChoiceEvent(const SDL_Event& event) {
    if (!choice_active) {
        return false;
    }
    int move = 0, pick = 0; // pick: 1 choose, -1 cancel
    if (event.type == SDL_EVENT_KEY_DOWN) {
        switch (event.key.key) {
        case SDLK_UP: case SDLK_W: move = -1; break;
        case SDLK_DOWN: case SDLK_S: move = 1; break;
        case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SPACE: pick = 1; break;
        case SDLK_ESCAPE: case SDLK_BACKSPACE: pick = -1; break;
        default: break;
        }
    } else if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
        switch (event.gbutton.button) {
        case SDL_GAMEPAD_BUTTON_DPAD_UP: move = -1; break;
        case SDL_GAMEPAD_BUTTON_DPAD_DOWN: move = 1; break;
        case SDL_GAMEPAD_BUTTON_SOUTH: pick = 1; break;
        case SDL_GAMEPAD_BUTTON_EAST: pick = -1; break;
        default: break;
        }
    } else if (event.type != SDL_EVENT_KEY_UP && event.type != SDL_EVENT_GAMEPAD_BUTTON_UP &&
               event.type != SDL_EVENT_GAMEPAD_AXIS_MOTION) {
        return false;
    }
    std::scoped_lock lock{choice_mutex};
    const int count = int(choice_items.size());
    if (move && count) {
        choice_index = (choice_index + move + count) % count;
    }
    if (pick) {
        choice_result = pick > 0 ? choice_index : -2;
        choice_active = false;
        std::printf("Overlay: list %s\n", pick > 0 ? "chosen" : "cancelled");
        std::fflush(stdout);
    }
    return true; // the game gets none of the list's keys
}

// ---- lbp3 (merge M-R8; their bug report toast) ----
void BugReportToast() {
    float alpha = 1.0f;
    bool error = false;
    const std::string text = BbBugReport::Toast(alpha, error);
    if (text.empty()) {
        return;
    }
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
                                   viewport->WorkPos.y + viewport->WorkSize.y - 40.0f * base_scale),
                            ImGuiCond_Always, ImVec2(0.5f, 1.0f));
    ImGui::SetNextWindowBgAlpha(0.85f * alpha);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
    ImGui::Begin("##bug_report", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing);
    if (error) {
        ImGui::TextColored(ImVec4(0.92f, 0.47f, 0.43f, 1.0f), "%s", text.c_str());
    } else {
        ImGui::TextUnformatted(text.c_str());
    }
    ImGui::End();
    ImGui::PopStyleVar();
}

// Recording (their F1 > Recording; lbp3_record.h). Off unless switched on here (lbppc.ini recording=1).
template <size_t N>
void ChoiceCombo(const char* label, std::atomic<int>& target, const char* const (&labels)[N], const int* values = nullptr) {
    int current = 0;
    for (int i = 0; i < int(N); ++i) {
        if ((values ? values[i] : i) == target) {
            current = i;
        }
    }
    if (stitched_active && int(N) <= MenuRows::MaxStepperValues) {
        // M-R13 (LBPPC look): a short choice is a stepper, the label left: left / right change it, no list to open.
        if (MenuSheet::StepperRow(label, &current, labels, int(N))) {
            target = values ? values[current] : current;
            dirty = true;
        }
        last_widget_hot = MenuSheet::RowHot();
        return;
    }
    if (ImGui::Combo(label, &current, labels, int(N))) {
        target = values ? values[current] : current;
        dirty = true;
    }
}

void RecordingRows() {
    namespace R = Lbp3Record;
    auto& s = BbSettings::Get();
    auto& r = R::Get();
    const R::Status st = R::GetStatus();
    PageSection("Video recording");
    RowCheckbox(MenuRows::Recording, s.recording); // M-R13: effect capture moved to "For bug hunting"
    if (!s.recording && !st.active) {
        return;
    }
    char text[512];
    PageSection("Record video");
    if (ImGui::Button(st.stopping ? "Saving..." : st.active ? "Stop  (F9)" : "Start  (F9)")) {
        R::Toggle();
    }
    if (st.active && st.width) {
        const int secs = int(st.seconds);
        ImGui::Text("%02d:%02d  %d x %d, %d fps, %s", secs / 60, secs % 60, st.width, st.height, st.fps,
                    st.encoder.empty() ? "starting" : st.encoder.c_str());
        ImGui::Text("%llu frames saved, %llu dropped, %.1f ms each", (unsigned long long)st.frames,
                    (unsigned long long)st.dropped, st.encode_ms);
        ImGui::TextDisabled("%s", st.file.c_str());
    } else if (!st.last_file.empty()) {
        ImGui::TextDisabled("Last video: %s", st.last_file.c_str());
    }
    if (!st.error.empty()) {
        ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.3f, 1.0f), "%s", st.error.c_str());
    }
    PageSection("Video settings");
    // M-R13: when these apply (the next recording), greyed while one runs.
    ImGui::TextDisabled("%s", MenuRows::StatusOf(MenuRows::RecordingSettings, menu_values).text.c_str());
    ImGui::BeginDisabled(st.active);
    u32 game_w, game_h;
    GameSize(game_w, game_h);
    std::snprintf(text, sizeof(text), "Game picture (%u x %u)", game_w, game_h);
    const char* const resolutions[] = {text, "1920 x 1080", "2560 x 1440", "3840 x 2160 (4K)", "Custom"};
    ChoiceCombo("Resolution", r.resolution, resolutions);
    if (r.resolution == R::ResCustom) {
        int edit[2] = {r.custom_width.load(), r.custom_height.load()};
        if (ImGui::InputInt2("Custom size", edit, ImGuiInputTextFlags_EnterReturnsTrue) ||
            ImGui::IsItemDeactivatedAfterEdit()) {
            r.custom_width = std::clamp((edit[0] + 4) / 8 * 8, 640, 7680);
            r.custom_height = std::clamp((edit[1] + 1) / 2 * 2, 360, 4320);
            dirty = true;
        }
    }
    static const char* const fps_labels[] = {"30", "60"};
    static const int fps_values[] = {30, 60};
    ChoiceCombo("Frame rate", r.fps, fps_labels, fps_values);
    static const char* const codecs[] = {"H.264 (most compatible)", "HEVC / H.265", "AV1"};
    ChoiceCombo("Codec", r.codec, codecs);
    static const char* const rates[] = {"Bitrate", "Constant quality"};
    ChoiceCombo("Rate control", r.rate_mode, rates);
    if (r.rate_mode == R::RateBitrate) {
        int v = r.bitrate_mbps;
        if (ImGui::SliderInt("Bitrate", &v, 5, 300, "%d Mbit/s")) {
            r.bitrate_mbps = v;
            dirty = true;
        }
    } else {
        int v = r.quality;
        if (ImGui::SliderInt("Quality", &v, 15, 40, "%d")) {
            r.quality = v;
            dirty = true;
        }
        Hint("Lower looks better. 18 to 24 looks very good.");
    }
    static const char* const containers[] = {"MP4", "MKV (kept if the game crashes)"};
    ChoiceCombo("File type", r.container, containers);
    // lbp3 (merge M-R8; their recording kept frame generation's frames): off by default.
    Checkbox("Frame generation's frames too", s.record_generated);
    Hint("With frame generation on: the video has the generated frames as well, as shown (the window's size). Off: "
         "only the game's own frames. Use a 60 fps video for it.");
    bool audio = r.audio;
    if (ImGui::Checkbox("Record audio", &audio)) {
        r.audio = audio;
        dirty = true;
    }
    ImGui::BeginDisabled(!r.audio);
    float gain = r.audio_gain;
    if (ImGui::SliderFloat("Audio volume", &gain, 0.25f, 8.0f, "%.2fx",
                           ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp)) {
        r.audio_gain = gain;
        dirty = true;
    }
    ImGui::EndDisabled();
    static char folder[512];
    static bool editing = false;
    if (!editing) {
        std::snprintf(folder, sizeof(folder), "%s", R::Folder().c_str());
    }
    ImGui::InputText("Folder", folder, sizeof(folder));
    editing = ImGui::IsItemActive();
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        r.folder = folder;
        dirty = true;
    }
    Hint("Where videos are saved. Empty: the videos folder in LBPPC's user folder.");
    PageSection("Controller inputs");
    bool inputs = r.inputs;
    if (ImGui::Checkbox("Save controller inputs next to the video", &inputs)) {
        r.inputs = inputs;
        dirty = true;
    }
    ImGui::BeginDisabled(!r.inputs);
    static const char* const marker_labels[] = {"Touchpad click", "R1", "L1", "R3 (right stick click)",
                                                "L3 (left stick click)", "Keyboard key only"};
    ChoiceCombo("Marker button", r.marker, marker_labels);
    Hint("Press it while recording to mark a moment. Each marker becomes a chapter in the video.");
    bool pass = r.marker_pass;
    if (ImGui::Checkbox("Pass the marker to the game", &pass)) {
        r.marker_pass = pass;
        dirty = true;
    }
    bool motion = r.motion;
    if (ImGui::Checkbox("Log raw controller data", &motion)) {
        r.motion = motion;
        dirty = true;
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();
}

// While recording: a small red badge (on the window only, never in the video).
void RecordingBadge() {
    const Lbp3Record::Status st = Lbp3Record::GetStatus();
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float pad = 12.0f * base_scale;
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + pad, viewport->WorkPos.y + viewport->WorkSize.y - pad),
                            ImGuiCond_Always, ImVec2(0.0f, 1.0f));
    ImGui::SetNextWindowBgAlpha(0.45f);
    ImGui::Begin("##recording", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing);
    const int secs = int(st.seconds);
    const bool blink = (secs & 1) == 0 || st.stopping;
    ImGui::TextColored(blink ? ImVec4(1.0f, 0.2f, 0.2f, 1.0f) : ImVec4(0.5f, 0.1f, 0.1f, 1.0f), "%s",
                       st.stopping ? "SAVING" : st.encoder.empty() ? "STARTING" : "REC");
    ImGui::SameLine();
    ImGui::Text("%02d:%02d", secs / 60, secs % 60);
    if (st.dropped) {
        ImGui::SameLine();
        ImGui::TextDisabled("(%llu frames dropped)", (unsigned long long)st.dropped);
    }
    ImGui::End();
}

// lbp3 (merge M-R8): their About tab's bug report and their switches without a page here (Discord, the save list).
// M-R13: the bug report and effect capture are the Capture page's "For bug hunting" (closed by default); the save list,
// Discord, mute and the menu look are the Game page's.
void BugHuntingRows() {
    auto& s = BbSettings::Get();
    if (!ImGui::CollapsingHeader("For bug hunting")) {
        return;
    }
    PageSection("Bug report");
    ImGui::BeginDisabled(BbBugReport::Busy());
    if (ImGui::Button(BbBugReport::Busy() ? "Making a bug report..." : "Save a bug report")) {
        BbBugReport::Request("menu");
    }
    ImGui::EndDisabled();
    Describe(MenuRows::BugReport);
    if (const std::string last = BbBugReport::LastResult(); !last.empty()) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextDisabled("Last: %s", last.c_str());
        ImGui::PopTextWrapPos();
    }
    RowCheckbox(MenuRows::BugReportKey, s.bug_report);
    RowCheckbox(MenuRows::ReportPicture, s.report_picture);
    // lbp3 (merge M-R8; their "Capture effect diagnostics", lbp3_drawdiff.h): off by default.
    PageSection("Effect capture (F10)");
    RowCheckbox(MenuRows::EffectCapture, s.effect_capture);
    if (s.effect_capture) {
        ImGui::BeginDisabled(Lbp3DrawDiff::CaptureActive());
        if (ImGui::Button("Capture now")) {
            Lbp3DrawDiff::RequestCapture();
        }
        ImGui::EndDisabled();
        if (const std::string status = Lbp3DrawDiff::CaptureStatus(); !status.empty()) {
            ImGui::SameLine();
            ImGui::TextDisabled("%s", status.c_str());
        }
    }
}

void LookRows(); // below (the menu look's choice)
void CreateLimitRow() {
    auto& s = BbSettings::Get();
    const char* labels[2] = {"Normal", "150%"};
    const bool greyed = MenuRows::StatusOf(MenuRows::CreateLimit, menu_values).state == MenuRows::State::Greyed;
    int index = s.create_limit == BbSettings::CreateLimitMore ? 1 : 0;
    bool changed = false;
    ImGui::BeginDisabled(greyed);
    if (stitched_active) {
        changed = MenuSheet::StepperRow(MenuRows::Get(MenuRows::CreateLimit).label, &index, labels, 2);
        last_widget_hot = MenuSheet::RowHot();
    } else {
        changed = ImGui::Combo(MenuRows::Get(MenuRows::CreateLimit).label, &index, labels, 2);
    }
    ImGui::EndDisabled();
    if (changed && !greyed) {
        s.create_limit = index ? BbSettings::CreateLimitMore : BbSettings::CreateLimitNormal;
        dirty = true;
        std::printf("Menu: Create mode limit %s\n", labels[index]);
        std::fflush(stdout);
    }
    Describe(MenuRows::CreateLimit);
}
void GameExtrasRows() {
    auto& s = BbSettings::Get();
    PageSection("Saves and status");
    RowCheckbox(MenuRows::SaveChooser, s.save_chooser);
    RowCheckbox(MenuRows::DiscordInGame, s.discord_in_game);
    PageSection("Sound");
    RowCheckbox(MenuRows::MuteBackground, s.mute_unfocused);
    PageSection("Create mode");
    CreateLimitRow();
    PageSection("Menu look");
    LookRows();
}

// M-R13 (design decision 3): three looks in the list: LBPPC (4, the default), Blueprint (3, the blueprint sheet) and
// Plain (0). The dark and craft looks (1, 2) keep working for a file that has them, and show in the list only while
// chosen. M-R17 (Ethan: one project): the looks are named by what they look like, not by a port.
void LookRows() {
    auto& s = BbSettings::Get();
    const int current = s.menu_style;
    const char* labels[4] = {"LBPPC", "Blueprint", "Plain", nullptr};
    int values[4] = {BbSettings::MenuStyleStitched, BbSettings::MenuStyleSheet, BbSettings::MenuStyleLbppc, -1};
    int count = 3;
    if (current == BbSettings::MenuStyleLbp3 || current == BbSettings::MenuStyleCraft) {
        labels[3] = current == BbSettings::MenuStyleLbp3 ? "Dark" : "Craft";
        values[3] = current;
        count = 4;
    }
    int index = 0;
    for (int i = 0; i < count; ++i) {
        if (values[i] == current) {
            index = i;
        }
    }
    bool changed = false;
    if (stitched_active) {
        changed = MenuSheet::StepperRow("Look", &index, labels, count);
        last_widget_hot = MenuSheet::RowHot();
    } else {
        changed = ImGui::Combo("Look", &index, labels, count);
    }
    if (changed && values[index] != current) {
        s.menu_style = values[index];
        dirty = true;
        std::printf("Menu: look %s\n", labels[index]);
        std::fflush(stdout);
    }
    Describe(MenuRows::MenuLook);
}

// About: the version, the team and what it is built with (M-R17: the text is MenuRows::About, one project made by its
// team as equals; menu-preview lays the same text out).
void AboutRows() {
    PageSection("LBPPC");
    ImGui::PushTextWrapPos(0.0f);
    const char* version = std::getenv("LBPPC_VERSION");
    ImGui::Text("Version %s", version && *version ? version : "(development build)");
    for (int i = 0; i < MenuRows::AboutCount(); ++i) {
        const MenuRows::AboutBlock& block = MenuRows::About(i);
        if (block.heading) {
            PageSection(block.heading);
        } else if (i > 0) {
            ImGui::Spacing();
        }
        if (block.dim) {
            ImGui::TextDisabled("%s", block.text);
        } else {
            ImGui::TextUnformatted(block.text);
        }
    }
    ImGui::PopTextWrapPos();
}

// ---- lbp3 (merge M-R9): LittleBigPlanet 3 PC's page layout (their lbp3_overlay.cpp Menu), menu_style 3 ----
// A sheet of blueprint paper with a white edge and a stitched border; a sidebar with the pages as tags (the open one
// a turned cardboard sticker) and Quit at the bottom; the page's name as a heading, its rows scrolling, a footer with
// the button prompts and the restart button. LBPPC's pages are drawn in it unchanged (sheet_active: their switches
// and section labels). Their two-column rows are not used: our pages lay out their own rows.
constexpr std::pair<ImGuiCol, ImVec4> SheetColors[] = {
    {ImGuiCol_WindowBg, {22 / 255.0f, 70 / 255.0f, 170 / 255.0f, 0.97f}},
    {ImGuiCol_PopupBg, {18 / 255.0f, 58 / 255.0f, 146 / 255.0f, 0.99f}},
    {ImGuiCol_Border, {1.0f, 1.0f, 1.0f, 0.55f}},
    {ImGuiCol_FrameBg, {12 / 255.0f, 44 / 255.0f, 112 / 255.0f, 1.0f}},
    {ImGuiCol_FrameBgHovered, {18 / 255.0f, 56 / 255.0f, 136 / 255.0f, 1.0f}},
    {ImGuiCol_FrameBgActive, {24 / 255.0f, 66 / 255.0f, 152 / 255.0f, 1.0f}},
    {ImGuiCol_Button, {14 / 255.0f, 50 / 255.0f, 124 / 255.0f, 1.0f}},
    {ImGuiCol_ButtonHovered, {30 / 255.0f, 80 / 255.0f, 176 / 255.0f, 1.0f}},
    {ImGuiCol_ButtonActive, {40 / 255.0f, 94 / 255.0f, 196 / 255.0f, 1.0f}},
    {ImGuiCol_Header, {30 / 255.0f, 80 / 255.0f, 176 / 255.0f, 1.0f}},
    {ImGuiCol_HeaderHovered, {36 / 255.0f, 90 / 255.0f, 190 / 255.0f, 1.0f}},
    {ImGuiCol_HeaderActive, {243 / 255.0f, 154 / 255.0f, 43 / 255.0f, 0.35f}},
    {ImGuiCol_Separator, {1.0f, 1.0f, 1.0f, 0.18f}},
    {ImGuiCol_ScrollbarGrab, {1.0f, 1.0f, 1.0f, 0.45f}},
    {ImGuiCol_ScrollbarGrabHovered, {1.0f, 1.0f, 1.0f, 0.6f}},
    {ImGuiCol_TableBorderLight, {1.0f, 1.0f, 1.0f, 0.1f}},
    {ImGuiCol_TableBorderStrong, {1.0f, 1.0f, 1.0f, 0.1f}},
};
constexpr int SheetColorCount = int(sizeof(SheetColors) / sizeof(*SheetColors));
// M-R13: the LBPPC look's (launcher/lbppc_theme.py): the window clear (the skin paints the felt), fields in FIELD with
// lime edges, the open-list highlight orange. The same entries as SheetColors (one pop count).
constexpr std::pair<ImGuiCol, ImVec4> StitchedColors[] = {
    {ImGuiCol_WindowBg, {0.0f, 0.0f, 0.0f, 0.0f}},
    {ImGuiCol_PopupBg, {22 / 255.0f, 26 / 255.0f, 42 / 255.0f, 0.99f}},
    {ImGuiCol_Border, {160 / 255.0f, 210 / 255.0f, 70 / 255.0f, 0.55f}},
    {ImGuiCol_FrameBg, {36 / 255.0f, 42 / 255.0f, 62 / 255.0f, 1.0f}},
    {ImGuiCol_FrameBgHovered, {48 / 255.0f, 56 / 255.0f, 82 / 255.0f, 1.0f}},
    {ImGuiCol_FrameBgActive, {58 / 255.0f, 66 / 255.0f, 96 / 255.0f, 1.0f}},
    {ImGuiCol_Button, {36 / 255.0f, 42 / 255.0f, 62 / 255.0f, 1.0f}},
    {ImGuiCol_ButtonHovered, {242 / 255.0f, 140 / 255.0f, 40 / 255.0f, 0.55f}},
    {ImGuiCol_ButtonActive, {242 / 255.0f, 140 / 255.0f, 40 / 255.0f, 0.8f}},
    {ImGuiCol_Header, {242 / 255.0f, 140 / 255.0f, 40 / 255.0f, 0.35f}},
    {ImGuiCol_HeaderHovered, {242 / 255.0f, 140 / 255.0f, 40 / 255.0f, 0.5f}},
    {ImGuiCol_HeaderActive, {242 / 255.0f, 140 / 255.0f, 40 / 255.0f, 0.65f}},
    {ImGuiCol_Separator, {160 / 255.0f, 210 / 255.0f, 70 / 255.0f, 0.25f}},
    // M-R17: a scrollbar that shows (lime), so a page with more rows than fit reads as one that scrolls.
    {ImGuiCol_ScrollbarGrab, {160 / 255.0f, 210 / 255.0f, 70 / 255.0f, 0.6f}},
    {ImGuiCol_ScrollbarGrabHovered, {160 / 255.0f, 210 / 255.0f, 70 / 255.0f, 0.85f}},
    {ImGuiCol_TableBorderLight, {1.0f, 1.0f, 1.0f, 0.1f}},
    {ImGuiCol_TableBorderStrong, {1.0f, 1.0f, 1.0f, 0.1f}},
};
static_assert(sizeof(StitchedColors) == sizeof(SheetColors));

// The sheet window, its sidebar and the page's heading; false (all popped) when the window is collapsed away.
// M-R13: what the row table's states depend on, this frame (Menu).
MenuRows::Values MenuValues() {
    const auto& s = BbSettings::Get();
    const auto env_on = [](const char* name) {
        const char* value = std::getenv(name);
        return value && *value;
    };
    const char* online_flag = std::getenv("BB_ONLINE");
    const char* trophies = std::getenv("LBPPC_TROPHIES");
    const char* sensors = std::getenv("LBPPC_MOTION_SENSORS");
    MenuRows::Values v;
    v.frame_rate_fixed_online = BbSettings::FrameRateOnline();
    v.frame_rate_restart = BbSettings::FrameRateNeedsRestart();
    v.started_at_30 = s.startup_frame_rate_limit == BbSettings::FrameRateOriginal;
    v.online = (online_flag && online_flag[0] == '1') || env_on("BB_SHADNET_NPID") || env_on("LBPPC_NP_USER");
    v.frame_gen = s.frame_gen;
    v.dlssg_max_multiplier = s.dlssg_max_multiplier;
    v.create_hooks = Lbp3Freecam::Get().supported != 0;
    v.mouse_create = s.mouse_create;
    const char* offline_only = std::getenv("LBPPC_MOUSE_FREECAM_OFFLINE_ONLY");
    v.mouse_freecam_offline_only = offline_only && offline_only[0] == '1';
    const char* mouse_online = std::getenv("LBPPC_MOUSE_ONLINE");
    v.mouse_online = !(mouse_online && mouse_online[0] == '0'); // 0.2.0-beta1: on unless LBPPC_MOUSE_ONLINE=0
    const char* teleport_online = std::getenv("LBPPC_TELEPORT_ONLINE");
    v.teleport_online = teleport_online && teleport_online[0] == '1';
    v.trophies_forced_off = trophies && trophies[0] == '0';
    v.motion_sensors_off = sensors && sensors[0] == '0';
    v.vsync_fixed = BbSettings::VsyncFixed();
    v.local_players_fixed = env_on("LBPPC_LOCAL_PLAYERS");
    v.create_limit_fixed = env_on("LBPPC_LEVEL_LIMITS");
    v.create_limit_restart = BbSettings::CreateLimitNeedsRestart();
    v.recording_active = Lbp3Record::GetStatus().active;
    v.other_restart = BbSettings::FsrSettingsNeedRestart() || s.object_motion != s.startup_object_motion ||
                      BbSettings::ResolutionNeedsRestart();
    return v;
}

// M-R13: the same layout draws look 3 (their blueprint) and look 4 (the LBPPC look); `skin` holds what differs.
// M-R17 (Ethan's feedback): the layout is MenuSheet's (bbport_menu_sheet.cpp), which menu-preview runs too: a top tab
// bar instead of the sidebar, every rectangle computed from the window before drawing.
MenuRows::FocusRule focus_rule; // the LBPPC look: the first row takes the focus on open and on a page change
MenuSheet::Frame sheet_frame;   // this frame's sheet (BeginSheet -> EndSheet)
MenuSheet::Actions sheet_actions;
// A change waits for a restart (the footer's Apply and restart).
bool RestartPending() {
    const auto& s = BbSettings::Get();
    return BbSettings::FsrSettingsNeedRestart() || s.object_motion != s.startup_object_motion ||
           BbSettings::ResolutionNeedsRestart() || BbSettings::FrameRateNeedsRestart() ||
           !MenuRows::RestartNote(menu_values).empty();
}
bool BeginSheet(bool& keep_open, const MenuSkin::Skin& skin) {
    auto& s = BbSettings::Get();
    const ImGuiIO& io = ImGui::GetIO();
    // The page: the menu file's tab= (wanted_page), else the last one (menu_tab); MenuSheet::Begin adds L1 / R1,
    // Q / E and a tab clicked.
    const int requested = wanted_page.load();
    sheet_frame = {};
    sheet_actions = {};
    sheet_frame.page = requested >= 0 && requested < PageCount ? requested : CurrentPage();
    sheet_frame.pad = SDL_HasGamepad();
    sheet_frame.fps = FpsText();
    sheet_frame.restart = RestartPending();
    sheet_frame.note = skin.controller ? MenuRows::RestartNote(menu_values) : std::string();
    sheet_frame.online = skin.controller && menu_values.online;
    sheet_frame.key_input = requested < 0 && !io.WantTextInput;
    const std::pair<ImGuiCol, ImVec4>* colors = skin.strip ? StitchedColors : SheetColors;
    for (int i = 0; i < SheetColorCount; ++i) {
        ImGui::PushStyleColor(colors[i].first, colors[i].second);
    }
    if (!MenuSheet::Begin(skin, base_scale, sheet_frame, sheet_actions)) {
        ImGui::PopStyleColor(SheetColorCount);
        return false;
    }
    if (sheet_frame.page != CurrentPage()) {
        s.menu_tab = MenuRows::SavedFromPage(sheet_frame.page);
        dirty = true;
    }
    if (sheet_actions.close) {
        keep_open = false;
    }
    sheet_page = sheet_frame.page;
    if (skin.controller && focus_rule.Update(true, sheet_page)) {
        focus_first_row = true; // BeginPage: the page's first row
    }
    sheet_active = true;
    stitched_active = skin.strip;
    strip_now = {};
    return true;
}
// The rows are drawn: the description strip (LBPPC look), the footer (button prompts, the restart button, Quit game,
// the frame rate and the restart / online note) and the window's end (MenuSheet::End); then what the player asked.
void EndSheet(const MenuSkin::Skin& skin) {
    sheet_active = false;
    stitched_active = false;
    if (skin.strip) {
        // The row under the cursor or the pad's focus; the last one stays while nothing is (no flicker).
        if (strip_now.set) {
            strip_shown = strip_now;
        }
        if (!strip_shown.set) {
            strip_shown = {"Move the cursor or the controller's focus onto a setting: what it does and when it applies "
                           "show here.",
                           {MenuRows::State::Info, ""},
                           true};
        }
    }
    MenuSheet::End(skin, base_scale, sheet_frame, sheet_actions, skin.strip ? strip_shown.description.c_str() : "",
                   skin.strip ? strip_shown.status : MenuRows::Status{MenuRows::State::Info, ""});
    ImGui::PopStyleColor(SheetColorCount);
    if (sheet_actions.quit) { // the same exit as the window's close button
        if (dirty) {
            dirty = false;
            BbSettings::Save();
        }
        SDL_Event quit{};
        quit.type = SDL_EVENT_QUIT;
        SDL_PushEvent(&quit);
    }
    if (sheet_actions.restart) {
        BbSettings::Save();
        runtime_restart();
    }
}

void Menu() {
    auto& s = BbSettings::Get();
    bool keep_open = true;
    // merge M-R9: their page layout (look 3); M-R13: the LBPPC look (4) is the same layout in the launcher's palette.
    const bool sheet = applied_style == BbSettings::MenuStyleSheet || applied_style == BbSettings::MenuStyleStitched;
    const MenuSkin::Skin& skin =
        applied_style == BbSettings::MenuStyleStitched ? MenuSkin::Stitched() : MenuSkin::Blueprint();
    menu_values = MenuValues();
    if (sheet) {
        if (!BeginSheet(keep_open, skin)) {
            return;
        }
    } else {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + 40.0f * base_scale,
                                   viewport->WorkPos.y + 40.0f * base_scale),
                            ImGuiCond_Appearing);
    ImGui::SetNextWindowSize(ImVec2(620.0f * base_scale, 0.0f), ImGuiCond_Appearing);
    // A menu taller than the screen would leave its last row (Close) off screen: the window
    // stays within the screen (below its 40 px offset) and scrolls instead.
    ImGui::SetNextWindowSizeConstraints(
        ImVec2(0.0f, 0.0f),
        ImVec2(FLT_MAX, std::max(viewport->WorkSize.y - 60.0f * base_scale, 200.0f * base_scale)));
    static const std::string title = "LBPPC - Settings (" + MenuOpeners() + ")###settings";
    if (!ImGui::Begin(title.c_str(), &keep_open, ImGuiWindowFlags_NoCollapse)) {
        ImGui::End();
        return;
    }
    ImGui::Text("%s", FpsText().c_str());
    }

    // lbppc: the temporal upscalers (FSR 3/4, DLSS, TAA) need a frame layout they know (Bloodborne's); none works
    // with LBP3's yet, so their section is left out. LBPPC_UPSCALER_MENU=1 (development) shows it.
    static const bool upscaler_menu = [] {
        const char* env = std::getenv("LBPPC_UPSCALER_MENU");
        return env && env[0] == '1';
    }();
    // lbp3 (merge M-R6): pages as LittleBigPlanet 3 PC's menu has them (lbppc.ini menu_tab keeps the last one).
    if (!sheet && !ImGui::BeginTabBar("##pages")) {
        ImGui::End();
        return;
    }
    if (BeginPage(PagePicture)) {
    PageSection("Picture");
    {
        // lbppc (0.2.0, M-R13): the Upscaler (lbppc.ini upscaling / upscaling_quality, as the launcher's Game page;
        // lbppc_upscaling.h). FSR 3.1, FSR 4 and DLSS switch live at the same quality; the rest after a restart.
        namespace Up = LbpUpscaling;
        LbpUpscaling::Support support;
        support.fsr4 = s.fsr4_supported || s.fsr411_supported || AnyFsr41();
        support.dlss = s.dlss_supported;
        const char* dlss_problem = s.dlss_problem.load();
        support.dlss_reason = dlss_problem && std::strstr(dlss_problem, "not installed") ? "the DLSS files are not installed"
                              : dlss_problem ? dlss_problem : nullptr;
        const int start = s.startup_upscaling >= 0 ? s.startup_upscaling : (Fsr1On() ? int(Up::Fsr1) : int(Up::Off));
        const int choice = s.upscaling >= 0 ? s.upscaling.load() : start;
        const int start_quality = s.startup_upscaling_quality >= 0 ? s.startup_upscaling_quality : Up::DefaultQuality;
        const int quality = s.upscaling_quality >= 0 ? s.upscaling_quality.load() : start_quality;
        if (ImGui::BeginCombo("Upscaler", Up::ChoiceNames[choice])) {
            for (int c = 0; c < Up::ChoiceCount; ++c) {
                const char* reason = Up::Unavailable(c, support);
                ImGui::BeginDisabled(reason != nullptr);
                if (ImGui::Selectable(Up::ChoiceNames[c], c == choice) && c != choice) {
                    Store(s.upscaling, c, true);
                    if (s.upscaling_quality < 0) Store(s.upscaling_quality, quality, true);
                    if (Up::Temporal(c) && Up::Temporal(start)) { // live: the same render size
                        const int live = c == Up::Dlss ? BbSettings::UpscalerDlss
                                         : c == Up::Fsr3 ? BbSettings::UpscalerFsr3
                                         : AnyFsr41() ? BbSettings::UpscalerFsr412
                                         : s.fsr4_supported ? BbSettings::UpscalerFsr4 : BbSettings::UpscalerFsr411;
                        Store(s.upscaler, live, true);
                    } else if (Up::Temporal(start)) {
                        Store(s.upscaler, int(BbSettings::UpscalerOff), true); // stretched until the restart
                    }
                }
                ImGui::EndDisabled();
                if (reason) {
                    ImGui::SameLine();
                    ImGui::TextDisabled("- %s", reason);
                }
            }
            ImGui::EndCombo();
        }
        Hint("Off and FSR 1 draw the game at the launcher's Resolution (FSR 1 sharpens it up to your window). FSR 3.1, "
             "FSR 4 and DLSS draw the scene below the Resolution and rebuild the detail from several frames, with the "
             "menus and text at the full Resolution. FSR 3.1 runs on any GPU, FSR 4 on AMD Radeon RX 9000, DLSS on "
             "NVIDIA RTX.");
        if (Up::Temporal(choice)) {
            if (ImGui::BeginCombo("Quality", Up::QualityNames[quality])) {
                for (int q = 0; q < Up::QualityCount; ++q) {
                    char label[64];
                    if (q == Up::Native) {
                        std::snprintf(label, sizeof(label), "%s (anti-aliasing only)", Up::QualityNames[q]);
                    } else {
                        std::snprintf(label, sizeof(label), "%s (%.1fx)", Up::QualityNames[q], Up::QualityScales[q]);
                    }
                    if (ImGui::Selectable(label, q == quality)) Store(s.upscaling_quality, q, q != quality);
                }
                ImGui::EndCombo();
            }
            Hint("How far below the Resolution the scene is drawn: Quality 1.5x, Balanced 1.7x, Performance 2x fewer "
                 "pixels per side. Native AA draws at the Resolution and only smooths the edges.");
        }
        u32 game_w, game_h;
        GameSize(game_w, game_h);
        if (Up::NeedsRestart(start, start_quality, choice, quality)) {
            ImGui::TextDisabled("Applies after a restart");
        } else if (Up::Temporal(choice) && output_width && output_width > game_w) {
            ImGui::Text("Scene at %u x %u, shown at %u x %u", game_w, game_h, output_width, output_height);
        } else if (output_width && (output_width > game_w || output_height > game_h)) {
            ImGui::Text("Drawn at %u x %u, shown at %u x %u: %s", game_w, game_h, output_width, output_height,
                        Fsr1On() ? "upscaled with FSR 1" : "stretched");
        } else {
            ImGui::Text("Drawn at %u x %u", game_w, game_h);
        }
    }
    Checkbox("Bloom", s.bloom);
    Hint("The game's glow around bright parts of the picture. Off: no glow; the rest of the picture is unchanged. "
         "Applies at once.");
    FireRows();
    if (upscaler_menu) {
    PageSection("Temporal upscaling");
    static const char* upscalers[] = {"Off", "FSR 3.1", "FSR 4 (INT8)", "FSR 4.1.1 (experimental)",
                                     "TAA (native anti-aliasing)", "DLSS (NVIDIA RTX)", "FSR 4.1.2 (experimental)"};
    static const char* later[] = {"XeSS"};
    int upscaler = s.upscaler;
    if (ImGui::BeginCombo("Upscaler", IsFsr41(upscaler) ? Fsr41Ui::Text(Fsr41Ui::Family) : upscalers[upscaler])) {
        static const int order[] = {BbSettings::UpscalerOff, BbSettings::UpscalerFsr3,
            BbSettings::UpscalerFsr4,
#ifdef _WIN32
            BbSettings::UpscalerFsr412,
#else
            BbSettings::UpscalerFsr411,
#endif
            BbSettings::UpscalerTaa, BbSettings::UpscalerDlss};
        static_assert(sizeof(order) / sizeof(*order) == BbSettings::UpscalerCount - 1);
        for (const int i : order) {
            const bool supported = i == BbSettings::UpscalerFsr4 ? s.fsr4_supported.load()
                : i == BbSettings::UpscalerFsr411 ? s.fsr411_supported.load()
                : i == BbSettings::UpscalerFsr412 ? AnyFsr41()
                : i == BbSettings::UpscalerDlss   ? s.dlss_supported.load() : true;
            ImGui::BeginDisabled(!supported);
            const bool family = i == BbSettings::UpscalerFsr412;
            if (ImGui::Selectable(family ? Fsr41Ui::Text(Fsr41Ui::Family) : upscalers[i],
                                  family ? IsFsr41(upscaler) : i == upscaler)) {
                if (family) {
                    if (!IsFsr41(upscaler)) {
                        bool restored=false;
                        if(s.FsrMethodSupported(s.fsr41_version,s.fsr411_backend)) {
                            Store(s.upscaler,s.fsr41_version.load(),true);
                            restored=true;
                        }
                        if(!restored) for (const auto& route : Fsr41Routes) {
                            if (!s.FsrMethodSupported(route.version, route.backend)) continue;
                            Store(s.fsr41_version, route.version, true);
                            Store(s.fsr411_backend, route.backend, true);
                            Store(s.upscaler, route.version, true);
                            break;
                        }
                    }
                } else Store(s.upscaler, i, true);
            }
            ImGui::EndDisabled();
            if (!supported) {
                ImGui::SameLine();
                if (family) {
                    ImGui::TextDisabled("- %s", Fsr41Ui::Text(Fsr41Ui::Unavailable));
                } else if (i == BbSettings::UpscalerFsr411) {
                    ImGui::TextDisabled("- unavailable");
                    if (const char* problem = s.fsr411_problem.load()) Hint(problem);
                } else {
                    ImGui::TextDisabled("- unsupported by this GPU");
                }
            }
        }
        for (const char* name : later) {
            ImGui::BeginDisabled();
            ImGui::Selectable(name, false);
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::TextDisabled("- in development");
        }
        ImGui::EndCombo();
    }
#ifdef _WIN32
    const bool fsr411_selected = IsFsr41(s.upscaler);
    const std::string settings_button = std::string(Fsr41Ui::Text(Fsr41Ui::Settings))+"##FSR41SettingsButton";
    ImGui::BeginDisabled(!fsr411_selected);
    if (ImGui::Button(settings_button.c_str())) ImGui::OpenPopup("###FSR41Settings");
    ImGui::EndDisabled();
    if (fsr411_selected) {
        ImGui::SameLine();
        for (const auto& route : Fsr41Routes) if (route.version==s.upscaler && route.backend==s.fsr411_backend)
            ImGui::TextDisabled("%s: %s", Fsr41Ui::Text(Fsr41Ui::Selected), route.title);
    } else if (!AnyFsr41()) ImGui::TextDisabled("%s", Fsr41Ui::Text(Fsr41Ui::Unavailable));
    Fsr41Settings();
    if (const char* problem = s.fsr4_method_problem.load(); problem && fsr411_selected) {
        ImGui::PushTextWrapPos();
        ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.3f, 1.0f), "%s", problem);
        ImGui::PopTextWrapPos();
    }
#endif
    if (const char* problem = s.dlss_problem.load(); problem && upscaler == BbSettings::UpscalerDlss) {
        ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.3f, 1.0f), "DLSS: %s", problem);
    }
    if (const char* problem = s.fsr4_problem.load()) {
        ImGui::PushTextWrapPos();
        ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.3f, 1.0f), "FSR 4 unavailable: %s", problem);
        if (!BbSettings::IsFsr4(s.upscaler))
            ImGui::TextUnformatted("The selected mode is active. You can select FSR 4 again.");
        ImGui::PopTextWrapPos();
    }
    if (BbSettings::IsFsr4(s.upscaler)) {
        if (s.upscaler == BbSettings::UpscalerFsr412) {
            Hint("FSR 4.1.2 uses the original AMD Vulkan driver or AMD DX12 bridge. Both FSR 4.1.1 methods remain available.");
        } else if (s.upscaler == BbSettings::UpscalerFsr411) {
#ifdef _WIN32
            Hint("FSR 4.1.1 temporal upscaling uses the method selected above. AMD DX12 is included in the Windows package; Vulkan assets can be downloaded in the launcher. Quality presets and sharpening apply to both methods.");
#else
            Hint("FSR 4.1.1 uses the Vulkan model passes. One model covers Native through Performance, with another for Ultra Performance. See tools/fsr4cap/build_assets.sh for asset preparation.");
#endif
        } else {
            Hint("FSR 4 INT8 uses the v07 model from the AMD FidelityFX SDK. Higher quality than FSR 3.1, with more GPU work. Changing presets rebuilds the model and may pause briefly. Assets: tools/fetch_fsr4_assets.sh.");
        }
        Checkbox("FSR 4: auto exposure", s.fsr4_auto_exposure);
        Checkbox("FSR 4: invert jitter", s.fsr4_invert_jitter);
        Hint("Ghosting diagnostics: FSR 4 uses exposure to normalize color and decide when to discard history. These options apply immediately.");
    }
    const bool upscaler_on = s.upscaler != BbSettings::UpscalerOff;
    const bool taa = s.upscaler == BbSettings::UpscalerTaa;
    ImGui::BeginDisabled(!upscaler_on);
    ImGui::BeginDisabled(taa);
    int preset = taa ? BbSettings::NativeAA : s.preset.load();
    char preset_label[64];
    std::snprintf(preset_label, sizeof(preset_label), "%s (x%.1f)", BbSettings::PresetName(preset),
                  BbSettings::PresetScale(preset));
    if (ImGui::BeginCombo("Preset", preset_label)) {
        for (int i = 0; i < BbSettings::PresetCount; ++i) {
            char label[64];
            const float scale = BbSettings::PresetScale(i);
            const int output = s.output_res;
            std::snprintf(label, sizeof(label), "%s (x%.1f, render %dx%d)",
                          BbSettings::PresetName(i), scale,
                          int(std::lround(BbSettings::OutputWidths[output] / scale / 2) * 2),
                          int(std::lround(BbSettings::OutputHeights[output] / scale / 2) * 2));
            if (ImGui::Selectable(label, i == preset)) {
                Store(s.preset, i, true);
            }
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    if (taa) {
        ImGui::TextWrapped("TAA smooths the scene at output resolution without FSR upscaling. The saved upscaling preset returns when you select an upscaler.");
    }
    ImGui::Text("Active scene resolution: %d x %d", s.active_render_width.load(),
                s.active_render_height.load());
    if (BbSettings::FixedRenderSession()) {
        ImGui::Text("Startup preset: %s", BbSettings::PresetName(s.startup_preset));
        if (const char* automatic = std::getenv("BB_AUTO_RENDER_RES");
            automatic && automatic[0] == '1') {
            Hint("At outputs other than 1080p, the scene resolution is patched at startup. Changes to the preset or output require a restart. This saves GPU work on older GPUs. Non-16:9 outputs always use this path to keep camera and HUD geometry synchronized.");
        } else {
            Hint("BB_RENDER_RES fixes the scene resolution at startup. Remove this explicit override to allow live resolution and preset changes. Changes to aspect ratio still require a restart.");
        }
    } else {
        Hint("Native AA uses the upscaler for anti-aliasing. Other presets reduce scene resolution relative to the output. The HUD is drawn at output resolution. Preset changes apply on the next frame in a live session.");
    }
    Checkbox("Sharpening (RCAS)", s.sharpen);
    ImGui::BeginDisabled(!s.sharpen);
    // lbppc (0.2.0-beta2): DLSS has its own Sharpness (lbppc.ini dlss_sharpness, 0.50 by default); the others share one.
    if (s.upscaler == BbSettings::UpscalerDlss) {
        Slider("Sharpness (DLSS)", s.dlss_sharpness, 0.0f, 2.0f);
        Hint("DLSS's own sharpening, 0.50 by default (the other upscalers keep theirs, 0.30). Ctrl+click the slider to "
             "enter an exact value.");
    } else {
        Slider("Sharpness", s.sharpness, 0.0f, 2.0f);
        Hint("Up to 1 uses the upscaler sharpening pass (RCAS). Values above 1 add another RCAS pass. Ctrl+click the slider to enter an exact value.");
    }
    ImGui::EndDisabled();
    Checkbox("Subpixel jitter", s.jitter);
    Hint("The camera shifts by a fraction of a pixel each frame so the upscaler can recover detail across multiple frames. Without jitter, it only smooths using frame history.");

    PageSection("Reactive mask");
    ImGui::BeginDisabled(taa);
    Checkbox("Enable mask", s.reactive);
    Hint("Marks transparent effects such as particles and fog so the upscaler relies less on history. Reduces trails, but can increase shimmer behind those effects.");
    ImGui::BeginDisabled(!s.reactive);
    Slider("Scale", s.reactive_scale, 0.0f, 4.0f);
    Slider("Threshold", s.reactive_threshold, 0.0f, 1.0f);
    Slider("Maximum", s.reactive_max, 0.0f, 1.0f);
    bool show_mask = s.debug_view == BbSettings::DebugReactive;
    if (ImGui::Checkbox("Show mask (debug)", &show_mask)) {
        s.debug_view = show_mask ? BbSettings::DebugReactive : BbSettings::DebugNone;
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    // Off on this GPU whatever the setting (vk_object_motion.cpp): greyed out, with the reason.
    const char* motion_unavailable = s.object_motion_unavailable.load();
    ImGui::BeginDisabled(motion_unavailable != nullptr);
    Checkbox("Object motion vectors", s.object_motion);
    ImGui::EndDisabled();
    if (motion_unavailable) {
        ImGui::TextDisabled("%s", motion_unavailable);
    }
    Hint("Accurate vectors for animated objects reduce breakup on clothing and weapons during movement. Static geometry receives no extra pass. Changes require a restart.");
#ifdef _WIN32
    const bool cache_available = !motion_unavailable && s.object_motion &&
        (s.upscaler == BbSettings::UpscalerFsr3 || BbSettings::IsFsr4(s.upscaler));
    ImGui::BeginDisabled(!cache_available);
    Checkbox(Fsr41Ui::Text(Fsr41Ui::MotionCacheLabel), s.object_motion_cache);
    ImGui::EndDisabled();
    Hint(Fsr41Ui::Text(Fsr41Ui::MotionCacheHelp));
    if (cache_available && BbSettings::FsrSettingsNeedRestart()) {
        const bool active = s.startup_object_motion_cache && s.startup_object_motion &&
            (s.startup_upscaler == BbSettings::UpscalerFsr3 || BbSettings::IsFsr4(s.startup_upscaler));
        ImGui::TextDisabled("Startup cache mode: %s; changes apply after restart", active ? "On" : "Off");
    }
#endif
    bool show_motion = s.debug_view == BbSettings::DebugMotion;
    if (ImGui::Checkbox("Show motion vectors (debug)", &show_motion)) {
        s.debug_view = show_motion ? BbSettings::DebugMotion : BbSettings::DebugNone;
    }
    Hint("Red/green: horizontal/vertical motion (8 pixels = full brightness). Blue: the pixel has accurate object motion, beyond camera motion. A moving object with no blue or red/green is treated as stationary and may leave trails.");
    ImGui::EndDisabled(); // upscaler off

    }
    EndPage();
    }

    if (BeginPage(PageFrameRate)) {
    FrameRateRows();
    PageSection("Frame generation");
    static const char* frame_gens[] = {"Off", "FSR 3.1 (any GPU)", "DLSS (NVIDIA RTX 40/50)",
        "AMD ML-FG 4.0.1 (RX 9000, 2x SDR, experimental)",
        "AMD ML-FG 4.0.2 (RX 9000, 2x SDR, experimental)"};
    static_assert(sizeof(frame_gens) / sizeof(*frame_gens) == BbSettings::FrameGenCount);
    const int frame_gen = s.frame_gen;
    if (ImGui::BeginCombo("Frame generation", frame_gens[frame_gen])) {
        for (int i = 0; i < BbSettings::FrameGenCount; ++i) {
            if (BbSettings::IsMlFrameGen(i) && !upscaler_menu) {
                continue; // lbppc: not offered (the launcher's choices: off, FSR 3.1, DLSS)
            }
            const bool supported = (i != BbSettings::FrameGenDlss || s.dlssg_max_multiplier > 1) &&
                (!BbSettings::IsMlFrameGen(i) || s.MlFgSupported(i));
            ImGui::BeginDisabled(!supported);
            if (ImGui::Selectable(frame_gens[i], i == frame_gen)) {
                BbSettings::SelectFrameGen(i);
                // lbp3 (merge M-R6; their rule): frame generation or the game's own extra frames, never both; merge
                // M-R11: only with LBPPC_60FPS_WITH_FG=0 (both run together by default).
                if (BbSettings::NeverBoth() && i != BbSettings::FrameGenOff &&
                    s.frame_rate_limit != BbSettings::FrameRateOriginal) {
                    s.frame_rate_limit = BbSettings::FrameRateOriginal;
                }
                dirty = true;
            }
            ImGui::EndDisabled();
            if (!supported) {
                ImGui::SameLine();
                ImGui::TextDisabled(BbSettings::IsMlFrameGen(i) ? "- unavailable" : "- unsupported by this GPU");
                if (BbSettings::IsMlFrameGen(i))
                    if (const char* problem = s.MlFgProblem(i)) Hint(problem);
            }
        }
        ImGui::EndCombo();
    }
    Describe(MenuRows::FrameGen); // M-R13: the row table's words ("Shows in the game, not in menus.")
    const int max_multiplier =
        s.frame_gen == BbSettings::FrameGenDlss ? s.dlssg_max_multiplier.load() : 2;
    ImGui::BeginDisabled(s.frame_gen == BbSettings::FrameGenOff || max_multiplier <= 2);
    int multiplier = std::min(s.frame_gen_multiplier.load(), max_multiplier);
    if (ImGui::SliderInt("Multiplier", &multiplier, 2, std::max(max_multiplier, 2), "%dx")) {
        Store(s.frame_gen_multiplier, multiplier, true);
    }
    ImGui::EndDisabled();
    Describe(MenuRows::Multiplier); // M-R13: greyed with the reason ("2x with FSR 3.1 and RTX 40")
    RowCheckbox(MenuRows::FitDisplay, s.frame_gen_fit_display); // greyed while frame generation is off
    // What runs now (fitted: at most the frames the display shows between two of the game's).
    if (s.ActiveFrameGen() != BbSettings::FrameGenOff && !s.frame_gen_hdr && s.frame_gen_display_hz > 0) {
        const int now = std::min(s.frame_gen_now.load(), multiplier - 1);
        if (now > 0 && s.frame_gen_flip_limit > 0) {
            ImGui::TextDisabled("Now %dx on a %d Hz display; V-Sync (FIFO) caps the game at %d FPS",
                                now + 1, s.frame_gen_display_hz.load(),
                                s.frame_gen_flip_limit.load());
        } else if (now > 0) {
            ImGui::TextDisabled("Now %dx on a %d Hz display", now + 1,
                                s.frame_gen_display_hz.load());
        } else if (s.frame_gen_fit_display) {
            ImGui::TextDisabled("Paused: no room on a %d Hz display at this frame rate",
                                s.frame_gen_display_hz.load());
        } else {
            ImGui::TextDisabled("Paused: presenting fell behind (V-Sync on a slower display?)");
        }
    }
    if (BbSettings::IsMlFrameGen(s.frame_gen)) {
        if (const char* problem = s.MlFgProblem(s.frame_gen)) {
            ImGui::PushTextWrapPos();
            ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.3f, 1.0f), "%s", problem);
            ImGui::PopTextWrapPos();
        }
        if (s.frame_gen_hdr)
            ImGui::TextDisabled("ML-FG paused: HDR output.");
    }
    if (const char* problem = s.frame_gen_problem.load(); problem && !s.frame_gen_hdr) {
        ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.3f, 1.0f), "%s", problem);
    }
    EndPage();
    }

    // M-R13: the seven pages (the Display page's block is the old Picture page's, above; Frame rate leads the tabs).
    if (BeginPage(PageControls)) {
        PlayersRows();       // lbp3 (merge M-R7): controllers and players first
        ButtonMappingRows(); // lbp3 (merge M-R7)
        ControlsRows();      // Mouse in Create mode
        EndPage();
    }
    if (BeginPage(PageCounter)) {
        // M-R13: the counter is drawn while this page is open (Render), so each switch shows at once.
        PageSection("Readouts");
        RowCheckbox(MenuRows::ShowFps, s.show_fps);
        RowCheckbox(MenuRows::ShowFrameTimes, s.show_frame_times);
        RowCheckbox(MenuRows::ShowLatency, s.show_latency);
        RowCheckbox(MenuRows::ShowVram, s.show_vram);
        RowCheckbox(MenuRows::ShowGpu, s.show_gpu);
        RowCheckbox(MenuRows::ShowCpu, s.show_cpu);
        RowCheckbox(MenuRows::ShowRam, s.show_ram);
        RowCheckbox(MenuRows::ShowGraph, s.show_fps_graph);
        RowCheckbox(MenuRows::ShowUpscaler, s.show_upscaler); // lbp3 (merge M-R7)
        if (ImGui::CollapsingHeader("More readouts")) { // closed by default
            RowCheckbox(MenuRows::GraphGameFrames, s.graph_game_frames);
            RowCheckbox(MenuRows::ShowRamTotal, s.show_ram_total);       // lbp3 (merge M-R7)
            RowCheckbox(MenuRows::ShowVramDriver, s.show_vram_driver);   // lbp3 (merge M-R9)
            RowCheckbox(MenuRows::ShowGpu3d, s.show_gpu_3d);             // lbp3 (merge M-R9)
            RowCheckbox(MenuRows::CounterColors, s.counter_colors);
        }
        // lbp3 (merge M-R8; their overlay Appearance): the counter's place, size, background and layout.
        PageSection("Appearance");
        static const char* const corners[] = {"Top left", "Top right", "Bottom left", "Bottom right"};
        ChoiceCombo("Corner", s.overlay_corner, corners);
        Describe(MenuRows::CounterCorner);
        {
            int size = s.overlay_scale;
            if (ImGui::SliderInt("Text size", &size, 50, 300, "%d%%")) {
                Store(s.overlay_scale, size, true);
            }
            Describe(MenuRows::CounterSize);
            int opacity = s.overlay_opacity;
            if (ImGui::SliderInt("Background opacity", &opacity, 0, 100, "%d%%")) {
                Store(s.overlay_opacity, opacity, true);
            }
            Describe(MenuRows::CounterOpacity);
        }
        static const char* const layouts[] = {"One line", "One item per line"};
        ChoiceCombo("Layout", s.overlay_layout, layouts);
        Describe(MenuRows::CounterLayout);
        EndPage();
    }
    if (BeginPage(PageGame)) {
        PageSection("Trophies");
        TrophiesRows();
        GameExtrasRows(); // the save list, Discord, mute, the menu look
        EndPage();
    }
    if (BeginPage(PageCapture)) {
        RecordingRows();
        if (Lbp3Freecam::Get().supported) { // only when on in this session (the hooks)
            FreecamRows();
            TeleportRows();
        } else {
            PageSection("Free camera and teleport");
            ImGui::TextDisabled("%s", MenuRows::StatusOf(MenuRows::FreeCamera, menu_values).text.c_str());
        }
        BugHuntingRows(); // effect capture and the bug report, closed by default
        EndPage();
    }
    if (BeginPage(PageAbout)) {
        AboutRows();
        EndPage();
    }
    if (!sheet) {
        ImGui::EndTabBar();
    }
    wanted_page = -1;

    // M-R13: a Create mouse switched on without its hooks also waits for a restart (MenuRows::RestartNote).
    const bool restart = BbSettings::FsrSettingsNeedRestart() ||
                         s.object_motion != s.startup_object_motion || BbSettings::ResolutionNeedsRestart() ||
                         BbSettings::FrameRateNeedsRestart() || !MenuRows::RestartNote(menu_values).empty();
    if (sheet) { // merge M-R9: their footer (prompts, restart button) and Quit in the sidebar
        EndSheet(skin);
        if (!keep_open) {
            SetOpen(false);
        }
        return;
    }
    if (restart) {
        ImGui::Separator();
        ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f),
                           "Changes will apply after restarting the game");
        if (ImGui::Button("Apply and restart")) {
            BbSettings::Save();
            runtime_restart();
        }
    }

    ImGui::Spacing();
    if (ImGui::Button("Close")) {
        keep_open = false;
    }
    // Issues #74, #116: leaving the game from the pad (this menu opens with L3+R3). A second
    // press confirms; the window thread then closes like the window's own close button.
    // (From bbport 0.51.)
    static bool quit_armed;
    ImGui::SameLine();
    // One ID for both labels ("###bb_quit"): with a new ID the button lost the pad's or keyboard's
    // focus at the first press, which disarmed it at once.
    if (ImGui::Button(quit_armed ? "Press again to quit###bb_quit" : "Quit game###bb_quit")) {
        if (quit_armed) {
            SDL_Event quit{};
            quit.type = SDL_EVENT_QUIT;
            SDL_PushEvent(&quit);
        }
        quit_armed = !quit_armed;
    }
    if (quit_armed && !ImGui::IsItemFocused() && !ImGui::IsItemHovered()) {
        quit_armed = false;
    }
    ImGui::SameLine();
    ImGui::TextDisabled("Settings are saved to lbppc.ini");
    ImGui::End();
    if (!keep_open) {
        SetOpen(false);
    }
}

// An invitation from another player (bbport_invite.h): window.cpp takes the answer.
void InvitationBox() {
    const std::string from = BbInvite::ShownFrom();
    if (from.empty()) {
        return;
    }
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
                                   viewport->WorkPos.y + viewport->WorkSize.y * 0.18f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowBgAlpha(0.94f);
    ImGui::Begin("##invitation", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::SetWindowFontScale(1.4f);
    ImGui::TextColored(ImVec4(0.95f, 0.64f, 0.23f, 1.0f), "%s invited you to play", from.c_str());
    ImGui::SetWindowFontScale(1.0f);
    ImGui::Separator();
    ImGui::Text("Cross (A) or Enter: join their game");
    ImGui::Text("Circle (B) or Esc: not now");
    ImGui::End();
}

const char* UpscalerLabel(int upscaler) {
    switch (upscaler) {
    case BbSettings::UpscalerFsr3: return "FSR 3.1";
    case BbSettings::UpscalerFsr4: return "FSR 4";
    case BbSettings::UpscalerFsr411: return "FSR 4.1.1";
    case BbSettings::UpscalerFsr412: return "FSR 4.1.2";
    case BbSettings::UpscalerTaa: return "TAA";
    case BbSettings::UpscalerDlss: return "DLSS";
    default: return "";
    }
}

// The upscaler's vendor colour, as the vendors brand them.
// TODO(port): Intel XeSS (blue, #0068B5) when it is implemented: add the enum value in
// bbport_settings.h and a case here.
ImVec4 UpscalerColor(int upscaler) {
    switch (upscaler) {
    case BbSettings::UpscalerDlss:
        return ImVec4(0.55f, 0.90f, 0.30f, 1.0f); // NVIDIA green
    case BbSettings::UpscalerFsr3:
    case BbSettings::UpscalerFsr4:
    case BbSettings::UpscalerFsr411:
    case BbSettings::UpscalerFsr412:
        return ImVec4(0.95f, 0.40f, 0.35f, 1.0f); // AMD red
    default:
        return ImVec4(0.75f, 0.75f, 0.75f, 1.0f); // TAA, off: no vendor
    }
}

/// The processor name Windows shows in System settings, read once (a reference: the counter asks
/// for it every frame).
const std::string& CpuName() {
#if defined(_WIN32)
    static const std::string name = [] {
        wchar_t buffer[256]{};
        DWORD bytes = sizeof(buffer);
        if (RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                         L"ProcessorNameString", RRF_RT_REG_SZ, nullptr, buffer, &bytes) !=
            ERROR_SUCCESS) {
            return std::string{};
        }
        char utf8[512]{};
        const int length =
            WideCharToMultiByte(CP_UTF8, 0, buffer, -1, utf8, sizeof(utf8), nullptr, nullptr);
        return std::string(utf8, length > 1 ? size_t(length - 1) : 0);
    }();
    return name;
#else
    static const std::string name;
    return name;
#endif
}

std::string gpu_name; ///< the Vulkan device's model name, set in Init
u32 output_width = 0, output_height = 0; ///< the presented size, set in Render

// A dim label, with every value starting in the same column (the reference overlay's look). The
// column is measured, not a constant: a longer label or a larger UI scale would otherwise crowd a
// value or clip it.
void Label(const char* text, float column) {
    ImGui::TextDisabled("%s", text);
    ImGui::SameLine(column);
}

// Frame-time graph: the last four seconds as a filled curve, milliseconds on the left, the same
// heights read as FPS on the right. Auto-ranged like a scope, no fixed reference lines: the axes
// carry the scale. Each axis gets a gutter sized from its own widest tick, and the plot is inset by
// half a line top and bottom, so no number sits on the curve or gets cut by the box.
void FrameTimeGraph(const std::array<float, FrameHistorySize>& history, size_t count, size_t next,
                    float average_ms) {
    char text[32];
    const float font = ImGui::GetFontSize();
    const float unit = 4.0f * base_scale;
    // The samples in ring order, oldest first. next is the next slot to write, so the oldest stored
    // one is count back from it (not next itself: it is unwritten until the ring has filled once).
    const size_t oldest = (next + FrameHistorySize - count) % FrameHistorySize;
    float lo = history[oldest];
    float hi = lo;
    for (size_t i = 1; i < count; ++i) {
        const float ms = history[(oldest + i) % FrameHistorySize];
        lo = std::min(lo, ms);
        hi = std::max(hi, ms);
    }
    // At least 4 ms of span, so a steady scene does not zoom into noise.
    if (hi - lo < 4.0f) {
        const float mid = 0.5f * (lo + hi);
        lo = mid - 2.0f;
        hi = mid + 2.0f;
    }
    lo = std::max(lo - 0.4f, 0.0f);
    hi += 0.4f;

    const float ticks[3] = {lo, 0.5f * (lo + hi), hi};
    float gutter_l = 0.0f, gutter_r = 0.0f;
    for (const float ms : ticks) {
        std::snprintf(text, sizeof(text), "%.1f", double(ms));
        gutter_l = std::max(gutter_l, ImGui::CalcTextSize(text).x);
        std::snprintf(text, sizeof(text), "%.0f", double(ms > 0.0f ? 1000.0f / ms : 0.0f));
        gutter_r = std::max(gutter_r, ImGui::CalcTextSize(text).x);
    }
    gutter_l += unit * 2.0f;
    gutter_r += unit * 2.0f;

    const float plot_w = 210.0f * base_scale;
    const float vpad = font * 0.5f + unit; // half a line above and below the plot
    const float w = gutter_l + plot_w + gutter_r;
    const float h = 60.0f * base_scale + 2.0f * vpad;

    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 end{origin.x + w, origin.y + h};
    ImGui::Dummy(ImVec2(w, h));
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImVec2 plot_min{origin.x + gutter_l, origin.y + vpad};
    const ImVec2 plot_max{end.x - gutter_r, end.y - vpad};
    IM_ASSERT(plot_max.x > plot_min.x && plot_max.y > plot_min.y); // gutters fit in the box
    const float plot_h = plot_max.y - plot_min.y;
    const ImVec4 tone = PaceColor(average_ms);
    const ImU32 line = ImGui::ColorConvertFloat4ToU32(tone);
    const ImU32 fill_top = ImGui::ColorConvertFloat4ToU32(ImVec4(tone.x, tone.y, tone.z, 0.35f));
    const ImU32 fill_bottom = ImGui::ColorConvertFloat4ToU32(ImVec4(tone.x, tone.y, tone.z, 0.02f));
    const ImU32 grid = ImGui::ColorConvertFloat4ToU32(ImVec4(1.0f, 1.0f, 1.0f, 0.08f));
    const bool plain = PlainCounter();
    const ImU32 ms_text = ImGui::ColorConvertFloat4ToU32(plain ? PlainValue : ImVec4(0.62f, 0.80f, 0.92f, 1.0f));
    const ImU32 fps_text = ImGui::ColorConvertFloat4ToU32(plain ? PlainValue : ImVec4(0.55f, 0.95f, 0.55f, 1.0f));

    draw->AddRectFilled(origin, end, ImGui::ColorConvertFloat4ToU32(ImVec4(0, 0, 0, 0.42f)),
                        4.0f * base_scale);
    const auto y_for = [&](float ms) {
        return plot_max.y - plot_h * (ms - lo) / (hi - lo);
    };
    for (int tick = 2; tick >= 0; --tick) {
        const float y = y_for(ticks[tick]);
        draw->AddLine(ImVec2(plot_min.x, y), ImVec2(plot_max.x, y), grid, 1.0f);
        std::snprintf(text, sizeof(text), "%.1f", double(ticks[tick]));
        draw->AddText(ImVec2(origin.x + unit, y - font * 0.5f), ms_text, text);
        std::snprintf(text, sizeof(text), "%.0f",
                      double(ticks[tick] > 0.0f ? 1000.0f / ticks[tick] : 0.0f));
        const ImVec2 size = ImGui::CalcTextSize(text);
        draw->AddText(ImVec2(end.x - unit - size.x, y - font * 0.5f), fps_text, text);
    }

    const float step = (plot_max.x - plot_min.x) / float(FrameHistorySize);
    ImVec2 points[FrameHistorySize];
    for (size_t i = 0; i < count; ++i) {
        const size_t sample = (oldest + i) % FrameHistorySize; // oldest first
        const float x = plot_min.x + step * float(i + 1);
        points[i] = ImVec2(x, std::clamp(y_for(history[sample]), plot_min.y, plot_max.y));
        draw->AddRectFilledMultiColor(ImVec2(x - step, points[i].y), ImVec2(x, plot_max.y),
                                      fill_top, fill_top, fill_bottom, fill_bottom);
    }
    draw->AddPolyline(points, int(count), line, ImDrawFlags_None, 1.5f * base_scale);
    draw->AddCircleFilled(points[count - 1], 2.2f * base_scale, line);
}

// lbp3 (merge M-R8; their overlay_layout 0, "One line"): the counter's values side by side, without the graph.
void FpsCounterLine() {
    const auto& s = BbSettings::Get();
    constexpr double gb = 1024.0 * 1024.0 * 1024.0;
    std::string text;
    char part[160];
    const auto add = [&](const char* value) {
        if (!text.empty()) {
            text += "  |  ";
        }
        text += value;
    };
    if (s.show_fps) {
        std::snprintf(part, sizeof(part), "%.1f FPS", frame_ms_avg > 0.0f ? 1000.0 / double(frame_ms_avg) : 0.0);
        add(part);
    }
    if (s.show_frame_times) {
        std::snprintf(part, sizeof(part), "%.1f ms", double(frame_ms_avg));
        add(part);
    }
    if (s.show_latency) {
        const float latency = s.latency_ms.load(std::memory_order_relaxed);
        std::snprintf(part, sizeof(part), latency > 0.0f ? "latency %.1f ms" : "latency --", double(latency));
        add(part);
    }
    if (const u64 used = vram_used.load(std::memory_order_relaxed); s.show_vram && used != 0) {
        std::snprintf(part, sizeof(part), "VRAM %.1f GB", double(used) / gb);
        add(part);
    }
    if (s.show_gpu) {
        const float gpu = Load().gpu.load(std::memory_order_relaxed);
        std::snprintf(part, sizeof(part), gpu < 0.0f ? "GPU --" : "GPU %.0f%%", double(gpu));
        add(part);
    }
    if (s.show_cpu) {
        const float cpu = Load().cpu.load(std::memory_order_relaxed);
        std::snprintf(part, sizeof(part), cpu < 0.0f ? "CPU --" : "CPU %.0f%%", double(cpu));
        add(part);
    }
    if (s.show_ram) {
        const u64 ram = Load().ram.load(std::memory_order_relaxed);
        std::snprintf(part, sizeof(part), ram == 0 ? "RAM --" : "RAM %.1f GB", double(ram) / gb);
        add(part);
    }
    if (s.show_upscaler) {
        u32 game_w, game_h;
        GameSize(game_w, game_h);
        const bool scaled = output_width && (output_width > game_w || output_height > game_h);
        add(scaled ? (Fsr1On() ? "FSR 1" : "Stretched") : "Native");
    }
    if (s.show_ram_total) {
        std::snprintf(part, sizeof(part), "PC %.0f GB", double(TotalMemory()) / gb);
        add(part);
    }
    if (s.show_vram_driver || s.show_gpu_3d) { // lbp3 (merge M-R9): their sampler, their item texts
        const Lbp3PerfStats::Sample& perf = PerfNow();
        if (s.show_gpu_3d) {
            std::snprintf(part, sizeof(part), perf.gpu_percent < 0.0f ? "GPU 3D n/a" : "GPU 3D %.0f%%",
                          double(perf.gpu_percent));
            add(part);
        }
        if (s.show_vram_driver) {
            std::snprintf(part, sizeof(part), perf.vram_used_gb < 0.0 ? "VRAM (driver) n/a" : "VRAM (driver) %.1f / %.1f GB",
                          perf.vram_used_gb, perf.vram_total_gb);
            add(part);
        }
    }
    if (!text.empty()) {
        ImGui::TextUnformatted(text.c_str());
    }
}

void FpsCounter() {
    const auto& s = BbSettings::Get();
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float pad = 12.0f * base_scale;
    // lbp3 (merge M-R8; their overlay_corner / overlay_opacity / overlay_scale): defaults top right, 50 %, 100 %.
    const int corner = std::clamp(s.overlay_corner.load(), 0, 3);
    const bool right = corner == 1 || corner == 3, bottom = corner >= 2;
    ImGui::SetNextWindowPos(ImVec2(right ? viewport->WorkPos.x + viewport->WorkSize.x - pad : viewport->WorkPos.x + pad,
                                   bottom ? viewport->WorkPos.y + viewport->WorkSize.y - pad : viewport->WorkPos.y + pad),
                            ImGuiCond_Always, ImVec2(right ? 1.0f : 0.0f, bottom ? 1.0f : 0.0f));
    ImGui::SetNextWindowBgAlpha(std::clamp(s.overlay_opacity.load(), 0, 100) / 100.0f);
    ImGui::Begin("##fps", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::SetWindowFontScale(std::clamp(s.overlay_scale.load(), 50, 300) / 100.0f);
    if (s.overlay_layout == 0) {
        FpsCounterLine();
        ImGui::SetWindowFontScale(1.0f);
        ImGui::End();
        return;
    }
    const ImVec4 pace = PaceColor(frame_ms_avg);
    const float rate = frame_ms_avg > 0.0f ? 1000.0f / frame_ms_avg : 0.0f;
    constexpr double gb = 1024.0 * 1024.0 * 1024.0;
    const float model_gap = 12.0f * base_scale;
    // One value column for the whole panel, as wide as the longest label it can show plus a gap.
    // Measured and constant, so values line up and never move when a switch is flipped.
    float column = 0.0f;
    for (const char* label : {"FPS:", "Frame:", "Latency:", "VRAM:", "GPU:", "CPU:", "RAM:", "Upscaler:", "PC RAM:"}) {
        column = std::max(column, ImGui::CalcTextSize(label).x);
    }
    if (s.show_vram_driver || s.show_gpu_3d) { // merge M-R9: wider only with their rows (LBPPC's counter as it was)
        column = std::max(column, ImGui::CalcTextSize("VRAM (driver):").x);
    }
    column += 10.0f * base_scale;
    if (s.show_fps) {
        Label("FPS:", column);
        ImGui::PushStyleColor(ImGuiCol_Text, pace);
        ImGui::Text("%.1f", double(rate));
        ImGui::PopStyleColor();
        ImGui::SameLine(0.0f, model_gap);
        // lbppc: the size the game draws at; the window's after it when that differs (scaled up).
        u32 game_w, game_h;
        GameSize(game_w, game_h);
        const bool scaled = output_width && (output_width > game_w || output_height > game_h);
        if (scaled) {
            ImGui::TextDisabled("|  %ux%u > %ux%u", game_w, game_h, output_width, output_height);
            ImGui::SameLine(0.0f, 6.0f * base_scale);
            ImGui::TextColored(PlainCounter() ? PlainValue : ImVec4(0.93f, 0.33f, 0.24f, 1.0f), "%s",
                               Fsr1On() ? "FSR 1" : "stretched");
        } else {
            ImGui::TextDisabled("|  %ux%u", game_w, game_h);
        }
        const int generated = s.frame_gen != BbSettings::FrameGenOff ? s.frame_gen_now.load() : 0;
        if (generated > 0 && s.game_fps > 0.0f) {
            ImGui::SameLine(0.0f, 6.0f * base_scale);
            ImGui::TextDisabled("(game %.0f, %dx)", double(s.game_fps.load()), generated);
        }
    }
    if (s.show_frame_times) {
        Label("Frame:", column);
        ImGui::PushStyleColor(ImGuiCol_Text, pace);
        ImGui::Text("%.1f ms", frame_ms_avg);
        ImGui::PopStyleColor();
    }
    // Render latency, its own line (it sat under FPS, where players took it for the frame time):
    // from the game starting a frame to its present (vk_low_latency.cpp), and the low latency mode.
    if (s.show_latency) {
        static const char* modes[] = {"Low latency off", "Reflex", "Reflex + Boost", "Anti-Lag 2",
                                      "Low latency"};
        const int mode = std::clamp(s.latency_mode.load(), 0, 4);
        Label("Latency:", column);
        if (const float latency = s.latency_ms.load(std::memory_order_relaxed); latency > 0.0f) {
            ImGui::Text("%.1f ms", double(latency));
        } else {
            ImGui::TextDisabled("--");
        }
        ImGui::SameLine(0.0f, model_gap);
        ImGui::TextDisabled("|  render latency, %s", modes[mode]);
    }
    // Video memory in use, against the limit the collector holds itself to: the same numbers the
    // low-memory warning reports. 0, so nothing shown, until the first collector pass.
    const u64 used = vram_used.load(std::memory_order_relaxed);
    if (s.show_vram && used != 0) {
        const u64 limit = vram_limit.load(std::memory_order_relaxed);
        Label("VRAM:", column);
        ImGui::PushStyleColor(ImGuiCol_Text,
                             VramColor(used, vram_pressure.load(std::memory_order_relaxed),
                                       vram_critical.load(std::memory_order_relaxed)));
        if (limit != 0) {
            ImGui::Text("%.1f / %.1f GB", double(used) / gb, double(limit) / gb);
        } else {
            ImGui::Text("%.1f GB", double(used) / gb);
        }
        ImGui::PopStyleColor();
        // The card's own headroom: the limit above is the port's conservative budget, so without
        // this "4.6 of 4.6" reads as "the card is full" when it is not.
        ImGui::SameLine(0.0f, 8.0f * base_scale);
        ImGui::TextDisabled("(card: %.1f GB free)",
                            double(vram_card_free.load(std::memory_order_relaxed)) / gb);
    }
    if (s.show_gpu) {
        Label("GPU:", column);
        const float gpu = Load().gpu.load(std::memory_order_relaxed);
        if (gpu < 0.0f) {
            ImGui::TextDisabled("--");
        } else {
            ImGui::TextColored(LoadColor(gpu, 90.0f, 97.0f), "%.0f%%", double(gpu));
        }
        if (!gpu_name.empty()) {
            ImGui::SameLine(0.0f, model_gap);
            ImGui::TextDisabled("%s", gpu_name.c_str());
        }
    }
    if (s.show_cpu) {
        Label("CPU:", column);
        const float cpu = Load().cpu.load(std::memory_order_relaxed);
        if (cpu < 0.0f) {
            ImGui::TextDisabled("--");
        } else {
            ImGui::TextColored(LoadColor(cpu, 70.0f, 90.0f), "%.0f%%", double(cpu));
        }
        const std::string& model = CpuName();
        if (!model.empty()) {
            ImGui::SameLine(0.0f, model_gap);
            ImGui::TextDisabled("%s", model.c_str());
        }
    }
    if (s.show_ram) {
        Label("RAM:", column);
        const u64 ram = Load().ram.load(std::memory_order_relaxed);
        if (ram == 0) {
            ImGui::TextDisabled("--");
        } else {
            ImGui::Text("%.1f GB", double(ram) / gb);
            // The machine's headroom, like the VRAM row's card figure: the game's working set on
            // its own looks like it is eating all the memory.
            const u64 free = Load().ram_free.load(std::memory_order_relaxed);
            if (free != 0) {
                ImGui::SameLine(0.0f, 8.0f * base_scale);
                ImGui::TextDisabled("(%.1f GB free)", double(free) / gb);
            }
        }
    }
    // lbp3 (merge M-R7; their perf overlay's Upscaler item): the upscaler in use, "Native" without one.
    if (s.show_upscaler) {
        Label("Upscaler:", column);
        static const bool temporal_menu = [] {
            const char* env = std::getenv("LBPPC_UPSCALER_MENU");
            return env && env[0] == '1';
        }();
        u32 game_w, game_h;
        GameSize(game_w, game_h);
        const bool scaled = output_width && (output_width > game_w || output_height > game_h);
        if (temporal_menu && s.upscaler != BbSettings::UpscalerOff) {
            ImGui::TextColored(PlainCounter() ? PlainValue : UpscalerColor(s.upscaler), "%s", UpscalerLabel(s.upscaler));
        } else {
            ImGui::Text("%s", scaled ? (Fsr1On() ? "FSR 1" : "Stretched") : "Native");
        }
    }
    // lbp3 (merge M-R7; their "RAM (game / total)"): the PC's physical memory.
    if (s.show_ram_total) {
        Label("PC RAM:", column);
        if (const u64 total = TotalMemory(); total != 0) {
            ImGui::Text("%.1f GB total", double(total) / gb);
        } else {
            ImGui::TextDisabled("--");
        }
    }
    // lbp3 (merge M-R9; their perf overlay's GPU and VRAM items, from their sampler).
    if (s.show_vram_driver || s.show_gpu_3d) {
        const Lbp3PerfStats::Sample& perf = PerfNow();
        if (s.show_gpu_3d) {
            Label("GPU 3D:", column);
            if (perf.gpu_percent < 0.0f) {
                ImGui::TextDisabled("--");
            } else {
                ImGui::TextColored(LoadColor(perf.gpu_percent, 90.0f, 97.0f), "%.0f%%", double(perf.gpu_percent));
            }
        }
        if (s.show_vram_driver) {
            Label("VRAM (driver):", column);
            if (perf.vram_used_gb < 0.0) {
                ImGui::TextDisabled("--");
            } else {
                ImGui::Text("%.1f / %.1f GB", perf.vram_used_gb, perf.vram_total_gb);
            }
        }
    }
    // lbppc: the game's own frames when asked (the default) and the game has flipped; otherwise every
    // presented image.
    const size_t game_count = game_history_count.load(std::memory_order_relaxed);
    const bool game_graph = s.graph_game_frames && game_count > 1;
    if (s.show_fps_graph && (game_graph || frame_history_count > 1)) {
        const float graph_ms = game_graph ? game_ms_avg.load(std::memory_order_relaxed) : frame_ms_avg;
        if (game_graph) {
            FrameTimeGraph(game_history, game_count, game_history_next.load(std::memory_order_relaxed),
                           graph_ms);
        } else {
            FrameTimeGraph(frame_history, frame_history_count, frame_history_next, graph_ms);
        }
        // Legend under the graph, the current values of what the line shows.
        const float square = 9.0f * base_scale;
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(square, square));
        ImGui::GetWindowDrawList()->AddRectFilled(at, ImVec2(at.x + square, at.y + square),
                                                  ImGui::ColorConvertFloat4ToU32(PaceColor(graph_ms)),
                                                  1.5f * base_scale);
        ImGui::SameLine(0.0f, 6.0f * base_scale);
        ImGui::Text("%s: %.1f ms", game_graph ? "Game frame" : "Frame", double(graph_ms));
        ImGui::SameLine(0.0f, 14.0f * base_scale);
        ImGui::TextDisabled("%.0f FPS", graph_ms > 0.0f ? 1000.0 / double(graph_ms) : 0.0);
    }
    ImGui::SetWindowFontScale(1.0f);
    ImGui::End();
}

bool WarningActive() {
    std::scoped_lock lock{warn_mutex};
    return !warn_headline.empty() && std::chrono::steady_clock::now() < warn_until;
}

// Amber banner at the top of the screen: the player should save before the game runs out of
// video memory (nothing is blocked; the game still crashes if it has to). The headline is
// brighter than the detail so the point of the banner reads first.
void WarningBanner() {
    std::string headline, detail;
    float fraction = -1.0f;
    {
        std::scoped_lock lock{warn_mutex};
        headline = warn_headline;
        detail = warn_detail;
        fraction = warn_fraction;
    }
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
                                   viewport->WorkPos.y + 24.0f * base_scale),
                            ImGuiCond_Always, ImVec2(0.5f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.92f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.42f, 0.20f, 0.02f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.95f, 0.60f, 0.20f, 1.0f));
    if (ImGui::Begin("##vram-warning", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                         ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                         ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoFocusOnAppearing)) {
        ImGui::PushTextWrapPos(560.0f * base_scale);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.00f, 0.82f, 0.45f, 1.00f));
        ImGui::TextUnformatted(headline.c_str());
        ImGui::PopStyleColor();
        if (fraction >= 0.0f) {
            // How much of the memory in use: the bar says in one glance what the numbers say.
            ImGui::PushStyleColor(ImGuiCol_PlotHistogram,
                                  fraction > 0.90f ? ImVec4(1.00f, 0.45f, 0.40f, 1.0f)
                                                   : ImVec4(1.00f, 0.72f, 0.30f, 1.0f));
            ImGui::ProgressBar(std::min(fraction, 1.0f), ImVec2(-FLT_MIN, 5.0f * base_scale), "");
            ImGui::PopStyleColor();
        }
        if (!detail.empty()) {
            ImGui::Spacing();
            ImGui::TextUnformatted(detail.c_str());
        }
        ImGui::PopTextWrapPos();
    }
    ImGui::End();
    ImGui::PopStyleColor(2);
}

// rexyness/LBPPC#11: a whole text file, or empty (the keyboard's word list and learned words; a BOM from a hand edit
// is dropped).
std::string ReadTextFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (text.rfind("\xEF\xBB\xBF", 0) == 0) {
        text.erase(0, 3);
    }
    return text;
}

std::filesystem::path LearnedWordsPath() {
    const char* user = Lbp3Runtime::UserDir();
    return user ? std::filesystem::u8path(user) / "learned_words.txt" : std::filesystem::path{};
}

// What the on-screen keyboard handed over as it closed, written once imgui_mutex is let go: its place (lbppc.ini) and
// the learned words (<user>/learned_words.txt, through a temporary file and a rename: a crash never leaves half a file).
void KeepKeyboardWrites(const ui::osk::layer::Writes& writes) {
    if (writes.place) {
        auto& s = BbSettings::Get();
        s.osk_place_x = writes.x;
        s.osk_place_y = writes.y;
        BbSettings::Save();
    }
    const std::filesystem::path path = LearnedWordsPath();
    if (!writes.learned || path.empty()) {
        return;
    }
    std::filesystem::path temporary = path;
    temporary += ".tmp";
    std::error_code error;
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        out << writes.learnedText;
        if (!out.flush()) {
            std::printf("[osk] could not write %s\n", temporary.string().c_str());
            return;
        }
    }
    std::filesystem::rename(temporary, path, error);
    if (error) {
        std::printf("[osk] could not keep the learned words: %s\n", error.message().c_str());
        std::filesystem::remove(temporary, error);
    }
}

} // namespace

void Init(const Vulkan::Instance& instance, vk::Format format, u32 image_count) {
    std::scoped_lock lock{imgui_mutex};
    if (initialized) {
        return;
    }
    gpu_name = std::string(instance.GetModelName());
    perf_instance = &instance; // merge M-R9: their sampler, started when wanted
    BbBugReport::SetPerfLine(&PerfLine);
    if (BbSettings::Get().bug_report) {
        StartPerfStats(); // the first report has numbers
    }
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // window positions are not kept
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    io.BackendPlatformName = "lbppc";

    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 6.0f;
    style.FrameRounding = 4.0f;
    style.GrabRounding = 4.0f;
    style.Colors[ImGuiCol_WindowBg].w = 0.92f;

    static ImVector<ImWchar> picker_glyphs;
    ImFontGlyphRangesBuilder ranges;
    ranges.AddRanges(io.Fonts->GetGlyphRangesDefault());
    ranges.AddRanges(io.Fonts->GetGlyphRangesCyrillic());
    for (const char* text : Fsr41Ui::texts[Fsr41Ui::Language()]) ranges.AddText(text);
    ranges.BuildRanges(&picker_glyphs);
    ImFontConfig font_config;
    font_config.FontDataOwnedByAtlas = false;
    io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(bb_font_ttf),
                                   int(bb_font_ttf_end - bb_font_ttf), 18.0f, &font_config, picker_glyphs.Data);

#ifdef _WIN32
    if (const char* windows=std::getenv("WINDIR")) {
        const std::string language=Fsr41Ui::languages[Fsr41Ui::Language()];
        const char* candidates[] = {"msyh.ttc","YuGothM.ttc","msgothic.ttc","malgun.ttf"};
        if (language=="zh" || language=="ja" || language=="ko") for(const char* file:candidates) {
            const auto path=std::filesystem::path(windows)/"Fonts"/file;
            if(!std::filesystem::is_regular_file(path)) continue;
            ImFontConfig merge; merge.MergeMode=true;
            io.Fonts->AddFontFromFileTTF(path.string().c_str(),18.f,&merge,picker_glyphs.Data);
        }
    }
#endif
    // lbp3 (merge M-R8): LittleBigPlanet 3 PC's fonts for their look (menu_style); DejaVu Sans above stays the default.
    // ImGui 1.92 renders glyphs on demand: nothing is rasterized until their look is chosen.
    // rexyness/LBPPC#11: DejaVu Sans behind the on-screen keyboard's Inter, for what is typed in other scripts.
    Lbp3Ui::LoadFonts(io, bb_font_ttf, int(bb_font_ttf_end - bb_font_ttf));
    const vk::Instance vk_instance = instance.GetInstance();
    ImGui_ImplVulkan_LoadFunctions(
        instance.ApiVersion(),
        [](const char* name, void* user) {
            return VULKAN_HPP_DEFAULT_DISPATCHER.vkGetInstanceProcAddr(
                *static_cast<const vk::Instance*>(user), name);
        },
        const_cast<vk::Instance*>(&vk_instance));

    const VkFormat color_format = static_cast<VkFormat>(format);
    ImGui_ImplVulkan_InitInfo info{};
    info.ApiVersion = instance.ApiVersion();
    info.Instance = vk_instance;
    info.PhysicalDevice = instance.GetPhysicalDevice();
    info.Device = instance.GetDevice();
    info.QueueFamily = instance.GetGraphicsQueueFamilyIndex();
    info.Queue = instance.GetGraphicsQueue();
    // lbppc (merge M-R10): one descriptor set per texture: the font atlas, the Trophies page's pictures (one per
    // trophy, 41+ for LBP3), the trophy notice and the save list's pictures. 16 ran out on the Trophies page: the
    // pictures past it were drawn with a null descriptor set (validation 06563 / 08600) and the device was lost a
    // few seconds later (m9-r2, m10-r9a/b).
    info.DescriptorPoolSize = 1024;
    info.CheckVkResultFn = [](VkResult result) {
        if (result != VK_SUCCESS) {
            static std::atomic<int> reported{0};
            if (reported.fetch_add(1) < 5) {
                std::printf("Overlay: Vulkan call failed (%d)\n", int(result));
                std::fflush(stdout);
            }
        }
    };
    info.MinImageCount = std::max(image_count, 2u);
    info.ImageCount = std::max(image_count, 2u);
    info.UseDynamicRendering = true;
    info.PipelineInfoMain.PipelineRenderingCreateInfo = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR,
        .colorAttachmentCount = 1,
        .pColorAttachmentFormats = &color_format,
    };
    if (!ImGui_ImplVulkan_Init(&info)) {
        std::printf("Overlay: ImGui Vulkan backend init failed\n");
        ImGui::DestroyContext();
        return;
    }
    initialized = true;
    std::printf("Overlay: menu ready (%s)\n", MenuOpeners().c_str());
    // M-R13: requests from other threads are taken from here on; the Settings screen's text names the openers.
    BbMenuRequest::SetReady(MenuKey() == SDLK_UNKNOWN && MenuPadCombo() == MenuPad::Off ? "" : MenuOpeners());
}

void UpdateTextInput(SDL_Window* window) {
    bool want = false;
    {
        std::scoped_lock lock{imgui_mutex};
        want = initialized && (menu_open ? ImGui::GetIO().WantTextInput : KeyboardUp());
    }
    if (want != SDL_TextInputActive(window)) {
        if (want) {
            SDL_StartTextInput(window);
        } else {
            SDL_StopTextInput(window);
        }
    }
}

bool HandleEvent(const SDL_Event& event) {
    std::scoped_lock lock{imgui_mutex};
    if (!initialized) {
        return false;
    }
    ImGuiIO& io = ImGui::GetIO();
    if (event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP) { // the keyboard's held Enter / Esc
        const bool down = event.type == SDL_EVENT_KEY_DOWN;
        if (event.key.key == SDLK_RETURN || event.key.key == SDLK_KP_ENTER) {
            enter_down = down;
        } else if (event.key.key == SDLK_ESCAPE) {
            esc_down = down;
        }
    }
    const bool is_open = menu_open;
    // rexyness/LBPPC#11: the on-screen keyboard on top (no menu over it) takes the keys, the text and the mouse; it
    // reads its player's controller itself (runtime_pad.c), so the controller's events are only for opening the menu
    // over it: Insert or Select+Start, not L3+R3, which are the keyboard's.
    const bool keyboard_top = !is_open && ui::osk::layer::Sync();
    if (is_open && RemapEvent(event)) { // lbp3 (merge M-R7): Button mapping waits for a key / button
        return true;
    }
    if (!is_open && ChoiceEvent(event)) { // lbp3 (merge M-R8): the save list takes its keys
        return true;
    }
    switch (event.type) {
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP: {
        const bool down = event.type == SDL_EVENT_KEY_DOWN;
        const bool menu_key = MenuKey() != SDLK_UNKNOWN && event.key.key == MenuKey();
        if (down && !event.key.repeat && (menu_key || (is_open && event.key.key == SDLK_ESCAPE))) {
            SetOpen(menu_key ? !is_open : false, "keyboard");
            return true;
        }
        if (keyboard_top) {
            return ui::osk::layer::Event(event);
        }
        if (!is_open) {
            return false;
        }
        io.AddKeyEvent(ImGuiMod_Ctrl, (event.key.mod & SDL_KMOD_CTRL) != 0);
        io.AddKeyEvent(ImGuiMod_Shift, (event.key.mod & SDL_KMOD_SHIFT) != 0);
        io.AddKeyEvent(ImGuiMod_Alt, (event.key.mod & SDL_KMOD_ALT) != 0);
        if (const ImGuiKey key = KeyFromSdl(event.key.key); key != ImGuiKey_None) {
            io.AddKeyEvent(key, down);
        }
        return true;
    }
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP: {
        const bool down = event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        const u8 button = event.gbutton.button;
        if (button == SDL_GAMEPAD_BUTTON_LEFT_STICK) {
            l3_down = down;
        } else if (button == SDL_GAMEPAD_BUTTON_RIGHT_STICK) {
            r3_down = down;
        } else if (button == SDL_GAMEPAD_BUTTON_BACK) {
            back_down = down;
        } else if (button == SDL_GAMEPAD_BUTTON_START) {
            start_down = down;
        }
        const MenuPad pad = MenuPadCombo();
        if (down && ((pad == MenuPad::L3R3 && l3_down && r3_down && !keyboard_top) ||
                     (pad == MenuPad::BackStart && back_down && start_down))) {
            SetOpen(!is_open, "controller");
            return true;
        }
        if (!is_open) {
            return keyboard_top;
        }
        if (const ImGuiKey key = KeyFromGamepad(button); key != ImGuiKey_None) {
            io.AddKeyEvent(key, down);
        }
        return true;
    }
    case SDL_EVENT_TEXT_INPUT: {
        // Typed characters (Ctrl+click on a slider, a text field): key events alone erase but
        // do not type. SDL sends them while text input is on (UpdateTextInput).
        if (keyboard_top) {
            return ui::osk::layer::Event(event);
        }
        if (!is_open) {
            return false;
        }
        io.AddInputCharactersUTF8(event.text.text);
        return true;
    }
    case SDL_EVENT_MOUSE_MOTION: {
        if (!is_open && !keyboard_top) {
            return false;
        }
        const float density = PixelDensity(event.motion.windowID);
        io.AddMousePosEvent(event.motion.x * density, event.motion.y * density);
        return true;
    }
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP: {
        if (!is_open && !keyboard_top) {
            return false;
        }
        const int button = event.button.button == SDL_BUTTON_LEFT    ? 0
                           : event.button.button == SDL_BUTTON_RIGHT  ? 1
                           : event.button.button == SDL_BUTTON_MIDDLE ? 2
                                                                      : -1;
        if (button >= 0) {
            io.AddMouseButtonEvent(button, event.type == SDL_EVENT_MOUSE_BUTTON_DOWN);
        }
        return true;
    }
    case SDL_EVENT_MOUSE_WHEEL:
        if (keyboard_top) {
            return true;
        }
        if (!is_open) {
            return false;
        }
        io.AddMouseWheelEvent(event.wheel.x, event.wheel.y);
        return true;
    default:
        return false;
    }
}

// Any of the counter's readouts asked for (the graph lives in the same window).
bool ReadoutsOn() {
    const auto& s = BbSettings::Get();
    return s.show_fps || s.show_frame_times || s.show_latency || s.show_vram || s.show_gpu ||
           s.show_cpu || s.show_ram || s.show_fps_graph || s.show_upscaler || s.show_ram_total || s.show_vram_driver ||
           s.show_gpu_3d;
}

bool Visible() {
    return initialized && (menu_open || BbMenuRequest::Waiting() || KeyboardUp() || BbInvite::BoxShown() ||
                           WarningActive() ||
                           ReadoutsOn() || trophy_pending || Lbp3Record::Active() || choice_active ||
                           BbBugReport::ToastActive());
}

// lbp3 (merge M-R8; their BeginChoice / PollChoice)
bool BeginChoice(const std::string& title, std::vector<std::string> items, std::vector<std::string> pictures,
                 int initial) {
    if (!initialized || items.empty() || choice_active) {
        return false;
    }
    std::vector<Lbp3Png::Image> decoded(items.size());
    for (size_t i = 0; i < items.size() && i < pictures.size(); ++i) {
        if (!pictures[i].empty()) {
            Lbp3Png::LoadRgba(pictures[i].c_str(), decoded[i]); // small PNGs (228 x 128), on the game's thread
        }
    }
    std::scoped_lock lock{choice_mutex};
    choice_title = title;
    choice_items = std::move(items);
    choice_pictures = std::move(decoded);
    choice_pictures_new = true;
    choice_index = std::clamp(initial, 0, int(choice_items.size()) - 1);
    choice_result = -1;
    choice_active = true;
    std::printf("Overlay: list \"%s\", %zu entries\n", choice_title.c_str(), choice_items.size());
    std::fflush(stdout);
    return true;
}

int PollChoice() {
    return choice_result;
}

bool ChoiceActive() {
    return choice_active;
}

void RequestBugReport(const char* trigger) {
    BbBugReport::Request(trigger);
}

bool TakeInputReload() {
    return input_reload.exchange(false);
}

void ShowTrophy(const std::string& icon, const std::string& name, int grade) {
    TrophyNotice notice;
    notice.name = name;
    notice.grade = grade;
    if (!icon.empty()) {
        Lbp3Png::LoadRgba(icon.c_str(), notice.picture); // a small PNG, on the unlocking thread
    }
    std::scoped_lock lock{trophy_queue_mutex};
    trophy_queue.push_back(std::move(notice));
    trophy_pending = true;
}

void ShowNotice(const std::string& title, const std::string& text) {
    TrophyNotice notice;
    notice.title = title;
    notice.name = text;
    std::scoped_lock lock{trophy_queue_mutex};
    trophy_queue.push_back(std::move(notice));
    trophy_pending = true;
}

bool CapturesInput() {
    return menu_open || KeyboardUp() || BbInvite::BoxShown() || choice_active;
}

bool Ready() {
    return initialized.load(std::memory_order_relaxed);
}

bool KeyboardUp() {
    return ui::osk::Visible() || keyboard_live;
}

bool KeyboardOnTop() {
    return KeyboardUp() && !menu_open;
}

bool KeyboardHasMouse(const SDL_Event& event) {
    switch (event.type) {
    case SDL_EVENT_MOUSE_MOTION:
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_WHEEL:
        return KeyboardUp();
    case SDL_EVENT_MOUSE_BUTTON_UP: {
        // Taken at every left release, so it can't swallow a later one.
        const bool closing_click = event.button.button == SDL_BUTTON_LEFT && keyboard_click_out.exchange(false);
        return KeyboardUp() || closing_click;
    }
    default:
        return false;
    }
}

void SetMenuOpen(int open) {
    // M-R13: the present thread opens it on its next frame, under imgui_mutex (SetOpen touches ImGui's IO).
    BbMenuRequest::Request(open, "menu file");
}

bool ShowTab(const std::string& name) {
    // M-R13: the seven pages' keys and names, the old pages' ("picture", "camera", "players", "trophies",
    // "recording") as aliases, or a page number of the seven.
    const int page = MenuRows::PageFromName(name);
    if (page < 0) {
        return false;
    }
    wanted_page = page;
    return true;
}

void Warn(const std::string& headline, const std::string& detail, float used_fraction) {
    std::scoped_lock lock{warn_mutex};
    warn_headline = headline;
    warn_detail = detail;
    warn_fraction = used_fraction;
    warn_until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
}

void SetVramUsage(u64 used_bytes, u64 limit_bytes, u64 pressure_bytes, u64 critical_bytes,
                  u64 card_free_bytes) {
    vram_used.store(used_bytes, std::memory_order_relaxed);
    vram_limit.store(limit_bytes, std::memory_order_relaxed);
    vram_pressure.store(pressure_bytes, std::memory_order_relaxed);
    vram_critical.store(critical_bytes, std::memory_order_relaxed);
    vram_card_free.store(card_free_bytes, std::memory_order_relaxed);
}

void NoteGameFrame() {
    static auto last = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    const float ms = std::chrono::duration<float, std::milli>(now - last).count();
    last = now;
    if (ms <= 0.0f || ms >= 1000.0f) {
        return; // loading screens and pauses would flatten the graph
    }
    const float average = game_ms_avg.load(std::memory_order_relaxed);
    game_ms_avg.store(average == 0.0f ? ms : average * 0.9f + ms * 0.1f, std::memory_order_relaxed);
    const size_t next = game_history_next.load(std::memory_order_relaxed);
    game_history[next] = ms;
    game_history_next.store((next + 1) % FrameHistorySize, std::memory_order_relaxed);
    game_history_count.store(std::min(game_history_count.load(std::memory_order_relaxed) + 1,
                                      FrameHistorySize),
                             std::memory_order_relaxed);
}

// Called for every presented image: the interval for the FPS readout and BB_FPS_LOG.
void NotePresent() {
    const auto now = std::chrono::steady_clock::now();
    const float ms = std::chrono::duration<float, std::milli>(now - last_present).count();
    last_present = now;
    last_present_ms = ms;
    if (ms > 0.0f && ms < 1000.0f) {
        frame_ms_avg = frame_ms_avg == 0.0f ? ms : frame_ms_avg * 0.95f + ms * 0.05f;
        frame_history[frame_history_next] = ms;
        frame_history_next = (frame_history_next + 1) % FrameHistorySize;
        frame_history_count = std::min(frame_history_count + 1, FrameHistorySize);
    }
    // CPU and RAM at 4 Hz (syscalls, and neither changes between two frames); the GPU reading
    // has its own thread, started the first time the readout is asked for.
    static auto last_sample = now;
    if (now - last_sample >= std::chrono::milliseconds(250)) {
        last_sample = now;
        SampleCpu();
        Load().ram.store(BbProcessMemory::Get().working_set, std::memory_order_relaxed);
        Load().ram_free.store(AvailableMemory(), std::memory_order_relaxed);
        if (BbSettings::Get().show_gpu) {
            StartGpuSampler();
        }
    }
    // BB_FPS_LOG=1: presents per second and the slowest frame, every 5 seconds (test runs).
    static const bool fps_log = [] {
        const char* env = std::getenv("BB_FPS_LOG");
        return env && env[0] == '1';
    }();
    if (fps_log) {
        static auto window_start = now;
        static int frames = 0;
        static float worst = 0.0f;
        ++frames;
        worst = std::max(worst, ms < 1000.0f ? ms : 0.0f);
        const float elapsed = std::chrono::duration<float>(now - window_start).count();
        if (elapsed >= 5.0f) {
            std::printf("Frame rate: %.1f FPS, slowest frame %.1f ms\n", frames / elapsed, worst);
            window_start = now;
            frames = 0;
            worst = 0.0f;
        }
    }
}

void Render(vk::CommandBuffer cmdbuf, vk::ImageView view, vk::Extent2D extent) {
    const float ms = last_present_ms;
    // What is actually presented: follows a window resize, unlike the configured output.
    output_width = extent.width;
    output_height = extent.height;
    if (!Visible()) {
        return;
    }
    std::unique_lock lock{imgui_mutex};
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(float(extent.width), float(extent.height));
    io.DeltaTime = ms > 0.0f && ms < 1000.0f ? ms / 1000.0f : 1.0f / 60.0f;
    // UI scale follows the display height (1080p = 1); M-R17: the same function menu-preview checks the layout with.
    const float scale = MenuSheet::ScaleFor(float(extent.height));
    if (std::abs(scale - base_scale) > 0.01f) {
        // M-R17: rebuilt from the look's unscaled style at the new scale (UpdateStyle), as menu-preview builds it, not
        // the scaled style scaled again (ImGui rounds each size every time, so resizes drifted).
        base_scale = scale;
        applied_style = -1;
    }

    // M-R13: a request from another thread (the game's Settings screen, the menu file) opens or closes the menu here.
    const char* asked_by = nullptr;
    if (const int wanted = BbMenuRequest::Take(menu_open, &asked_by); wanted != BbMenuRequest::None) {
        SetOpen(wanted == 1, asked_by);
    }
    // rexyness/LBPPC#11: the on-screen keyboard picks up the game's Show / Close and reads its player's pad, before
    // ImGui's frame; with the menu over it, it waits.
    const bool keyboard = ui::osk::layer::Sync();
    keyboard_live = keyboard;
    if (keyboard) {
        ui::osk::layer::Poll(!menu_open);
    }
    UpdateStyle();              // lbp3 (merge M-R8): the menu's look
    UpdateTrophyListTextures(); // lbp3 (merge M-R7)
    UpdateChoiceTextures();     // lbp3 (merge M-R8)
    UpdateTrophyNotice(io.DeltaTime);
    ImGui_ImplVulkan_NewFrame();
    ImGui::NewFrame();
    ImFont* style_font = StyleFont();
    if (style_font) {
        ImGui::PushFont(style_font, Lbp3Ui::BodySize);
    }
    if (keyboard) {
        ui::osk::layer::Frame(!menu_open, io.DisplaySize); // its own fonts, on the background list: under the menu
    }
    if (menu_open) {
        Menu();
    }
    if (choice_active) {
        ChoiceBox(); // lbp3 (merge M-R8)
    }
    BugReportToast(); // lbp3 (merge M-R8)
    if (trophy_seconds >= 0.0f) {
        TrophyNoticeBox();
    }
    if (Lbp3Record::Active()) {
        RecordingBadge();
    }
    // M-R13: also while the menu shows its Counter page, so a switch there shows at once.
    if (ReadoutsOn() && MenuRows::CounterShown(menu_open, CurrentPage())) {
        FpsCounter();
    }
    if (!menu_open) {
        focus_rule.Update(false, -1); // the next open puts the focus on the first row again
    }
    if (!menu_open && !keyboard) {
        InvitationBox(); // waits while the keyboard is up
    }
    if (WarningActive()) {
        WarningBanner();
    }
    if (style_font) {
        ImGui::PopFont();
    }
    ImGui::Render();

    const vk::RenderingAttachmentInfo attachment{
        .imageView = view,
        .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eLoad,
        .storeOp = vk::AttachmentStoreOp::eStore,
    };
    cmdbuf.beginRendering(vk::RenderingInfo{
        .renderArea = {{0, 0}, extent},
        .layerCount = 1,
        .colorAttachmentCount = 1,
        .pColorAttachments = &attachment,
    });
    {
        // Font atlas uploads submit to the graphics queue themselves.
        std::scoped_lock submit_lock{Vulkan::Scheduler::submit_mutex};
        ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmdbuf);
    }
    cmdbuf.endRendering();
    const ui::osk::layer::Writes keyboard_writes = ui::osk::layer::TakeWrites();
    lock.unlock(); // no file is written under imgui_mutex
    KeepKeyboardWrites(keyboard_writes);
}

} // namespace BbOverlay

// rexyness/LBPPC#11: what the on-screen keyboard asks of its host (osk_overlay.h). imgui_mutex held, except WordList
// and LearnedWords, which its loader thread calls.
namespace ui::osk::host {

ImFont* Font() {
    ImFont* font = Lbp3Ui::KeyboardText();
    return font ? font : ImGui::GetIO().Fonts->Fonts[0]; // DejaVu Sans, the atlas default
}

ImFont* KeyFont() {
    ImFont* font = Lbp3Ui::Semibold();
    return font ? font : ImGui::GetIO().Fonts->Fonts[0];
}

bool ReadPad(int player, Pad& out) {
    Lbp3KeyboardPad pad{0, 128, 128, 128, 128};
    const bool ok = Lbp3Runtime::KeyboardPad(player, &pad);
    out = {pad.buttons, pad.lx, pad.ly, pad.rx, pad.ry};
    return ok;
}

bool KeyHeld(bool enter) {
    return enter ? BbOverlay::enter_down : BbOverlay::esc_down;
}

void ReleaseMouse() {
    ImGuiIO& io = ImGui::GetIO();
    if (io.MouseDown[ImGuiMouseButton_Left]) {
        BbOverlay::keyboard_click_out = true; // its release goes to neither ImGui's menu nor the Create mouse
    }
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
}

// data/osk beside bin/ in a package, at the top of the source beside out/ in a build; inside the exe's own folder last.
std::string WordList() {
    const char* base = SDL_GetBasePath();
    const std::filesystem::path exe = std::filesystem::u8path(base ? base : "");
    for (const std::filesystem::path& dir : {exe / ".." / "data" / "osk", exe / "data" / "osk"}) {
        std::string text = BbOverlay::ReadTextFile(dir / "words_en.txt");
        if (!text.empty()) {
            return text;
        }
    }
    return {};
}

std::string LearnedWords() {
    const std::filesystem::path path = BbOverlay::LearnedWordsPath();
    return path.empty() ? std::string{} : BbOverlay::ReadTextFile(path);
}

bool SuggestionsOn() {
    return BbSettings::Get().word_suggestions;
}

bool LoadPlace(float& x, float& y) {
    const auto& s = BbSettings::Get();
    if (s.osk_place_x < 0.0f || s.osk_place_y < 0.0f) {
        return false;
    }
    x = s.osk_place_x;
    y = s.osk_place_y;
    return true;
}

} // namespace ui::osk::host
