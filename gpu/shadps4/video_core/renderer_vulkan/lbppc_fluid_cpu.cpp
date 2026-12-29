// SPDX-FileCopyrightText: Copyright 2026 LBPPC
// SPDX-License-Identifier: GPL-2.0-or-later

// lbppc: the steps of LBP3's fire, gas and smoke simulation on the CPU (LBPPC_FLUID_CPU). Ported from
// LittleBigPlanet 3 Recompiled's shadPS4 fork (rexyness/LittleBigPlanet-3-Recompiled), where they were
// proved bit for bit against the GPU in its check mode.
//
// The game's fluid simulation is a chain of small compute shaders and CPU jobs (Flip_* in spu.prx) in
// lock-step: after each step the compute queue writes a label, a CPU job reads the step's results and
// writes the next ring slot, and the compute queue waits for it (about 17 round trips a frame). On the
// PS4 the CPU reads the GPU's memory directly. Here the results stay in GPU buffers unless they are
// copied back, and every copy back is a wait for the GPU. Without them the CPU jobs work from stale
// values: the fire, gas and smoke are blown about as if by strong wind (#43), or don't show.
//
// A step run here instead reads and writes guest memory on the thread that would record the dispatch,
// in microseconds, with no GPU work and nothing to copy back; the label after it is written after it,
// as for any dispatch. Ranges the GPU wrote last are copied back first (EnsureCurrent), so the inputs
// are what the GPU would have read.
//
// Each step is written from what its shader computes, rounding as the shader does (every multiply and
// add on its own, sums in the shader's order; CMakeLists.txt builds this file with -ffp-contract=off),
// so the results match the GPU's bit for bit; LBPPC_FLUID_CPU=check counts the ones that don't. A
// frame's steps, in order:
// - cs 8e534fb4593c4c58, the grid update (once, 529 groups): per grid cell, b += k2 a + k1 and
//   a -= min(a, 2.92 a^4) (a decay that grows with the fourth power).
// - cs 1db9533c3089119f + db624fa6942b9961, the pressure solver's clear and multiply (5 pairs, 513
//   groups): q = A p over the grid's fluid cells, one conjugate-gradient iteration each.
// - cs d3f1bde48a49461c, the face average (3 times, one an axis, 513 groups): per cell, the mean of its
//   two faces along the axis, from a face grid one larger along it.
// - cs 93470a9e331679a5 and f8ca5fa410806334, grid-to-particle (6 and 12-14 times, 4x1x1 groups): per
//   selected particle, a trilinear sample of a grid at its cell, stored (set, added or averaged with the
//   stored value).
// All six run here, so nothing in the chain waits for the GPU. Their bound ranges overlap (the fluid
// arrays sit 0x10000 apart under 0x20000-0x80000 V#s), so one step left on the GPU makes the others
// copy back what it wrote first.
// The shaders are matched by hash (game version 1.28); a game update that changed them would leave the
// steps on the GPU.

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "lbp3_settings.h"
#include "shader_recompiler/info.h"
#include "video_core/buffer_cache/buffer_cache.h"
#include "video_core/renderer_vulkan/lbppc_fluid_cpu.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"

// The GPU code rounds every multiply and add on its own (NoContraction): no fused multiply-adds.
#if defined(__clang__)
#pragma clang fp contract(off)
#endif

extern "C" uint64_t lbppc_game_base(void); // src/probe.c

namespace Vulkan::FluidCpu {

namespace {

// The steps run here, by shader hash (game version 1.28).
enum Step : u32 {
    kGridToParticle,    // cs f8ca5fa410806334: 12-14 a frame, 4x1x1 groups
    kSolverClear,       // cs 1db9533c3089119f: 5 a frame, 513 groups
    kSolverMultiply,    // cs db624fa6942b9961: 5 a frame, 513 groups
    kGridToParticleSet, // cs 93470a9e331679a5: 6 a frame, 4x1x1 groups
    kFaceAverage,       // cs d3f1bde48a49461c: 3 a frame, 513 groups
    kGridUpdate,        // cs 8e534fb4593c4c58: once a frame, 529 groups
    kNumSteps,
};
constexpr std::array<u64, kNumSteps> kStepHashes = {
    0xf8ca5fa410806334ULL, 0x1db9533c3089119fULL, 0xdb624fa6942b9961ULL,
    0x93470a9e331679a5ULL, 0xd3f1bde48a49461cULL, 0x8e534fb4593c4c58ULL,
};
constexpr std::array<const char*, kNumSteps> kStepNames = {
    "grid-to-particle", "solver clear", "solver multiply",
    "grid-to-particle (set/add)", "face average", "grid update",
};
constexpr std::array<const char*, kNumSteps> kShortNames = {"g2p",     "clear", "multiply",
                                                            "g2p-set", "faces", "update"};

enum class Mode { Off, Check, On };

// LBPPC_FLUID_CPU: on by default; 0 (or off) leaves the steps on the GPU; check runs them on both and
// compares (slow: every step's inputs are copied back from the GPU first).
Mode GetMode() {
    static const Mode mode = [] {
        const char* v = std::getenv("LBPPC_FLUID_CPU");
        const std::string_view s = v ? v : "";
        Mode m = Mode::On;
        if (s == "check") {
            m = Mode::Check;
        } else if (s == "0" || s == "off") {
            m = Mode::Off;
        }
        std::printf("GPU: fire and gas steps on the CPU: %s (LBPPC_FLUID_CPU)\n",
                    m == Mode::Check ? "check (computed on both, compared)"
                    : m == Mode::On  ? "on"
                                     : "off, on the GPU");
        return m;
    }();
    return mode;
}

// Which steps run here: LBPPC_FLUID_CPU_STEPS, any of g2p (both grid-to-particle shaders), solve,
// faces, update (default all; for tests). The solver's clear and multiply go together: the clear
// zeroes what the multiply writes.
bool StepEnabled(Step step) {
    static const std::array<bool, kNumSteps> enabled = [] {
        const char* v = std::getenv("LBPPC_FLUID_CPU_STEPS");
        const std::string_view s = v ? v : "g2p,solve,faces,update";
        const auto has = [&](std::string_view t) { return s.find(t) != std::string_view::npos; };
        const bool g2p = has("g2p"), solve = has("solve"), faces = has("faces"),
                   update = has("update");
        if (v) {
            std::printf("GPU: fire and gas steps on the CPU:%s%s%s%s (LBPPC_FLUID_CPU_STEPS=%s)\n",
                        g2p ? " grid-to-particle" : "", solve ? " solver" : "",
                        faces ? " face-average" : "", update ? " grid-update" : "", v);
        }
        return std::array<bool, kNumSteps>{g2p, solve, solve, g2p, faces, update};
    }();
    return enabled[step];
}

// One bound buffer as the shader sees it: dword i from the V#'s base; reads past its end give 0 and
// writes past it are dropped (the GPU's robust buffer access).
struct View {
    VAddr addr{};
    u32 size{};

