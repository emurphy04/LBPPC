// SPDX-License-Identifier: GPL-2.0-or-later
// lbp3: controller input log next to a video recording (see lbp3_record_input.h).
#include "lbp3_record_input.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <mutex>
#include <string>
#include <type_traits>
#include <vector>

#include <SDL3/SDL.h>
#include "../../src/record_pad.h"
#include "bbport_bug_report.h" // lbppc (merge M-R8)
#include "lbp3_overlay.h"
#include "lbp3_record.h"

namespace Lbp3RecordInput {

namespace {

constexpr int Players = 4;

// PS4 OrbisPadData button bits, in the order the CSV lists them.
constexpr struct {
    uint32_t bit;
    const char* name;
} ButtonNames[] = {
    {0x4000, "cross"},  {0x2000, "circle"}, {0x8000, "square"},  {0x1000, "triangle"}, {0x400, "l1"},
    {0x800, "r1"},      {0x100, "l2"},      {0x200, "r2"},       {0x2, "l3"},          {0x4, "r3"},
    {0x8, "options"},   {0x100000, "touchpad"}, {0x10, "up"},     {0x40, "down"},       {0x80, "left"},
    {0x20, "right"},
};

using Position = std::remove_reference_t<decltype(Lbp3GameState::p[0])>;

struct Poll {
    double t;
    Lbp3PadRecord r;
};
struct Player {
    bool active = false;
    Lbp3PadRecord r{};
};
struct FrameRow {
    int64_t index = 0, pts = 0;
    double t = 0.0;
    int marker = 0;  // first marker number pressed for this frame, 0 none
    int menu = 0;    // F1 menu or a system dialog (text entry, save list) open
    int state = 0;   // a game-state snapshot belongs to this present
    int paused = 0, popit = -1, loading = 0, in_level = 0;
    Player p[Players];
    Position pos[Players]{};
};
struct Snapshot {
    int id = 0;
    Lbp3GameState s{};
};
struct Pending {
    int number, player;
};

std::mutex mutex;
std::atomic<bool> open{false};
std::atomic<double> clock_t0{-1.0};
std::atomic<int> flip_state{0};
Meta meta;
std::string base;
Lbp3PadRecord latest[Players];
double latest_t[Players];
bool seen[Players];
std::vector<Poll> polls;      // since the last Flush
std::vector<FrameRow> rows;   // the whole recording (written at End: the player columns are known then)
std::vector<Marker> markers;
std::vector<Pending> pending; // marker presses waiting for the next frame
int marker_count = 0;
std::string devices[Players];
Snapshot ring[64];
int next_id = 1;
uint32_t last_sim = 0;
int stalled = 0, paused_now = 0;
FILE* polls_csv = nullptr;
std::string start_utc;

std::string Names(uint32_t buttons) {
    std::string out;
    for (const auto& b : ButtonNames) {
        if (buttons & b.bit) {
            out += out.empty() ? b.name : std::string("+") + b.name;
        }
    }
    return out;
}

float Norm(uint8_t v) { // 0..255 stick centred at 128 -> -1..1
    return std::clamp((float(v) - 128.0f) / 127.0f, -1.0f, 1.0f);
}

std::string Json(const std::string& text) {
    std::string out = "\"";
    for (char c : text) {
        if (c == '"' || c == '\\') {
            out += '\\';
        }
        out += (unsigned char)c < 0x20 ? ' ' : c;
    }
    return out + "\"";
}

std::string Timecode(int64_t pts, int fps) {
    char text[32];
    const int64_t s = pts / fps;
    std::snprintf(text, sizeof(text), "%02lld:%02lld:%02lld:%02lld", (long long)(s / 3600), (long long)(s / 60 % 60),
                  (long long)(s % 60), (long long)(pts % fps));
    return text;
}

std::string Num(float v, const char* format = "%.2f") {
    if (!std::isfinite(v)) {
        return "";
    }
    char text[32];
    std::snprintf(text, sizeof(text), format, v);
    return text;
}

const Lbp3GameState* FindState(int id) {
    if (id <= 0) {
        return nullptr;
    }
    const Snapshot& s = ring[id % 64];
    return s.id == id ? &s.s : nullptr;
}

} // namespace

void SetClock(double t0) {
    clock_t0 = t0;
}

bool Wanted() {
    return open.load(std::memory_order_relaxed);
}

void SetFlipState(int id) {
    flip_state = id;
}

void Begin(const std::string& base_path, const Meta& m) {
    std::scoped_lock lock{mutex};
    meta = m;
    base = base_path;
    polls.clear();
    rows.clear();
    markers.clear();
    pending.clear();
    marker_count = 0;
    stalled = paused_now = 0;
    last_sim = 0;
    for (auto& d : devices) {
        d.clear();
    }
    std::fill(std::begin(seen), std::end(seen), false);
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    gmtime_s(&tm, &now);
#else
    gmtime_r(&now, &tm);
#endif
    char text[32];
    std::strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%SZ", &tm);
    start_utc = text;
    polls_csv = std::fopen((base + ".polls.csv").c_str(), "w");
    if (!polls_csv) {
        std::printf("Recording: cannot write the input log %s.polls.csv\n", base.c_str());
        return;
    }
    std::fputs("time_s,player,buttons,lx,ly,rx,ry,l2,r2", polls_csv);
    if (meta.motion) {
        std::fputs(",accel_x,accel_y,accel_z,gyro_x,gyro_y,gyro_z,raw_lx,raw_ly,raw_rx,raw_ry,raw_l2,raw_r2,raw_buttons_hex",
                   polls_csv);
    }
    std::fputc('\n', polls_csv);
    open = true;
}

void SetEncoder(const std::string& name) {
    std::scoped_lock lock{mutex};
    meta.encoder = name;
}

void Abort() {
    if (!open) {
        return;
    }
    open = false;
    clock_t0 = -1.0;
    std::scoped_lock lock{mutex};
    if (polls_csv) {
        std::fclose(polls_csv);
    }
    polls_csv = nullptr;
    std::remove((base + ".polls.csv").c_str());
}

void Frame(int64_t index, int64_t pts, double seconds) {
    if (!open) {
        return;
    }
    const int id = flip_state.load();
    const bool menu = Lbp3Overlay::CapturesInput();
    std::scoped_lock lock{mutex};
    FrameRow f{};
    f.index = index;
    f.pts = pts;
    f.t = double(pts) / meta.fps;
    f.menu = menu;
    for (int p = 0; p < Players; ++p) {
        // A player the game reads (pad open) and that is logged in, read within the last second.
        if (!seen[p] || seconds - latest_t[p] > 1.0 || !latest[p].logged_in) {
            continue;
        }
        f.p[p].active = true;
        f.p[p].r = latest[p];
        if (devices[p].empty()) {
            devices[p] = latest[p].device;
        }
    }
    if (const Lbp3GameState* st = FindState(id)) {
        f.state = 1;
        for (int p = 0; p < Players; ++p) {
            f.pos[p] = st->p[p];
        }
        f.loading = st->loading;
        f.in_level = !st->frontend && !st->loading;
        f.popit = st->popit;
        // Paused: in a level and the simulation frame did not advance over two passes (real presents).
        if (st->kind != 'E') {
            stalled = f.in_level && st->sim_frame == last_sim ? stalled + 1 : 0;
            paused_now = stalled >= 2;
            last_sim = st->sim_frame;
        }
        f.paused = st->paused >= 0 ? st->paused : f.in_level && paused_now; // the player's UI state, else sim stall
    }
    for (const Pending& m : pending) {
        if (!f.marker) {
            f.marker = m.number;
        }
        markers.push_back({m.number, m.player, index, pts, f.t});
        std::printf("Recording: marker %d (player %d) at %s\n", m.number, m.player, Timecode(pts, meta.fps).c_str());
    }
    pending.clear();
    rows.push_back(f);
}

void Flush() {
    std::vector<Poll> p;
    {
        std::scoped_lock lock{mutex};
        p.swap(polls);
    }
    if (!polls_csv) {
        return;
    }
    for (const Poll& poll : p) {
        const Lbp3PadRecord& r = poll.r;
        std::fprintf(polls_csv, "%.4f,%d,%s,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f", poll.t, r.player, Names(r.buttons).c_str(),
                     Norm(r.lx), Norm(r.ly), Norm(r.rx), Norm(r.ry), r.l2 / 255.0f, r.r2 / 255.0f);
        if (meta.motion) {
            std::fprintf(polls_csv, ",%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,0x%08x", r.accel[0],
                         r.accel[1], r.accel[2], r.gyro[0], r.gyro[1], r.gyro[2], r.raw_axes[0], r.raw_axes[1],
                         r.raw_axes[2], r.raw_axes[3], r.raw_axes[4], r.raw_axes[5], r.raw_buttons);
        }
        std::fputc('\n', polls_csv);
    }
}

std::vector<Marker> Markers() {
    std::scoped_lock lock{mutex};
    return markers;
}

void End(uint64_t frames_written) {
    if (!open) {
        return;
    }
    open = false;
    clock_t0 = -1.0;
    Flush();
    std::vector<FrameRow> all;
    std::vector<Marker> marks;
    {
        std::scoped_lock lock{mutex};
        all.swap(rows);
        marks = markers;
        if (polls_csv) {
            std::fclose(polls_csv);
        }
        polls_csv = nullptr;
    }
    bool used[Players]{};
    for (const FrameRow& f : all) {
        for (int p = 0; p < Players; ++p) {
            used[p] = used[p] || f.p[p].active || (f.state && f.pos[p].valid);
        }
    }
    if (FILE* csv = std::fopen((base + ".inputs.csv").c_str(), "w")) {
        std::fputs("frame,time_s,timecode,menu,paused,popit,loading,in_level,marker", csv);
        for (int p = 0; p < Players; ++p) {
            if (!used[p]) {
                continue;
            }
            const int n = p + 1;
            std::fprintf(csv,
                         ",P%d_buttons,P%d_lx,P%d_ly,P%d_rx,P%d_ry,P%d_l2,P%d_r2,P%d_lx_255,P%d_ly_255,P%d_rx_255,"
                         "P%d_ry_255,P%d_x,P%d_y,P%d_z,P%d_layer,P%d_sx,P%d_sy,P%d_onscreen",
                         n, n, n, n, n, n, n, n, n, n, n, n, n, n, n, n, n, n);
            if (meta.motion) {
                std::fprintf(csv,
                             ",P%d_accel_x,P%d_accel_y,P%d_accel_z,P%d_gyro_x,P%d_gyro_y,P%d_gyro_z,P%d_quat_x,"
                             "P%d_quat_y,P%d_quat_z,P%d_quat_w,P%d_touch,P%d_raw_lx,P%d_raw_ly,P%d_raw_rx,P%d_raw_ry,"
                             "P%d_raw_l2,P%d_raw_r2,P%d_raw_buttons_hex",
                             n, n, n, n, n, n, n, n, n, n, n, n, n, n, n, n, n, n);
            }
        }
        std::fputc('\n', csv);
        for (const FrameRow& f : all) {
            const auto flag = [&](int v) { return f.state && v >= 0 ? std::to_string(v) : std::string(); };
            std::fprintf(csv, "%lld,%.4f,%s,%d,%s,%s,%s,%s,%s", (long long)f.index, f.t,
                         Timecode(f.pts, meta.fps).c_str(), f.menu, flag(f.paused).c_str(), flag(f.popit).c_str(),
                         flag(f.loading).c_str(), flag(f.in_level).c_str(),
                         f.marker ? std::to_string(f.marker).c_str() : "");
            for (int p = 0; p < Players; ++p) {
                if (!used[p]) {
                    continue;
                }
                const Lbp3PadRecord& r = f.p[p].r;
                if (f.p[p].active) {
                    std::fprintf(csv, ",%s,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%u,%u,%u,%u", Names(r.buttons).c_str(),
                                 Norm(r.lx), Norm(r.ly), Norm(r.rx), Norm(r.ry), r.l2 / 255.0f, r.r2 / 255.0f, r.lx,
                                 r.ly, r.rx, r.ry);
                } else {
                    std::fputs(",,,,,,,,,,,", csv);
                }
                const Position& q = f.pos[p];
                if (f.state && q.valid) {
                    const bool proj = std::isfinite(q.u) && std::isfinite(q.v);
                    std::fprintf(csv, ",%s,%s,%s,%s,%s,%s,%d", Num(q.x).c_str(), Num(q.y).c_str(), Num(q.z).c_str(),
                                 Num(q.layer).c_str(), proj ? Num(q.u * meta.width, "%.1f").c_str() : "",
                                 proj ? Num(q.v * meta.height, "%.1f").c_str() : "", q.onscreen);
                } else {
                    std::fputs(",,,,,,,", csv);
                }
                if (meta.motion) {
                    if (f.p[p].active) {
                        std::string touch;
                        for (int i = 0; i < r.touch_count && i < 2; ++i) {
                            touch += (i ? " " : "") + std::to_string(r.touch_x[i]) + ":" + std::to_string(r.touch_y[i]);
                        }
                        std::fprintf(csv,
                                     ",%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%s,%.4f,%.4f,%.4f,%.4f,%.4f,"
                                     "%.4f,0x%08x",
                                     r.accel[0], r.accel[1], r.accel[2], r.gyro[0], r.gyro[1], r.gyro[2],
                                     r.orientation[0], r.orientation[1], r.orientation[2], r.orientation[3],
                                     touch.c_str(), r.raw_axes[0], r.raw_axes[1], r.raw_axes[2], r.raw_axes[3],
                                     r.raw_axes[4], r.raw_axes[5], r.raw_buttons);
                    } else {
                        std::fputs(",,,,,,,,,,,,,,,,,,", csv);
                    }
                }
            }
            std::fputc('\n', csv);
        }
        std::fclose(csv);
    }
    if (FILE* m = std::fopen((base + ".markers.csv").c_str(), "w")) {
        std::fputs("marker,frame,time_s,timecode,player\n", m);
        for (const Marker& k : marks) {
            std::fprintf(m, "%d,%lld,%.4f,%s,%d\n", k.number, (long long)k.frame, k.time,
                         Timecode(k.pts, meta.fps).c_str(), k.player);
        }
        std::fclose(m);
    }
    if (FILE* json = std::fopen((base + ".meta.json").c_str(), "w")) {
        std::string players;
        for (int p = 0; p < Players; ++p) {
            if (!used[p]) {
                continue;
            }
            players += std::string(players.empty() ? "" : ", ") + "\"P" + std::to_string(p + 1) +
                       "\": " + Json(devices[p]);
        }
        std::fprintf(json,
                     "{\n  \"format\": \"lbp3-input-log\", \"version\": 2,\n  \"video\": %s, \"encoder\": %s, "
                     "\"codec\": %s, \"container\": %s,\n  \"width\": %d, \"height\": %d, \"fps\": %d, "
                     "\"start_utc\": %s,\n  \"frames_in_video\": %llu, \"frames_logged\": %zu, \"markers\": %zu,\n"
                     "  \"players\": {%s},\n"
                     "  \"notes\": \"inputs.csv: one row per video frame, time_s = position on the video timeline. "
                     "Sticks -1..1 (x right, y down) and 0..255 (centre 128), triggers 0..1. x/y/z: Sackboy's drawn "
                     "world position, layer: LBP3 layer depth, sx/sy: his screen spot in video pixels (empty: "
                     "unknown). paused/in_level/loading/popit: game state of the present (empty: unknown).\"\n}\n",
                     Json(meta.video).c_str(), Json(meta.encoder).c_str(), Json(meta.codec).c_str(),
                     Json(meta.container).c_str(), meta.width, meta.height, meta.fps, Json(start_utc).c_str(),
                     (unsigned long long)frames_written, all.size(), marks.size(), players.c_str());
        std::fclose(json);
    }
    std::printf("Recording: input log %s.inputs.csv (%zu frames, video %llu, %zu markers)\n", base.c_str(),
                all.size(), (unsigned long long)frames_written, marks.size());
}

} // namespace Lbp3RecordInput

