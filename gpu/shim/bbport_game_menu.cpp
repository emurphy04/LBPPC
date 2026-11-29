// SPDX-License-Identifier: GPL-2.0-or-later
// lbppc: the PC section of LBP3's own Settings screen (scripts/settings_menu.py adds it to the game's
// script; the game draws it like its other sections). Every text the section shows and every press
// reaches us as a LAMS.Translate key (probe.c, quit_menu_translate): the title, line n's label, a press
// of line n (which changes that setting and saves it as the in-game overlay does) and line n's
// description (the pane beside the list, while the line is under the cursor). A check box asks whether
// it is ticked through Profile.IsSectionHeadingToggled (probe.c, pc_settings_checked).
//
// The lines are fixed in the script (settings_menu.py LINES: the same order, each line's kind): change
// both together.
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>

#include "../bbgpu.h"
#include "bbport_settings.h"

namespace {

constexpr int32_t Title = 0x4C425053;       // 'LBPS'
constexpr int32_t Label = 0x4C424C00;       // 'LBL' + line
constexpr int32_t Action = 0x4C424100;      // 'LBA' + line
constexpr int32_t Description = 0x4C424400; // 'LBD' + line; + Lines: the heading's
constexpr int32_t Checked = 0x4C424300;     // 'LBC' + line

using Values = BbSettings::Values;

// A line: its label, what its description pane says, and for a check box the setting it shows. The
// two buttons (frame generation and its multiplier) have no setting here: their own code below.
struct Line {
    const char* label;
    const char* description;
    std::atomic<bool> Values::*setting;
};

const Line lines[] = {
    {"Frame generation",
     "Frame generation shows a generated picture between two of the game's own, so 30 frames a second "
     "look like 60 or more. FSR 3.1 works on any graphics card; DLSS needs a GeForce RTX 40 or 50.",
     nullptr},
    {"Frame generation multiplier",
     "How many pictures are shown for each of the game's frames. DLSS on a GeForce RTX 50 can show up to 4; "
     "FSR 3.1 and the RTX 40 show 2.",
     nullptr},
    {"Fit frame generation to the display",
     "Never show more pictures than your display can: when the game runs faster, fewer are generated and "
     "the graphics card does less.",
     &Values::frame_gen_fit_display},
    {"FPS counter", "Shows the frames shown each second in the top corner of the screen.", &Values::show_fps},
    {"Frame times", "Adds the time each frame takes, in milliseconds, under the FPS counter.",
     &Values::show_frame_times},
    {"Render latency",
     "Adds the time from the game starting a frame to it reaching the screen, and the low latency mode in use "
     "(NVIDIA Reflex or AMD Anti-Lag 2, set in the launcher).",
     &Values::show_latency},
    {"GPU usage", "Adds how busy the graphics card is.", &Values::show_gpu},
    {"CPU usage", "Adds how busy the processor is.", &Values::show_cpu},
    {"Video memory", "Adds the graphics card memory in use.", &Values::show_vram},
    {"RAM usage", "Adds the system memory in use.", &Values::show_ram},
    {"Frame time graph", "Adds a graph of the last frames' times, where stutter shows as spikes.",
     &Values::show_fps_graph},
    {"Graph the game's own frames",
     "The graph shows the game's own frames, not the generated ones, which can hide the game's stutter.",
     &Values::graph_game_frames},
    {"Colour-coded values",
     "The counter's values in green, amber or red by how they stand. Off: all in plain grey.",
     &Values::counter_colors},
    {"Mute when in the background", "Silences the game while its window isn't the one in use.",
     &Values::mute_unfocused},
};
constexpr int Lines = int(sizeof(lines) / sizeof(*lines));
constexpr const char* SectionDescription =
    "Settings of the PC version: frame generation, the performance counter and sound. The launcher has the "
    "rest (resolution, display mode, low latency, upscaling).";

std::mutex mutex;
std::u16string texts[2]; // what the last label and description returned (the game copies them at once)

std::u16string Utf16(const std::string& text) {
    return std::u16string(text.begin(), text.end()); // ASCII
}

bool DlssFrameGen() {
    return BbSettings::Get().dlssg_max_multiplier > 1;
}

const char* FrameGenName(int provider) {
    switch (provider) {
    case BbSettings::FrameGenOff: return "Off";
    case BbSettings::FrameGenFsr3: return "FSR 3.1";
    case BbSettings::FrameGenDlss: return "DLSS";
    default: return "AMD ML-FG"; // the launcher's experimental choices: shown, left by a press
    }
}

std::string LineText(int line) {
    auto& s = BbSettings::Get();
    char text[96];
    switch (line) {
    case 0: std::snprintf(text, sizeof(text), "%s: %s", lines[0].label, FrameGenName(s.frame_gen)); break;
    case 1: {
        const bool more = s.frame_gen == BbSettings::FrameGenDlss && s.dlssg_max_multiplier > 2;
        std::snprintf(text, sizeof(text), "%s: %dx", lines[1].label,
                      s.frame_gen == BbSettings::FrameGenOff
                          ? 2 : std::min<int>(s.frame_gen_multiplier, more ? s.dlssg_max_multiplier.load() : 2));
        break;
    }
    default: return lines[line].label;
    }
    return text;
}

// A press of line `line`: the next value, saved (lbppc.ini) as the overlay saves its changes.
void Press(int line) {
    auto& s = BbSettings::Get();
    switch (line) {
    case 0: {
        const int now = s.frame_gen;
        const int next = now == BbSettings::FrameGenOff  ? BbSettings::FrameGenFsr3
                         : now == BbSettings::FrameGenFsr3 && DlssFrameGen() ? BbSettings::FrameGenDlss
                                                                             : BbSettings::FrameGenOff;
        BbSettings::SelectFrameGen(next);
        break;
    }
    case 1: {
        if (s.frame_gen != BbSettings::FrameGenDlss || s.dlssg_max_multiplier <= 2) return; // only 2x here
        const int next = s.frame_gen_multiplier >= s.dlssg_max_multiplier ? 2 : s.frame_gen_multiplier + 1;
        s.frame_gen_multiplier = next;
        break;
    }
    default: {
        auto& setting = s.*lines[line].setting;
        setting = !setting;
        break;
    }
    }
    BbSettings::Save();
    const auto setting = lines[line].setting;
    std::printf("PC settings (game menu): %s%s\n", LineText(line).c_str(),
                setting ? (BbSettings::Get().*setting ? ": On" : ": Off") : "");
    std::fflush(stdout);
}

const uint16_t* Returned(int slot, std::u16string text) {
    texts[slot] = std::move(text);
    return reinterpret_cast<const uint16_t*>(texts[slot].c_str());
}

} // namespace

extern "C" const uint16_t* bbgpu_settings_menu_text(int32_t key) {
    static const char16_t title[] = u"PC", empty[] = u"";
    std::scoped_lock lock{mutex};
    if (key == Title) return reinterpret_cast<const uint16_t*>(title);
    if (key >= Label && key < Label + Lines) return Returned(0, Utf16(LineText(key - Label)));
    if (key >= Action && key < Action + Lines) {
        Press(key - Action);
        return reinterpret_cast<const uint16_t*>(empty);
    }
    if (key >= Description && key < Description + Lines) return Returned(1, Utf16(lines[key - Description].description));
    if (key == Description + Lines) return Returned(1, Utf16(SectionDescription));
    return nullptr; // not ours
}

extern "C" int bbgpu_settings_menu_checked(int32_t key) {
    if (key < Checked || key >= Checked + Lines) return -1; // not ours
    const auto setting = lines[key - Checked].setting;
    return setting && (BbSettings::Get().*setting).load() ? 1 : 0;
}
