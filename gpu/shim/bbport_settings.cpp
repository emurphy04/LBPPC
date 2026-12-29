// SPDX-License-Identifier: GPL-2.0-or-later
#include "bbport_settings.h"
#include "lbppc_upscaling.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace BbSettings {

void SaveOwn(); // the keys this file knows (below Save)

namespace {

const char* Path() {
    const char* env = std::getenv("BB_CONFIG");
    if (env && env[0]) {
        return env;
    }
    // lbppc: the settings file was bbport.ini (the Bloodborne port's name) before 0.1.1: renamed once, settings kept.
    static const bool renamed = [] {
        std::error_code error;
        if (!std::filesystem::exists("lbppc.ini", error) && std::filesystem::exists("bbport.ini", error)) {
            std::filesystem::rename("bbport.ini", "lbppc.ini", error);
        }
        return true;
    }();
    (void)renamed;
    return "lbppc.ini";
}

float Clamp(float v, float lo, float hi) {
    return std::clamp(v, lo, hi);
}

/// The FPS overlay's readouts: key=0|1 each, in the order the menu lists them.
struct Readout {
    const char* key;
    std::atomic<bool> Values::*member;
};
constexpr Readout Readouts[] = {
    {"show_fps", &Values::show_fps},
    {"show_frame_times", &Values::show_frame_times},
    {"show_latency", &Values::show_latency},
    {"show_vram", &Values::show_vram},
    {"show_gpu", &Values::show_gpu},
    {"show_cpu", &Values::show_cpu},
    {"show_ram", &Values::show_ram},
    {"show_fps_graph", &Values::show_fps_graph},
    {"graph_game_frames", &Values::graph_game_frames},
    {"counter_colors", &Values::counter_colors},
    {"show_upscaling", &Values::show_upscaler},  // lbp3 (merge M-R7; not "show_upscaler": no "upscaler=" inside)
    {"show_ram_total", &Values::show_ram_total}, // lbp3 (merge M-R7)
    {"show_vram_driver", &Values::show_vram_driver}, // lbp3 (merge M-R9; their perf-stats sampler)
    {"show_gpu_3d", &Values::show_gpu_3d},           // lbp3 (merge M-R9)
};

/// lbp3 (merge M-R6): their switches with a key=0|1 each (LittleBigPlanet 3 PC lbp3_settings.cpp names).
constexpr Readout Switches[] = {
    {"mouse_create", &Values::mouse_create},
    {"mouse_create_buttons", &Values::mouse_create_buttons},
    {"mouse_create_menus", &Values::mouse_create_menus},
    {"trophies", &Values::trophies},
    {"fire_tuning", &Values::fire_tuning}, // lbppc: the fire sliders on
    {"recording", &Values::recording}, // merge M-R7: their video recording, off by default
    // merge M-R8 (defaults in bbport_settings.h):
    {"discord_in_game", &Values::discord_in_game},
    {"pad_background", &Values::pad_background},
    {"record_generated", &Values::record_generated},
    {"effect_capture", &Values::effect_capture},
    {"bug_report", &Values::bug_report},
    {"report_picture", &Values::report_picture},
    {"save_chooser", &Values::save_chooser},
    {"word_suggestions", &Values::word_suggestions}, // lbppc (rexyness/LBPPC#11): the on-screen keyboard
};

/// lbp3 (merge M-R8): whole-number keys with their range (out-of-range values are clamped).
struct IntKey {
    const char* key;
    std::atomic<int> Values::*member;
    int lo, hi;
};
/// lbppc: the menu's fire sliders: lowest and highest value.
struct FloatKey {
    const char* key;
    std::atomic<float> Values::*member;
    float lo, hi;
};
constexpr FloatKey FloatKeys[] = {
    {"fire_speed", &Values::fire_speed, 0.25f, 2.0f},
    {"fire_wind", &Values::fire_wind, -2.0f, 2.0f},
    {"fire_rise", &Values::fire_rise, 0.0f, 2.0f},
    {"fire_cooling", &Values::fire_cooling, 0.25f, 4.0f},
    {"fire_length", &Values::fire_length, 0.1f, 2.0f},
    {"fire_amount", &Values::fire_amount, 0.1f, 2.0f},
    {"fire_brightness", &Values::fire_brightness, 0.0f, 2.0f},
};
constexpr IntKey IntKeys[] = {
    {"menu_style", &Values::menu_style, 0, MenuStyleCount - 1},
    {"menu_style_seen", &Values::menu_style_seen, 0, 99}, // M-R13
    {"overlay_corner", &Values::overlay_corner, 0, 3},
    {"overlay_scale", &Values::overlay_scale, 50, 300},
    {"overlay_opacity", &Values::overlay_opacity, 0, 100},
    {"overlay_layout", &Values::overlay_layout, 0, 1},
    {"keyboard_player", &Values::keyboard_player, 0, 4},
};

/// lbp3 (merge M-R7): other modules' keys (RegisterKeys).
struct KeyHook {
    bool (*set)(const std::string&, const std::string&);
    void (*save)(FILE*);
};
std::vector<KeyHook>& KeyHooks() {
    static std::vector<KeyHook> hooks;
    return hooks;
}

/// One key=value; false for a key this file does not know (Save keeps those lines as they are).
bool Set(Values& v, const std::string& key, const std::string& value) {
    const float f = float(std::atof(value.c_str()));
    const int i = std::atoi(value.c_str());
    for (const Readout& readout : Readouts) {
        if (key == readout.key) {
            v.*readout.member = value != "0";
            return true;
        }
    }
    for (const Readout& readout : Switches) {
        if (key == readout.key) {
            v.*readout.member = value != "0";
            return true;
        }
    }
    if (key == "local_coop") { // lbppc: not in Switches, Save writes it only when the menu changed it
        v.local_coop = value != "0";
        return true;
    }
    if (key == "mouse_create_speed") {
        v.mouse_create_speed = Clamp(f, 0.25f, 4.0f);
        return true;
    }
    if (key == "osk_place_x" || key == "osk_place_y") { // lbppc: the on-screen keyboard's last place
        (key == "osk_place_x" ? v.osk_place_x : v.osk_place_y) = std::isfinite(f) && f >= 0.0f ? std::min(f, 1.0f) : -1.0f;
        return true;
    }
    for (const FloatKey& entry : FloatKeys) { // lbppc: the fire sliders
        if (key == entry.key) {
            if (std::isfinite(f)) {
                v.*entry.member = std::clamp(f, entry.lo, entry.hi);
            }
            return true;
        }
    }
    for (const IntKey& entry : IntKeys) { // merge M-R8
        if (key == entry.key) {
            v.*entry.member = std::clamp(i, entry.lo, entry.hi);
            return true;
        }
    }
    if (key == "gyro_sensitivity") { // merge M-R8 (their range)
        v.gyro_sensitivity = Clamp(f, 0.0f, 4.0f);
        return true;
    }
    if (key.size() == 11 && key.compare(0, 6, "player") == 0 && key.compare(7, 4, "_pad") == 0 && key[6] >= '1' &&
        key[6] <= '4') { // merge M-R8: player1_pad .. player4_pad (their names)
        std::scoped_lock lock{v.players_mutex};
        v.player_pad[key[6] - '1'] = value.empty() || value.find('\n') != std::string::npos ? "auto" : value;
        v.player_pad_version++;
        return true;
    }
    if (key == "menu_tab") {
        v.menu_tab = std::clamp(i, 0, 31); // M-R13: 20.. the seven pages (MenuRows::SavedBase), 0..9 older builds'
        return true;
    }
    if (key == "upscaler") {
        for (int u = 0; u < UpscalerCount; ++u) {
            if (value == UpscalerName(u)) {
                v.upscaler = u;
            }
        }
    } else if (key == "upscaling") { // lbppc (M-R13): lbppc_upscaling.h
        v.upscaling = LbpUpscaling::ParseChoice(value);
    } else if (key == "upscaling_quality") {
        v.upscaling_quality = LbpUpscaling::ParseQuality(value);
    } else if (key == "frame_gen") {
        for (int g = 0; g < FrameGenCount; ++g) {
            if (value == FrameGenName(g)) {
                v.frame_gen = g;
            }
        }
    } else if (key == "frame_gen_multiplier") {
        v.frame_gen_multiplier = std::clamp(i, 2, 4);
    } else if (key == "dlss_model") { // lbp3 F113: 0 = DLSS 4.5 (M / L), 1 = NVIDIA's choice (K), else E/F/J/K/L/M
        v.dlss_model = (i == 1 || i == 5 || i == 6 || (i >= 10 && i <= 13)) ? i : 0;
    } else if (key == "frame_gen_fit_display") {
        v.frame_gen_fit_display = i != 0;
    } else if (key == "preset") {
        v.preset = std::clamp(i, 0, PresetCount - 1);
    } else if (key == "sharpen") {
        v.sharpen = i != 0;
    } else if (key == "sharpness") {
        v.sharpness = Clamp(f, 0.0f, 2.0f);
    } else if (key == "dlss_sharpness") { // lbppc (0.2.0-beta2): DLSS's own, 0.50 by default
        v.dlss_sharpness = Clamp(f, 0.0f, 2.0f);
    } else if (key == "jitter") {
        v.jitter = i != 0;
    } else if (key == "reactive") {
        v.reactive = i != 0;
    } else if (key == "object_motion") {
        v.object_motion = i != 0;
    } else if (key == "fsr411_backend") {
        v.fsr411_backend = value == "dx12" ? Fsr411Dx12 : Fsr411Vulkan;
    } else if (key == "fsr41_version") {
        v.fsr41_version = value == "fsr411" ? UpscalerFsr411 : UpscalerFsr412;
    } else if (key == "object_motion_cache") {
        v.object_motion_cache = value == "1";
    } else if (key == "fsr_compatibility_options") {
        v.fsr_compatibility_options = value == "1";
    } else if (key == "reactive_scale") {
        v.reactive_scale = Clamp(f, 0.0f, 16.0f);
    } else if (key == "reactive_threshold") {
        v.reactive_threshold = Clamp(f, 0.0f, 1.0f);
    } else if (key == "reactive_max") {
        v.reactive_max = Clamp(f, 0.0f, 1.0f);
    } else if (key == "debug_view") {
        // lbppc: a debug view (motion vectors) lasts only while the game runs. Saved, it came back on every start:
        // a player who ticked it, or opened the menu with L3+R3 by accident, saw the game as red and green edges
        // on black from then on (#24). (void)i: the saved value is ignored.
        (void)i;
        v.debug_view = DebugNone;
    } else if (key == "mute_unfocused") {
        v.mute_unfocused = i != 0;
    } else if (key == "fsr4_auto_exposure") {
        v.fsr4_auto_exposure = i != 0;
    } else if (key == "fsr4_invert_jitter") {
        v.fsr4_invert_jitter = i != 0;
    } else if (key == "sharp_ui") {
        v.sharp_ui = i != 0;
    } else if (key == "frame_rate_limit") { // lbp3 F119 (merge S2)
        v.frame_rate_limit = NormalizeFrameRateLimit(i);
    } else if (key == "bloom") { // lbp3 F105 (merge G2)
        v.bloom = i != 0;
    } else if (key == "vsync") { // lbppc: the Display page's V-Sync
        v.vsync = i != 0;
    } else if (key == "create_limit") { // lbppc: the Game page's Create mode limit
        v.create_limit = i >= CreateLimitMore ? CreateLimitMore : CreateLimitNormal;
    } else if (key == "async_shaders") {
        v.async_shaders = i != 0;
    } else if (key == "output_res") {
        for (int r = 0; r < OutputCount; ++r) {
            if (value == std::to_string(OutputWidths[r]) + "x" + std::to_string(OutputHeights[r])) {
                v.output_res = r;
            }
        }
    } else {
        for (const KeyHook& hook : KeyHooks()) { // lbp3 (merge M-R7): record_* (lbp3_record.cpp)
            if (hook.set(key, value)) {
                return true;
            }
        }
        return false;
    }
    return true;
}

bool trophies_env_off = false;
/// merge M-R12: a menu (the overlay's row, the game's Settings screen, the menu file) chose a frame rate limit this
/// session, so Save writes it even when it is the start value again (30 -> 60 -> 30 left the file at 60 before).
std::atomic<bool> frame_rate_chosen{false};
/// lbppc: the menu changed local_coop since the last Save (SetLocalCoop).
std::atomic<bool> local_coop_chosen{false};

/// merge M-R9: LittleBigPlanet 3 PC's performance overlay keys (their lbp3_settings.cpp): show_fps turns the overlay
/// on, overlay_fps .. overlay_vram choose its items (fps, frame time, upscaler without any). As LBPPC's show_* rows:
/// their RAM item ("used / total") is our RAM and PC RAM rows, their VRAM item our VRAM row (the driver's own figures
/// are show_vram_driver, a separate choice). scripts/lbp3_ini_import.py OVERLAY_ITEMS does the same: keep them equal.
struct TheirOverlayItem {
    const char* key;
    bool on_by_default;
    std::atomic<bool> Values::*ours;
    std::atomic<bool> Values::*also;
};
constexpr TheirOverlayItem TheirOverlayItems[] = {
    {"overlay_fps", true, &Values::show_fps, nullptr},
    {"overlay_frametime", true, &Values::show_frame_times, nullptr},
    {"overlay_upscaler", true, &Values::show_upscaler, nullptr},
    {"overlay_gpu", false, &Values::show_gpu, nullptr},
    {"overlay_cpu", false, &Values::show_cpu, nullptr},
    {"overlay_ram", false, &Values::show_ram, &Values::show_ram_total},
    {"overlay_vram", false, &Values::show_vram, nullptr},
};

/// Their lbp3.ini read as lbppc.ini (BB_CONFIG naming it, or the file copied over): known by their item keys and no
/// show_frame_times line (LBPPC's Save always writes one, and lbp3_ini_import.py adds ours instead of theirs), so a
/// file LBPPC wrote is never touched. True when it translated.
bool TranslateTheirOverlay(Values& v, const std::vector<std::pair<std::string, std::string>>& lines) {
    const auto find = [&](const char* key) -> const std::string* {
        for (const auto& [k, value] : lines) {
            if (k == key) {
                return &value;
            }
        }
        return nullptr;
    };
    bool theirs = false;
    for (const TheirOverlayItem& item : TheirOverlayItems) {
        theirs = theirs || find(item.key);
    }
    if (!theirs || find("show_frame_times")) {
        return false;
    }
    const std::string* master = find("show_fps");
    const bool on = master && !master->empty() && *master != "0";
    for (const TheirOverlayItem& item : TheirOverlayItems) {
        const std::string* value = find(item.key);
        const bool shown = on && (value ? !value->empty() && *value != "0" : item.on_by_default);
        v.*item.ours = shown;
        if (item.also) {
            v.*item.also = shown;
        }
    }
    if (on && !find("overlay_layout")) {
        v.overlay_layout = 0; // their default: one line
    }
    return true;
}

} // namespace

