// lbppc (merge M-R6): lbppc.ini after the settings union with LittleBigPlanet 3 PC (bbport_settings.cpp): every key
// written back, their keys kept, the frame-rate / frame-generation rule (never both), the menu file's live keys, the
// session overrides that are never saved. The Lbp3Options part is from their tests/test_graphics_settings.cpp
// (sethlikepie, Emre_exe), unchanged; their keys LBPPC has no feature for (render_scale, readbacks, ...) are only
// kept (the unknown-key rule), so their parsing asserts are not repeated here. Synthetic data only.
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include "bbport_settings.h"
#include "lbp3_menu_options.h"
#include "lbp3_window_fit.h"

static void SetEnv(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value);
#else
    if (*value) setenv(name, value, 1); else unsetenv(name);
#endif
}

static std::string Read(const char* path) {
    std::ifstream in(path);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
}

static bool Has(const std::string& text, const std::string& line) {
    return text.find(line + "\n") != std::string::npos;
}

int main() {
    namespace S = BbSettings;
    const char* path = "settings-union-test.ini";
    SetEnv("BB_CONFIG", path);
    for (const char* name : {"LBPPC_FRAME_RATE_LIMIT", "LBPPC_TROPHIES", "LBPPC_TROPHY_POPUP", "BB_ONLINE", "BB_SHADNET_NPID",
                             "LBPPC_NP_USER", "LBPPC_60FPS_ONLINE", "BB_FRAME_GEN", "BB_UPSCALER",
                             "LBPPC_DLSS_SHARPNESS", "BB_FSR_SHARPNESS", "LBPPC_UPSCALING", "BB_UPSCALE_PRESET"}) {
        SetEnv(name, "");
    }
    auto& v = S::Get();

    // Defaults: LBPPC behaviour (60 fps since 0.2.0; 0.2.0-beta2: frame generation off, the Create mouse on, DLSS's
    // own sharpness 0.50, the others' 0.30; 1920x1080; trophies on).
    std::ofstream(path) << "# empty\n";
    S::Load();
    assert(v.frame_rate_limit == S::FrameRateDefault && S::FrameRateDefault == 60 && S::FrameRateLimit() == 60 &&
           S::ExtraFramesWanted() && !S::FrameRateNeedsRestart());
    // Online at 60 since 0.2.0; LBPPC_60FPS_ONLINE=0 keeps online sessions at 30.
    SetEnv("BB_ONLINE", "1");
    assert(!S::FrameRateOnline());
    SetEnv("LBPPC_60FPS_ONLINE", "1");
    assert(!S::FrameRateOnline());
    SetEnv("LBPPC_60FPS_ONLINE", "0");
    assert(S::FrameRateOnline());
    SetEnv("BB_ONLINE", "");
    assert(!S::FrameRateOnline());
    SetEnv("LBPPC_60FPS_ONLINE", "");
    assert(v.mouse_create && v.mouse_create_buttons && v.mouse_create_menus && v.mouse_create_speed == 1.0f);
    assert(v.trophies && S::TrophiesOn() && v.trophy_popups == S::TrophyPopupsAuto && v.menu_tab == 0 && v.bloom && v.async_shaders);
    assert(v.frame_gen == S::FrameGenOff && S::OutputWidths[v.output_res] == 1920 &&
           S::OutputHeights[v.output_res] == 1080);
    assert(v.sharpness == 0.3f && v.dlss_sharpness == 0.5f && S::SharpnessFor(v, true) == 0.5f &&
           S::SharpnessFor(v, false) == 0.3f);
    assert(v.upscaling == -1 && v.upscaling_quality == -1 && v.startup_upscaling_quality == -1);
    // run.py started the PC's default upscaler (no upscaling lines): the menu's start quality is the session's.
    SetEnv("LBPPC_UPSCALING", "dlss");
    SetEnv("BB_UPSCALE_PRESET", "0");
    S::Load();
    assert(v.startup_upscaling == 4 && v.upscaling == -1 && v.startup_upscaling_quality == 0);
    SetEnv("LBPPC_UPSCALING", "");
    SetEnv("BB_UPSCALE_PRESET", "");
    v.preset = S::NativeAA;
    // A tester's DLSS sharpness for a session.
    SetEnv("LBPPC_DLSS_SHARPNESS", "0.8");
    S::Load();
    assert(v.dlss_sharpness == 0.8f && v.sharpness == 0.3f);
    SetEnv("LBPPC_DLSS_SHARPNESS", "");
    v.dlss_sharpness = 0.5f;

    // Every key survives a restart (Load, Save, Load, Save), ours and theirs; their keys without an LBPPC feature
    // (lbp3.ini import) are kept as they are.
    const char* const round_trip[] = {
        "upscaler=fsr412", "preset=2", "sharpen=0", "sharpness=0.55", "jitter=0", "reactive=1", "object_motion=0",
        "reactive_scale=0.50", "reactive_threshold=0.40", "reactive_max=0.60", "fsr4_auto_exposure=0",
        "fsr4_invert_jitter=1", "show_fps=1", "show_frame_times=1", "show_latency=1", "show_vram=1", "show_gpu=1",
        "show_cpu=1", "show_ram=1", "show_fps_graph=1", "graph_game_frames=0", "counter_colors=0",
        "fsr411_backend=dx12", "object_motion_cache=1", "fsr_compatibility_options=1", "fsr41_version=fsr412",
        "frame_gen=fsr402", "frame_gen_multiplier=3", "frame_gen_fit_display=1", "output_res=2560x1440", "bloom=0",
        "async_shaders=0", "mute_unfocused=1", "sharp_ui=1", "dlss_model=12", "dlss_sharpness=0.70",
        "frame_rate_limit=144",
        "mouse_create=1", "mouse_create_buttons=0", "mouse_create_menus=0", "mouse_create_speed=2.50", "trophies=0",
        "trophy_popups=1",
        "menu_tab=4",
        // theirs, kept unchanged:
        "render_scale=1.5", "display_mode=borderless", "deferred_readback=0", "overlay_corner=3", "gyro=0"};
    {
        std::ofstream out(path);
        for (const char* line : round_trip) {
            out << line << '\n';
        }
    }
    S::Load();
    assert(v.mouse_create && !v.mouse_create_buttons && v.mouse_create_speed == 2.5f && !v.trophies);
    assert(v.menu_tab == 4 && v.frame_rate_limit == 144 && v.frame_gen == S::FrameGenFsr402);
    v.frame_rate_limit = 30; // the menu changes it and back: the file's own line is what the player chose
    v.frame_rate_limit = 144;
    S::Save();
    S::Load();
    S::Save();
    const std::string all = Read(path);
    int lost = 0;
    for (const char* line : round_trip) {
        if (!Has(all, line)) {
            std::printf("not kept: %s\n", line);
            ++lost;
        }
    }
    std::fflush(stdout);
    assert(lost == 0);

    // Local co-op: on without a line; the menu's choice is written once, and a later Save for another setting keeps
    // what the launcher wrote meanwhile.
    std::ofstream(path) << "show_fps=1\n";
    S::Load();
    assert(v.local_coop);
    S::Save();
    assert(!Has(Read(path), "local_coop=1") && !Has(Read(path), "local_coop=0"));
    S::SetLocalCoop(false);
    S::Save();
    assert(!v.local_coop && Has(Read(path), "local_coop=0"));
    std::ofstream(path) << "local_coop=1\n"; // the launcher, while the game runs
    S::Save();
    assert(Has(Read(path), "local_coop=1") && !Has(Read(path), "local_coop=0"));
    assert(S::Apply("local_coop", "1") && v.local_coop && S::Apply("local_coop", "0") && !v.local_coop);
    S::Save();
    S::Load();
    assert(!v.local_coop && Has(Read(path), "local_coop=0") && !Has(Read(path), "local_coop=1"));
    std::ofstream(path) << "local_coop=1\n";
    S::Load();
    assert(v.local_coop);

    // merge M-R11 (the default): frame generation and the extra frames together, both choices kept.
    std::ofstream(path) << "frame_gen=fsr3\nframe_rate_limit=60\n";
    S::Load();
    assert(!S::NeverBoth() && S::FrameRateLimit() == 60 && v.frame_gen == S::FrameGenFsr3);
    S::SetFrameRateLimit(120);
    assert(v.frame_gen == S::FrameGenFsr3 && S::FrameRateLimit() == 120);
    assert(S::Apply("frame_gen", "dlss") && v.frame_gen == S::FrameGenDlss && v.frame_rate_limit == 120);

    // Never both (LBPPC_60FPS_WITH_FG=0, their rule): the frame rate limit turns frame generation off, frame
    // generation turns the limit back to 30.
    SetEnv("LBPPC_60FPS_WITH_FG", "0");
    std::ofstream(path) << "frame_gen=fsr3\nframe_rate_limit=60\n";
    S::Load();
    assert(S::FrameRateLimit() == 30); // frame generation on: 30 + generated frames (run.py does the same)
    S::SetFrameRateLimit(60);
    assert(v.frame_gen == S::FrameGenOff && v.frame_rate_limit == 60 && S::FrameRateLimit() == 60);
    assert(S::Apply("frame_gen", "dlss") && v.frame_gen == S::FrameGenDlss && v.frame_rate_limit == 30);
    assert(S::Apply("frame_rate_limit", "120") && v.frame_gen == S::FrameGenOff && v.frame_rate_limit == 120);
    assert(S::Apply("frame_rate_limit", "5000") && v.frame_rate_limit == 1000);
    assert(S::Apply("frame_rate_limit", "12") && v.frame_rate_limit == 30);
    assert(S::Apply("frame_gen", "fsr401") && v.frame_gen == S::FrameGenFsr401);
    assert(!S::Apply("frame_gen", "bogus") && !S::Apply("no_such_key", "1"));

    // Leaving 30 needs a restart (the hooks go in at start); a session started above 30 changes live.
    std::ofstream(path) << "frame_rate_limit=30\n";
    S::Load();
    S::SetFrameRateLimit(60);
    assert(S::FrameRateNeedsRestart() && S::FrameRateLimit() == 30);
    std::ofstream(path) << "frame_rate_limit=60\n";
    S::Load();
    S::SetFrameRateLimit(144);
    assert(!S::FrameRateNeedsRestart() && S::FrameRateLimit() == 144);
    // merge M-R11: a session started at 30 with frame generation keeps it until the restart; the file gets the new
    // limit with frame generation off (never both at the next start).
    std::ofstream(path) << "frame_gen=fsr3\nframe_rate_limit=30\n";
    S::Load();
    S::SetFrameRateLimit(60);
    assert(S::FrameRateNeedsRestart() && v.frame_gen == S::FrameGenFsr3 && S::FrameRateLimit() == 30);
    S::Save();
    assert(Has(Read(path), "frame_gen=off") && Has(Read(path), "frame_rate_limit=60"));
    S::SetFrameRateLimit(30); // back to the start mode: nothing to restart for, frame generation as it was
    assert(!S::FrameRateNeedsRestart() && v.frame_gen == S::FrameGenFsr3);
    S::Save();
    assert(Has(Read(path), "frame_gen=fsr3"));
    SetEnv("LBPPC_60FPS_WITH_FG", "");
    // Together (the default): the restart keeps frame generation.
    std::ofstream(path) << "frame_gen=fsr3\nframe_rate_limit=30\n";
    S::Load();
    S::SetFrameRateLimit(60);
    assert(S::FrameRateNeedsRestart() && v.frame_gen == S::FrameGenFsr3 && S::FrameRateLimit() == 30);
    S::Save();
    assert(Has(Read(path), "frame_gen=fsr3") && Has(Read(path), "frame_rate_limit=60"));

    // A session override (run.py's LBPPC_FRAME_RATE_LIMIT) is never saved; the menu's later choice is.
    std::ofstream(path) << "frame_rate_limit=30\n";
    SetEnv("LBPPC_FRAME_RATE_LIMIT", "60");
    S::Load();
    assert(v.frame_rate_limit == 60);
    S::Save();
    assert(Has(Read(path), "frame_rate_limit=30") && !Has(Read(path), "frame_rate_limit=60"));
    S::SetFrameRateLimit(120);
    S::Save();
    assert(Has(Read(path), "frame_rate_limit=120"));
    SetEnv("LBPPC_FRAME_RATE_LIMIT", "");

    // Online: the limit as offline since 0.2.0; LBPPC_60FPS_ONLINE=0 keeps it at 30 (the rule before).
    assert(!S::FrameRateOnline());
    SetEnv("BB_SHADNET_NPID", "test");
    assert(!S::FrameRateOnline());
    SetEnv("LBPPC_60FPS_ONLINE", "0");
    assert(S::FrameRateOnline());
    SetEnv("LBPPC_60FPS_ONLINE", "");
    SetEnv("BB_SHADNET_NPID", "");
    SetEnv("BB_ONLINE", "1");
    assert(!S::FrameRateOnline());
    SetEnv("LBPPC_60FPS_ONLINE", "0");
    assert(S::FrameRateOnline());
    SetEnv("LBPPC_60FPS_ONLINE", "");
    SetEnv("BB_ONLINE", "");

    // Trophies: LBPPC_TROPHIES=0 is a session value, the file's choice stays.
    std::ofstream(path) << "trophies=1\n";
    SetEnv("LBPPC_TROPHIES", "0");
    S::Load();
    assert(v.trophies && !S::TrophiesOn());
    S::Save();
    assert(Has(Read(path), "trophies=1"));
    SetEnv("LBPPC_TROPHIES", "");
    // Trophy pop-ups: automatic without a line; LBPPC_TROPHY_POPUP is a session value, the file's choice stays.
    v.trophy_popups = S::TrophyPopupsAuto;
    assert(S::TrophyPopups() == S::TrophyPopupsAuto);
    assert(S::Apply("trophy_popups", "0") && S::TrophyPopups() == S::TrophyPopupsOff);
    SetEnv("LBPPC_TROPHY_POPUP", "1");
    assert(S::TrophyPopups() == S::TrophyPopupsOn && v.trophy_popups == S::TrophyPopupsOff);
    S::Save();
    assert(Has(Read(path), "trophy_popups=0"));
    SetEnv("LBPPC_TROPHY_POPUP", "0");
    v.trophy_popups = S::TrophyPopupsOn;
    assert(S::TrophyPopups() == S::TrophyPopupsOff);
    SetEnv("LBPPC_TROPHY_POPUP", "");
    assert(S::TrophyPopups() == S::TrophyPopupsOn);

    // The menu file's live window keys: counted requests, never saved.
    const unsigned before = v.display_request;
    assert(S::Apply("display_mode", "fullscreen") && v.display_mode == 2);
    assert(S::Apply("display_mode", "windowed") && v.display_mode == 0);
    assert(!S::Apply("display_mode", "huge"));
    assert(S::Apply("window_size", "1600x900") && v.windowed_width == 1600 && v.windowed_height == 900);
    assert(!S::Apply("window_size", "10x10") && !S::Apply("window_size", "big"));
    assert(v.display_request == before + 3);
    S::Save();
    assert(Read(path).find("window_size=") == std::string::npos);
    assert(S::Apply("mouse_create", "1") && v.mouse_create && S::Apply("mouse_create_speed", "9") &&
           v.mouse_create_speed == 4.0f);

    { // From LittleBigPlanet 3 PC's test_graphics_settings.cpp (PT3-GFX), unchanged: the choices both menus share.
        namespace O = Lbp3Options;
        const O::Size q1440{2560, 1440};
        auto plan = O::MakePlan(O::Dlss, O::Quality, 0, {}, false, q1440);
        assert(plan.render == (O::Size{1704, 960}) && plan.display == q1440 && plan.super_resolution);
        plan = O::MakePlan(O::Fsr3, O::Native, 0, {}, false, {1920, 1080});
        assert(plan.render == O::GameSize && plan.display == O::GameSize && !plan.output_at_render);
        const O::Size fit = O::WindowFit({2560, 1368}, {22, 56});
        assert(fit == (O::Size{2536, 1312}));
        auto wl = O::WindowSizeOptions(fit, {1920, 1080});
        assert(wl.labels[wl.current] == "1920 x 1080" && wl.sizes.size() == 4);
        // merge M-R9 (lbp3_window_fit in the Display page and the window): their PT3B-CLAMP asserts.
        assert(O::FitWindow({2560, 1440}, fit) == fit && O::FitWindow({1920, 1080}, fit) == (O::Size{1920, 1080}));
        assert(O::FitWindow({2560, 1440}, {}) == (O::Size{2560, 1440}) && O::WindowFit({0, 0}, {16, 39}) == O::Size{});
        wl = O::WindowSizeOptions(fit, {2560, 1440}); // too big: selects the size it opens at
        assert(wl.sizes.size() == 4 && wl.labels.back() == "Fits the screen (2536 x 1312)" && wl.current == 3);
        wl = O::WindowSizeOptions(fit, {1700, 1000});
        assert(wl.labels[wl.current] == "1700 x 1000 (custom)" && wl.sizes.size() == 5);
        wl = O::WindowSizeOptions({3840, 2112}, {2560, 1440}); // 4K at 100%: 2560 x 1440 fits; 3840 x 2160 doesn't
        assert(wl.labels[wl.current] == "2560 x 1440" && wl.labels.back() == "Fits the screen (3840 x 2112)");
        wl = O::WindowSizeOptions({}, {3840, 2160}); // fit unknown: every preset
        assert(wl.sizes.size() == 6 && wl.labels[wl.current] == "3840 x 2160");
        // This PC's main monitor (Windows; {0, 0} elsewhere): a fit rounded as WindowFit rounds.
        const O::Size here = Lbp3WindowFit::ForMonitorIndex(0);
#ifdef _WIN32
        assert(here.w >= 320 && here.h >= 180 && here.w % 8 == 0 && here.h % 2 == 0);
        assert(Lbp3WindowFit::ForMonitorIndex(99) == here); // no such monitor: the main one
        assert(!Lbp3WindowFit::CenterInWorkArea(nullptr) && Lbp3WindowFit::ForWindow(nullptr) == O::Size{});
#else
        assert(here == O::Size{});
#endif
        const auto fr = O::FrameRateOptions(239.76, true);
        assert(fr.front().label == "30 (original)" && fr.back().value == O::FrameRateCustom);
        assert(fr[fr.size() - 4].label == "239 (your display)" && fr[fr.size() - 3].label == "Match display (239.76 Hz)");
        assert(fr[fr.size() - 2].label == "Unlimited (VSync caps it at 240)");
        assert(O::FrameRatePreview(fr, 77) == "Custom (77)");
        assert(O::FrameRateIndex(fr, 30) == 0);
    }
    std::remove(path);
    std::puts("PASS: settings union");
}
