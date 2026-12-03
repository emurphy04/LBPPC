// lbppc (merge M-R8): LittleBigPlanet 3 PC's tests/test_perf_overlay.cpp (sethlikepie, Emre_exe), adapted to the
// merged settings (bbport_settings.cpp): the counter's overlay_scale / overlay_corner / overlay_opacity /
// overlay_layout keys with their names and meanings, clamped, written back, and LBPPC's counter as the default (top
// right, 100 %, 50 %, one item per line). Their Lbp3PerfStats::Format / CpuPercent asserts as theirs (merge M-R9: their
// perf-stats module is in, feeding the show_vram_driver / show_gpu_3d rows and the bug report); their overlay_fps ..
// overlay_vram keys are LBPPC's show_* keys here. Also the M-R8 menu keys (menu_style, Players page, switches).
// Synthetic data only.
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include "bbport_settings.h"
#include "lbp3_perf_stats.h"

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

// Their asserts (tests/test_perf_overlay.cpp), unchanged.
static void TheirFormat() {
    namespace P = Lbp3PerfStats;
    assert(P::CpuPercent(50, 100, 1) == 50.0f);
    assert(P::CpuPercent(400, 100, 8) == 50.0f);
    assert(P::CpuPercent(5000, 100, 4) == 100.0f);
    assert(P::CpuPercent(10, 0, 4) < 0.0f && P::CpuPercent(10, 100, 0) < 0.0f);

    P::Sample s;
    s.fps = 238.4f;
    s.frame_ms = 4.19f;
    s.upscaler = "FSR 3.1";
    s.gpu_name = "RTX 4070";
    s.gpu_percent = 87.2f;
    s.cpu_percent = 34.0f;
    s.ram_used_gb = 6.12;
    s.ram_total_gb = 31.9;
    s.vram_used_gb = 5.4;
    s.vram_total_gb = 12.0;
    assert(P::Format(s, P::DefaultItems, true) == "238 FPS   4.2 ms   FSR 3.1");
    assert(P::Format(s, P::AllItems, false) ==
           "238 FPS\n4.2 ms\nFSR 3.1\nRTX 4070 87%\nCPU 34%\nRAM 6.1 / 31.9 GB\nVRAM 5.4 / 12.0 GB");
    assert(P::Format(s, P::Cpu | P::Vram, true) == "CPU 34%   VRAM 5.4 / 12.0 GB");
    assert(P::Format(s, 0, true).empty());
    // merge M-R9: the bug report's line (GPU, CPU, RAM, VRAM on one line).
    assert(P::Format(s, P::Gpu | P::Cpu | P::Ram | P::Vram, true) ==
           "RTX 4070 87%   CPU 34%   RAM 6.1 / 31.9 GB   VRAM 5.4 / 12.0 GB");

    P::Sample unknown;
    unknown.upscaler = "";
    assert(P::Format(unknown, P::Upscaler | P::Gpu | P::Cpu | P::Ram | P::Vram, false) ==
           "Native\nGPU n/a\nCPU n/a\nRAM n/a\nVRAM n/a");
    unknown.ram_used_gb = 2.0;
    assert(P::Format(unknown, P::Ram, true) == "RAM 2.0 GB");
}