Values& Get() {
    static Values values;
    return values;
}

void Load() {
    auto& v = Get();
    v.fg401_fallback = -1;
    v.fg401_fallback_source = -1;
    v.frame_gen_hdr = false;
    v.frame_gen_problem = nullptr;
    v.fg401_problem = nullptr;
    v.fg402_problem = nullptr;
    v.fsr411_backend = Fsr411Vulkan;
    v.fsr41_version = UpscalerFsr412;
    v.fsr4_method_problem = nullptr;
    v.object_motion_cache = false;
    v.fsr_compatibility_options = false;
    v.menu_style_seen = 0; // M-R13: from the file (below)
    if (FILE* file = std::fopen(Path(), "r")) {
        char line[256];
        std::vector<std::pair<std::string, std::string>> lines; // merge M-R9: for TranslateTheirOverlay
        while (std::fgets(line, sizeof(line), file)) {
            std::string text{line};
            text.erase(text.find_last_not_of(" \t\r\n") + 1);
            const auto eq = text.find('=');
            if (text.empty() || text[0] == '#' || eq == std::string::npos) {
                continue;
            }
            Set(v, text.substr(0, eq), text.substr(eq + 1));
            lines.emplace_back(text.substr(0, eq), text.substr(eq + 1));
        }
        std::fclose(file);
        std::printf("Settings: %s\n", Path());
        if (TranslateTheirOverlay(v, lines)) {
            std::printf("Settings: LittleBigPlanet 3 PC's overlay keys (show_fps, overlay_*) read as LBPPC's counter\n");
        }
    }
    // M-R13 (design decision 2): a file on look 0 that has not seen the LBPPC look moves to it once. Every Save writes
    // menu_style, so "never chose" and "chose 0" look the same; menu_style_seen tells them apart from now on.
    if (v.menu_style_seen < MenuStyleStitched) {
        if (v.menu_style == MenuStyleLbppc) {
            v.menu_style = MenuStyleStitched;
            std::printf("Settings: menu look moved to the LBPPC look (once; Plain is in the Look list)\n");
        }
        v.menu_style_seen = MenuStyleStitched;
    }
    // Environment overrides (scripts, A/B tests).
    if (const char* env = std::getenv("BB_UPSCALER")) {
        v.upscaler = UpscalerOff;
        for (int u = 0; u < UpscalerCount; ++u) {
            if (std::strcmp(env, UpscalerName(u)) == 0) v.upscaler = u;
        }
    }
    const std::pair<const char*, const char*> env_keys[] = {
        {"BB_FSR_SHARPNESS", "sharpness"},        {"LBPPC_DLSS_SHARPNESS", "dlss_sharpness"},
        {"BB_JITTER", "jitter"},
        {"BB_REACTIVE", "reactive"},              {"BB_REACTIVE_SCALE", "reactive_scale"},
        {"BB_REACTIVE_THRESHOLD", "reactive_threshold"}, {"BB_REACTIVE_MAX", "reactive_max"},
        {"BB_UPSCALE_PRESET", "preset"},            {"BB_OBJECT_MOTION", "object_motion"},
        {"BB_FRAME_GEN", "frame_gen"},              {"BB_FRAME_GEN_MULTIPLIER", "frame_gen_multiplier"},
        {"BB_FRAME_GEN_FIT_DISPLAY", "frame_gen_fit_display"},
    };
    for (const auto& [env, key] : env_keys) {
        if (const char* value = std::getenv(env)) {
            Set(v, key, value);
        }
    }
    // Direct engine launches retain the explicit A/B overrides. Launcher starts refresh
    // their derived environment from this file in run.py, including after an overlay restart.
    const char* shared = std::getenv("BB_SHARED_GRAPHICS_CONFIG");
    if (!shared || std::strcmp(shared, "1") != 0) {
        if (const char* native = std::getenv("BB_FSR411_NATIVE")) {
            v.fsr411_backend = native[0] == '1' ? Fsr411Dx12 : Fsr411Vulkan;
        }
        if (const char* backend = std::getenv("BB_FSR411_BACKEND")) {
            Set(v, "fsr411_backend", backend);
        }
        if (const char* cache = std::getenv("BB_OBJECT_MOTION_CACHE")) {
            Set(v, "object_motion_cache", cache);
        }
    }
    // lbp3 F119 (merge S2): run.py's session limit (an env set by a tester, the slow-PC rule, or 30 online with
    // LBPPC_60FPS_ONLINE=0). Not saved unless the
    // menu changes it (the file's value is kept by Save's unknown-key rule only when the menu never set it: see Save).
    if (const char* limit = std::getenv("LBPPC_FRAME_RATE_LIMIT"); limit && *limit) {
        v.frame_rate_limit = NormalizeFrameRateLimit(std::atoi(limit));
    }
    v.startup_frame_rate_limit = v.frame_rate_limit;
    frame_rate_chosen = false;
    local_coop_chosen = false;
    // lbppc (M-R13): what run.py applied this session (LBPPC_UPSCALING; the file's choice otherwise).
    if (const char* up = std::getenv("LBPPC_UPSCALING"); up && LbpUpscaling::ParseChoice(up) >= 0) {
        v.startup_upscaling = LbpUpscaling::ParseChoice(up);
    } else {
        v.startup_upscaling = v.upscaling;
    }
    v.startup_upscaling_quality = v.upscaling_quality;
    // 0.2.0-beta2: no upscaling_quality line but run.py started an upscaler (the default for this PC): the quality it
    // started at (BB_UPSCALE_PRESET, the same numbers), so the menu shows the session's and no restart is asked for.
    if (v.startup_upscaling_quality < 0 && v.startup_upscaling >= 0 && std::getenv("BB_UPSCALE_PRESET")) {
        v.startup_upscaling_quality = std::clamp(v.preset.load(), 0, LbpUpscaling::QualityCount - 1);
    }
    // lbp3 (merge M-R7): run.py's 60-fps start-up rule started this session at 30 (LBPPC_60FPS_SLOW_START=1).
    if (const char* slow = std::getenv("LBPPC_60FPS_SLOW_STARTED"); slow && *slow) {
        v.slow_start_30 = true;
        std::printf("Frame rate: started at 30 by the slow-PC start-up rule (last 60 fps session %s steps/s)\n", slow);
    }
    // lbp3 (merge X2/M-R6): LBPPC_TROPHIES=0 turns trophies off for a session (the file's choice is kept).
    const char* trophies = std::getenv("LBPPC_TROPHIES");
    trophies_env_off = trophies && trophies[0] == '0';
    v.startup_create_limit = v.create_limit;
    v.startup_preset = v.preset;
    if (v.upscaler == UpscalerFsr411 || v.upscaler == UpscalerFsr412) v.fsr41_version = v.upscaler.load();
    v.startup_upscaler = v.upscaler;
    v.startup_object_motion = v.object_motion;
    v.startup_fsr411_backend = v.fsr411_backend;
    v.active_fsr411_backend = v.fsr411_backend.load();
    v.startup_object_motion_cache = v.object_motion_cache;
    v.startup_output_res = v.output_res;
}