extern "C" int lbp3_record_inputs_wanted(void) {
    // lbppc (merge M-R8): also while the F12 bug report keeps its last 30 s of input (bbport_bug_report.h).
    return Lbp3RecordInput::Wanted() || BbBugReport::InputsWanted() ? 1 : 0;
}

extern "C" void lbp3_record_pad(const Lbp3PadRecord* record) {
    using namespace Lbp3RecordInput;
    // lbppc (merge M-R8): their bug report's input log (Lbp3BugReport::NotePad), for LBPPC's local report.
    if (record && BbBugReport::InputsWanted()) {
        BbBugReport::NotePad(*record);
    }
    if (!Wanted() || !record || record->player < 1 || record->player > Players) {
        return;
    }
    // Before the first video frame (encoder just opened) only the latest state is kept: frame 0
    // shows what the game had then.
    const double t0 = clock_t0.load();
    const double t = t0 >= 0.0 ? Lbp3Record::Now() - t0 : 0.0;
    std::scoped_lock lock{mutex};
    const int p = record->player - 1;
    latest[p] = *record;
    latest_t[p] = t;
    seen[p] = true;
    if (t0 >= 0.0 && t >= 0.0) {
        polls.push_back({t, *record});
    }
}

extern "C" void lbp3_record_marker(int player) {
    using namespace Lbp3RecordInput;
    if (!Wanted() || clock_t0.load() < 0.0) {
        return;
    }
    std::scoped_lock lock{mutex};
    pending.push_back({++marker_count, player});
}

extern "C" int lbp3_record_game_state(const Lbp3GameState* state) {
    using namespace Lbp3RecordInput;
    if (!Wanted() || !state) {
        return 0;
    }
    std::scoped_lock lock{mutex};
    const int id = next_id;
    next_id = next_id >= 0x7fff ? 1 : next_id + 1;
    ring[id % 64] = {id, *state};
    return id;
}

extern "C" int lbp3_record_marker_button(void) {
    return Lbp3Record::Get().marker;
}

extern "C" int lbp3_record_marker_scancode(void) {
    static std::string last;
    static int code = 0;
    const std::string key = Lbp3Record::MarkerKey();
    if (key != last) {
        last = key;
        code = key.empty() ? 0 : int(SDL_GetScancodeFromName(key.c_str()));
    }
    return code;
}

extern "C" int lbp3_record_marker_swallow(void) {
    return Lbp3Record::Get().marker_pass ? 0 : 1;
}
