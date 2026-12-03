// SPDX-License-Identifier: GPL-2.0-or-later
// lbp3 (lbp3 F75 DRAWDIFF): see lbp3_drawdiff.h.

#include "lbp3_drawdiff.h"
#include "lbp3_runtime.h" // lbppc (merge M-R8): the capture folder

#include "miniz.h"

#include <algorithm>
#include <atomic>
#include <ctime>
#include <filesystem>
#include <thread>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Lbp3DrawDiff {

namespace {

struct ClassInfo {
    uint64_t vs, ps, rt0, rt1, depth;
    uint32_t blend0, mrt_mask;
    bool compute, indirect;
    uint64_t prims_total = 0, draws_total = 0;
    uint32_t merged = 0; ///< class without its render targets (ping-pong pairs fold together)
};

struct Cnt {
    uint32_t draws = 0;
    uint64_t prims = 0;
    uint64_t tex = 0;
    uint64_t rts = 0; ///< render targets of the merged class's draws (ping-pong detection)
};

struct Frame {
    char kind;
    double t_ms;
    std::unordered_map<uint32_t, Cnt> classes;
};

std::mutex mutex;
std::unordered_map<uint64_t, uint32_t> class_index;
std::vector<ClassInfo> classes;
std::unordered_map<uint64_t, uint32_t> merged_index;
std::vector<uint32_t> merged_first; ///< first class of each merged class (for its description)
Frame current{};
std::vector<Frame> window;
double window_start_ms = 0.0;
double window_seconds = 5.0;
uint64_t presents_total = 0;
FILE* raw = nullptr;

// Capture tool state (0 idle, 1 armed, 2 recording).
std::atomic<int> capture_state{0};
int capture_count = 16, capture_index = -1, capture_last_present = -1;
unsigned capture_draws = 0, capture_dispatches = 0;
double capture_t0 = 0.0;
std::string capture_dir, capture_text, capture_status;
std::mutex status_mutex;
bool env_on = false;

std::unordered_set<uint64_t> skip_set;
std::string skip_file;
double skip_checked_ms = 0.0;

double NowMs() {
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

void ParseSkip(const char* text) {
    skip_set.clear();
    const char* p = text;
    while (p && *p) {
        char* end = nullptr;
        const unsigned long long v = std::strtoull(p, &end, 16);
        if (end == p) {
            ++p;
            continue;
        }
        if (v) skip_set.insert(v);
        p = end;
    }
}

void PollSkipFile(double now) {
    if (skip_file.empty() || now - skip_checked_ms < 1000.0) return;
    skip_checked_ms = now;
    FILE* f = std::fopen(skip_file.c_str(), "rb");
    std::string text;
    if (f) {
        char buf[4096];
        const size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
        buf[n] = 0;
        text = buf;
        std::fclose(f);
    }
    static std::string last = "\x01";
    if (text != last) {
        last = text;
        ParseSkip(text.c_str());
        std::printf("DRAWDIFF: skip list now %zu entries (%s)\n", skip_set.size(), skip_file.c_str());
    }
}

uint64_t Mix(uint64_t h, uint64_t v) {
    h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    return h * 0xFF51AFD7ED558CCDull;
}

uint32_t ClassOf(ClassInfo info) {
    uint64_t key = Mix(Mix(Mix(Mix(Mix(info.vs, info.ps), info.rt0), info.rt1), info.depth),
                       uint64_t(info.blend0) << 32 | info.mrt_mask << 2 | info.compute << 1 | info.indirect);
    auto [it, inserted] = class_index.try_emplace(key, uint32_t(classes.size()));
    if (inserted) {
        const uint64_t mkey = Mix(Mix(info.vs, info.ps), uint64_t(info.blend0) << 32 | info.mrt_mask << 2 |
                                                             info.compute << 1 | info.indirect);
        auto [mit, minserted] = merged_index.try_emplace(mkey, uint32_t(merged_first.size()));
        if (minserted) merged_first.push_back(uint32_t(classes.size()));
        info.merged = mit->second;
        classes.push_back(info);
    }
    return it->second;
}

bool Skipped(uint32_t id, uint64_t shader) {
    if (skip_set.empty()) return false;
    return skip_set.count(shader & 0xffffffffull) || skip_set.count(shader) || skip_set.count(0xc0000000ull | classes[id].merged);
}

std::string Describe(uint32_t mid) {
    const uint32_t id = merged_first[mid];
    const ClassInfo& c = classes[id];
    char buf[256];
    if (c.compute) {
        std::snprintf(buf, sizeof(buf), "m%u cs=%08llx%s groups~%llu", mid, (unsigned long long)(c.vs & 0xffffffffull),
                      c.indirect ? " indirect" : "",
                      (unsigned long long)(c.draws_total ? c.prims_total / c.draws_total : 0));
    } else {
        std::snprintf(buf, sizeof(buf), "m%u vs=%08llx ps=%08llx rt=%llx%s%llx db=%llx bl=%08x mrt=%x%s n~%llu", mid,
                      (unsigned long long)(c.vs & 0xffffffffull), (unsigned long long)(c.ps & 0xffffffffull),
                      (unsigned long long)c.rt0, c.rt1 ? "+" : "", (unsigned long long)c.rt1,
                      (unsigned long long)c.depth, c.blend0, c.mrt_mask, c.indirect ? " indirect" : "",
                      (unsigned long long)(c.draws_total ? c.prims_total / c.draws_total : 0));
    }
    return buf;
}

// Kind/draw-count sequence of the first frames, e.g. "E0R2E0R2".
std::string Sequence(uint32_t id, size_t max_frames = 24) {
    std::string s;
    for (size_t i = 0; i < window.size() && i < max_frames; ++i) {
        const auto& f = window[i];
        auto it = f.classes.find(id);
        const unsigned d = it == f.classes.end() ? 0 : it->second.draws;
        char buf[16];
        std::snprintf(buf, sizeof(buf), "%c%u", f.kind ? f.kind : '.', d);
        s += buf;
    }
    return s;
}

struct Row {
    double score;
    std::string text;
};

void PrintRows(const char* tag, std::vector<Row>& rows, size_t limit) {
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.score > b.score; });
    for (size_t i = 0; i < rows.size() && i < limit; ++i) {
        std::printf("DRAWDIFF %s: %s\n", tag, rows[i].text.c_str());
        if (raw) std::fprintf(raw, "%s %s\n", tag, rows[i].text.c_str());
    }
}