bool NeverBoth() {
    // merge M-R11 (Ethan): frame generation and the game's own extra frames run together (FG generates between the
    // drawn frames). LBPPC_60FPS_WITH_FG=0 brings back LittleBigPlanet 3 PC's rule (one or the other, the last chosen).
    // Read each call (tests set it); a getenv is cheap next to a frame.
    const char* env = std::getenv("LBPPC_60FPS_WITH_FG");
    return env && env[0] == '0';
}

int FrameRateLimit() {
    const auto& v = Get();
    if (v.startup_frame_rate_limit == FrameRateOriginal || (NeverBoth() && v.ActiveFrameGen() != FrameGenOff) ||
        v.slow_pc_30) {
        return FrameRateOriginal;
    }
    return v.frame_rate_limit.load();
}

bool ExtraFramesWanted() {
    return FrameRateLimit() != FrameRateOriginal;
}

bool CreateLimitNeedsRestart() {
    return Get().create_limit != Get().startup_create_limit;
}

bool TrophiesOn() {
    return Get().trophies.load() && !trophies_env_off;
}

void SetFrameRateLimit(int limit) {
    auto& v = Get();
    v.frame_rate_limit = NormalizeFrameRateLimit(limit);
    frame_rate_chosen = true; // merge M-R12: saved even when back at the start value (30 -> 60 -> 30)
    // merge M-R11: a session started at 30 has no extra-frame hooks and LBPPC's 30 FPS pacing (run.py), so a limit
    // above 30 only applies after a restart (FrameRateNeedsRestart): the session keeps its start mode until then.
    // With their never-both rule (LBPPC_60FPS_WITH_FG=0) frame generation also stays on until that restart, and Save
    // writes frame_gen=off with the new limit.
    if (NeverBoth() && v.frame_rate_limit != FrameRateOriginal && v.frame_gen != FrameGenOff &&
        !FrameRateNeedsRestart()) {
        SelectFrameGen(FrameGenOff); // their rule: never both (the last choice wins)
    }
    std::printf("Frame rate: limit %d chosen%s\n", v.frame_rate_limit.load(),
                FrameRateNeedsRestart() ? ": restart the game to apply (this session stays in its start mode)" : "");
    std::fflush(stdout);
}