    bool In(u32 dw) const {
        return u64{dw} * 4 + 4 <= size;
    }
    u32 Ld(u32 dw) const {
        if (!In(dw)) {
            return 0;
        }
        u32 x;
        std::memcpy(&x, reinterpret_cast<const void*>(addr + u64{dw} * 4), sizeof(x));
        return x;
    }
    float LdF(u32 dw) const {
        return std::bit_cast<float>(Ld(dw));
    }
};

// Check mode: a value the CPU computed for the dispatch about to run on the GPU.
struct Expect {
    VAddr addr;
    u32 bits;
};
thread_local std::vector<Expect> t_expect;
thread_local Step t_expect_step{};

// What ran over the last 5 s, logged while the fluid runs (beside the frame stats).
struct Window {
    std::chrono::steady_clock::time_point start{}, last{};
    std::array<u64, kNumSteps> steps{};
    u64 values{};
    u64 fallbacks{};
    u64 copies{}; // copy-backs that found pages the GPU wrote
    u64 particles_sum{}, particles_max{}, particles_n{}; // grid-to-particle steps' particle counts
    double cpu_us{};
    double copy_us{};
};
Window g_window;

// Check mode's counts, written when the GPU's copies land (scheduler's deferred operations).
struct CheckCounts {
    std::mutex mutex;
    std::array<u64, kNumSteps> compared{};
    std::array<u64, kNumSteps> different{};
    std::array<u32, kNumSteps> max_ulp{};
    int lines = 0;
};
CheckCounts g_check;

void PrintWindow(double secs) {
    const auto& w = g_window;
    std::string per;
    for (u32 i = 0; i < kNumSteps; ++i) {
        if (w.steps[i] != 0) {
            per += std::string(per.empty() ? " " : ", ") + kShortNames[i] + " " +
                   std::to_string(w.steps[i]);
        }
    }
    std::string check;
    if (GetMode() == Mode::Check) {
        std::scoped_lock lock{g_check.mutex};
        u64 compared = 0, different = 0;
        u32 max_ulp = 0;
        for (u32 i = 0; i < kNumSteps; ++i) {
            compared += g_check.compared[i];
            different += g_check.different[i];
            max_ulp = std::max(max_ulp, g_check.max_ulp[i]);
            if (g_check.compared[i] != 0) {
                check += std::string(check.empty() ? "" : ", ") + kShortNames[i] + " " +
                         std::to_string(g_check.different[i]) + "/" +
                         std::to_string(g_check.compared[i]);
            }
        }
        check = "; check: " + std::to_string(different) + " different of " +
                std::to_string(compared) + " (max " + std::to_string(max_ulp) + " ulp; " + check +
                ")";
        g_check.compared = {};
        g_check.different = {};
        g_check.max_ulp = {};
    }
    std::printf("Fluid steps (%.1f s):%s; particles avg %llu max %llu; %llu values, CPU %.1f ms, copied back "
                "first %llu (%.1f ms); left on the GPU %llu%s\n",
                secs, per.c_str(),
                static_cast<unsigned long long>(w.particles_n ? w.particles_sum / w.particles_n : 0),
                static_cast<unsigned long long>(w.particles_max),
                static_cast<unsigned long long>(w.values), w.cpu_us / 1000.0,
                static_cast<unsigned long long>(w.copies), w.copy_us / 1000.0,
                static_cast<unsigned long long>(w.fallbacks), check.c_str());
}

// Before a step: after the fluid was idle (a level without it, a pause), the last window (a burst
// shorter than 5 s included) is logged and a new one starts.
void BeginWindow() {
    using namespace std::chrono;
    const auto now = steady_clock::now();
    auto& w = g_window;
    if (w.start == steady_clock::time_point{} || now - w.last > milliseconds(500)) {
        if (w.start != steady_clock::time_point{} && w.last > w.start) {
            PrintWindow(duration<double>(w.last - w.start).count());
        }
        w = {};
        w.start = w.last = now;
    }
}

// After a step: the line, once the window is 5 s long.
void CountWindow() {
    using namespace std::chrono;
    const auto now = steady_clock::now();
    auto& w = g_window;
    w.last = now;
    const double secs = duration<double>(now - w.start).count();
    if (secs < 5.0) {
        return;
    }
    PrintWindow(secs);
    w = {};
    w.start = w.last = now;
}

// Guest memory is current for [addr, addr + size) before the CPU reads or writes it: pages the GPU
// wrote last are copied back first, waiting for the GPU (only those: never a page the CPU has written
// since, whose guest copy is the newer one).
void EnsureCurrent(Rasterizer& rasterizer, VAddr addr, u64 size) {
    if (size == 0) {
        return;
    }
    const auto t0 = std::chrono::steady_clock::now();
    if (rasterizer.GetBufferCache().DownloadGpuOnly(addr, size) != 0) {
        ++g_window.copies;
    }
    g_window.copy_us +=
        std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
}

// Before the CPU writes a step's output to guest memory: the range is marked CPU-modified (and
// unprotected) up front, as a guest write fault would, so its next GPU use uploads it and no fault is
// taken here. This runs on the GPU side (the command or recording thread), which holds the caches.
void PrepareWrite(Rasterizer& rasterizer, VAddr addr, u64 size) {
    if (size != 0) {
        rasterizer.InvalidateMemory(addr, size, true);
    }
}

void Fallback(Step step, const char* why) {
    static std::array<int, kNumSteps> lines{};
    if (lines[step] < 4) {
        ++lines[step];
        std::printf("Fluid steps: %s left on the GPU: %s\n", kStepNames[step], why);
    }
    ++g_window.fallbacks;
    CountWindow();
}

// The bound guest buffers as views, in binding order. False (the step stays on the GPU) unless the
// shader binds N guest buffers, those from `written_from` on written, then the flat user-data buffer
// with at least `flat_dwords` dwords, in a dispatch without a start offset.
template <size_t N>
bool Bind(const Shader::Info& cs, const AmdGpu::ComputeProgram& program, Step step, u32 written_from,
          u32 flat_dwords, std::array<View, N>& b) {
    if (cs.buffers.size() != N + 1 || !cs.buffers[N].IsSpecial()) {
        Fallback(step, "unexpected bindings");
        return false;
    }
    for (u32 i = 0; i < N; ++i) {
        const auto& desc = cs.buffers[i];
        if (desc.IsSpecial() || desc.is_written != (i >= written_from)) {
            Fallback(step, "unexpected bindings");
            return false;
        }
        const auto sharp = desc.GetSharp(cs);
        b[i] = View{sharp.base_address, sharp.GetSize()};
        if (b[i].addr == 0 && b[i].size != 0) {
            Fallback(step, "a null buffer");
            return false;
        }
    }
    if (cs.FlatUserData().size() < flat_dwords) {
        Fallback(step, "short user data");
        return false;
    }
    if (program.start_x != 0 || program.start_y != 0 || program.start_z != 0) {
        Fallback(step, "a dispatch with a start offset");
        return false;
    }
    const u64 groups = u64{program.dim_x} * program.dim_y * program.dim_z;
    if (groups == 0 || groups > 4096) {
        Fallback(step, "an unexpected dispatch size");
        return false;
    }
    return true;
}

// The thread index as these shaders form it (64 threads a group).
u32 ThreadIndex(u32 wx, u32 wy, u32 wz, u32 lx) {
    return ((wx << 6) + lx) + (wy << 6) + (wz << 12);
}

u32 MaxThreadIndex(const AmdGpu::ComputeProgram& program) {
    u32 max_index = 0;
    for (u32 wz = 0; wz < program.dim_z; ++wz) {
        for (u32 wy = 0; wy < program.dim_y; ++wy) {
            max_index = std::max(max_index, ThreadIndex(program.dim_x - 1, wy, wz, 63));
        }
    }
    return max_index;
}

// Calls cell(idx, x, y, z) for the dispatch's threads, with x = idx % nx, y = idx / nx % ny and
// z = idx / (nx ny) % nz as the grid shaders form them: GCN's unsigned division, which is exact for
// these sizes (checked over all of them against the shader's float-reciprocal sequence); a 0 divisor
// gives all ones, which no bounds test passes. A 1-D dispatch runs threads 0..n-1 with running
// counters; any other, every thread with a division.
template <typename F>
void ForEachCell(const AmdGpu::ComputeProgram& program, u32 n, u32 nx, u32 ny, u32 nz, F&& cell) {
    if (program.dim_y == 1 && program.dim_z == 1 && nx != 0 && ny != 0 && nz != 0 &&
        u64{nx} * ny <= 0xFFFFFFFFull) {
        u32 x = 0, y = 0, z = 0;
        for (u32 idx = 0; idx < n; ++idx) {
            cell(idx, x, y, z);
            if (++x == nx) {
                x = 0;
                if (++y == ny) {
                    y = 0;
                    if (++z == nz) {
                        z = 0;
                    }
                }
            }
        }
        return;
    }
    const u32 nxny = nx * ny;
    const auto div = [](u32 a, u32 d) { return d ? a / d : 0xFFFFFFFFu; };
    const auto mod = [](u32 a, u32 d) { return d ? a % d : 0xFFFFFFFFu; };
    for (u32 wz = 0; wz < program.dim_z; ++wz) {
        for (u32 wy = 0; wy < program.dim_y; ++wy) {
            for (u32 wx = 0; wx < program.dim_x; ++wx) {
                for (u32 lx = 0; lx < 64; ++lx) {
                    const u32 idx = ThreadIndex(wx, wy, wz, lx);
                    cell(idx, mod(idx, nx), mod(div(idx, nx), ny), mod(div(idx, nxny), nz));
                }
            }
        }
    }
}

// The grid steps' fast path: a 1-D dispatch whose threads cover the whole nx x ny x nz grid, so each
// cell's thread index is the cell's own index and the cells can be walked row by row.
bool CoversGrid(const AmdGpu::ComputeProgram& program, u32 n, u32 nx, u32 ny, u32 nz) {
    if (program.dim_y != 1 || program.dim_z != 1 || nx == 0 || ny == 0 || nz == 0) {
        return false;
    }
    const u64 cells = u64{nx} * ny * nz;
    return cells <= n;
}

// [0, bytes) lies inside the view, and its floats can be read and written in place: then no access in
// that range needs the GPU's robust-access rule (past the end: read 0, drop the write).
bool Holds(const View& v, u64 bytes) {
    return v.addr % 4 == 0 && bytes <= v.size;
}

// A value the step computed: written to guest memory (on), or kept to compare with the GPU's (check).
void Store(Mode mode, VAddr dst, float value) {
    const u32 bits = std::bit_cast<u32>(value);
    if (mode == Mode::On) {
        std::memcpy(reinterpret_cast<void*>(dst), &bits, sizeof(bits));
    } else {
        t_expect.push_back({dst, bits});
    }
}

// t0: when the step began; the copy-back time it spent since then is taken out of its CPU time.
void Finish(Step step, std::chrono::steady_clock::time_point t0, double copy_us_before, u64 values) {
    auto& w = g_window;
    w.values += values;
    const double total =
        std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
    w.cpu_us += total - (w.copy_us - copy_us_before);
    ++w.steps[step];
    CountWindow();
}

// The velocity grid grid-to-particle samples: k varies fastest (k_cells to a row), then i (i_rows rows
// to a slice), then j. Indices wrap as u32, as the shader's do; cells past the buffer read 0.
struct Grid {
    View cells;
    u32 k_cells;
    u32 i_rows;