void Analyze(double now) {
    const size_t n = window.size();
    if (n < 6) return;
    // Fold classes that differ only in render targets (ping-pong pairs); rts records which targets.
    for (auto& f : window) {
        std::unordered_map<uint32_t, Cnt> merged;
        for (const auto& [id, c] : f.classes) {
            const ClassInfo& info = classes[id];
            Cnt& m = merged[info.merged];
            m.draws += c.draws;
            m.prims += c.prims;
            m.tex ^= c.tex;
            m.rts ^= Mix(Mix(info.rt0, info.rt1), info.depth);
        }
        f.classes = std::move(merged);
    }
    unsigned kinds[256] = {};
    uint64_t draws = 0;
    std::unordered_set<uint32_t> seen;
    for (const auto& f : window) {
        ++kinds[uint8_t(f.kind)];
        for (const auto& [id, c] : f.classes) {
            seen.insert(id);
            draws += c.draws;
        }
    }
    static const double t0 = window_start_ms;
    std::printf("DRAWDIFF: window at %.0f s (since first present), %.1f s, %zu presents (E %u R %u S %u O %u M %u none %u), %zu classes, %.0f draws/present\n",
                (now - t0) / 1000.0, (now - window_start_ms) / 1000.0, n, kinds['E'], kinds['R'], kinds['S'], kinds['O'], kinds['M'], kinds[0],
                seen.size(), double(draws) / n);
    if (raw) std::fprintf(raw, "WINDOW t=%.0f presents=%zu E=%u R=%u none=%u classes=%zu\n", now, n, kinds['E'], kinds['R'], kinds[0], seen.size());

    auto get = [&](size_t i, uint32_t id) -> Cnt {
        auto it = window[i].classes.find(id);
        return it == window[i].classes.end() ? Cnt{} : it->second;
    };

    // 1. Real vs extra within a pass: pairs (E at i, R at i+1).
    std::vector<Row> re_rows, alt_rows, tex_rows, pp_rows;
    std::vector<size_t> pairs;
    for (size_t i = 0; i + 1 < n; ++i)
        if (window[i].kind == 'E' && window[i + 1].kind == 'R') pairs.push_back(i);
    for (uint32_t id : seen) {
        if (pairs.size() >= 8) {
            unsigned only_r = 0, only_e = 0, cnt_diff = 0, tex_diff = 0, both = 0, any = 0;
            double sum_e = 0, sum_r = 0;
            for (size_t i : pairs) {
                const Cnt e = get(i, id), r = get(i + 1, id);
                sum_e += e.draws;
                sum_r += r.draws;
                if (!e.draws && !r.draws) continue;
                ++any;
                if (!e.draws) ++only_r;
                else if (!r.draws) ++only_e;
                else {
                    ++both;
                    if (e.draws != r.draws || e.prims != r.prims) ++cnt_diff;
                    if (e.tex != r.tex) ++tex_diff;
                }
            }
            const double np = double(pairs.size());
            if (any >= 4) {
                const double pres = double(only_r + only_e) / any;
                const double cnt = both ? double(cnt_diff) / any : 0.0;
                if (pres >= 0.5 || cnt >= 0.5) {
                    char buf[512];
                    std::snprintf(buf, sizeof(buf),
                                  "%s | pairs %u/%u: only-real %u only-extra %u count-diff %u tex-diff %u | draws/frame E %.2f R %.2f | %s",
                                  Describe(id).c_str(), any, unsigned(np), only_r, only_e, cnt_diff, tex_diff,
                                  sum_e / np, sum_r / np, Sequence(id).c_str());
                    re_rows.push_back({(pres * 2 + cnt) * std::log2(2.0 + any), buf});
                }
                if (both >= 4 && double(tex_diff) / both >= 0.6) {
                    char buf[512];
                    std::snprintf(buf, sizeof(buf), "in-pass E/R texture set differs %u/%u | %s", tex_diff, both, Describe(id).c_str());
                    tex_rows.push_back({double(tex_diff) / both * std::log2(2.0 + both), buf});
                }
            }
        }
        // 2. Alternation over consecutive presents (any kind; with 60 fps off this is the game's own 30 Hz).
        unsigned triples = 0, zig_pres = 0, zig_cnt = 0, zig_tex = 0, zig_rt = 0, present_frames = 0;
        for (size_t i = 0; i < n; ++i)
            if (get(i, id).draws) ++present_frames;
        if (present_frames < 3) continue;
        for (size_t i = 1; i + 1 < n; ++i) {
            const Cnt a = get(i - 1, id), b = get(i, id), c = get(i + 1, id);
            if (!a.draws && !b.draws && !c.draws) continue;
            ++triples;
            const bool pa = a.draws, pb = b.draws, pc = c.draws;
            if (pa != pb && pc == pa) ++zig_pres;
            const double d1 = double(b.draws) - a.draws, d2 = double(c.draws) - b.draws;
            if (d1 * d2 < 0) ++zig_cnt;
            if (pa && pb && pc && b.tex != a.tex && c.tex == a.tex) ++zig_tex;
            if (pa && pb && pc && b.rts != a.rts && c.rts == a.rts) ++zig_rt;
        }
        if (triples < 8) continue;
        const double zp = double(zig_pres) / triples, zc = double(zig_cnt) / triples, zt = double(zig_tex) / triples;
        if (zp >= 0.6 || zc >= 0.6) {
            char buf[512];
            std::snprintf(buf, sizeof(buf), "%s | triples %u: presence zigzag %.2f count zigzag %.2f in %u/%zu presents | %s",
                          Describe(id).c_str(), triples, zp, zc, present_frames, n, Sequence(id).c_str());
            alt_rows.push_back({std::max(zp, zc) * std::log2(2.0 + triples), buf});
        }
        if (double(zig_rt) / triples >= 0.6) {
            char buf[512];
            std::snprintf(buf, sizeof(buf), "render-target ping-pong %.2f over %u triples | %s", double(zig_rt) / triples, triples,
                          Describe(id).c_str());
            pp_rows.push_back({double(zig_rt) / triples * std::log2(2.0 + triples), buf});
        }
        if (zt >= 0.6) {
            char buf[512];
            std::snprintf(buf, sizeof(buf), "texture set zigzag %.2f over %u triples | %s", zt, triples, Describe(id).c_str());
            tex_rows.push_back({zt * std::log2(2.0 + triples), buf});
        }
    }
    PrintRows("RE", re_rows, 20);
    PrintRows("ALT", alt_rows, 15);
    PrintRows("TEX", tex_rows, 10);
    PrintRows("PP", pp_rows, 6);
    std::fflush(stdout);
    if (raw) std::fflush(raw);
}