void SetLocalCoop(bool on) {
    Get().local_coop = on;
    local_coop_chosen = true;
}

bool FrameRateOnline() {
    // As scripts/frame_rate_env.py and runtime_lbp3_60fps.c: any of these is an online session. Since 0.2.0 online
    // runs at the player's limit too (Ethan's co-op test at 60); LBPPC_60FPS_ONLINE=0 keeps online sessions at 30.
    const char* online = std::getenv("BB_ONLINE");
    const char* npid = std::getenv("BB_SHADNET_NPID");
    const char* user = std::getenv("LBPPC_NP_USER");
    const char* opt_out = std::getenv("LBPPC_60FPS_ONLINE");
    const bool is_online = (online && online[0] == '1') || (npid && *npid) || (user && *user);
    return is_online && opt_out && std::strcmp(opt_out, "0") == 0;
}

const char* VsyncFixed() {
    const char* vrr = std::getenv("BB_VRR"); // as EmulatorSettings.IsVrr()
    if (vrr && (vrr[0] == '1' || vrr[0] == 'y' || vrr[0] == 't')) {
        return "On while VRR is on (launcher): VRR needs V-Sync.";
    }
    const char* mode = std::getenv("BB_PRESENT_MODE");
    if (mode && *mode) {
        return "Set for this session by BB_PRESENT_MODE.";
    }
    return nullptr;
}