    u32 Index(u32 i, u32 j, u32 k) const {
        return k_cells * (i_rows * j + i) + k;
    }
    float At(u32 i, u32 j, u32 k) const {
        return cells.LdF(Index(i, j, k));
    }
};

// Linear interpolation from a to b, rounded in the shader's two forms: (1 - t) a + t b along i and k,
// and t b + (-t a + a) along j.
float LerpWeighted(float a, float b, float t) {
    return (1.0f - t) * a + t * b;
}
float LerpOffset(float a, float b, float t) {
    return t * b + (-t * a + a);
}

// cs f8ca5fa410806334 (kGridToParticle) and cs 93470a9e331679a5 (kGridToParticleSet): the same
// bindings and sample. Bindings (shader binding = index): 0 the step's header (dwords 0-6), 1 the
// particles' flags (type in bits 16-19), 2-4 each particle's cell (i, j, k), 5 / 7 / 8 its fractions in
// the cell along i / k / j, 6 the grid, 9 the per-particle result; then the flat user-data buffer
// (dword 38: the particle limit). Header: 0 particles; 1 flags (sign: particles of `type` only, else
// every other type; bit 30, set/add only: store the sample, else add it); 2 k_cells, 3 i_rows; 5 type;
// 6 f8ca5fa4: 3 = average with the stored value, 93470a9e: a type left out.
bool RunGridToParticle(Step step, const Shader::Info& cs, const AmdGpu::ComputeProgram& program,
                       Rasterizer& rasterizer, Mode mode) {
    std::array<View, 10> b{};
    if (!Bind(cs, program, step, 9, 39, b)) {
        return false;
    }
    const auto t0 = std::chrono::steady_clock::now();
    const double copy0 = g_window.copy_us;
    const bool set_add = step == kGridToParticleSet;

    EnsureCurrent(rasterizer, b[0].addr, std::min<u64>(b[0].size, 7 * 4));
    const u32 particles = b[0].Ld(0);
    g_window.particles_sum += particles;
    g_window.particles_max = std::max<u64>(g_window.particles_max, particles);
    ++g_window.particles_n;
    const u32 flags = b[0].Ld(1);
    const bool only_type = static_cast<s32>(flags) < 0; // else every type but this one
    const Grid grid{b[6], b[0].Ld(2), b[0].Ld(3)};
    const u32 type = b[0].Ld(5);
    const u32 word6 = b[0].Ld(6);
    const bool average = !set_add && word6 == 3;          // with the value already stored
    const bool store = set_add && (flags & 0x40000000u); // else add to the stored value
    const u32 limit = cs.FlatUserData()[38];

    const u32 count = std::min<u64>(particles, u64{MaxThreadIndex(program)} + 1);

    // The per-particle inputs and the result (read when averaging) for every particle in range.
    for (const u32 slot : {1u, 2u, 3u, 4u, 5u, 7u, 8u, 9u}) {
        EnsureCurrent(rasterizer, b[slot].addr, std::min<u64>(b[slot].size, u64{count} * 4));
    }
    if (mode == Mode::On) {
        PrepareWrite(rasterizer, b[9].addr, std::min<u64>(b[9].size, u64{count} * 4));
    }

    const auto selected = [&](u32 idx) {
        if (idx >= particles) {
            return false;
        }
        const u32 its_type = (b[1].Ld(idx) >> 16) & 0xF;
        if (set_add && its_type == word6) {
            return false;
        }
        return (its_type == type) == only_type;
    };

    // The grid cells the selected particles read (each one's cell and its +1 neighbours): copied back
    // first if the GPU wrote them.
    u32 lo = ~0u, hi = 0;
    for (u32 idx = 0; idx < count; ++idx) {
        if (!selected(idx)) {
            continue;
        }
        const u32 i = b[2].Ld(idx), j = b[3].Ld(idx), k = b[4].Ld(idx);
        for (u32 corner = 0; corner < 8; ++corner) {
            const u32 di = corner & 1, dj = (corner >> 1) & 1, dk = corner >> 2;
            const u32 cell = grid.Index(i + di, j + dj, k + dk);
            lo = std::min(lo, cell);
            hi = std::max(hi, cell);
        }
    }
    if (lo <= hi) {
        const u64 first = u64{lo} * 4;
        if (first < b[6].size) {
            const u64 last = std::min<u64>(u64{hi} * 4 + 4, b[6].size);
            EnsureCurrent(rasterizer, b[6].addr + first, last - first);
        }
    }

    u64 values = 0;
    for (u32 wz = 0; wz < program.dim_z; ++wz) {
        for (u32 wy = 0; wy < program.dim_y; ++wy) {
            for (u32 wx = 0; wx < program.dim_x; ++wx) {
                for (u32 lx = 0; lx < 64; ++lx) {
                    const u32 idx = ThreadIndex(wx, wy, wz, lx);
                    if (!selected(idx)) {
                        continue;
                    }
                    // Trilinear: along i, then k, then j.
                    const u32 i = b[2].Ld(idx), j = b[3].Ld(idx), k = b[4].Ld(idx);
                    const float fi = b[5].LdF(idx);
                    const float fk = b[7].LdF(idx);
                    const float fj = b[8].LdF(idx);
                    const auto along_i = [&](u32 jj, u32 kk) {
                        return LerpWeighted(grid.At(i, jj, kk), grid.At(i + 1, jj, kk), fi);
                    };
                    const float at_j = LerpWeighted(along_i(j, k), along_i(j, k + 1), fk);
                    const float at_j1 = LerpWeighted(along_i(j + 1, k), along_i(j + 1, k + 1), fk);
                    const float sample = LerpOffset(at_j, at_j1, fj);

                    if (idx >= limit || !b[9].In(idx)) {
                        continue;
                    }
                    float result = sample;
                    if (average) {
                        result = (sample + b[9].LdF(idx)) * 0.5f;
                    } else if (set_add && !store) {
                        result = sample + b[9].LdF(idx);
                    }
                    Store(mode, b[9].addr + u64{idx} * 4, result);
                    ++values;
                }
            }
        }
    }

    Finish(step, t0, copy0, values);
    return mode == Mode::On;
}

// cs 1db9533c3089119f, the pressure solver's clear: zeroes the first min(count, limit) floats of its
// output (the product the multiply then writes, cell by cell). Bindings: 0 the header (dword 0: count),
// 1 the output; flat user data dword 6: the limit. The thread index uses only the x group (y and z
// groups write the same values again).
bool RunSolverClear(const Shader::Info& cs, const AmdGpu::ComputeProgram& program,
                    Rasterizer& rasterizer, Mode mode) {
    std::array<View, 2> b{};
    if (!Bind(cs, program, kSolverClear, 1, 7, b)) {
        return false;
    }
    if (mode != Mode::On) {
        return false; // checked through the multiply's output, which the GPU clears first
    }
    const auto t0 = std::chrono::steady_clock::now();
    const double copy0 = g_window.copy_us;
    EnsureCurrent(rasterizer, b[0].addr, std::min<u64>(b[0].size, 4));
    const u32 count = b[0].Ld(0);
    const u32 limit = cs.FlatUserData()[6];
    const u64 threads = u64{program.dim_x} * 64;
    const u64 n = std::min<u64>({u64{count}, u64{limit}, threads, u64{b[1].size} / 4});
    if (n != 0) {
        EnsureCurrent(rasterizer, b[1].addr, n * 4);
        PrepareWrite(rasterizer, b[1].addr, n * 4);
        std::memset(reinterpret_cast<void*>(b[1].addr), 0, n * 4); // 0.0f
    }
    Finish(kSolverClear, t0, copy0, n);
    return true;
}

// cs db624fa6942b9961, the pressure solver's multiply: q = A p over a 3D grid (a conjugate-gradient
// iteration; the CPU jobs do the rest of each iteration). Bindings: 0 the header (dwords 0-3: cells,
// nx, ny, nz), 1 the cell flags (a byte a cell, 4 to a dword), 2 A (4 floats a cell: the diagonal, then
// the +x, +y and +z neighbours' coefficients), 3 p, 4 q; flat user data dword 18: the limit. For each
// interior cell flagged 1 (fluid):
//   q[c] = A[c-1].x p[c-1] + A[c].d p[c] + A[c].x p[c+1] + A[c-nx].y p[c-nx] + A[c].y p[c+nx]
//        + A[c-nxny].z p[c-nxny] + A[c].z p[c+nxny], added in that order.
// The shader splits the thread index into x, y and z with GCN's exact unsigned division; here the same
// values come from counters (or a real division off the common path).
bool RunSolverMultiply(const Shader::Info& cs, const AmdGpu::ComputeProgram& program,
                       Rasterizer& rasterizer, Mode mode) {
    std::array<View, 5> b{};
    if (!Bind(cs, program, kSolverMultiply, 4, 19, b)) {
        return false;
    }
    const auto t0 = std::chrono::steady_clock::now();
    const double copy0 = g_window.copy_us;
    EnsureCurrent(rasterizer, b[0].addr, std::min<u64>(b[0].size, 16));
    const u32 cells = b[0].Ld(0);
    const u32 nx = b[0].Ld(1);
    const u32 ny = b[0].Ld(2);
    const u32 nz = b[0].Ld(3);
    const u32 limit = cs.FlatUserData()[18];
    const u32 nxny = nx * ny; // one z slice
    const u32 n = std::min<u64>(cells, u64{MaxThreadIndex(program)} + 1);

    // What the cells in range read: their flags, and A and p up to a slice beyond them.
    const u64 reach = u64{n} + nxny + 1;
    EnsureCurrent(rasterizer, b[1].addr, std::min<u64>(b[1].size, (u64{n} + 3) / 4 * 4));
    EnsureCurrent(rasterizer, b[2].addr, std::min<u64>(b[2].size, reach * 16));
    EnsureCurrent(rasterizer, b[3].addr, std::min<u64>(b[3].size, reach * 4));
    EnsureCurrent(rasterizer, b[4].addr, std::min<u64>(b[4].size, u64{n} * 4));
    if (mode == Mode::On) {
        PrepareWrite(rasterizer, b[4].addr, std::min<u64>(b[4].size, u64{n} * 4));
    }

    // A's four floats a cell: the diagonal, then the +x, +y and +z neighbours' coefficients.
    enum : u32 { kDiag, kPlusX, kPlusY, kPlusZ };
    const auto a = [&](u32 c, u32 coef) { return b[2].LdF((c << 2) + coef); };
    const auto p = [&](u32 c) { return b[3].LdF(c); };

    u64 values = 0;
    const auto cell = [&](u32 idx, u32 x, u32 y, u32 z) {
        // Interior cells only (unsigned compares, as the shader makes them).
        if (idx >= cells || x < 1 || x >= nx - 1 || y < 1 || y >= ny - 1 || z < 1 || z >= nz - 1) {
            return;
        }
        const u32 flag = (b[1].Ld(idx >> 2) >> (8 * (idx & 3))) & 0xFF;
        if (flag != 1) { // not fluid
            return;
        }
        // Cell indices wrap as u32, as the shader's do. Neighbours are 1 apart in x, nx in y and nxny
        // in z; a -x, -y or -z coefficient is that neighbour's own +x, +y or +z one.
        const u32 c = x + nx * (y + ny * z);
        float q = a(c, kDiag) * p(c) + a(c - 1, kPlusX) * p(c - 1);
        q = a(c, kPlusX) * p(c + 1) + q;
        q = a(c - nx, kPlusY) * p(c - nx) + q;
        q = a(c, kPlusY) * p(c + nx) + q;
        q = a(c - nxny, kPlusZ) * p(c - nxny) + q;
        q = a(c, kPlusZ) * p(c + nxny) + q;

        if (c >= limit || !b[4].In(c)) {
            return;
        }
        Store(mode, b[4].addr + u64{c} * 4, q);
        ++values;
    };

    const u64 grid = u64{nx} * ny * nz;
    if (CoversGrid(program, n, nx, ny, nz) && nx >= 3 && ny >= 3 && nz >= 3 &&
        Holds(b[1], (grid + 3) / 4 * 4) && Holds(b[2], grid * 16) && Holds(b[3], grid * 4) &&
        Holds(b[4], grid * 4)) {
        // Every interior cell's reads and its write are inside the buffers: the same sums over plain
        // rows, no per-load checks. (Threads past the grid, if any, would only repeat a cell's
        // identical write.)
        const auto* flags = reinterpret_cast<const u8*>(b[1].addr);
        const auto* A = reinterpret_cast<const float*>(b[2].addr);
        const auto* P = reinterpret_cast<const float*>(b[3].addr);
        auto* Q = reinterpret_cast<float*>(b[4].addr);
        const bool on = mode == Mode::On;
        for (u32 z = 1; z + 1 < nz; ++z) {
            for (u32 y = 1; y + 1 < ny; ++y) {
                const u32 row = nx * (y + ny * z);
                for (u32 x = 1; x + 1 < nx; ++x) {
                    const u32 c = row + x;
                    if (flags[c] != 1) {
                        continue;
                    }
                    float q = A[c * 4 + kDiag] * P[c] + A[(c - 1) * 4 + kPlusX] * P[c - 1];
                    q = A[c * 4 + kPlusX] * P[c + 1] + q;
                    q = A[(c - nx) * 4 + kPlusY] * P[c - nx] + q;
                    q = A[c * 4 + kPlusY] * P[c + nx] + q;
                    q = A[(c - nxny) * 4 + kPlusZ] * P[c - nxny] + q;
                    q = A[c * 4 + kPlusZ] * P[c + nxny] + q;
                    if (c >= limit) {
                        continue;
                    }
                    if (on) {
                        Q[c] = q;
                    } else {
                        Store(mode, b[4].addr + u64{c} * 4, q);
                    }
                    ++values;
                }
            }
        }
    } else {
        ForEachCell(program, n, nx, ny, nz, cell);
    }

    Finish(kSolverMultiply, t0, copy0, values);
    return mode == Mode::On;
}

// cs d3f1bde48a49461c, the face average: per cell of an nx x ny x nz grid, the mean of its two faces
// along one axis, out[c] = (in[f] + in[f + one step along the axis]) * 0.5, from a face grid of
// in_nx x in_ny x .. (one larger along the axis). Bindings: 0 the header (dwords 0-6: cells, the axis
// 0/1/2, nx, ny, nz, in_nx, in_ny), 1 the faces, 2 the cells; flat user data dword 10: the limit. Every
// cell inside the grid, the border included.
bool RunFaceAverage(const Shader::Info& cs, const AmdGpu::ComputeProgram& program,
                    Rasterizer& rasterizer, Mode mode) {
    std::array<View, 3> b{};
    if (!Bind(cs, program, kFaceAverage, 2, 11, b)) {
        return false;
    }
    const auto t0 = std::chrono::steady_clock::now();
    const double copy0 = g_window.copy_us;
    EnsureCurrent(rasterizer, b[0].addr, std::min<u64>(b[0].size, 7 * 4));
    const u32 cells = b[0].Ld(0);
    const u32 axis = b[0].Ld(1);
    const u32 nx = b[0].Ld(2), ny = b[0].Ld(3), nz = b[0].Ld(4);
    const u32 in_nx = b[0].Ld(5), in_ny = b[0].Ld(6);
    const u32 limit = cs.FlatUserData()[10];
    const u32 n = std::min<u64>(cells, u64{MaxThreadIndex(program)} + 1);

    EnsureCurrent(rasterizer, b[1].addr, b[1].size);
    const u64 out_bytes = std::min<u64>(b[2].size, u64{n} * 4);
    EnsureCurrent(rasterizer, b[2].addr, out_bytes);
    if (mode == Mode::On) {
        PrepareWrite(rasterizer, b[2].addr, out_bytes);
    }

    const u32 dx = axis == 0, dy = axis == 1, dz = axis == 2;
    const auto face = [&](u32 x, u32 y, u32 z) { return b[1].LdF(x + in_nx * (y + in_ny * z)); };

    u64 values = 0;
    const auto cell = [&](u32 idx, u32 x, u32 y, u32 z) {
        if (idx >= cells || x >= nx || y >= ny || z >= nz) {
            return;
        }
        const float mean = (face(x, y, z) + face(x + dx, y + dy, z + dz)) * 0.5f;
        const u32 c = x + nx * (y + ny * z);
        if (c >= limit || !b[2].In(c)) {
            return;
        }
        Store(mode, b[2].addr + u64{c} * 4, mean);
        ++values;
    };

    // The largest face index read; the index grows with x, y and z, so it bounds them all.
    const u64 grid = u64{nx} * ny * nz;
    const u64 last_face =
        (u64{nx} - 1 + dx) + u64{in_nx} * ((u64{ny} - 1 + dy) + u64{in_ny} * (u64{nz} - 1 + dz));
    if (CoversGrid(program, n, nx, ny, nz) && Holds(b[1], (last_face + 1) * 4) &&
        Holds(b[2], grid * 4)) {
        // Every read and write is inside the buffers (no u32 index wraps): plain rows.
        const auto* in = reinterpret_cast<const float*>(b[1].addr);
        auto* out = reinterpret_cast<float*>(b[2].addr);
        const bool on = mode == Mode::On;
        for (u32 z = 0; z < nz; ++z) {
            for (u32 y = 0; y < ny; ++y) {
                const u32 out_row = nx * (y + ny * z);
                const u32 in_row = in_nx * (y + in_ny * z);
                const u32 next_row = dx + in_nx * ((y + dy) + in_ny * (z + dz));
                for (u32 x = 0; x < nx; ++x) {
                    const u32 c = out_row + x;
                    const float mean = (in[in_row + x] + in[next_row + x]) * 0.5f;
                    if (c >= limit) {
                        continue;
                    }
                    if (on) {
                        out[c] = mean;
                    } else {
                        Store(mode, b[2].addr + u64{c} * 4, mean);
                    }
                    ++values;
                }
            }
        }
    } else {
        ForEachCell(program, n, nx, ny, nz, cell);
    }

    Finish(kFaceAverage, t0, copy0, values);
    return mode == Mode::On;
}

// min(a, b) as the shader's FMin rounds it here: a NaN operand gives the other one; equal values (+0
// and -0) give the first (checked bit for bit in check mode).
float ShaderMin(float a, float b) {
    if (a != a) {
        return b;
    }
    if (b != b) {
        return a;
    }
    return b < a ? b : a;
}

// cs 8e534fb4593c4c58, the grid update: for each cell i below the count, of two grids a and b,
//   b[i] = k2 a[i] + (k1 + b[i]),   a[i] = a[i] - min(a[i], 2.92 a[i]^4)
// (a decay that grows with the fourth power; a negative a goes to 0). Bindings: 0 the header (dwords
// 0-2: count, k1, k2 as floats), 1 a, 2 b; flat user data dwords 6 and 10: b's and a's limits.
//
// The menu's fire sliders (Display > Fire and wind; bbport_settings.h fire_*) apply here, before the step, once per
// simulation step. Four are the game's own fluid settings (RFluidSettings, pointer 0x132d9e8; the names are the
// game's): FlipDT, FireLife, FireDensity, FireAlpha, each the game's value times the slider. Flame rise and cooling
// multiply k2 and the 2.92 below. The wind is a sideways push on the fire simulation's u grid, in this step because
// here the CPU jobs wait for it, and it counts like the buoyancy on the v grid. All at 1 (wind 0): nothing changes.
struct FireTune {
    float rise = 1.0f, cooling = 1.0f, wind = 0.0f;
};
template <typename T>
T GuestRead(u64 address) {
    T value;
    std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(T));
    return value;
}
FireTune ApplyFireSettings() {
    const auto& s = Lbp3Settings::Get();
    const bool on = s.fire_tuning;
    const auto pick = [on](const std::atomic<float>& v, float off) { return on ? v.load() : off; };
    const FireTune tune{pick(s.fire_rise, 1.0f), pick(s.fire_cooling, 1.0f), pick(s.fire_wind, 0.0f)};
    enum { Dt, Life, Density, Alpha, Fields };
    constexpr u32 offsets[Fields] = {0x4ac, 0x2f0, 0x2f4, 0x304}; // Life is an integer
    const float scale[Fields] = {pick(s.fire_speed, 1.0f), pick(s.fire_length, 1.0f), pick(s.fire_amount, 1.0f),
                                 pick(s.fire_brightness, 1.0f)};
    static u64 object = 0;
    static u32 original[Fields]{}, written[Fields]{};
    static bool usable = false;
    const u64 base = lbppc_game_base();
    const u64 now = base ? GuestRead<u64>(base + 0x132d9e8) : 0;
    if (now < 0x10000) {
        return tune;
    }
    if (now != object) { // the first step, or the game loaded the settings again
        object = now;
        for (u32 i = 0; i < Fields; ++i) {
            original[i] = written[i] = GuestRead<u32>(now + offsets[i]);
        }
        const float dt = std::bit_cast<float>(original[Dt]);
        const float density = std::bit_cast<float>(original[Density]), alpha = std::bit_cast<float>(original[Alpha]);
        const s32 life = s32(original[Life]);
        usable = dt > 0.0005f && dt < 0.1f && life > 0 && life < 10000 && density > 0.0f && density < 1e6f &&
                 alpha > 0.0f && alpha < 1e6f;
        if (!usable) {
            std::printf("Fire settings: the game's values are not as expected (FlipDT %.6f FireLife %d FireDensity %.4f "
                        "FireAlpha %.4f): speed, length, amount and brightness left alone\n", dt, life, density, alpha);
        }
    }
    if (usable) {
        for (u32 i = 0; i < Fields; ++i) {
            const u32 current = GuestRead<u32>(now + offsets[i]);
            if (current != written[i]) { // the game changed it: its new value counts
                original[i] = current;
            }
            u32 value = original[i];
            if (scale[i] != 1.0f) {
                // The game puts twice the life in 8 bits of a particle, so it stops at 127.
                value = i == Life ? u32(std::clamp(s32(float(s32(original[i])) * scale[i] + 0.5f), 1,
                                                   std::max(127, s32(original[i]))))
                                  : std::bit_cast<u32>(std::bit_cast<float>(original[i]) * scale[i]);
            }
            if (value != current) {
                std::memcpy(reinterpret_cast<void*>(now + offsets[i]), &value, sizeof(value));
            }
            written[i] = value;
        }
    }
    return tune;
}
// The fire simulation's u grid (0x133b460[0]: +0x54 cells, +0x60 u, +0xa0 v), when `v` is its v grid.
void PushFire(Rasterizer& rasterizer, VAddr v, float push) {
    const u64 base = lbppc_game_base();
    const u64 sims = base ? GuestRead<u64>(base + 0x133b460) : 0;
    const u64 sim = sims >= 0x10000 ? GuestRead<u64>(sims) : 0;
    if (sim < 0x10000 || GuestRead<u64>(sim + 0xa0) != v) {
        return;
    }
    const u64 u = GuestRead<u64>(sim + 0x60);
    const u32 cells = GuestRead<u32>(sim + 0x54);
    if (u < 0x10000 || cells == 0 || cells > 0x10000) {
        return;
    }
    EnsureCurrent(rasterizer, u, u64{cells} * 4);
    PrepareWrite(rasterizer, u, u64{cells} * 4);
    auto* grid = reinterpret_cast<float*>(u);
    for (u32 i = 0; i < cells; ++i) {
        grid[i] += push;
    }
}

bool RunGridUpdate(const Shader::Info& cs, const AmdGpu::ComputeProgram& program,
                   Rasterizer& rasterizer, Mode mode) {
    std::array<View, 3> b{};
    if (!Bind(cs, program, kGridUpdate, 1, 11, b)) {
        return false;
    }
    const auto t0 = std::chrono::steady_clock::now();
    const double copy0 = g_window.copy_us;
    EnsureCurrent(rasterizer, b[0].addr, std::min<u64>(b[0].size, 3 * 4));
    const u32 count = b[0].Ld(0);
    const FireTune tune = mode == Mode::On ? ApplyFireSettings() : FireTune{};
    const float k1 = b[0].LdF(1), k2 = b[0].LdF(2) * tune.rise;
    const u32 limit_b = cs.FlatUserData()[6], limit_a = cs.FlatUserData()[10];
    const u32 n = std::min<u64>(count, u64{MaxThreadIndex(program)} + 1);
    const View& ga = b[1];
    const View& gb = b[2];
    const float decay = std::bit_cast<float>(0x403AE148u) * tune.cooling; // 2.92f
    if (tune.wind != 0.0f) {
        PushFire(rasterizer, gb.addr, tune.wind * std::abs(k1)); // k1: one step of gravity
    }

    for (const u32 slot : {1u, 2u}) {
        const u64 bytes = std::min<u64>(b[slot].size, u64{n} * 4);
        EnsureCurrent(rasterizer, b[slot].addr, bytes);
        if (mode == Mode::On) {
            PrepareWrite(rasterizer, b[slot].addr, bytes);
        }
    }

    u64 values = 0;
    if (program.dim_y == 1 && program.dim_z == 1 && Holds(ga, u64{n} * 4) && Holds(gb, u64{n} * 4)) {
        // A 1-D dispatch: threads 0..n-1 are cells 0..n-1, all inside both grids. Plain loops.
        auto* A = reinterpret_cast<float*>(ga.addr);
        auto* B = reinterpret_cast<float*>(gb.addr);
        const bool on = mode == Mode::On;
        for (u32 i = 0; i < n; ++i) {
            const float a = A[i];
            const float new_b = k2 * a + (k1 + B[i]);
            const float a2 = a * a;
            const float new_a = a - ShaderMin(a, decay * (a2 * a2));
            if (on) {
                if (i < limit_b) {
                    B[i] = new_b;
                    ++values;
                }
                if (i < limit_a) {
                    A[i] = new_a;
                    ++values;
                }
            } else {
                if (i < limit_b) {
                    Store(mode, gb.addr + u64{i} * 4, new_b);
                    ++values;
                }
                if (i < limit_a) {
                    Store(mode, ga.addr + u64{i} * 4, new_a);
                    ++values;
                }
            }
        }
    } else {
        for (u32 wz = 0; wz < program.dim_z; ++wz) {
            for (u32 wy = 0; wy < program.dim_y; ++wy) {
                for (u32 wx = 0; wx < program.dim_x; ++wx) {
                    for (u32 lx = 0; lx < 64; ++lx) {
                        const u32 i = ThreadIndex(wx, wy, wz, lx);
                        if (i >= count) {
                            continue;
                        }
                        const float a = ga.LdF(i);
                        const float new_b = k2 * a + (k1 + gb.LdF(i));
                        if (i < limit_b && gb.In(i)) {
                            Store(mode, gb.addr + u64{i} * 4, new_b);
                            ++values;
                        }
                        const float a2 = a * a;
                        const float new_a = a - ShaderMin(a, decay * (a2 * a2));
                        if (i < limit_a && ga.In(i)) {
                            Store(mode, ga.addr + u64{i} * 4, new_a);
                            ++values;
                        }
                    }
                }
            }
        }
    }

    Finish(kGridUpdate, t0, copy0, values);
    return mode == Mode::On;
}

const u64* FindStep(u64 pgm_hash) {
    const auto it = std::find(kStepHashes.begin(), kStepHashes.end(), pgm_hash);
    return it == kStepHashes.end() ? nullptr : &*it;
}

std::atomic<std::chrono::steady_clock::rep> g_last_step{0};

} // namespace

