// SPDX-License-Identifier: GPL-2.0-or-later
// lbp3: F119: the frame rate limit's status for the menu, the display refresh for the runtime, pacing statistics.
// From LittleBigPlanet 3 PC (gpu/shim/lbp3_frame_rate.cpp). lbppc (merge S2): on LBPPC's settings (BbSettings:
// frame_rate_limit, the limit in effect = BbSettings::FrameRateLimit(); frame generation = ActiveFrameGen()); VSync =
// the present mode (BB_PRESENT_MODE Immediate is off); the display refresh falls back to BbDisplayRefreshHz(); the
// present count is kept here (NotePresent is called for every presented image, vk_presenter.cpp).
#include "lbp3_frame_rate.h"
#include "bbport_settings.h"
#include "lbp3_menu_options.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

#include "common/types.h"

u32 BbDisplayRefreshHz(); // bbgpu.cpp: primary display refresh rate, 60 when unknown

namespace Lbp3FrameRate {

namespace {

std::atomic<double> g_display_hz{0.0};
std::atomic<double> g_target{0.0}, g_controller{0.0};
std::atomic<bool> g_reported{false};
std::atomic<unsigned long long> g_presents{0};

double TestRefresh() {
    static const double hz = [] {
        const char* e = std::getenv("LBP3_TEST_REFRESH");
        const double v = e && *e ? std::atof(e) : 0.0;
        if (v > 0.0) {
            std::printf("FR: LBP3_TEST_REFRESH: the display counts as %.3f Hz (test)\n", v);
        }
        return v >= 24.0 && v <= 1000.0 ? v : 0.0;
    }();
    return hz;
}

bool Vsync() {
    static const bool on = [] {
        const char* mode = std::getenv("BB_PRESENT_MODE");
        return !(mode && std::strcmp(mode, "Immediate") == 0);
    }();
    return on;
}

double NowMs() {
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

// Pacing statistics (LBP3_FR_STATS=1, on with LBP3_FRAME_STATS=1 / BB_FRAME_STATS=1): present times of the last 5 s.
constexpr int RingSize = 1 << 14;
double g_ring[RingSize];
std::atomic<unsigned> g_ring_n{0};

void PrintStats(double now) {
    static double last = 0.0;
    static unsigned from = 0;
    if (last == 0.0) {
        last = now;
        from = g_ring_n.load(std::memory_order_relaxed);
        return;
    }
    if (now - last < 5000.0) {
        return;
    }
    const unsigned to = g_ring_n.load(std::memory_order_relaxed);
    const unsigned n = std::min<unsigned>(to - from, RingSize - 1);
    static std::vector<double> d;
    d.clear();
    for (unsigned i = to - n + 1; i != to; ++i) {
        d.push_back(g_ring[i % RingSize] - g_ring[(i - 1) % RingSize]);
    }
    const double secs = (now - last) / 1000.0;
    if (!d.empty()) {
        std::sort(d.begin(), d.end());
        const auto pct = [&](double p) { return d[std::min<size_t>(d.size() - 1, size_t(p * double(d.size())))]; };
        const Status s = Get();
        std::printf("FR: %.1f presents/s, interval median %.2f ms p99 %.2f ms max %.2f ms; limit %d target %.1f controller %.1f "
                    "display %.2f Hz vsync %d (%s)\n",
                    double(to - from) / secs, pct(0.5), pct(0.99), d.back(), s.limit, s.target_fps, s.controller_fps,
                    s.display_hz, int(s.vsync), s.state_text);
        std::fflush(stdout);
    }
    last = now;
    from = to;
}

} // namespace

double DisplayRefreshHz() {
    if (const double test = TestRefresh(); test > 0.0) {
        return test;
    }
    const double hz = g_display_hz.load(std::memory_order_relaxed);
    if (hz >= 24.0) {
        return hz;
    }
    const double primary = double(BbDisplayRefreshHz());
    return primary >= 24.0 ? primary : 60.0;
}

void PublishDisplayRefresh(double hz) {
    const double was = g_display_hz.exchange(hz, std::memory_order_relaxed);
    if (std::abs(was - hz) > 0.01) {
        std::printf("FR: the window's display runs at %.3f Hz%s\n", hz, TestRefresh() > 0.0 ? " (LBP3_TEST_REFRESH overrides it)" : "");
    }
}

double EffectiveTarget(int limit, double display_hz, bool vsync) {
    limit = BbSettings::NormalizeFrameRateLimit(limit);
    if (limit == BbSettings::FrameRateOriginal) {
        return 30.0;
    }
    if (limit == BbSettings::FrameRateMatchDisplay) {
        return display_hz;
    }
    if (limit == BbSettings::FrameRateUnlimited) {
        return vsync ? display_hz : 0.0;
    }
    return vsync ? std::min(double(limit), display_hz) : double(limit);
}

std::vector<int> MenuRates(double display_hz, bool vsync) {
    return Lbp3Options::FrameRateCommonRates(display_hz, vsync); // lbp3: PT3-GFX: shared with the launcher
}

Status Get() {
    const auto& v = BbSettings::Get();
    Status s;
    s.limit = v.frame_rate_limit;
    s.display_hz = DisplayRefreshHz();
    s.vsync = Vsync();
    s.live = v.frame_rate_live;
    s.target_fps = EffectiveTarget(BbSettings::FrameRateLimit(), s.display_hz, s.vsync);
    s.controller_fps = g_reported ? g_controller.load(std::memory_order_relaxed) : 0.0;
    { // presents per second over 1 s windows (as the FPS overlay)
        static std::mutex mutex;
        static unsigned long long base = 0;
        static double t0 = 0.0, fps = 0.0;
        std::scoped_lock lock{mutex};
        const double now = NowMs();
        if (t0 == 0.0 || now - t0 >= 1000.0) {
            const unsigned long long c = g_presents.load(std::memory_order_relaxed);
            if (t0 != 0.0 && c >= base) {
                fps = double(c - base) * 1000.0 / (now - t0);
            }
            base = c;
            t0 = now;
        }
        s.measured_fps = fps;
    }
    const int status = v.lbp3_60fps_status; // Lbp3FpsStatus, set by the runtime
    const bool on = v.frame_rate_limit != BbSettings::FrameRateOriginal;
    const bool started_on = v.startup_frame_rate_limit != BbSettings::FrameRateOriginal &&
                            status != BbSettings::Lbp3FpsNotInstalled;
    // merge M-R11: a session started above 30 whose runtime has not reported yet (the game's first passes, the
    // loading screens before them) waits; "Applies after a restart" there read as if the choice was lost.
    const bool before_first_pass = v.startup_frame_rate_limit != BbSettings::FrameRateOriginal &&
                                   status == BbSettings::Lbp3FpsNotInstalled && !g_reported.load();
    using enum State;
    if (!on) {
        s.state = started_on ? OriginalNow : Original;
    } else if (before_first_pass) {
        s.state = Waiting;
    } else if (!started_on) {
        s.state = RestartNeeded;
    } else if (BbSettings::NeverBoth() && v.ActiveFrameGen() != BbSettings::FrameGenOff) {
        s.state = FrameGeneration;
    } else if (status == BbSettings::Lbp3FpsWaiting) {
        s.state = Waiting;
    } else if (status == BbSettings::Lbp3FpsFallback) {
        s.state = Fallback;
    } else if (s.vsync && s.limit > 0 && double(s.limit) > s.display_hz + 0.5) {
        s.state = LimitedByDisplay;
    } else if (s.controller_fps > 0.0 && (s.target_fps == 0.0 || s.controller_fps < s.target_fps - 3.0)) {
        s.state = LimitedByPc;
    } else {
        s.state = Active;
    }
    static const char* const texts[] = {
        "Original 30 fps",
        "30 fps now. Restart to get the original 30 fps mode",
        "Applies after a restart",
        "Active",
        "Held back by this PC in this scene",
        "Capped by your monitor's refresh rate (VSync is on)",
        "30 fps in menus and loading screens",
        "30 fps for a moment: this scene is too heavy",
        "Off: frame generation is on",
    };
    s.state_text = texts[int(s.state)];
    return s;
}

void NotePresent() {
    g_presents.fetch_add(1, std::memory_order_relaxed);
    static const bool on = [] {
        const char* a = std::getenv("LBP3_FR_STATS");
        const char* b = std::getenv("BB_FRAME_STATS");
        const bool extra = BbSettings::Get().startup_frame_rate_limit != BbSettings::FrameRateOriginal;
        return (a && *a == '1') || (b && *b == '1' && extra);
    }();
    if (!on) {
        return;
    }
    const double now = NowMs();
    const unsigned i = g_ring_n.load(std::memory_order_relaxed);
    g_ring[i % RingSize] = now;
    g_ring_n.store(i + 1, std::memory_order_release);
    PrintStats(now);
}

} // namespace Lbp3FrameRate

extern "C" double lbp3gpu_display_refresh_hz(void) {
    return Lbp3FrameRate::DisplayRefreshHz();
}

extern "C" int lbp3gpu_frame_rate_limit(void) {
    return BbSettings::FrameRateLimit();
}

extern "C" int lbp3gpu_vsync(void) {
    return Lbp3FrameRate::Vsync() ? 1 : 0;
}

extern "C" void lbp3gpu_frame_rate_report(double target_fps, double controller_fps, int live) {
    Lbp3FrameRate::g_target.store(target_fps, std::memory_order_relaxed);
    Lbp3FrameRate::g_controller.store(controller_fps, std::memory_order_relaxed);
    Lbp3FrameRate::g_reported.store(true, std::memory_order_relaxed);
    BbSettings::Get().frame_rate_live = live != 0;
}

// lbppc (merge M-R6): slow-PC rule, a proposal behind LBPPC_60FPS_SLOW_PC=1 (off by default; docs/merge/RESULTS.md).
// On a PC that cannot draw 30 frames a second, the extra frames slow the game itself (M-R5, Radeon iGPU: 5-12 synced
// steps a second against ~14 at 30). Judged on the runtime's 5 s windows with the game stepping: three in a row
// under 25 steps a second -> the limit in effect is 30 for the rest of the session (BbSettings::FrameRateLimit; the
// runtime goes back to single presents within a pass).
// lbppc (merge M-R7): the start-up half (LBPPC_60FPS_SLOW_START=1, off by default; E8 is Ethan's). Every judged 5 s
// window of a session that started above 30 is written to frame_rate_history.txt next to lbppc.ini (the session's
// average steps a second, the window count, BB_GPU_ID); scripts/frame_rate_env.py reads it at the next start and
// starts at 30 when that session stepped under 25 a second over at least 30 s. Choosing a frame rate in the menu
// during such a session removes the file (the player's choice wins at the next start).
namespace {
std::string HistoryPath() {
    const char* config = std::getenv("BB_CONFIG");
    const std::string base = config && *config ? config : "lbppc.ini";
    const size_t slash = base.find_last_of("/\\");
    return slash == std::string::npos ? std::string("frame_rate_history.txt")
                                      : base.substr(0, slash) + "/frame_rate_history.txt";
}
bool SlowStartOn() {
    static const bool on = [] {
        const char* env = std::getenv("LBPPC_60FPS_SLOW_START");
        return env && env[0] == '1';
    }();
    return on;
}
void RecordWindow(double steps_per_s) {
    static double sum = 0.0;
    static int windows = 0;
    sum += steps_per_s;
    ++windows;
    const std::string path = HistoryPath();
    const std::string temp = path + ".tmp";
    if (FILE* file = std::fopen(temp.c_str(), "w")) {
        const char* gpu = std::getenv("BB_GPU_ID");
        std::fprintf(file,
                     "# LBPPC: the last 60 fps session on this PC (game steps a second over its 5 s windows); read at\n"
                     "# start by scripts/frame_rate_env.py when LBPPC_60FPS_SLOW_START=1. Safe to delete.\n"
                     "gpu_id=%s\nwindows=%d\nsteps_per_s=%.2f\nlimit=%d\n",
                     gpu ? gpu : "", windows, sum / windows, BbSettings::Get().startup_frame_rate_limit);
        std::fclose(file);
        std::remove(path.c_str());
        std::rename(temp.c_str(), path.c_str());
    }
}
} // namespace

namespace BbSettings {
void ForgetSlowStart() { // the menu's frame rate row, in a session the start-up rule started at 30
    if (Get().slow_start_30.exchange(false)) {
        std::remove(HistoryPath().c_str());
        std::printf("Frame rate: start-up rule cleared (frame_rate_history.txt removed): the next start uses the "
                    "menu's choice\n");
    }
}
} // namespace BbSettings

extern "C" void lbp3gpu_60fps_window(double steps_per_s, double extra_per_s) {
    static const bool on = [] {
        const char* env = std::getenv("LBPPC_60FPS_SLOW_PC");
        return env && env[0] == '1';
    }();
    static int low = 0;
    auto& v = BbSettings::Get();
    if (SlowStartOn() && v.startup_frame_rate_limit != BbSettings::FrameRateOriginal &&
        BbSettings::FrameRateLimit() != BbSettings::FrameRateOriginal && steps_per_s > 1.0) {
        RecordWindow(steps_per_s);
    }
    if (!on || v.slow_pc_30) {
        return;
    }
    // m6-slow (Radeon iGPU): their adaptive fallback already holds most passes at one present (0-1.2 extras/s), yet
    // the game runs 9-12 steps/s in the level against ~14 in a 30 fps session: judged on the steps alone.
    (void)extra_per_s;
    const bool judged = BbSettings::FrameRateLimit() != BbSettings::FrameRateOriginal && steps_per_s > 1.0;
    low = judged && steps_per_s < 25.0 ? low + 1 : judged ? 0 : low;
    std::printf("Frame rate: slow-PC check %.1f steps/s, %.1f extra frames/s%s (%d of 3)\n", steps_per_s, extra_per_s,
                judged ? "" : ", not judged", low);
    if (low >= 3) {
        v.slow_pc_30 = true;
        std::printf("Frame rate: this PC keeps %.1f game steps a second with extra frames (under 25 for 15 s): 30 for "
                    "the rest of this session (LBPPC_60FPS_SLOW_PC)\n", steps_per_s);
    }
    std::fflush(stdout);
}