bool Init() {
    const char* env = std::getenv("LBP3_DRAWDIFF");
    const bool on = env && env[0] && env[0] != '0';
    if (const char* s = std::getenv("LBP3_DRAWDIFF_CAPTURE_COUNT")) capture_count = std::clamp(std::atoi(s), 2, 120);
    if (!on) return false;
    if (const char* s = std::getenv("LBP3_DRAWDIFF_SECONDS")) window_seconds = std::max(1.0, std::atof(s));
    if (const char* s = std::getenv("LBP3_DRAWDIFF_SKIP")) ParseSkip(s);
    if (const char* s = std::getenv("LBP3_DRAWDIFF_SKIPFILE")) skip_file = s;
    if (const char* s = std::getenv("LBP3_DRAWDIFF_OUT")) raw = std::fopen(s, "wb");
    std::printf("DRAWDIFF (F75): on, %.0f s windows, %zu skipped shaders/classes%s%s\n", window_seconds, skip_set.size(),
                skip_file.empty() ? "" : ", skip file ", skip_file.c_str());
    return true;
}

} // namespace

bool Enabled() {
    static const bool on = (env_on = Init());
    return on || capture_state.load(std::memory_order_relaxed) != 0;
}

void RequestCapture() {
    Enabled();
    int expected = 0;
    if (capture_state.compare_exchange_strong(expected, 1)) {
        std::printf("DRAWDIFF capture: armed (%d presents)\n", capture_count);
        std::fflush(stdout);
        std::scoped_lock lock{status_mutex};
        capture_status = "capturing...";
    }
}