bool Active() {
    const std::chrono::steady_clock::duration last{g_last_step.load(std::memory_order_relaxed)};
    return last.count() != 0 &&
           std::chrono::steady_clock::now().time_since_epoch() - last < std::chrono::seconds(1);
}

bool Run(const Shader::Info& cs, const AmdGpu::ComputeProgram& program, Rasterizer& rasterizer) {
    const u64* found = FindStep(cs.pgm_hash);
    if (!found) {
        return false;
    }
    g_last_step.store(std::chrono::steady_clock::now().time_since_epoch().count(),
                      std::memory_order_relaxed);
    const Mode mode = GetMode();
    const Step step = static_cast<Step>(found - kStepHashes.data());
    if (mode == Mode::Off || !StepEnabled(step)) {
        return false;
    }
    BeginWindow();
    t_expect.clear();
    t_expect_step = step;
    switch (step) {
    case kGridToParticle:
    case kGridToParticleSet:
        return RunGridToParticle(step, cs, program, rasterizer, mode);
    case kSolverClear:
        return RunSolverClear(cs, program, rasterizer, mode);
    case kSolverMultiply:
        return RunSolverMultiply(cs, program, rasterizer, mode);
    case kFaceAverage:
        return RunFaceAverage(cs, program, rasterizer, mode);
    case kGridUpdate:
        return RunGridUpdate(cs, program, rasterizer, mode);
    default:
        return false;
    }
}

