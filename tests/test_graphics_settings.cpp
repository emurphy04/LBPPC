// lbppc (merge M-R8): LittleBigPlanet 3 PC's tests/test_graphics_settings.cpp (sethlikepie, Emre_exe), adapted to the
// merged settings. Their Lbp3Graphics parsing (render resolution, engine fps, readbacks, RCAS strength, frames queued)
// tests their renderer's options, which the merged tree keeps only as lbppc.ini lines (the unknown-key rule; checked
// here); their Lbp3Options asserts are in settings-union-test. What the merge has from their Display tab is checked:
// the live display keys are never written to lbppc.ini (the launcher chooses how the game starts), the monitor and
// exclusive-mode list (lbp3_display.h, theirs) hands over a copy, and the M-R8 switches default off and round-trip.
// Synthetic data only.
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include "bbport_settings.h"
#include "lbp3_display.h"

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
    const char* path = "graphics-settings-test.ini";
    SetEnv("BB_CONFIG", path);
    for (const char* name : {"LBPPC_FRAME_RATE_LIMIT", "BB_ONLINE", "BB_FRAME_GEN", "BB_UPSCALER"}) {
        SetEnv(name, "");
    }
    auto& v = S::Get();
    {
        std::ofstream out(path);
        // Their graphics keys (lbp3.ini, imported by scripts/lbp3_ini_import.py) and LBPPC's.
        out << "display_mode=borderless\nvsync=0\nfps_limit=240\nrender_resolution=1440p\nengine_fps=240\n"
               "deferred_readback=0\nrcas_strength=40\nframes_queued=2\nbloom=0\nasync_shaders=0\n"
               "record_generated=1\neffect_capture=1\nbug_report=1\nreport_picture=0\n";
    }
    S::Load();
    assert(!v.bloom && !v.async_shaders && v.record_generated && v.effect_capture && v.bug_report && !v.report_picture);
    assert(v.frame_rate_limit == S::FrameRateDefault); // their fps_limit is not LBPPC's frame rate limit
    // The menu's live display choice (window.cpp applies it): never saved.
    v.display_mode = 2;
    v.monitor = 1;
    v.fullscreen_width = 2560;
    v.fullscreen_height = 1440;
    v.fullscreen_refresh_mhz = 143856;
    assert(S::Apply("overlay_corner", "0") && v.overlay_corner == 0); // the menu file's live keys
    S::Save();
    const std::string saved = Read(path);
    for (const char* line : {"display_mode=borderless", "vsync=0", "fps_limit=240", "render_resolution=1440p",
                             "engine_fps=240", "deferred_readback=0", "rcas_strength=40", "frames_queued=2"}) {
        assert(Has(saved, line)); // their keys kept as they were
    }
    for (const char* line : {"bloom=0", "async_shaders=0", "record_generated=1", "effect_capture=1", "bug_report=1",
                             "report_picture=0", "overlay_corner=0"}) {
        assert(Has(saved, line));
    }
    assert(saved.find("monitor=") == std::string::npos && saved.find("fullscreen_") == std::string::npos);

    // Their Display tab's list: the window thread publishes, the menu reads a copy.
    Lbp3Display::State state;
    Lbp3Display::Monitor m;
    m.name = "Test display";
    m.width = 2560;
    m.height = 1440;
    m.refresh_mhz = 143856;
    m.primary = true;
    m.modes = {{2560, 1440, 143856}, {1920, 1080, 60000}};
    state.monitors = {m, m};
    state.monitors[1].primary = false;
    state.window_monitor = 1;
    Lbp3Display::Publish(state);
    const Lbp3Display::State copy = Lbp3Display::Snapshot();
    assert(copy.monitors.size() == 2 && copy.window_monitor == 1 && copy.monitors[0].primary &&
           !copy.monitors[1].primary && copy.monitors[0].modes.size() == 2 && copy.monitors[0].modes[1].width == 1920);
    std::remove(path);
    std::printf("graphics-settings-test: pass\n");
    return 0;
}