bool CaptureActive() {
    return capture_state.load(std::memory_order_relaxed) == 2;
}

int LastPresentCaptureIndex() {
    return capture_last_present;
}

std::string CaptureDir() {
    std::scoped_lock lock{mutex};
    return capture_dir;
}

std::string CaptureStatus() {
    std::scoped_lock lock{status_mutex};
    return capture_status;
}

namespace {

std::string NewCaptureDir() {
    // lbppc (merge M-R8): <user>/captures, the runtime's user folder (as lbp3_record.cpp's videos); theirs was
    // <LBP3_DATA_DIR>/user/captures.
    const char* user = Lbp3Runtime::UserDir();
    const char* data = std::getenv("LBP3_DATA_DIR");
    const std::filesystem::path user_dir = user && *user   ? std::filesystem::path(user)
                                           : data && *data ? std::filesystem::path(data) / "user"
                                                           : std::filesystem::current_path() / "user";
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char name[64];
    std::strftime(name, sizeof(name), "drawdiff_%Y%m%d-%H%M%S", &tm);
    const auto dir = user_dir / "captures" / name;
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return std::filesystem::absolute(dir, ec).string();
}

void WriteCapture(std::string dir, std::string text, int presents) {
    std::thread([dir = std::move(dir), text = std::move(text), presents] {
        mz_ulong len = mz_compressBound(mz_ulong(text.size()));
        std::vector<unsigned char> z(len);
        size_t bytes = 0;
        if (mz_compress2(z.data(), &len, (const unsigned char*)text.data(), mz_ulong(text.size()), 9) == MZ_OK) {
            if (FILE* f = std::fopen((dir + "/draws.txt.z").c_str(), "wb")) {
                std::fwrite(z.data(), 1, len, f);
                std::fclose(f);
                bytes = len;
            }
        }
        // The pictures are written by the presenter once the GPU finished them.
        std::this_thread::sleep_for(std::chrono::seconds(2));
        std::printf("DRAWDIFF capture saved: %s (%d presents, draw list %zu KB)\n", dir.c_str(), presents, bytes / 1024);
        std::fflush(stdout);
        std::scoped_lock lock{status_mutex};
        capture_status = "saved: " + dir;
    }).detach();
}

} // namespace

