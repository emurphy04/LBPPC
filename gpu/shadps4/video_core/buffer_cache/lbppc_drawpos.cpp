// SPDX-License-Identifier: GPL-2.0-or-later
// lbppc (#71/#38 diagnostics): see lbppc_drawpos.h.

#include "video_core/buffer_cache/lbppc_drawpos.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

extern "C" {
LbppcDrawPosEntry lbppc_drawpos_ring[16];
uint64_t lbppc_drawpos_head;
}

namespace LbppcDrawPos {

double NowMs() {
    static const auto start = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

namespace {

constexpr uint32_t kSlots = 64;
constexpr uint32_t kRing = 16;
constexpr float kLoose = 64.0f;

struct Hist {
    uint64_t step[8];
    uint32_t count[8];
    uint32_t distinct, n, amb, overflow;
    void Add(uint64_t s) {
        ++n;
        for (uint32_t i = 0; i < distinct; ++i) {
            if (step[i] == s) {
                ++count[i];
                return;
            }
        }
        if (distinct < 8) {
            step[distinct] = s;
            count[distinct++] = 1;
        } else {
            ++overflow;
        }
    }
};

/// One bound range's loose hits in a row (a mesh around the player: their mean is its middle).
struct Cluster {
    uint64_t address, bytes;
    uint32_t n;
    char where;
    double sum[3];
};

struct Frame {
    uint64_t frame, sim;
    double a_ms, b_ms;
    Hist a, b;
    uint32_t c_same, c_changed, c_lost, stale, loose;
    uint32_t pages, pages_due, pages_clean, pages_same, pages_changed, pages_stale;
    uint32_t num_clusters;
    Cluster clusters[8];
    void AddCluster(char where, uint64_t address, uint64_t bytes, uint32_t n, const double* sum) {
        for (uint32_t i = 0; i < num_clusters; ++i) {
            Cluster& c = clusters[i];
            if (c.address == address && c.bytes == bytes && c.where == where) {
                c.n += n;
                for (int k = 0; k < 3; ++k) {
                    c.sum[k] += sum[k];
                }
                return;
            }
        }
        if (num_clusters < 8) {
            clusters[num_clusters++] = {address, bytes, n, where, {sum[0], sum[1], sum[2]}};
        }
    }
};

struct Watched {
    uint64_t bind_step, bind_frame;
    int64_t copied_step; // -1: none yet or not a match
    uint8_t layout;
};

/// A 4 KiB guest page B saw holding mesh rows: the hash B saw (when an upload was due) and the last copy's.
struct Page {
    uint64_t bind_hash, copied_hash, bind_frame;
    bool pending, copied;
};

uint64_t PageHash(const uint8_t* data) {
    uint64_t h = 1469598103934665603ull;
    const auto* words = reinterpret_cast<const uint64_t*>(data);
    for (size_t i = 0; i < 4096 / 8; ++i) {
        uint64_t w;
        std::memcpy(&w, words + i, 8);
        h = (h ^ w) * 1099511628211ull;
    }
    return h;
}

std::mutex mutex;
std::unordered_map<uint64_t, Page> pages;
Frame frames[kSlots];
uint64_t frame_a, frame_b;
std::map<uint64_t, Watched> watched;
std::map<uint64_t, bool> first_hits;
uint32_t lines;

const uint32_t max_lines = [] {
    const char* env = std::getenv("LBPPC_DRAWPOS_MAX");
    return env ? static_cast<uint32_t>(std::strtoul(env, nullptr, 10)) : 20000u;
}();

struct Snapshot {
    uint32_t n;
    uint64_t latest;
    uint64_t step[kRing];
    float p[kRing][3];
    float lo, hi;
};

bool Take(Snapshot& s) {
    const uint64_t head = __atomic_load_n(&lbppc_drawpos_head, __ATOMIC_ACQUIRE);
    if (head < 2) {
        return false;
    }
    s.n = 0;
    s.latest = head;
    s.lo = INFINITY;
    s.hi = -INFINITY;
    for (uint64_t k = 0; k < kRing && k < head; ++k) {
        const uint64_t step = head - k;
        const LbppcDrawPosEntry& e = lbppc_drawpos_ring[step % kRing];
        float p[3];
        std::memcpy(p, e.p, sizeof(p));
        if (__atomic_load_n(&e.step, __ATOMIC_ACQUIRE) != step) {
            continue; // being rewritten
        }
        // Near the origin every zero-filled buffer would match.
        if (std::fabs(p[0]) < 1.0f && std::fabs(p[1]) < 1.0f) {
            continue;
        }
        s.step[s.n] = step;
        std::memcpy(s.p[s.n], p, sizeof(p));
        s.lo = std::min(s.lo, p[0]);
        s.hi = std::max(s.hi, p[0]);
        ++s.n;
    }
    s.lo -= kLoose;
    s.hi += kLoose;
    return s.n > 0;
}

bool Near(float a, float b) {
    return std::fabs(a - b) <= 0.01f + 1e-6f * std::fabs(b);
}

/// Entries of `s` whose position is at float `i` of `f` in `layout` (1: x y z in a row; 2: four floats apart).
uint32_t Match(const Snapshot& s, const float* f, size_t count, size_t i, uint8_t layout, uint32_t& mask) {
    const size_t stride = layout == 1 ? 1 : 4;
    mask = 0;
    if (i + 2 * stride >= count) {
        return 0;
    }
    const float x = f[i], y = f[i + stride], z = f[i + 2 * stride];
    uint32_t matches = 0;
    for (uint32_t e = 0; e < s.n; ++e) {
        if (Near(x, s.p[e][0]) && Near(y, s.p[e][1]) && Near(z, s.p[e][2])) {
            mask |= 1u << e;
            ++matches;
        }
    }
    return matches;
}

/// Within kLoose of the latest position on all three axes, in a row (1) or a column (2); 0 if neither.
uint8_t Loose(const Snapshot& s, const float* f, size_t count, size_t i) {
    for (uint8_t layout = 1; layout <= 2; ++layout) {
        const size_t stride = layout == 1 ? 1 : 4;
        if (i + 2 * stride < count && std::fabs(f[i] - s.p[0][0]) < kLoose &&
            std::fabs(f[i + stride] - s.p[0][1]) < kLoose &&
            std::fabs(f[i + 2 * stride] - s.p[0][2]) < 2 * kLoose) {
            return layout;
        }
    }
    return 0;
}

std::mutex loose_mutex;
uint32_t loose_printed;
const uint32_t loose_max = [] {
    const char* env = std::getenv("LBPPC_DRAWPOS_LOOSE");
    return env ? static_cast<uint32_t>(std::strtoul(env, nullptr, 10)) : 0u;
}();

/// LBPPC_DRAWPOS_LOOSE=n: the first n loose hits, with the values and the latest position.
void PrintLoose(char where, const Snapshot& s, uint64_t buffer, size_t bytes, const float* f, size_t i,
                uint8_t layout) {
    // Only while the player moves (a position held still matches the scenery around it).
    if (s.n < 2 || std::fabs(s.p[0][0] - s.p[s.n - 1][0]) < 8.0f) {
        return;
    }
    std::scoped_lock lk{loose_mutex};
    if (loose_printed >= loose_max) {
        return;
    }
    ++loose_printed;
    const size_t stride = layout == 1 ? 1 : 4;
    std::printf("DrawPos: loose %c at +%#zx in %#llx (%zu bytes), %s: %.3f %.3f %.3f; sim %llu at %.3f %.3f %.3f\n",
                where, i * sizeof(float), static_cast<unsigned long long>(buffer), bytes,
                layout == 1 ? "row" : "column", f[i], f[i + stride], f[i + 2 * stride],
                static_cast<unsigned long long>(s.latest), s.p[0][0], s.p[0][1], s.p[0][2]);
}

/// Loose hits in a row, summed per scan (the caller resets them): the middle of a mesh drawn around the player.
thread_local uint32_t loose_rows;
thread_local double loose_sum[3];

struct Hit {
    uint64_t address;
    uint64_t step; // 0: ambiguous
    uint8_t layout;
};

/// Hits in `data` (guest `address`), at most `max`; returns the count, adds loose ones to `loose`.
size_t Find(char where, const Snapshot& s, uint64_t address, const void* data, size_t bytes, Hit* out,
            size_t max, uint32_t& loose) {
    const auto* f = static_cast<const float*>(data);
    const size_t count = bytes / sizeof(float);
    size_t hits = 0;
    for (size_t i = 0; i < count; ++i) {
        const float x = f[i];
        if (!(x >= s.lo && x <= s.hi)) {
            continue;
        }
        bool strict = false;
        for (uint8_t layout = 1; layout <= 2; ++layout) {
            uint32_t mask;
            const uint32_t matches = Match(s, f, count, i, layout, mask);
            if (!matches) {
                continue;
            }
            strict = true;
            if (hits < max) {
                out[hits++] = {address + i * sizeof(float),
                               matches == 1 ? s.step[__builtin_ctz(mask)] : 0, layout};
            }
        }
        if (!strict) {
            if (const uint8_t layout = Loose(s, f, count, i)) {
                ++loose;
                if (layout == 1) {
                    ++loose_rows;
                    loose_sum[0] += f[i];
                    loose_sum[1] += f[i + 1];
                    loose_sum[2] += f[i + 2];
                }
                if (loose_max) {
                    PrintLoose(where, s, address, bytes, f, i, layout);
                }
            }
        }
    }
    return hits;
}

/// Each range is searched once a frame (per thread): the same buffers are bound by many draws.
bool FirstThisFrame(int stage, uint64_t frame, uint64_t address, size_t bytes) {
    thread_local std::unordered_set<uint64_t> seen[2];
    thread_local uint64_t seen_frame[2] = {~uint64_t{0}, ~uint64_t{0}};
    if (seen_frame[stage] != frame) {
        seen[stage].clear();
        seen_frame[stage] = frame;
    }
    return seen[stage].insert(address ^ (static_cast<uint64_t>(bytes) << 44)).second;
}

Frame* Slot(uint64_t frame) {
    Frame& fr = frames[frame % kSlots];
    return fr.frame == frame ? &fr : nullptr;
}

void NoteFirst(char where, uint64_t buffer, size_t bytes, const Hit& hit, uint64_t sim) {
    if (first_hits.size() >= 40 || first_hits.count(hit.address)) {
        return;
    }
    first_hits[hit.address] = true;
    std::printf("DrawPos: hit %c at %#llx (+%#llx in %#llx, %zu bytes), %s, step %llu, sim %llu\n", where,
                static_cast<unsigned long long>(hit.address),
                static_cast<unsigned long long>(hit.address - buffer), static_cast<unsigned long long>(buffer),
                bytes, hit.layout == 1 ? "row" : "column", static_cast<unsigned long long>(hit.step),
                static_cast<unsigned long long>(sim));
}

void PrintHist(char* out, size_t room, const char* name, const Hist& h, uint64_t sim) {
    int used = std::snprintf(out, room, "; %s %u [", name, h.n);
    for (uint32_t i = 0; i < h.distinct && used > 0 && static_cast<size_t>(used) < room; ++i) {
        used += std::snprintf(out + used, room - used, "%s%llu(%+lld):%u", i ? " " : "",
                              static_cast<unsigned long long>(h.step[i]),
                              static_cast<long long>(h.step[i]) - static_cast<long long>(sim), h.count[i]);
    }
    if (used > 0 && static_cast<size_t>(used) < room) {
        std::snprintf(out + used, room - used, "] amb %u%s", h.amb, h.overflow ? " +more" : "");
    }
}

} // namespace

/// LBPPC_DRAWPOS=2: flips and presents only (no searching, which slows frames down).
const bool timing_only = [] {
    const char* env = std::getenv("LBPPC_DRAWPOS");
    return env && env[0] == '2';
}();

bool Enabled() {
    static const bool on = [] {
        const char* env = std::getenv("LBPPC_DRAWPOS");
        const bool enabled = env && (env[0] == '1' || env[0] == '2');
        if (enabled) {
            std::printf("DrawPos: on%s (needs LBPPC_POS_LOG=1 for positions)\n",
                        timing_only ? ", flips and presents only" : "");
        }
        return enabled;
    }();
    return on;
}

void FlipA() {
    std::scoped_lock lk{mutex};
    Frame& fr = frames[frame_a % kSlots];
    if (fr.frame == frame_a) {
        fr.sim = __atomic_load_n(&lbppc_drawpos_head, __ATOMIC_ACQUIRE);
        fr.a_ms = NowMs();
    }
    ++frame_a;
    frames[frame_a % kSlots] = Frame{};
    frames[frame_a % kSlots].frame = frame_a;
}

namespace {
double present_stage[5];
// The latest flip's way to the present (FlipStage); [0] is the flip itself. Written in order by the threads it
// passes, a frame at a time (flips are ~33 ms apart, the way takes a few).
double flip_stage[7];
int flip_how;
} // namespace

void PresentStage(int stage) {
    present_stage[stage] = NowMs(); // the presenter thread only
}

void FlipStage(int stage, int how) {
    std::scoped_lock lk{mutex};
    flip_stage[stage] = NowMs();
    if (stage == 4) {
        flip_how = how;
    }
}

void Presented() {
    static double last;
    static uint32_t printed;
    const double now = NowMs();
    const double* t = present_stage;
    std::scoped_lock lk{mutex};
    if (printed < max_lines) {
        ++printed;
        const double* f = flip_stage;
        std::printf("DrawPresent: at %.2f ms, +%.2f ms, frame %llu; entered %.2f before, acquire %.2f, record %.2f, "
                    "submit %.2f, lock %.2f, present %.2f; after flip: irq %.2f, label %.2f, queued %.2f, taken %.2f "
                    "(%s), swap %.2f, present %.2f, image %.2f\n",
                    now, now - last, static_cast<unsigned long long>(frame_b), now - t[0], t[1] - t[0], t[2] - t[1],
                    t[3] - t[2], t[4] - t[3], now - t[4], f[1] - f[0], f[2] - f[0], f[3] - f[0], f[4] - f[0],
                    flip_how ? "between ticks" : "at a tick", f[5] - f[0], f[6] - f[0], t[0] - f[0]);
    }
    last = now;
}

void FlipB() {
    std::scoped_lock lk{mutex};
    flip_stage[0] = NowMs();
    if (Frame* fr = Slot(frame_b)) {
        fr->b_ms = NowMs();
    }
    const uint64_t done = frame_b++;
    if (timing_only && lines < max_lines) {
        ++lines;
        std::printf("DrawFlip: frame %llu at %.2f ms, sim %llu\n", static_cast<unsigned long long>(done), NowMs(),
                    static_cast<unsigned long long>(__atomic_load_n(&lbppc_drawpos_head, __ATOMIC_ACQUIRE)));
        return;
    }
    if (done < 2 || lines >= max_lines) {
        return;
    }
    const Frame* fr = Slot(done - 2);
    if (!fr || (!fr->a.n && !fr->b.n && !fr->loose)) {
        return;
    }
    ++lines;
    char a[512], b[512];
    PrintHist(a, sizeof(a), "A", fr->a, fr->sim);
    PrintHist(b, sizeof(b), "B", fr->b, fr->sim);
    std::printf("DrawPos: frame %llu, sim %llu, A at %.1f ms, B +%.1f ms%s%s; C same %u changed %u lost %u; "
                "stale %u; loose %u\n",
                static_cast<unsigned long long>(fr->frame), static_cast<unsigned long long>(fr->sim), fr->a_ms,
                fr->b_ms - fr->a_ms, a, b, fr->c_same, fr->c_changed, fr->c_lost, fr->stale, fr->loose);
    if (fr->num_clusters) {
        // The simulated position at that step, and each mesh's middle (most hits first).
        const LbppcDrawPosEntry& e = lbppc_drawpos_ring[fr->sim % kRing];
        const bool have = __atomic_load_n(&e.step, __ATOMIC_ACQUIRE) == fr->sim;
        Cluster sorted[8];
        std::copy(fr->clusters, fr->clusters + fr->num_clusters, sorted);
        std::sort(sorted, sorted + fr->num_clusters, [](const Cluster& l, const Cluster& r) { return l.n > r.n; });
        char text[1024];
        int used = std::snprintf(
            text, sizeof(text),
            "DrawMesh: frame %llu, sim %llu at %.3f %.3f %.3f; pages %u: upload due %u (copy same %u, changed %u), "
            "clean %u (stale %u)",
            static_cast<unsigned long long>(fr->frame), static_cast<unsigned long long>(fr->sim), have ? e.p[0] : NAN,
            have ? e.p[1] : NAN, have ? e.p[2] : NAN, fr->pages, fr->pages_due, fr->pages_same, fr->pages_changed,
            fr->pages_clean, fr->pages_stale);
        for (uint32_t i = 0; i < fr->num_clusters && i < 4 && used > 0 && static_cast<size_t>(used) < sizeof(text);
             ++i) {
            const Cluster& c = sorted[i];
            used += std::snprintf(text + used, sizeof(text) - used, "; %c %#llx/%llu n %u at %.3f %.3f %.3f", c.where,
                                  static_cast<unsigned long long>(c.address),
                                  static_cast<unsigned long long>(c.bytes), c.n, c.sum[0] / c.n, c.sum[1] / c.n,
                                  c.sum[2] / c.n);
        }
        std::printf("%s\n", text);
    }
    if ((lines & 31) == 0) {
        std::fflush(stdout);
    }
}

namespace {
/// Calls `scan(start, bytes)` for the 4 KiB pages of the range not yet searched this frame by this stage (each
/// piece runs 32 bytes into the next page, so a position across the boundary is found).
template <typename Scan>
void NewPieces(int stage, uint64_t frame, uint64_t address, size_t bytes, Scan&& scan) {
    const uint64_t end = address + bytes;
    for (uint64_t page = address >> 12; page <= (end - 1) >> 12; ++page) {
        if (!FirstThisFrame(stage, frame, page, 0)) {
            continue;
        }
        const uint64_t start = std::max(address, page << 12);
        const uint64_t stop = std::min(end, ((page + 1) << 12) + 32);
        scan(start, static_cast<size_t>(stop - start));
    }
}
} // namespace

void ScanA(uint64_t address, const void* data, size_t bytes) {
    Snapshot s;
    if (timing_only || !bytes || !Take(s)) {
        return;
    }
    Hit hits[16];
    uint32_t loose = 0;
    size_t n = 0;
    loose_rows = 0;
    loose_sum[0] = loose_sum[1] = loose_sum[2] = 0.0;
    NewPieces(0, __atomic_load_n(&frame_a, __ATOMIC_RELAXED), address, bytes, [&](uint64_t start, size_t size) {
        n += Find('A', s, start, static_cast<const uint8_t*>(data) + (start - address), size, hits + n, 16 - n,
                  loose);
    });
    if (!n && !loose) {
        return;
    }
    std::scoped_lock lk{mutex};
    Frame* fr = Slot(frame_a);
    if (!fr) {
        return;
    }
    fr->loose += loose;
    if (loose_rows >= 8) {
        fr->AddCluster('A', address, bytes, loose_rows, loose_sum);
    }
    for (size_t i = 0; i < n; ++i) {
        if (hits[i].step) {
            fr->a.Add(hits[i].step);
            NoteFirst('A', address, bytes, hits[i], s.latest);
        } else {
            ++fr->a.amb;
        }
    }
}

void ScanB(uint64_t address, size_t bytes, void (*read)(void*, uint64_t, void*, size_t),
           bool (*clean)(void*, uint64_t, uint64_t), void* context) {
    Snapshot s;
    if (timing_only || !bytes || !Take(s)) {
        return;
    }
    Hit hits[16];
    uint32_t loose = 0;
    size_t n = 0;
    thread_local uint8_t piece[4096 + 64];
    loose_rows = 0;
    loose_sum[0] = loose_sum[1] = loose_sum[2] = 0.0;
    // Whole pages holding loose rows (the mesh around the player): their hash now, and whether an upload comes.
    struct PageSeen {
        uint64_t page, hash;
        bool clean;
    };
    PageSeen seen_pages[64];
    uint32_t num_seen = 0;
    NewPieces(1, __atomic_load_n(&frame_b, __ATOMIC_RELAXED), address, bytes, [&](uint64_t start, size_t size) {
        read(context, start, piece, size);
        const uint32_t rows_before = loose_rows;
        n += Find('B', s, start, piece, size, hits + n, 16 - n, loose);
        if (loose_rows > rows_before && (start & 4095) == 0 && size >= 4096 && num_seen < 64) {
            seen_pages[num_seen++] = {start, PageHash(piece), clean && clean(context, start, 4096)};
        }
    });
    if (num_seen) {
        std::scoped_lock lk{mutex};
        Frame* fr = Slot(frame_b);
        if (pages.size() > 65536) {
            pages.clear();
        }
        for (uint32_t i = 0; i < num_seen && fr; ++i) {
            Page& p = pages[seen_pages[i].page];
            ++fr->pages;
            if (seen_pages[i].clean) {
                // No upload comes: the GPU reads what the last copy took.
                ++fr->pages_clean;
                if (p.copied && p.copied_hash != seen_pages[i].hash) {
                    ++fr->pages_stale;
                }
                p.pending = false;
            } else {
                ++fr->pages_due;
                p.pending = true;
                p.bind_hash = seen_pages[i].hash;
                p.bind_frame = frame_b;
            }
        }
    }
    if (!n && !loose) {
        return;
    }
    bool is_clean[16];
    for (size_t i = 0; i < n; ++i) {
        is_clean[i] = clean && clean(context, hits[i].address, hits[i].layout == 1 ? 12 : 36);
    }
    const bool whole_clean = loose_rows >= 8 && clean && clean(context, address, bytes);
    std::scoped_lock lk{mutex};
    Frame* fr = Slot(frame_b);
    if (!fr) {
        return;
    }
    fr->loose += loose;
    if (loose_rows >= 8) {
        // 'b': the tracker holds the whole range clean (no upload comes for this draw); 'B': uploaded or streamed.
        fr->AddCluster(whole_clean ? 'b' : 'B', address, bytes, loose_rows, loose_sum);
    }
    if (watched.size() > 4096) {
        watched.clear();
    }
    for (size_t i = 0; i < n; ++i) {
        const Hit& hit = hits[i];
        if (!hit.step) {
            ++fr->b.amb;
            continue;
        }
        fr->b.Add(hit.step);
        NoteFirst('B', address, bytes, hit, s.latest);
        auto [it, added] = watched.try_emplace(hit.address, Watched{0, 0, -1, hit.layout});
        Watched& w = it->second;
        if (is_clean[i] && w.copied_step >= 0 && static_cast<uint64_t>(w.copied_step) != hit.step) {
            ++fr->stale;
        }
        w.bind_step = hit.step;
        w.bind_frame = frame_b;
        w.layout = hit.layout;
    }
}

void ScanC(uint64_t address, const void* data, size_t bytes) {
    if (timing_only) {
        return;
    }
    {
        std::scoped_lock lk{mutex};
        // Pages B saw with mesh rows: did the copy take what B saw at bind time?
        if (!pages.empty()) {
            for (uint64_t page = (address + 4095) & ~uint64_t{4095}; page + 4096 <= address + bytes; page += 4096) {
                const auto it = pages.find(page);
                if (it == pages.end()) {
                    continue;
                }
                Page& p = it->second;
                p.copied_hash = PageHash(static_cast<const uint8_t*>(data) + (page - address));
                p.copied = true;
                if (p.pending) {
                    p.pending = false;
                    if (Frame* fr = Slot(p.bind_frame)) {
                        ++(p.copied_hash == p.bind_hash ? fr->pages_same : fr->pages_changed);
                    }
                }
            }
        }
        if (watched.empty() || watched.lower_bound(address) == watched.end() ||
            watched.lower_bound(address)->first >= address + bytes) {
            return;
        }
    }
    Snapshot s;
    const bool have = Take(s);
    std::scoped_lock lk{mutex};
    for (auto it = watched.lower_bound(address); it != watched.end() && it->first < address + bytes; ++it) {
        Watched& w = it->second;
        const uint64_t offset = it->first - address;
        const size_t span = w.layout == 1 ? 12 : 36;
        if (offset + span > bytes || offset % sizeof(float)) {
            continue;
        }
        uint32_t mask = 0;
        const auto* f = static_cast<const float*>(data);
        const size_t i = offset / sizeof(float);
        const uint32_t matches = have ? Match(s, f, bytes / sizeof(float), i, w.layout, mask) : 0;
        bool same = false;
        int64_t copied = -1;
        for (uint32_t e = 0; e < (have ? s.n : 0u); ++e) {
            if (mask & (1u << e)) {
                same |= s.step[e] == w.bind_step;
                copied = static_cast<int64_t>(s.step[e]);
            }
        }
        if (same) {
            copied = static_cast<int64_t>(w.bind_step);
        }
        w.copied_step = matches ? copied : -1;
        Frame* fr = Slot(w.bind_frame);
        if (!fr) {
            continue;
        }
        if (same) {
            ++fr->c_same;
        } else if (matches) {
            ++fr->c_changed;
        } else {
            ++fr->c_lost;
        }
    }
}

} // namespace LbppcDrawPos