std::string PresentMode() {
    const char* vrr = std::getenv("BB_VRR");
    if (vrr && (vrr[0] == '1' || vrr[0] == 'y' || vrr[0] == 't')) {
        return "Fifo";
    }
    const char* mode = std::getenv("BB_PRESENT_MODE");
    if (mode && *mode) {
        return mode;
    }
    return Get().vsync ? "Mailbox" : "Immediate";
}

bool VsyncOn() {
    return PresentMode() != "Immediate";
}

bool FrameRateNeedsRestart() {
    const auto& v = Get();
    // The extra-frame hooks go in at start only: 30 -> anything else needs a restart; the rest is live.
    return v.startup_frame_rate_limit == FrameRateOriginal && v.frame_rate_limit != FrameRateOriginal;
}

bool Apply(const std::string& key, const std::string& value) {
    auto& v = Get();
    if (key == "frame_rate_limit") {
        SetFrameRateLimit(std::atoi(value.c_str()));
        return true;
    }
    if (key == "local_coop") {
        SetLocalCoop(value != "0");
        return true;
    }
    if (key == "frame_gen") {
        for (int g = 0; g < FrameGenCount; ++g) {
            if (value == FrameGenName(g)) {
                SelectFrameGen(g);
                if (NeverBoth() && g != FrameGenOff && v.frame_rate_limit != FrameRateOriginal) {
                    v.frame_rate_limit = FrameRateOriginal; // never both: frame generation chosen last
                }
                return true;
            }
        }
        return false;
    }
    if (key == "display_mode") { // live only (see Values::display_mode): windowed, borderless, fullscreen
        static constexpr const char* modes[] = {"windowed", "borderless", "fullscreen"};
        for (int m = 0; m < 3; ++m) {
            if (value == modes[m]) {
                v.display_mode = m;
                ++v.display_request;
                return true;
            }
        }
        return false;
    }
    if (key == "window_size") {
        int w = 0, h = 0;
        if (std::sscanf(value.c_str(), "%dx%d", &w, &h) != 2 || w < 640 || h < 360) {
            return false;
        }
        v.windowed_width = w;
        v.windowed_height = h;
        ++v.display_request;
        return true;
    }
    if (key == "monitor") { // merge M-R8 (their Display tab's keys; live only): 0 = the main monitor, 1.. the others
        v.monitor = std::clamp(std::atoi(value.c_str()), 0, 15);
        ++v.display_request;
        return true;
    }
    if (key == "fullscreen_mode") { // merge M-R8: "desktop" or WxH@Hz (their format; Hz may have decimals)
        int w = 0, h = 0;
        double hz = 0.0;
        const int n = std::sscanf(value.c_str(), "%dx%d@%lf", &w, &h, &hz);
        const bool mode = n >= 2 && w >= 320 && h >= 180;
        if (!mode && value != "desktop") {
            return false;
        }
        v.fullscreen_width = mode ? w : 0;
        v.fullscreen_height = mode ? h : 0;
        v.fullscreen_refresh_mhz = mode && n == 3 ? int(hz * 1000.0 + 0.5) : 0;
        ++v.display_request;
        return true;
    }
    return Set(v, key, value);
}