static thread_local std::string note_extra;
void NoteExtra(const std::string& text) { note_extra += text; }
static thread_local uint64_t note_vh, note_vb0; static thread_local uint32_t note_nv;
void NoteVerts(uint64_t vh, uint64_t vb0, uint32_t nverts) { note_vh = vh; note_vb0 = vb0; note_nv = nverts; }
bool NoteDraw(uint64_t vs, uint64_t ps, uint64_t rt0, uint64_t rt1, uint64_t depth, uint32_t blend0,
              uint32_t mrt_mask, uint32_t count, uint32_t instances, uint64_t tex, bool indirect, uint64_t cb) {
    std::scoped_lock lock{mutex};
    if (capture_state.load(std::memory_order_relaxed) == 2) {
        char line[256];
        std::snprintf(line, sizeof(line), "D %llx %llx %llx %llx %llx %x %x %u %u %llx %llx %d %llx %llx %u\n", (unsigned long long)vs,
                      (unsigned long long)ps, (unsigned long long)rt0, (unsigned long long)rt1, (unsigned long long)depth,
                      blend0, mrt_mask, count, instances, (unsigned long long)tex, (unsigned long long)cb, indirect ? 1 : 0, (unsigned long long)note_vh, (unsigned long long)note_vb0, note_nv);
        note_vh = note_vb0 = 0; note_nv = 0;
        if (!note_extra.empty()) { std::string l2(line); l2.pop_back(); capture_text += l2 + note_extra + "\n"; note_extra.clear(); }
        else capture_text += line;
        ++capture_draws;
    }
    if (!env_on && skip_set.empty()) return false;
    ClassInfo info{vs, ps, rt0, rt1, depth, blend0, mrt_mask, false, indirect};
    const uint32_t id = ClassOf(info);
    const uint64_t prims = uint64_t(count) * std::max(1u, instances);
    classes[id].prims_total += prims;
    classes[id].draws_total += 1;
    Cnt& c = current.classes[id];
    c.draws += 1;
    c.prims += prims;
    c.tex = Mix(c.tex, tex);
    return Skipped(id, ps);
}

bool NoteDispatch(uint64_t cs, uint32_t x, uint32_t y, uint32_t z, uint64_t tex, bool indirect, uint64_t cb) {
    std::scoped_lock lock{mutex};
    if (capture_state.load(std::memory_order_relaxed) == 2) {
        char line[200];
        std::snprintf(line, sizeof(line), "C %llx %u %u %u %llx %llx %d\n", (unsigned long long)cs, x, y, z,
                      (unsigned long long)tex, (unsigned long long)cb, indirect ? 1 : 0);
        if (!note_extra.empty()) { std::string l2(line); l2.pop_back(); capture_text += l2 + note_extra + "\n"; note_extra.clear(); }
        else capture_text += line;
        ++capture_dispatches;
    }
    if (!env_on && skip_set.empty()) return false;
    ClassInfo info{cs, 0, 0, 0, 0, 0, 0, true, indirect};
    const uint32_t id = ClassOf(info);
    const uint64_t groups = uint64_t(x) * std::max(1u, y) * std::max(1u, z);
    classes[id].prims_total += groups;
    classes[id].draws_total += 1;
    Cnt& c = current.classes[id];
    c.draws += 1;
    c.prims += groups;
    c.tex = Mix(c.tex, tex);
    return Skipped(id, cs);
}

void NotePresent(int kind) {
    std::scoped_lock lock{mutex};
    const double now = NowMs();
    capture_last_present = -1;
    const int cstate = capture_state.load(std::memory_order_relaxed);
    if (cstate == 1) { // start at a frame boundary: the next present's draws are complete
        capture_dir = NewCaptureDir();
        capture_text.clear();
        capture_text.reserve(1 << 22);
        char head[512];
        const char* mode = std::getenv("LBP3_60FPS");
        std::snprintf(head, sizeof(head), "# F75 drawdiff capture v1\n# LBP3_60FPS=%s presents=%d\n"
                      "# D vs ps rt0 rt1 depth blend0 mrt_mask indices instances texhash cbhash indirect\n"
                      "# C cs x y z texhash cbhash indirect\n# P index kind ms draws dispatches (closes the present above)\n",
                      mode ? mode : "0", capture_count);
        capture_text += head;
        capture_index = 0;
        capture_draws = capture_dispatches = 0;
        capture_t0 = now;
        capture_state.store(2);
    } else if (cstate == 2) {
        char line[96];
        std::snprintf(line, sizeof(line), "P %d %c %.3f %u %u\n", capture_index, (kind & 0xff) ? char(kind & 0xff) : '-',
                      now - capture_t0, capture_draws, capture_dispatches);
        capture_text += line;
        capture_last_present = capture_index;
        capture_draws = capture_dispatches = 0;
        if (++capture_index >= capture_count) {
            WriteCapture(capture_dir, std::move(capture_text), capture_count);
            capture_text = std::string{};
            capture_state.store(0);
        }
    }
    if (!env_on) return;
    if (!window_start_ms) window_start_ms = now;
    current.kind = char(kind & 0xff);
    current.t_ms = now;
    window.push_back(std::move(current));
    current = Frame{};
    ++presents_total;
    PollSkipFile(now);
    if (now - window_start_ms >= window_seconds * 1000.0) {
        Analyze(now);
        window.clear();
        window_start_ms = now;
    }
}

} // namespace Lbp3DrawDiff