bool CheckWanted(u64 pgm_hash) {
    const u64* found = FindStep(pgm_hash);
    if (!found || GetMode() != Mode::Check) {
        return false;
    }
    return StepEnabled(static_cast<Step>(found - kStepHashes.data()));
}

void CheckAfterDispatch(Runtime& runtime, Scheduler& scheduler,
                        std::span<const WrittenBinding> written) {
    std::vector<Expect> expect = std::move(t_expect);
    t_expect.clear();
    const Step step = t_expect_step;
    if (expect.empty()) {
        return;
    }
    // The written bindings, copied after the dispatch (GPU order) into one host allocation.
    struct Slot {
        VAddr address;
        u64 size;
        u64 at; // offset in the staging allocation
    };
    std::vector<Slot> slots;
    u64 total = 0;
    for (const auto& w : written) {
        if (!w.buffer || w.size == 0) {
            continue;
        }
        slots.push_back({w.address, w.size, total});
        total += (w.size + 63) & ~u64{63};
    }
    if (total == 0) {
        return;
    }
    auto& pool = runtime.GetStagingPool();
    const auto staging = pool.Request(total, VideoCore::MemoryType::HostCached, 64, true);
    for (size_t i = 0, s = 0; i < written.size(); ++i) {
        const auto& w = written[i];
        if (!w.buffer || w.size == 0) {
            continue;
        }
        const vk::BufferCopy copy{
            .srcOffset = w.offset, .dstOffset = staging.offset + slots[s++].at, .size = w.size};
        runtime.CopyBuffer(w.buffer, staging.buffer, std::span<const vk::BufferCopy>(&copy, 1));
    }
    scheduler.DeferOperation([staging, slots = std::move(slots), expect = std::move(expect), step,
                              &pool] {
        staging.Invalidate();
        u64 compared = 0, different = 0;
        u32 max_ulp = 0;
        for (const auto& e : expect) {
            const auto slot = std::find_if(slots.begin(), slots.end(), [&](const Slot& s) {
                return e.addr >= s.address && e.addr + 4 <= s.address + s.size;
            });
            if (slot == slots.end()) {
                continue;
            }
            u32 gpu;
            std::memcpy(&gpu, staging.mapped + slot->at + (e.addr - slot->address), sizeof(gpu));
            ++compared;
            if (gpu == e.bits) {
                continue;
            }
            ++different;
            const s64 ulp = static_cast<s64>(static_cast<s32>(gpu)) - static_cast<s32>(e.bits);
            max_ulp = std::max<u32>(
                max_ulp, static_cast<u32>(std::min<s64>(ulp < 0 ? -ulp : ulp, 0xffffffff)));
            std::scoped_lock lock{g_check.mutex};
            if (g_check.lines < 20) {
                ++g_check.lines;
                std::printf("Fluid steps: %s different at %llx: GPU %08x (%g), CPU %08x (%g)\n",
                            kStepNames[step], static_cast<unsigned long long>(e.addr), gpu,
                            std::bit_cast<float>(gpu), e.bits, std::bit_cast<float>(e.bits));
            }
        }
        {
            std::scoped_lock lock{g_check.mutex};
            g_check.compared[step] += compared;
            g_check.different[step] += different;
            g_check.max_ulp[step] = std::max(g_check.max_ulp[step], max_ulp);
        }
        pool.FreeDeferred(staging);
    });
}

} // namespace Vulkan::FluidCpu