void ConfigureUpscalerSupport(bool fsr4, bool fsr411, const char* fsr411_problem) {
    auto& v = Get();
    v.fsr4_supported = fsr4;
    v.fsr411_supported = fsr411;
    static std::string method_problem;
    method_problem = fsr411 ? "" : fsr411_problem ? fsr411_problem :
        "GPU/driver does not support the selected FSR 4.1.1 method";
    v.fsr411_problem = method_problem.empty() ? nullptr : method_problem.c_str();
    const int requested = v.upscaler;
    if ((requested == UpscalerFsr4 && !v.fsr4_supported) ||
        (requested == UpscalerFsr411 && !v.fsr411_supported)) {
        static std::string kept;
        kept = requested == UpscalerFsr411 && fsr411_problem ? fsr411_problem :
            "GPU/driver does not support the selected FSR 4 shaders";
        std::printf("Upscaler: %s unavailable: %s; falling back to FSR 3.1 before the first frame\n",
                    UpscalerName(requested), kept.c_str());
        kept += "; using FSR 3.1";
        v.fsr4_problem = kept.c_str();
        v.upscaler = UpscalerFsr3;
    }
}

void ConfigureFg401Support(bool available, const char* problem, int provider) {
    auto& v = Get();
    auto& supported = provider == FrameGenFsr402 ? v.fg402_supported : v.fg401_supported;
    auto& message = provider == FrameGenFsr402 ? v.fg402_problem : v.fg401_problem;
    supported = available;
    static std::string kept[2];
    auto& text = kept[provider == FrameGenFsr402];
    text = problem ? problem : "";
    message = available || text.empty() ? nullptr : text.c_str();
}

void SelectFrameGen(int provider) {
    auto& v = Get();
    v.frame_gen = provider;
    v.fg401_fallback = -1;
    v.fg401_fallback_source = -1;
    v.frame_gen_problem = nullptr;
}

void FrameGenFailure(int provider, const char* problem) {
    auto& v = Get();
    if (IsMlFrameGen(provider)) {
        ConfigureFg401Support(false, problem, provider);
        v.fg401_fallback_source = provider;
        v.fg401_fallback = FrameGenFsr3;
        v.frame_gen_problem = "ML-FG failed; FSR 3.1 FG active.";
    } else if (IsMlFrameGen(v.frame_gen)) {
        v.fg401_fallback_source = v.frame_gen.load();
        v.fg401_fallback = FrameGenOff;
        v.frame_gen_problem = "Frame generation unavailable; FG off.";
    } else {
        // Existing DLSS / FSR 3.1 fallback policy.
        static std::string kept;
        kept = problem ? problem : "Frame generation failed.";
        v.frame_gen_problem = kept.c_str();
        v.frame_gen = provider == FrameGenDlss ? FrameGenFsr3 : FrameGenOff;
    }
}