int main() {
    namespace S = BbSettings;
    TheirFormat();
    const char* path = "perf-overlay-test.ini";
    SetEnv("BB_CONFIG", path);
    auto& v = S::Get();
    assert(!v.show_vram_driver && !v.show_gpu_3d); // merge M-R9: their sampler's rows, off by default
    // LBPPC's counter and menu before the merge: the defaults.
    assert(v.overlay_scale == 100 && v.overlay_corner == 1 && v.overlay_opacity == 50 && v.overlay_layout == 1);
    // M-R13: the LBPPC look (4) is the default menu look.
    assert(v.menu_style == S::MenuStyleStitched && !v.discord_in_game && v.pad_background && v.keyboard_player == 1);
    assert(v.gyro_sensitivity == 1.0f && !v.record_generated && !v.effect_capture && !v.bug_report &&
           !v.report_picture && !v.save_chooser);
    for (int p = 0; p < 4; ++p) {
        assert(v.player_pad[p] == "auto");
    }

    {
        std::ofstream out(path);
        out << "show_fps=1\nshow_frame_times=1\nshow_gpu=1\nshow_cpu=1\nshow_ram=0\nshow_vram=1\n"
               "overlay_scale=400\noverlay_corner=2\noverlay_opacity=-5\noverlay_layout=0\nmenu_tab=3\n"
               "menu_style=2\ndiscord_in_game=1\nkeyboard_player=7\ngyro_sensitivity=9\n"
               "player2_pad=030000004c050000e60c000000016800|DualSense Wireless Controller|0\nplayer3_pad=none\n"
               "save_chooser=1\nlbp3_only_key=kept\nshow_vram_driver=1\nshow_gpu_3d=0\n";
    }
    S::Load();
    assert(v.show_fps && v.show_frame_times && v.show_gpu && v.show_cpu && !v.show_ram && v.show_vram);
    assert(v.show_vram_driver && !v.show_gpu_3d);
    assert(v.overlay_scale == 300 && v.overlay_corner == 2 && v.overlay_opacity == 0); // clamped, as theirs
    assert(v.overlay_layout == 0 && v.menu_tab == 3);                                  // their 0 = one line
    assert(v.menu_style == S::MenuStyleCraft && v.discord_in_game && v.keyboard_player == 4);
    assert(v.gyro_sensitivity == 4.0f && v.save_chooser);
    assert(v.player_pad[0] == "auto" && v.player_pad[2] == "none");
    assert(v.player_pad[1] == "030000004c050000e60c000000016800|DualSense Wireless Controller|0");

    v.overlay_scale = 150;
    v.overlay_opacity = 70;
    v.menu_tab = 1;
    v.player_pad[2] = "auto";
    S::Save();
    const std::string saved = Read(path);
    for (const char* line : {"show_fps=1", "show_ram=0", "overlay_scale=150", "overlay_corner=2", "overlay_opacity=70",
                             "overlay_layout=0", "menu_tab=1", "menu_style=2", "discord_in_game=1",
                             "keyboard_player=4", "gyro_sensitivity=4.00", "player3_pad=auto", "save_chooser=1",
                             "lbp3_only_key=kept", "show_vram_driver=1", "show_gpu_3d=0"}) {
        assert(Has(saved, line));
    }
    assert(Has(saved, "player2_pad=030000004c050000e60c000000016800|DualSense Wireless Controller|0"));

    {
        std::ofstream out(path);
        out << "overlay_corner=9\nmenu_tab=-1\noverlay_scale=10\nmenu_style=-3\nplayer1_pad=\n";
    }
    S::Load();
    assert(v.overlay_corner == 3 && v.menu_tab == 0 && v.overlay_scale == 50); // LBPPC clamps the corner too
    // clamped to 0, then (no menu_style_seen) moved to the LBPPC look once (M-R13)
    assert(v.menu_style == S::MenuStyleStitched && v.player_pad[0] == "auto");
    { // merge M-R9: their page layout is look 3; M-R13: the LBPPC look is 4, above it clamps to it
        std::ofstream out(path);
        out << "menu_style=3\n";
    }
    S::Load();
    assert(v.menu_style == S::MenuStyleSheet && S::MenuStyleCount == 5);
    {
        std::ofstream out(path);
        out << "menu_style=9\n";
    }
    S::Load();
    assert(v.menu_style == S::MenuStyleStitched);

    // merge M-R9: their lbp3.ini read as lbppc.ini (synthetic): show_fps = the overlay on, overlay_* its items.
    {
        std::ofstream out(path);
        out << "show_fps=1\noverlay_fps=0\noverlay_frametime=1\noverlay_upscaler=0\noverlay_gpu=1\n"
               "overlay_cpu=1\noverlay_ram=1\noverlay_vram=1\noverlay_layout=1\n";
    }
    S::Load();
    assert(!v.show_fps && v.show_frame_times && !v.show_upscaler && v.show_gpu && v.show_cpu && v.show_ram &&
           v.show_ram_total && v.show_vram && v.overlay_layout == 1);
    { // overlay off: every item off, whatever the items say
        std::ofstream out(path);
        out << "show_fps=0\noverlay_fps=1\noverlay_gpu=1\n";
    }
    S::Load();
    assert(!v.show_fps && !v.show_frame_times && !v.show_gpu && !v.show_ram && !v.show_vram);
    { // on without item keys but one: their defaults (fps, frame time, upscaler), their one-line layout
        std::ofstream out(path);
        out << "show_fps=1\noverlay_vram=1\n";
    }
    S::Load();
    assert(v.show_fps && v.show_frame_times && v.show_upscaler && !v.show_gpu && v.show_vram &&
           v.overlay_layout == 0);
    { // a file LBPPC wrote (show_frame_times present): never translated, even with an old overlay_fps line
        std::ofstream out(path);
        out << "show_fps=1\nshow_frame_times=0\noverlay_fps=0\noverlay_gpu=1\nshow_gpu=0\n";
    }
    S::Load();
    assert(v.show_fps && !v.show_frame_times && !v.show_gpu);
    std::remove(path);
    std::printf("perf-overlay-test: pass\n");
    return 0;
}