void ConfigureDlssSupport(bool available, const char* problem) {
    auto& v = Get();
    v.dlss_supported = available;
    static std::string kept;
    kept = problem ? problem : "";
    v.dlss_problem = available || kept.empty() ? nullptr : kept.c_str();
    if (v.upscaler == UpscalerDlss && !available) {
        std::printf("Upscaler: DLSS unavailable (%s); falling back to FSR 3.1\n",
                    kept.empty() ? "lbppc_dlss.dll or nvngx_dlss.dll missing" : kept.c_str());
        v.upscaler = UpscalerFsr3;
    }
}

bool FixedRenderSession() {
    const char* size = std::getenv("BB_RENDER_RES");
    return size && size[0];
}

int RenderPreset() {
    const auto& v = Get();
    return FixedRenderSession() ? v.startup_preset :
        v.upscaler == UpscalerTaa ? NativeAA : v.preset.load();
}

bool ResolutionNeedsRestart() {
    const auto& v = Get();
    // TAA needs the live path (native guest targets): run.sh selects it on restart. Ultrawide
    // outputs patch the camera and HUD at startup.
    if (Ultrawide(v.output_res) != Ultrawide(v.startup_output_res)) return true;
    return FixedRenderSession() &&
        (v.preset != v.startup_preset || v.output_res != v.startup_output_res ||
         (v.upscaler == UpscalerOff) != (v.startup_upscaler == UpscalerOff) ||
         (v.upscaler == UpscalerTaa) != (v.startup_upscaler == UpscalerTaa));
}

bool FsrSettingsNeedRestart() {
    const auto& v = Get();
    const bool fsr_now = v.upscaler == UpscalerFsr3 || IsFsr4(v.upscaler);
    const bool fsr_start = v.startup_upscaler == UpscalerFsr3 || IsFsr4(v.startup_upscaler);
    return v.object_motion_cache != v.startup_object_motion_cache ||
        (v.object_motion_cache &&
         (fsr_now && v.object_motion) != (fsr_start && v.startup_object_motion));
}

namespace {
// lbppc (merge step G2): the key of a "key=value" line, or "" for comments and other lines.
std::string KeyOf(const std::string& line) {
    const auto eq = line.find('=');
    if (line.empty() || line[0] == '#' || eq == std::string::npos) {
        return {};
    }
    return line.substr(0, eq);
}
std::vector<std::string> ReadLines(const char* path) {
    std::vector<std::string> lines;
    if (FILE* file = std::fopen(path, "r")) {
        char line[1024];
        while (std::fgets(line, sizeof(line), file)) {
            std::string text{line};
            text.erase(text.find_last_not_of("\r\n") + 1);
            lines.push_back(std::move(text));
        }
        std::fclose(file);
    }
    return lines;
}
} // namespace

void Save() {
    // The present thread (the keyboard's settings) and the window thread (the menu closing) both save.
    static std::mutex save_mutex;
    std::scoped_lock save_lock{save_mutex};
    // lbppc (merge step G2): keys this file does not write (LittleBigPlanet 3 PC's, imported from lbp3.ini, which
    // their features read as they arrive; or ones a newer version wrote) are kept after ours, not dropped.
    const std::vector<std::string> before = ReadLines(Path());
    SaveOwn();
    std::set<std::string> written;
    for (const std::string& line : ReadLines(Path())) {
        if (auto key = KeyOf(line); !key.empty()) {
            written.insert(std::move(key));
        }
    }
    FILE* file = nullptr;
    for (const std::string& line : before) {
        const std::string key = KeyOf(line);
        if (key.empty() || written.contains(key)) {
            continue;
        }
        if (!file && !(file = std::fopen(Path(), "a"))) {
            return;
        }
        std::fprintf(file, "%s\n", line.c_str());
        written.insert(key);
    }
    if (file) {
        std::fclose(file);
    }
}

void SaveOwn() {
    const auto& v = Get();
    FILE* file = std::fopen(Path(), "w");
    if (!file) {
        std::printf("Settings: cannot write %s\n", Path());
        return;
    }
    std::fprintf(file,
                 "# bbport settings (in-game menu: Insert / L3+R3)\n"
                 "upscaler=%s\npreset=%d\nsharpen=%d\nsharpness=%.2f\njitter=%d\n"
                 "reactive=%d\nobject_motion=%d\nreactive_scale=%.2f\nreactive_threshold=%.2f\nreactive_max=%.2f\n"
                 "debug_view=%d\nfsr4_auto_exposure=%d\nfsr4_invert_jitter=%d\n",
                 UpscalerName(v.upscaler), v.preset.load(), int(v.sharpen.load()),
                 v.sharpness.load(), int(v.jitter.load()), int(v.reactive.load()),
                 int(v.object_motion.load()),
                 v.reactive_scale.load(), v.reactive_threshold.load(), v.reactive_max.load(),
                 v.debug_view.load(), int(v.fsr4_auto_exposure.load()),
                 int(v.fsr4_invert_jitter.load()));
    for (const Readout& readout : Readouts) {
        std::fprintf(file, "%s=%d\n", readout.key, int((v.*readout.member).load()));
    }
    std::fprintf(file, "fsr411_backend=%s\nobject_motion_cache=%d\n",
                 v.fsr411_backend == Fsr411Dx12 ? "dx12" : "vk",
                 int(v.object_motion_cache.load()));
    std::fprintf(file, "fsr_compatibility_options=%d\n", int(v.fsr_compatibility_options.load()));
    std::fprintf(file, "fsr41_version=%s\n", v.fsr41_version == UpscalerFsr411 ? "fsr411" : "fsr412");
    // merge M-R11: frame generation kept on for this session after a limit above 30 was chosen (SetFrameRateLimit,
    // restart needed) is saved off: the next start draws the game's own extra frames.
    const int saved_frame_gen = NeverBoth() && FrameRateNeedsRestart() ? int(FrameGenOff) : v.frame_gen.load();
    std::fprintf(file, "frame_gen=%s\nframe_gen_multiplier=%d\nframe_gen_fit_display=%d\n",
                 FrameGenName(saved_frame_gen), v.frame_gen_multiplier.load(),
                 int(v.frame_gen_fit_display.load()));
    std::fprintf(file, "output_res=%dx%d\n", OutputWidths[v.output_res], OutputHeights[v.output_res]);
    std::fprintf(file, "bloom=%d\nasync_shaders=%d\n", int(v.bloom.load()), int(v.async_shaders.load()));
    std::fprintf(file, "vsync=%d\n", int(v.vsync.load()));
    std::fprintf(file, "create_limit=%d\n", v.create_limit.load());
    // lbp3 F119: only a limit the menu changed is written here; otherwise the file's own line is kept by Save (a
    // session override, LBPPC_FRAME_RATE_LIMIT or 30 online, never replaces the player's choice).
    if (frame_rate_chosen || v.frame_rate_limit != v.startup_frame_rate_limit) {
        std::fprintf(file, "frame_rate_limit=%d\n", v.frame_rate_limit.load());
    }
    if (local_coop_chosen.exchange(false)) { // lbppc: otherwise the file's own line (maybe the launcher's newer one)
        std::fprintf(file, "local_coop=%d\n", int(v.local_coop.load()));
    }
    std::fprintf(file, "mute_unfocused=%d\n", int(v.mute_unfocused.load()));
    std::fprintf(file, "sharp_ui=%d\n", int(v.sharp_ui.load()));
    std::fprintf(file, "dlss_model=%d\n", v.dlss_model.load());
    std::fprintf(file, "dlss_sharpness=%.2f\n", v.dlss_sharpness.load()); // lbppc (0.2.0-beta2)
    if (const int up = v.upscaling; up >= 0 && up < LbpUpscaling::ChoiceCount) { // lbppc (M-R13)
        std::fprintf(file, "upscaling=%s\n", LbpUpscaling::ChoiceKeys[up]);
    }
    if (const int q = v.upscaling_quality; q >= 0 && q < LbpUpscaling::QualityCount) {
        std::fprintf(file, "upscaling_quality=%s\n", LbpUpscaling::QualityKeys[q]);
    }
    for (const Readout& readout : Switches) { // lbp3 (merge M-R6)
        std::fprintf(file, "%s=%d\n", readout.key, int((v.*readout.member).load()));
    }
    std::fprintf(file, "mouse_create_speed=%.2f\nmenu_tab=%d\n", v.mouse_create_speed.load(), v.menu_tab.load());
    if (v.osk_place_x >= 0.0f && v.osk_place_y >= 0.0f) { // lbppc: the on-screen keyboard was moved once
        std::fprintf(file, "osk_place_x=%.4f\nosk_place_y=%.4f\n", v.osk_place_x.load(), v.osk_place_y.load());
    }
    for (const FloatKey& entry : FloatKeys) { // lbppc: the fire sliders
        std::fprintf(file, "%s=%.2f\n", entry.key, (v.*entry.member).load());
    }
    for (const IntKey& entry : IntKeys) { // merge M-R8
        std::fprintf(file, "%s=%d\n", entry.key, (v.*entry.member).load());
    }
    std::fprintf(file, "gyro_sensitivity=%.2f\n", v.gyro_sensitivity.load());
    {
        std::scoped_lock lock{v.players_mutex};
        for (int p = 0; p < 4; ++p) {
            std::fprintf(file, "player%d_pad=%s\n", p + 1, v.player_pad[p].c_str());
        }
    }
    for (const KeyHook& hook : KeyHooks()) { // lbp3 (merge M-R7)
        hook.save(file);
    }
    std::fclose(file);
}

void RegisterKeys(bool (*set)(const std::string& key, const std::string& value), void (*save)(FILE* file)) {
    KeyHooks().push_back({set, save});
}

float PresetScale(int preset) {
    static constexpr float scales[PresetCount] = {1.0f, 1.5f, 1.7f, 2.0f, 3.0f};
    return scales[std::clamp(preset, 0, PresetCount - 1)];
}

const char* PresetName(int preset) {
    static constexpr const char* names[PresetCount] = {"Native AA", "Quality", "Balanced",
                                                       "Performance", "Ultra Performance"};
    return names[std::clamp(preset, 0, PresetCount - 1)];
}

const char* FrameGenName(int frame_gen) {
    static constexpr const char* names[FrameGenCount] = {"off", "fsr3", "dlss", "fsr401", "fsr402"};
    return names[std::clamp(frame_gen, 0, FrameGenCount - 1)];
}

const char* UpscalerName(int upscaler) {
    static constexpr const char* names[UpscalerCount] = {"off", "fsr3", "fsr4", "fsr411", "taa", "dlss", "fsr412"};
    return names[std::clamp(upscaler, 0, UpscalerCount - 1)];
}

} // namespace BbSettings
