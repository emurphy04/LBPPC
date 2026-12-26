// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <mutex>
#include <unordered_set>
#include <set>
#include <tuple>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <xxhash.h>
#include <cstring>    // lbp3 F83
#include <format>     // lbp3 F83
#include <filesystem> // lbp3 F83
#include "video_core/renderer_vulkan/ui_composition.h"
#include "video_core/renderer_vulkan/scene_profile.h"
#include "lbp3_settings.h"
#include "lbp3_toggles.h"
#include "lbp3_drawdiff.h"
#include "video_core/renderer_vulkan/vk_frame_capture.h"
#include "common/hash.h"
#include "common/debug.h"
#include "core/debug_state.h"
#include "core/emulator_settings.h"
#include "core/memory.h"
#include "shader_recompiler/resource.h"
#include "shader_recompiler/runtime_info.h"
#include "video_core/amdgpu/liverpool.h"
#include "video_core/amdgpu/pm4_cmds.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/buffer_cache/buffer_cache.h"
#include "video_core/buffer_cache/lbppc_drawpos.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"
#include "video_core/renderer_vulkan/vk_depth_stencil_state.h"
#include "video_core/renderer_vulkan/vk_indirect_guard.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "shader_recompiler/frontend/render_scale.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"
#include "video_core/renderer_vulkan/vk_gpu_profiler.h"
#include "lbp3_threads.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_shader_hle.h"
#include "video_core/renderer_vulkan/lbppc_fluid_cpu.h"
#include "video_core/texture_cache/image_view.h"
#include "video_core/texture_cache/texture_cache.h"
#include <vk_mem_alloc.h> // lbp3 F83 pass dumps (after vk_common)
#include <unordered_map>    // lbp3 F83 CBLOG
#include "lbp3_f83_scan.h" // lbp3 F83 SCAN

namespace Libraries::VideoOut { extern std::atomic<bool> g_lbp3_timed_flips; } // lbp3: F96, driver.cpp: variable rate above 60 fixed

extern std::atomic<int> lbppc_particle_depth; // amdgpu/liverpool.cpp (diagnostics, #43)
extern std::vector<std::string> lbppc_marker_names; // amdgpu/liverpool.cpp (LBPPC_UI_TRACE)
extern std::atomic<u64> lbppc_particle_draws[2];
extern std::atomic<int> lbppc_pass_depth; // amdgpu/liverpool.cpp (LBPPC_PASS_LOG diagnostics)
extern "C" void lbppc_read_trap_set(uint64_t address, uint64_t size); // probe.c (diagnostics, #43)
// LBPPC_VOLUME_READERS (#43): the linear 64x32x16 volume's memory, for its buffer readers.
static VAddr lbppc_volume_reader_range[2] = {};
// LBPPC_BUFFER_RANGE=address:size (#43): each program binding a buffer or image over that guest range is named
// once per program and slot (the fluid sim's grids: is any of them GPU-written?).
static bool LbppcBufferRangeHit(VAddr base, u64 size) {
    static const std::pair<VAddr, VAddr> range = [] {
        const char* env = std::getenv("LBPPC_BUFFER_RANGE");
        if (!env) return std::pair<VAddr, VAddr>{0, 0};
        char* end;
        const VAddr lo = std::strtoull(env, &end, 0);
        const u64 n = *end == ':' ? std::strtoull(end + 1, nullptr, 0) : 0;
        return std::pair<VAddr, VAddr>{lo, lo + n};
    }();
    return range.first && base && base < range.second && base + size > range.first;
}
static std::atomic<u64> lbppc_pass_draws[2]{}; // draws issued in the logged passes, and recorded

void F111AddPsWatch(u64 address); // lbp3 F111 (gnmdriver.cpp)
namespace Vulkan {
extern std::atomic<u64> g_f111_wait_until_frame; // lbp3 F111 THUMBWAIT (vk_pipeline_cache.cpp)

// lbppc diagnostics (#43): LBPPC_DISPATCH_LOG=1 names each compute program's buffers ('b') and images ('i')
// once per (program, slot, address): address, size (or width x height x depth), written; and every 10 s the
// dispatches of each program since the last summary. Numbers only.
static bool DispatchLogEnabled() {
    static const bool enabled = std::getenv("LBPPC_DISPATCH_LOG") != nullptr;
    return enabled;
}
static void DispatchLogResource(u64 hash, char kind, u32 slot, VAddr address, u64 size, bool written,
                                u32 extra) {
    static std::mutex mutex;
    static std::set<std::tuple<u64, char, u32, VAddr>> said;
    static std::map<u64, u32> per_program;
    std::scoped_lock lock{mutex};
    if (per_program[hash] >= 48 || !said.emplace(hash, kind, slot, address).second) {
        return;
    }
    ++per_program[hash];
    std::printf("Dispatch log: %016llx %c%u at %#llx size %#llx written %d extra %#x\n",
                (unsigned long long)hash, kind, slot, (unsigned long long)address,
                (unsigned long long)size, int(written), extra);
}
static void DispatchLogCount(u64 hash, u32 x, u32 y, u32 z) {
    static std::mutex mutex;
    static std::map<u64, std::pair<u64, u32>> counts;
    static auto window = std::chrono::steady_clock::now();
    std::scoped_lock lock{mutex};
    auto& entry = counts[hash];
    ++entry.first;
    entry.second = x * y * z;
    const auto now = std::chrono::steady_clock::now();
    if (now - window < std::chrono::seconds(10)) {
        return;
    }
    window = now;
    std::string line = "Dispatch log: 10 s:";
    for (auto& [h, c] : counts) {
        if (c.first) {
            char part[64];
            std::snprintf(part, sizeof(part), " %016llx x%llu (%u groups)", (unsigned long long)h,
                          (unsigned long long)c.first, c.second);
            line += part;
            c.first = 0;
        }
    }
    std::puts(line.c_str());
}

// lbppc diagnostics (#43): LBPPC_GAS_STATS=<hash>[,<hash>...] (16 or fewer leading hex digits of compute program
// hashes): every LBPPC_GAS_STATS_EVERY-th dispatch (default 32) of each listed program, each of its buffer bindings
// is copied to host memory after the dispatch, in GPU order, without touching guest memory. One line per slot when
// the copy lands: dispatch index of that program, slot, address, buffer format, float count, mean, mean abs,
// non-finite, denormal and zero counts, and a hash of the bytes (exact comparison between GPUs). Numbers only.
struct LbppcGasBinding {
    u32 slot;
    VAddr address;
    const VideoCore::Buffer* buffer;
    u64 offset;
    u64 size;
    bool written;
    u32 dfmt, nfmt;
    u64 guest_hash, guest_zero; // guest memory over the binding when it was bound (before the dispatch)
};
static thread_local bool lbppc_gas_collect = false;
static thread_local std::vector<LbppcGasBinding> lbppc_gas_bindings;
static bool LbppcGasSample(u64 hash, u64& index) {
    static const std::vector<std::pair<u64, u32>> wanted = [] {
        std::vector<std::pair<u64, u32>> list;
        for (const char* c = std::getenv("LBPPC_GAS_STATS"); c && *c;) {
            const char* start = c;
            char* end;
            const u64 value = std::strtoull(c, &end, 16);
            const u32 digits = u32(end - start);
            if (digits == 0 || digits > 16) break;
            list.emplace_back(value << (64 - 4 * digits), 4 * digits);
            c = *end == ',' ? end + 1 : end;
            if (*end != ',') break;
        }
        return list;
    }();
    if (wanted.empty()) return false;
    static const u64 every = [] {
        const char* env = std::getenv("LBPPC_GAS_STATS_EVERY");
        const u64 n = env ? std::strtoull(env, nullptr, 0) : 32;
        return n ? n : 1;
    }();
    // LBPPC_GAS_STATS_MAX=n: only dispatch indices below n are sampled.
    static const u64 max_index = [] {
        const char* env = std::getenv("LBPPC_GAS_STATS_MAX");
        return env ? std::strtoull(env, nullptr, 0) : ~0ull;
    }();
    static std::mutex mutex;
    static std::map<u64, u64> counts;
    for (const auto& [prefix, bits] : wanted) {
        if ((hash >> (64 - bits)) == (prefix >> (64 - bits))) {
            std::scoped_lock lock{mutex};
            index = counts[hash]++;
            return index < max_index && index % every == 0;
        }
    }
    return false;
}
static void LbppcGasReadback(Runtime& runtime, Scheduler& scheduler, u64 hash, u64 index, u32 groups) {
    auto& pool = runtime.GetStagingPool();
    std::vector<std::pair<LbppcGasBinding, u64>> slots; // binding, offset in the staging allocation
    u64 total = 0;
    for (const auto& b : lbppc_gas_bindings) {
        if (!b.buffer || b.size == 0) continue;
        slots.emplace_back(b, total);
        total += (b.size + 63) & ~u64(63);
    }
    lbppc_gas_bindings.clear();
    if (total == 0) return;
    const auto staging = pool.Request(total, VideoCore::MemoryType::HostCached, 64, true);
    for (const auto& [b, at] : slots) {
        const vk::BufferCopy copy{.srcOffset = b.offset, .dstOffset = staging.offset + at, .size = b.size};
        runtime.CopyBuffer(b.buffer, staging.buffer, std::span<const vk::BufferCopy>(&copy, 1));
    }
    scheduler.DeferOperation([staging, slots = std::move(slots), hash, index, groups, &pool] {
        staging.Invalidate();
        for (const auto& [b, at] : slots) {
            const u8* bytes = staging.mapped + at;
            const u64 count = b.size / 4;
            double sum = 0, abs_sum = 0;
            u64 nonfinite = 0, denormal = 0, zero = 0;
            for (u64 i = 0; i < count; ++i) {
                u32 bits;
                std::memcpy(&bits, bytes + i * 4, 4);
                const u32 exponent = (bits >> 23) & 0xff;
                if (exponent == 0xff) {
                    ++nonfinite;
                    continue;
                }
                if (exponent == 0) {
                    if (bits & 0x7fffff) ++denormal; else ++zero;
                }
                float f;
                std::memcpy(&f, &bits, 4);
                sum += f;
                abs_sum += std::fabs(f);
            }
            const u64 finite = count - nonfinite;
            std::string words;
            // Mostly-zero slots (lists rather than grids?): the first four non-zero words and their indices.
            if (b.size > 64 && zero * 100 >= count * 99) {
                u32 shown = 0;
                for (u64 i = 0; i < count && shown < 4; ++i) {
                    u32 w;
                    std::memcpy(&w, bytes + i * 4, 4);
                    if (w & 0x7fffffff) {
                        words += fmt::format(" [{}]{:08x}", i, w);
                        ++shown;
                    }
                }
            }
            if (b.size <= 64) {
                for (u64 i = 0; i < count; ++i) {
                    u32 w;
                    std::memcpy(&w, bytes + i * 4, 4);
                    words += fmt::format(" {:08x}", w);
                }
            }
            std::printf("Gas stats: %016llx #%llu g%u b%u at %#llx w%d f%u/%u n%llu mean %.7g abs %.7g nf %llu "
                        "dn %llu z %llu h %016llx gh %016llx gz %llu%s\n",
                        (unsigned long long)hash, (unsigned long long)index, groups, b.slot,
                        (unsigned long long)b.address, int(b.written), b.dfmt, b.nfmt,
                        (unsigned long long)count, finite ? sum / double(finite) : 0.0,
                        finite ? abs_sum / double(finite) : 0.0, (unsigned long long)nonfinite,
                        (unsigned long long)denormal, (unsigned long long)zero,
                        (unsigned long long)XXH3_64bits(bytes, b.size), (unsigned long long)b.guest_hash,
                        (unsigned long long)b.guest_zero, words.c_str());
        }
        pool.FreeDeferred(staging);
    });
}

static Shader::PushData MakeUserData(const AmdGpu::Regs& regs) {
    // TODO(roamic): Add support for multiple viewports and geometry shaders when ViewportIndex
    // is encountered and implemented in the recompiler.
    Shader::PushData push_data{};
    push_data.xoffset = regs.viewport_control.xoffset_enable ? regs.viewports[0].xoffset : 0.f;
    push_data.xscale = regs.viewport_control.xscale_enable ? regs.viewports[0].xscale : 1.f;
    push_data.yoffset = regs.viewport_control.yoffset_enable ? regs.viewports[0].yoffset : 0.f;
    push_data.yscale = regs.viewport_control.yscale_enable ? regs.viewports[0].yscale : 1.f;
    return push_data;
}

Rasterizer::Rasterizer(const Instance& instance_, Scheduler& scheduler_, Runtime& runtime_,
                       AmdGpu::Liverpool* liverpool_)
    : instance{instance_}, scheduler{scheduler_}, runtime{runtime_}, page_manager{this},
      buffer_cache{instance, scheduler, runtime, liverpool_, texture_cache, page_manager},
      texture_cache{instance, scheduler, runtime, liverpool_, buffer_cache, page_manager},
      liverpool{liverpool_}, memory{Core::Memory::Instance()},
      pipeline_cache{instance, scheduler, liverpool, buffer_cache.GetSparsePageShift()},
      host_markers_enabled{EmulatorSettings.IsVkHostMarkersEnabled()},
      guest_markers_enabled{EmulatorSettings.IsVkGuestMarkersEnabled()} {
    // Before the rasterizer is bound: Liverpool enqueues buffers only once it sees it.
    draw_prep = std::make_unique<DrawPreparation>(pipeline_cache);
    scene_targets = std::make_unique<SceneTargets>(instance, scheduler, runtime, texture_cache);
    // Object motion first: it fixes the buffer addresses the motion shader variants embed.
    object_motion = std::make_unique<ObjectMotion>(instance, scheduler);
    camera_motion = std::make_unique<CameraMotion>(instance, scheduler, texture_cache, runtime);
    camera_motion->SetObjectMotion(object_motion.get());
    upscaler = std::make_unique<TemporalUpscaler>(instance, scheduler, texture_cache, runtime,
                                                  *camera_motion, *scene_targets);
    if (!EmulatorSettings.IsNullGPU()) {
        liverpool->BindRasterizer(this);
    }
    memory->SetRasterizer(this);

    GpuProfiler::Init(instance, scheduler);
    GpuFrameTime::Init(instance, scheduler);
    Crumbs::Init(instance);
    if (DrawPipeWanted()) {
        constant_ring = std::make_unique<ConstantRing>(instance, scheduler);
        draw_pipe = std::make_unique<DrawPipe>(&RunDrawPacket, this);
    }
    // lbp3: this thread joins the texture binding helper before it changes image state.
    runtime.SetImageAccessHook(&JoinBindHelper, this);
    scheduler.SetSubmitCallback([this](Vulkan::SubmitInfo& info) {
        runtime.FlushBarriers();
        buffer_cache.SubmitPendingArenaBinds(info);
    });
}

Rasterizer::~Rasterizer() = default;


// lbp3 F43 (Step A): where DrawRecord's time goes on the recording thread (LBP3_DRAWREC_PROF=1).
namespace {
const bool drec_prof_on = [] {
    const char* env = std::getenv("LBP3_DRAWREC_PROF");
    return env && env[0] == '1';
}();
struct DrawRecProf {
    u64 cycles[10]{};
    u64 draws = 0, last = 0, window_tsc = 0;
    std::chrono::steady_clock::time_point window{};
} drec;
} // namespace
#define DREC_START() if (drec_prof_on) { drec.last = __rdtsc(); ++drec.draws; }
#define DREC_MARK(i) if (drec_prof_on) { const u64 t_ = __rdtsc(); drec.cycles[i] += t_ - drec.last; drec.last = t_; }
static void DrawRecProfReport() {
    if (!drec_prof_on || (drec.draws & 1023) != 0) {
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    const u64 tsc = __rdtsc();
    if (drec.window_tsc == 0) {
        drec.window = now;
        drec.window_tsc = tsc;
        return;
    }
    const double seconds = std::chrono::duration<double>(now - drec.window).count();
    if (seconds < 5.0) {
        return;
    }
    const double per_us = (tsc - drec.window_tsc) / (seconds * 1e6);
    static constexpr const char* names[] = {"hooks", "renderstate", "bindres", "begin", "vtx/idx+barrier",
                                            "motion", "descriptors", "dynstate+begin", "record", "reset+kick"};
    double total = 0;
    for (const u64 c : drec.cycles) total += c;
    std::printf("DrawRec profile: %.0f draws/s, %.2f us/draw:", drec.draws / seconds,
                total / per_us / std::max<u64>(1, drec.draws));
    for (u32 i = 0; i < 10; ++i) {
        std::printf(" %s %.2f", names[i], drec.cycles[i] / per_us / std::max<u64>(1, drec.draws));
        drec.cycles[i] = 0;
    }
    std::printf("\n");
    drec.draws = 0;
    drec.window = now;
    drec.window_tsc = tsc;
}

inline const AmdGpu::Regs& Rasterizer::Regs() const {
    return stage_regs ? *stage_regs : liverpool->regs;
}

inline AmdGpu::CbDbExtent Rasterizer::CbExtent(u32 index) const {
    return stage_regs ? pipe_cb_extent[index] : liverpool->last_cb_extent[index];
}

inline const AmdGpu::ComputeProgram& Rasterizer::CsRegs() const {
    return stage_cs ? *stage_cs : liverpool->GetCsRegs();
}

inline AmdGpu::CbDbExtent Rasterizer::DbExtent() const {
    return stage_regs ? pipe_db_extent : liverpool->last_db_extent;
}

namespace {
/// magic_enum::enum_contains, from a table: it scans every enumerator (per texture per draw).
bool IsKnownFormat(AmdGpu::DataFormat data_fmt, AmdGpu::NumberFormat num_fmt) {
    static const auto tables = [] {
        std::pair<std::array<bool, 256>, std::array<bool, 256>> t{};
        for (const auto value : magic_enum::enum_values<AmdGpu::DataFormat>()) {
            if (static_cast<u32>(value) < 256) {
                t.first[static_cast<u32>(value)] = true;
            }
        }
        for (const auto value : magic_enum::enum_values<AmdGpu::NumberFormat>()) {
            if (static_cast<u32>(value) < 256) {
                t.second[static_cast<u32>(value)] = true;
            }
        }
        return t;
    }();
    const u32 d = static_cast<u32>(data_fmt), n = static_cast<u32>(num_fmt);
    return d < 256 && n < 256 && tables.first[d] && tables.second[n];
}
} // namespace

bool Rasterizer::FilterDraw() {
    const auto& regs = Regs();
    if (regs.color_control.mode == AmdGpu::ColorControl::OperationMode::EliminateFastClear) {
        // Clears the render target if FCE is launched before any draws
        EliminateFastClear();
        return false;
    }
    if (regs.color_control.mode == AmdGpu::ColorControl::OperationMode::FmaskDecompress) {
        // TODO: check for a valid MRT1 to promote the draw to the resolve pass.
        LOG_TRACE(Render_Vulkan, "FMask decompression pass skipped");
        ScopedMarkerInsert("FmaskDecompress");
        EliminateFastClear();
        return false;
    }
    if (regs.color_control.mode == AmdGpu::ColorControl::OperationMode::Resolve) {
        LOG_TRACE(Render_Vulkan, "Resolve pass");
        Resolve();
        return false;
    }
    if (regs.primitive_type == AmdGpu::PrimitiveType::None) {
        LOG_TRACE(Render_Vulkan, "Primitive type 'None' skipped");
        ScopedMarkerInsert("PrimitiveTypeNone");
        return false;
    }

    const bool cb_disabled =
        regs.color_control.mode == AmdGpu::ColorControl::OperationMode::Disable;
    const auto depth_copy =
        regs.depth_render_override.force_z_dirty && regs.depth_render_override.force_z_valid &&
        regs.depth_buffer.DepthValid() && regs.depth_buffer.DepthWriteValid() &&
        regs.depth_buffer.DepthAddress() != regs.depth_buffer.DepthWriteAddress();
    const auto stencil_copy =
        regs.depth_render_override.force_stencil_dirty &&
        regs.depth_render_override.force_stencil_valid && regs.depth_buffer.StencilValid() &&
        regs.depth_buffer.StencilWriteValid() &&
        regs.depth_buffer.StencilAddress() != regs.depth_buffer.StencilWriteAddress();
    if (cb_disabled && (depth_copy || stencil_copy)) {
        // Games may disable color buffer and enable force depth/stencil dirty and valid to
        // do a copy from one depth-stencil surface to another, without a pixel shader.
        // We need to detect this case and perform the copy, otherwise it will have no effect.
        LOG_TRACE(Render_Vulkan, "Performing depth-stencil override copy");
        DepthStencilCopy(depth_copy, stencil_copy);
        return false;
    }

    return true;
}

template <typename... Parts>
VideoCore::ImageId Rasterizer::FindTargetMemoized(VideoCore::TextureCache::ImageDesc& desc,
                                                  LastTarget& last, auto&& make_desc,
                                                  const Parts&... parts) {
    static_assert((sizeof(Parts) + ...) <= 256, "target memo key too large");
    std::array<u8, 256> key{};
    u32 key_size = 0;
    const auto append = [&](const auto& part) {
        std::memcpy(key.data() + key_size, &part, sizeof(part));
        key_size += sizeof(part);
    };
    (append(parts), ...);
    const u64 generation = texture_cache.RegistryGeneration();
    const bool memo_enabled = !Lbp3Toggle::Disabled(Lbp3Toggle::TextureBindingMemo);
    if (memo_enabled && last.generation == generation && last.key_size == key_size &&
        std::memcmp(last.key.data(), key.data(), key_size) == 0) {
        texture_cache.MarkFound(last.image_id);
        return last.image_id;
    }
    const auto remember = [&](VideoCore::ImageId image_id) {
        last.key = key;
        last.key_size = key_size;
        last.generation = generation;
        last.image_id = image_id;
    };
    u64 hash = 0xCBF29CE484222325ull;
    for (u32 i = 0; i < key_size; i += 8) {
        u64 word;
        std::memcpy(&word, key.data() + i, 8);
        hash = (hash ^ word) * 0x100000001B3ull;
        hash ^= hash >> 29;
    }
    auto& memo = target_memo[hash % target_memo.size()];
    if (memo.generation == generation && memo.key_size == key_size &&
        std::memcmp(memo.key.data(), key.data(), key_size) == 0 && memo_enabled) {
        desc = memo.desc;
        texture_cache.MarkFound(memo.image_id);
        remember(memo.image_id);
        return memo.image_id;
    }
    make_desc();
    const VideoCore::ImageId image_id = texture_cache.FindImage(desc);
    if (generation == texture_cache.RegistryGeneration()) {
        memo.key = key;
        memo.key_size = key_size;
        memo.generation = generation;
        memo.image_id = image_id;
        memo.desc = desc;
        remember(image_id);
    } else {
        last.generation = ~0ULL;
    }
    return image_id;
}


namespace {
// lbp3 F42 diagnostics: LBP3_VPDUMP_HASH=<vs hash hex> prints every vertex-stage buffer of that shader (VPDUMP lines).
u64 VpDumpHash() {
    static const u64 h = [] { const char* e = std::getenv("LBP3_VPDUMP_HASH"); return e ? std::strtoull(e, nullptr, 16) : 0ull; }();
    return h;
}
void VpDump(u64 hash, u32 index, u64 addr, u64 size) {
    static u32 lines = 0;
    static bool big = false; // only draws whose first buffer starts with a large basis (the My Moon marker shell)
    const float* f = reinterpret_cast<const float*>(addr);
    if (index == 0) big = size >= 16 && (std::fabs(f[0]) > 5000.f || std::fabs(f[1]) > 5000.f || std::fabs(f[2]) > 5000.f);
    if (!big || lines++ > 400000) return;
    const u32 n = u32(std::min<u64>(size / 4, 64));
    std::printf("VPDUMP %016llx b%u addr %llx size %llu:", (unsigned long long)hash, index, (unsigned long long)addr,
                (unsigned long long)size);
    for (u32 i = 0; i < n; ++i) std::printf(" %g", f[i]);
    std::printf("\n");
}
} // namespace
void Rasterizer::PrepareRenderState(const GraphicsPipeline* pipeline) {
    // Prefetch render targets to handle overlaps with bound textures (e.g. mipgen)
    const auto& key = pipeline->GetGraphicsKey();
    const auto& regs = Regs();
    if (regs.color_control.degamma_enable) {
        LOG_WARNING(Render_Vulkan, "Color buffers require gamma correction");
    }

    const bool skip_cb_binding =
        regs.color_control.mode == AmdGpu::ColorControl::OperationMode::Disable;
    for (s32 cb = 0; cb < std::bit_width(key.mrt_mask); ++cb) {
        auto& [image_id, desc] = cb_descs[cb];
        const auto& col_buf = regs.color_buffers[cb];
        const u32 target_mask = regs.color_target_mask.GetMask(cb);
        if (skip_cb_binding || !col_buf || !target_mask || (key.mrt_mask & (1 << cb)) == 0) {
            image_id = {};
            continue;
        }
        const auto& hint = CbExtent(cb);
        const u32 tag = 1;
        image_id = bound_images.emplace_back(FindTargetMemoized(
            desc, last_targets[cb], [&] { std::construct_at(&desc, col_buf, hint); }, tag,
            col_buf, hint));
        auto& image = texture_cache.GetImage(image_id);
        image.binding.is_target = 1u;
    }

    if (GetEffectiveDepthStencilState(regs).needs_attachment) {
        const auto htile_address = regs.depth_htile_data_base.GetAddress();
        const auto& hint = DbExtent();
        auto& [image_id, desc] = db_desc;
        const u32 tag = 2;
        image_id = bound_images.emplace_back(FindTargetMemoized(
            desc, last_targets[AmdGpu::NUM_COLOR_BUFFERS],
            [&] {
                std::construct_at(&desc, regs.depth_buffer, regs.depth_view, regs.depth_control,
                                  htile_address, hint);
            },
            tag, regs.depth_buffer, regs.depth_view, regs.depth_control, htile_address, hint));
        auto& image = texture_cache.GetImage(image_id);
        image.binding.is_target = 1u;
    } else {
        db_desc.first = {};
    }
    // lbp3: the G-buffer pass (5+ color targets) holds the scene depth, and its constants the
    // main camera (shadow passes bind the same layout with the light's camera).
    gbuffer_draw = camera_motion->Enabled() && std::popcount(key.mrt_mask) >= 5 && db_desc.first;
    if (gbuffer_draw) {
        camera_motion->OnGBufferPass(db_desc.first);
    }
    // lbp3: game profiles (scene_profile.h): the camera vertex shaders name the scene targets.
    profile_camera_draw = false;
    // lbppc (M-R13): also with LBPPC's camera (LbpCamera) when a temporal upscaler names the scene targets by them.
    if (camera_motion->Enabled() && camera_motion->ProfileTargets() && db_desc.first) {
        const int role =
            SceneProfile::CameraRole(pipeline->GetStage(Shader::SwStage::Vertex).pgm_hash);
        profile_camera_draw = camera_motion->OnSceneDraw(role, cb_descs[0].first, db_desc.first);
        vp_log_draw = CameraMotion::LogAllViewProjections();
        profile_scene_seen |= camera_motion->SceneDepth(db_desc.first);
    }
    if (upscaler->Enabled() && cb_descs[0].first) {
        upscaler->OnColorTarget(cb_descs[0].first);
        if (const auto* ps = pipeline->GetStages()[u32(Shader::SwStage::Fragment)]) {
            upscaler->OnResolveTarget(ps->pgm_hash, cb_descs[0].first);
        }
    }
    // lbp3: scene color: a full-size RGBA16F target drawn with the scene depth.
    if (upscaler->Enabled() && db_desc.first && db_desc.first == camera_motion->Depth() &&
        cb_descs[0].first && std::popcount(key.mrt_mask) <= 2) {
        const auto& color = texture_cache.GetImage(cb_descs[0].first);
        const auto& depth = texture_cache.GetImage(db_desc.first);
        if (color.info.pixel_format == vk::Format::eR16G16B16A16Sfloat &&
            color.info.size.width == depth.info.size.width &&
            color.info.size.height == depth.info.size.height) {
            upscaler->OnSceneColor(cb_descs[0].first);
            // Blended geometry without depth writes (not full-screen passes): transparents and
            // effects start. Blended layers writing depth (decals, wet/blood ground) are
            // surfaces and stay in the history.
            if (regs.blend_control[0].enable && !regs.color_buffers[0].info.blend_bypass &&
                !regs.depth_control.depth_write_enable &&
                (regs.num_indices > 6 || regs.num_instances.NumInstances() > 1)) {
                upscaler->OnBlendedSceneDraw();
            } else if (regs.num_indices <= 6 && regs.num_instances.NumInstances() <= 1) {
                // A full-screen pass over the scene (the fog composite): the transparents are in.
                upscaler->OnSceneComposite();
            }
        }
    }
}

static std::pair<u32, u32> GetDrawOffsets(
    const AmdGpu::Regs& regs, const Shader::Info& info,
    const std::optional<Shader::Gcn::FetchShaderData>& fetch_shader) {
    u32 vertex_offset = regs.index_offset;
    u32 instance_offset = 0;
    if (fetch_shader) {
        if (vertex_offset == 0 && fetch_shader->vertex_offset_sgpr != -1) {
            vertex_offset = info.UserData()[fetch_shader->vertex_offset_sgpr];
        }
        if (fetch_shader->instance_offset_sgpr != -1) {
            instance_offset = info.UserData()[fetch_shader->instance_offset_sgpr];
        }
    }
    return {vertex_offset, instance_offset};
}

void Rasterizer::EliminateFastClear() {
    auto& col_buf = Regs().color_buffers[0];
    if (!col_buf || !col_buf.info.fast_clear) {
        return;
    }
    VideoCore::TextureCache::ImageDesc desc(col_buf, CbExtent(0));
    const auto image_id = texture_cache.FindImage(desc);
    const auto& image_view = texture_cache.FindRenderTarget(image_id, desc);
    if (!texture_cache.IsMetaCleared(col_buf.CmaskAddress(), col_buf.view.slice_start)) {
        return;
    }
    for (u32 slice = col_buf.view.slice_start; slice <= col_buf.view.slice_max; ++slice) {
        texture_cache.TouchMeta(col_buf.CmaskAddress(), slice, false);
    }
    auto& image = texture_cache.GetImage(image_id);
    const auto clear_value = LiverpoolToVK::ColorBufferClearValue(col_buf);

    ScopeMarkerBegin(fmt::format("EliminateFastClear:MRT={:#x}:M={:#x}", col_buf.Address(),
                                 col_buf.CmaskAddress()));
    runtime.ClearImage(&image, desc.view_info.range, clear_value);
    ScopeMarkerEnd();
}

// lbp3: two-stage draw pipeline (vk_draw_pipe.h). Packet layout, 8-byte aligned parts:
// DrawPacket, u16 block indices, u32 block words (RegDirty::BlockWords each), then per stage a
// PacketStage with its user data and flattened user data, then (verification) the full file.
namespace {
enum class PacketKind : u32 { Draw, Task, Dispatch, Special, Indirect, IndirectDispatch };
struct TaskPacket {
    PacketKind kind;
    u32 size;
    Rasterizer::OrderedTask task;
};
struct DrawPacket {
    PacketKind kind;
    const Pipeline* pipeline;
    const PreparedDraw* prepared;
    u32 index_offset;
    u8 is_indexed;
    u8 regs_reset;
    u16 num_blocks;
    u32 num_stages;
    u32 verify;
    std::array<AmdGpu::CbDbExtent, AmdGpu::NUM_COLOR_BUFFERS> cb_extent;
    AmdGpu::CbDbExtent db_extent;
    u64 ring_end; ///< constant ring position after this packet's copies
};
struct PacketStage {
    const Shader::Info* info;
    VAddr pgm_base;
    u32 ud_size;
    u32 flat_size;
    u32 num_ring;
    u32 pad;
};
constexpr u32 AlignPacket(u32 size) {
    return (size + 7) & ~7u;
}
u32 VerifyInterval() {
    static const u32 interval = [] {
        const char* env = std::getenv("LBP3_PIPE_VERIFY");
        return env ? static_cast<u32>(std::strtoul(env, nullptr, 10)) : 0u;
    }();
    return interval;
}
} // namespace

bool Rasterizer::DrawPipeWanted() {
    const char* env = std::getenv("LBP3_DRAW_PIPE");
    if (env && env[0]) {
        return env[0] == '1';
    }
    // Stage B spins while draws flow. Measured ahead with 16 threads (+19%) and with 4 cores /
    // 8 threads (taskset, Steam Deck-like: +18%).
    return Lbp3Threads::Available() >= 8;
}

bool Rasterizer::UseDrawPipe() const {
    return draw_pipe && !host_markers_enabled && !Lbp3Toggle::Disabled(Lbp3Toggle::DrawPipeline);
}

bool Rasterizer::OnStageA() const {
#ifdef _WIN32
    // lbp3 (Windows): libc++ compares std::thread::id through winpthreads' pthread_equal,
    // which asks the kernel (GetThreadId) for both threads: two system calls per check, many
    // per draw. The numeric thread id comes from the TEB.
    return static_cast<u32>(gettid()) == liverpool->GetGpuCommandProcessorThreadId();
#else
    return std::this_thread::get_id() == liverpool->GetGpuCommandProcessorThread();
#endif
}

namespace {
/// Stage A: cycles waited per drain site (LBP3_FRAME_STATS), keyed by function name and line.
std::unordered_map<const char*, std::unordered_map<u32, u64>> drain_sites;
} // namespace

void Rasterizer::DrainDrawPipe(u32 reason, u32 line, const char* function) {
    if (!draw_pipe || !OnStageA()) {
        return;
    }
    static const bool stats = std::getenv("LBP3_FRAME_STATS") != nullptr;
    if (!stats) {
        draw_pipe->Drain(reason);
        return;
    }
    const u64 before = draw_pipe->drain_cycles;
    draw_pipe->Drain(reason);
    if (const u64 waited = draw_pipe->drain_cycles - before) {
        drain_sites[function][line] += waited;
    }
}

bool Rasterizer::IsGpuSideThread() const {
    return OnStageA() || DrawPipe::OnStageB();
}

bool Rasterizer::IsGpuSideThreadId(u32 tid) const {
    // The userfaultfd thread handles the fault while the faulting thread waits: without locks
    // only if that thread owns the caches. The GPU command thread does not while the draw
    // recording thread may be running, so its faults take the locked path of guest threads.
    if (draw_pipe) {
        return tid == draw_pipe->StageBThreadId();
    }
    return tid == liverpool->GetGpuCommandProcessorThreadId();
}

void Rasterizer::NotePendingGpuWrite(VAddr address, u64 size) {
    if (!draw_pipe || !size) {
        return;
    }
    // Draws write the same buffers over and over: an entry for the range only moves on.
    const u64 position = draw_pipe->Head();
    const VAddr end = address + size;
    for (auto& write : pending_writes) {
        if (address <= write.end && write.begin <= end) {
            write.begin = std::min(write.begin, address);
            write.end = std::max(write.end, end);
            write.position = position;
            pending_min = std::min(pending_min, address);
            pending_max = std::max(pending_max, end);
            return;
        }
    }
    pending_writes.push_back({address, end, position});
    pending_min = std::min(pending_min, address);
    pending_max = std::max(pending_max, end);
}

bool Rasterizer::PendingWriteOverlaps(VAddr address, u64 size) {
    if (pending_writes.empty() || address >= pending_max || address + size <= pending_min) {
        return false;
    }
    // Now and then drop entries whose writes the recording thread has done: the bounds shrink.
    if ((++pending_checks & 63) == 0) {
        std::erase_if(pending_writes, [&](const PendingWrite& write) {
            return draw_pipe->Reached(write.position);
        });
        pending_min = ~VAddr{0};
        pending_max = 0;
        for (const auto& write : pending_writes) {
            pending_min = std::min(pending_min, write.begin);
            pending_max = std::max(pending_max, write.end);
        }
    }
    const VAddr end = address + size;
    for (const auto& write : pending_writes) {
        if (address < write.end && write.begin < end && !draw_pipe->Reached(write.position)) {
            return true;
        }
    }
    return false;
}

void Rasterizer::CollectRingBindings(const Shader::Info& stage, const PreparedDraw* prepared,
                           boost::container::static_vector<RingBinding, Shader::NUM_BUFFERS>& out) {
    const PreparedStage* prepared_stage = nullptr;
    if (prepared && !Lbp3Toggle::Disabled(Lbp3Toggle::PreparedResources)) {
        for (u32 i = 0; i < prepared->num_stages; ++i) {
            const auto& candidate = prepared->stages[i];
            if (&candidate.program->info == &stage &&
                candidate.num_buffers == stage.buffers.size()) {
                prepared_stage = &candidate;
                break;
            }
        }
    }
    const u64 alignment = std::max<u64>(instance.StorageMinAlignment(),
                                        instance.UniformMinAlignment());
    const auto copy = [&](u32 index, const void* source, VAddr address, u64 size) {
        const auto offset = constant_ring->Allocate(size, alignment);
        if (!offset) {
            return;
        }
        u8* dst = constant_ring->Data(*offset);
        if (source) {
            std::memcpy(dst, source, size);
        } else {
            memory->CopySparseMemory(address, dst, size);
            if (LbppcDrawPos::Enabled()) {
                LbppcDrawPos::ScanA(address, dst, size);
            }
        }
        constant_ring->Flush(*offset, size);
        out.push_back({index, static_cast<u32>(size), *offset, address});
    };
    for (u32 index = 0; index < stage.buffers.size(); ++index) {
        const auto& desc = stage.buffers[index];
        if (desc.IsSpecial()) {
            if (desc.buffer_type == Shader::BufferType::Flatbuf &&
                !stage.flattened_ud_buf.empty()) {
                copy(index, stage.flattened_ud_buf.data(), 0,
                     stage.flattened_ud_buf.size() * sizeof(u32));
            }
            continue;
        }
        const auto vsharp = prepared_stage ? prepared_stage->buffer_sharps[index]
                                           : desc.GetSharp(stage);
        const VAddr address = vsharp.base_address;
        if (address == 0 || vsharp.GetSize() == 0) {
            continue;
        }
        const u64 size = memory->ClampRangeSize(address, vsharp.GetSize());
        if (desc.is_written) {
            NotePendingGpuWrite(address, size);
            continue;
        }
        // The stream path of BufferCache::ObtainBuffer, taken here: small, read-only, not
        // written by the GPU (now or by work still queued for the recording thread).
        if (size == 0 || size > VideoCore::BufferCache::STREAM_THRESHOLD ||
            buffer_cache.IsRegionGpuModified(address, size) || PendingWriteOverlaps(address, size)) {
            continue;
        }
        copy(index, nullptr, address, size);
    }
}

void Rasterizer::PostDraw(const Pipeline* pipeline, const PreparedDraw* used_prepared,
                          bool is_indexed, u32 index_offset, const AmdGpu::ComputeProgram* cs,
                          const IndirectDraw* indirect) {
    auto& dirty = liverpool->pipe_dirty;
    if (!pipe_synced) {
        // Stage B has not run yet: its register copy starts as this one.
        pipe_regs = liverpool->regs;
        dirty.Clear();
        pipe_synced = true;
    }
    std::array<u16, AmdGpu::RegDirty::NumBlocks> blocks;
    u32 num_blocks = 0;
#ifdef __GLIBCXX__
    for (size_t block = dirty.blocks._Find_first(); block < dirty.blocks.size();
         block = dirty.blocks._Find_next(block)) {
        blocks[num_blocks++] = static_cast<u16>(block);
    }
#else
    if (dirty.blocks.any()) {
        for (size_t block = 0; block < dirty.blocks.size(); ++block) {
            if (dirty.blocks.test(block)) {
                blocks[num_blocks++] = static_cast<u16>(block);
            }
        }
    }
#endif
    const auto stages =
        pipeline ? pipeline->GetStages() : std::span<const Shader::Info* const>{};
    // Constants: copied here into the ring, the recording thread only binds them.
    thread_local std::array<boost::container::static_vector<RingBinding, Shader::NUM_BUFFERS>,
                            Shader::MaxStageTypes>
        rings;
    u32 num_stages = 0;
    u32 size = sizeof(DrawPacket) + AlignPacket(num_blocks * sizeof(u16)) +
               num_blocks * AmdGpu::RegDirty::BlockWords * sizeof(u32);
    for (const auto* stage : stages) {
        if (stage) {
            auto& ring = rings[num_stages];
            ring.clear();
            if (constant_ring && !Lbp3Toggle::Disabled(Lbp3Toggle::ConstantRing)) {
                CollectRingBindings(*stage, used_prepared, ring);
            }
            ++num_stages;
            size += sizeof(PacketStage) +
                    AlignPacket(u32(stage->user_data.size() + stage->flattened_ud_buf.size()) *
                                sizeof(u32)) +
                    u32(ring.size() * sizeof(RingBinding));
        }
    }
    if (cs) {
        size += AlignPacket(sizeof(AmdGpu::ComputeProgram));
    }
    if (indirect) {
        size += AlignPacket(sizeof(IndirectDraw));
    }
    const u32 interval = VerifyInterval();
    const bool verify = interval && (draw_pipe->packets % interval) == 0;
    if (verify) {
        size += sizeof(AmdGpu::Regs);
    }

    u8* out = draw_pipe->Begin(size);
    u8* const start = out;
    auto& packet = *reinterpret_cast<DrawPacket*>(out);
    packet.kind = cs         ? (indirect ? PacketKind::IndirectDispatch : PacketKind::Dispatch)
                  : indirect ? PacketKind::Indirect
                  : pipeline ? PacketKind::Draw
                             : PacketKind::Special;
    packet.pipeline = pipeline;
    packet.prepared = used_prepared;
    packet.index_offset = index_offset;
    packet.is_indexed = is_indexed;
    packet.regs_reset = dirty.reset;
    packet.num_blocks = static_cast<u16>(num_blocks);
    packet.num_stages = num_stages;
    packet.verify = verify;
    packet.cb_extent = liverpool->last_cb_extent;
    packet.db_extent = liverpool->last_db_extent;
    packet.ring_end = constant_ring ? constant_ring->Position() : 0;
    out += sizeof(DrawPacket);
    std::memcpy(out, blocks.data(), num_blocks * sizeof(u16));
    out += AlignPacket(num_blocks * sizeof(u16));
    for (u32 i = 0; i < num_blocks; ++i) {
        std::memcpy(out,
                    liverpool->regs.reg_array.data() + blocks[i] * AmdGpu::RegDirty::BlockWords,
                    AmdGpu::RegDirty::BlockWords * sizeof(u32));
        out += AmdGpu::RegDirty::BlockWords * sizeof(u32);
    }
    u32 stage_index = 0;
    for (const auto* stage : stages) {
        if (!stage) {
            continue;
        }
        const auto& ring = rings[stage_index++];
        auto& header = *reinterpret_cast<PacketStage*>(out);
        header = {stage,
                  stage->pgm_base,
                  static_cast<u32>(stage->user_data.size()),
                  static_cast<u32>(stage->flattened_ud_buf.size()),
                  static_cast<u32>(ring.size()),
                  0};
        out += sizeof(PacketStage);
        std::memcpy(out, ring.data(), ring.size() * sizeof(RingBinding));
        out += ring.size() * sizeof(RingBinding);
        std::memcpy(out, stage->user_data.data(), stage->user_data.size_bytes());
        std::memcpy(out + stage->user_data.size_bytes(), stage->flattened_ud_buf.data(),
                    stage->flattened_ud_buf.size() * sizeof(u32));
        out += AlignPacket(u32(stage->user_data.size() + stage->flattened_ud_buf.size()) *
                           sizeof(u32));
    }
    if (cs) {
        std::memcpy(out, cs, sizeof(AmdGpu::ComputeProgram));
        out += AlignPacket(sizeof(AmdGpu::ComputeProgram));
    }
    if (indirect) {
        std::memcpy(out, indirect, sizeof(IndirectDraw));
        out += AlignPacket(sizeof(IndirectDraw));
    }
    if (verify) {
        std::memcpy(out, &liverpool->regs, sizeof(AmdGpu::Regs));
        out += sizeof(AmdGpu::Regs);
    }
    dirty.Clear();
    draw_pipe->Commit(static_cast<u32>(out - start));
    PrintPipeStats();
}

void Rasterizer::RetireSubmission() {
    if (!draw_pipe || !OnStageA()) {
        return;
    }
    while (!pipe_keepalive.empty() && draw_pipe->Reached(pipe_keepalive.front().first)) {
        pipe_keepalive.pop_front();
    }
    if (!draw_pipe->Idle()) {
        pipe_keepalive.emplace_back(draw_pipe->Head(), draw_prep->KeepCurrent());
    }
}

bool Rasterizer::RunInOrder(OrderedTask task, const void* data, u32 size, u64 toggle) {
    if (!UseDrawPipe() || Lbp3Toggle::Disabled(toggle)) {
        DrainDrawPipe(DrawPipe::ReasonRasterizer);
        task(*this, static_cast<const u8*>(data));
        return false;
    }
    const u32 total = sizeof(TaskPacket) + AlignPacket(size);
    u8* out = draw_pipe->Begin(total);
    *reinterpret_cast<TaskPacket*>(out) = {PacketKind::Task, size, task};
    std::memcpy(out + sizeof(TaskPacket), data, size);
    draw_pipe->Commit(total);
    return true;
}

void Rasterizer::RunDrawPacket(void* context, const u8* data, u32 size) {
    auto& self = *static_cast<Rasterizer*>(context);
    if (*reinterpret_cast<const PacketKind*>(data) == PacketKind::Task) {
        const auto& task = *reinterpret_cast<const TaskPacket*>(data);
        task.task(self, data + sizeof(TaskPacket));
        return;
    }
    const auto& packet = *reinterpret_cast<const DrawPacket*>(data);
    const u8* in = data + sizeof(DrawPacket);
    const auto* blocks = reinterpret_cast<const u16*>(in);
    in += AlignPacket(packet.num_blocks * sizeof(u16));
    auto& regs = self.pipe_regs;
    if (packet.regs_reset) {
        regs.SetDefaults();
    }
    for (u32 i = 0; i < packet.num_blocks; ++i) {
        std::memcpy(regs.reg_array.data() + blocks[i] * AmdGpu::RegDirty::BlockWords, in,
                    AmdGpu::RegDirty::BlockWords * sizeof(u32));
        in += AmdGpu::RegDirty::BlockWords * sizeof(u32);
    }
    ASSERT(packet.num_stages <= Shader::Info::MaxUdSnapshots);
    for (u32 i = 0; i < packet.num_stages; ++i) {
        const auto& stage = *reinterpret_cast<const PacketStage*>(in);
        in += sizeof(PacketStage);
        self.ring_stages[i] = {stage.info, reinterpret_cast<const RingBinding*>(in),
                               stage.num_ring};
        in += stage.num_ring * sizeof(RingBinding);
        const auto* words = reinterpret_cast<const u32*>(in);
        Shader::Info::ud_snapshots[i] = {stage.info, words, stage.ud_size, words + stage.ud_size,
                                         stage.flat_size, stage.pgm_base};
        in += AlignPacket((stage.ud_size + stage.flat_size) * sizeof(u32));
    }
    Shader::Info::num_ud_snapshots = packet.num_stages;
    self.num_ring_stages = packet.num_stages;
    const AmdGpu::ComputeProgram* cs = nullptr;
    if (packet.kind == PacketKind::Dispatch || packet.kind == PacketKind::IndirectDispatch) {
        cs = reinterpret_cast<const AmdGpu::ComputeProgram*>(in);
        in += AlignPacket(sizeof(AmdGpu::ComputeProgram));
    }
    const IndirectDraw* indirect = nullptr;
    if (packet.kind == PacketKind::Indirect || packet.kind == PacketKind::IndirectDispatch) {
        indirect = reinterpret_cast<const IndirectDraw*>(in);
        in += AlignPacket(sizeof(IndirectDraw));
    }
    if (packet.verify) {
        // The resource tables the GPU thread walked must read the same now: else a write
        // still queued here (WriteData, DMA) changed them after that thread read them.
        static u32 flat_reports = 0;
        for (u32 i = 0; i < packet.num_stages && flat_reports < 32; ++i) {
            const auto& snapshot = Shader::Info::ud_snapshots[i];
            const auto& srt = snapshot.info->srt_info;
            // Stages the pipeline selection did not refresh (no user data) keep their tables.
            if (!srt.walker_func || snapshot.flat_size == 0 || snapshot.user_data_size == 0) {
                continue;
            }
            std::vector<u32> flat(snapshot.flat_size);
            std::memcpy(flat.data(), snapshot.user_data,
                        std::min(snapshot.user_data_size, snapshot.flat_size) * sizeof(u32));
            // Pointers in the tables may be stale by now: a fault only skips the check.
            sigjmp_buf recover;
            if (sigsetjmp(recover, 0)) {
                runtime_fault_recover = nullptr;
                continue;
            }
            runtime_fault_recover = &recover;
            srt.walker_func(snapshot.user_data, flat.data());
            runtime_fault_recover = nullptr;
            if (std::memcmp(flat.data(), snapshot.flat, snapshot.flat_size * sizeof(u32)) != 0) {
                u32 first = 0, count = 0;
                for (u32 w = 0; w < snapshot.flat_size; ++w) {
                    if (flat[w] != snapshot.flat[w]) {
                        first = count++ ? first : w;
                    }
                }
                std::printf("Draw pipe: resource tables of shader %016llx changed after the GPU "
                            "thread read them (%u of %u words, first %u: %#x -> %#x, user data "
                            "%u words)\n",
                            static_cast<unsigned long long>(snapshot.info->pgm_hash), count,
                            snapshot.flat_size, first, snapshot.flat[first], flat[first],
                            snapshot.user_data_size);
                ++flat_reports;
            }
        }
        const auto* live = reinterpret_cast<const AmdGpu::Regs*>(in);
        in += sizeof(AmdGpu::Regs);
        static u32 reports = 0;
        for (u32 block = 0; block < AmdGpu::RegDirty::NumBlocks && reports < 32; ++block) {
            const u32 at = block * AmdGpu::RegDirty::BlockWords;
            if (std::memcmp(regs.reg_array.data() + at, live->reg_array.data() + at,
                            AmdGpu::RegDirty::BlockWords * sizeof(u32)) != 0) {
                for (u32 w = at; w < at + AmdGpu::RegDirty::BlockWords; ++w) {
                    if (regs.reg_array[w] != live->reg_array[w]) {
                        std::printf("Draw pipe: register copy differs at word %#x (%#x vs %#x)\n",
                                    w, regs.reg_array[w], live->reg_array[w]);
                        ++reports;
                        break;
                    }
                }
            }
        }
    }
    ASSERT(static_cast<u32>(in - data) == size);
    stage_regs = &regs;
    self.pipe_cb_extent = packet.cb_extent;
    self.pipe_db_extent = packet.db_extent;
    if (packet.kind == PacketKind::Special) {
        // A draw FilterDraw handles (fast clear elimination, resolve, depth copy, skip).
        FrameCapture::Poll();
        self.scheduler.PopPendingOperations();
        self.FilterDraw();
    } else if (cs) {
        stage_cs = cs;
        self.dispatch_on_gfx = packet.is_indexed;
        const auto* pipeline = static_cast<const ComputePipeline*>(packet.pipeline);
        if (indirect) {
            self.DispatchIndirectRecord(pipeline, indirect->args, indirect->stride);
        } else {
            self.DispatchRecord(pipeline);
        }
        stage_cs = nullptr;
    } else if (indirect) {
        self.DrawIndirectRecord(static_cast<const GraphicsPipeline*>(packet.pipeline),
                                packet.is_indexed, *indirect);
    } else {
        self.DrawRecord(static_cast<const GraphicsPipeline*>(packet.pipeline), packet.prepared,
                        packet.is_indexed, packet.index_offset);
    }
    Shader::Info::num_ud_snapshots = 0;
    self.num_ring_stages = 0;
    if (self.constant_ring) {
        self.constant_ring->Stamp(packet.ring_end);
    }
}

void Rasterizer::PrintPipeStats() {
    static const bool stats = std::getenv("LBP3_FRAME_STATS") != nullptr;
    if (!stats || (draw_pipe->packets & 1023) != 0) {
        return;
    }
    static auto window = std::chrono::steady_clock::now();
    static u64 last_packets = 0, last_drains = 0, last_drain_cycles = 0, last_busy = 0;
    static u64 last_tsc = __rdtsc();
    const auto now = std::chrono::steady_clock::now();
    const double seconds = std::chrono::duration<double>(now - window).count();
    if (seconds < 5.0) {
        return;
    }
    const u64 tsc = __rdtsc();
    const double cycles = double(tsc - last_tsc);
    const u64 busy = draw_pipe->busy_cycles.load(std::memory_order_relaxed);
    std::printf("Draw pipe: %.0f draws/s pipelined, %.0f drains/s that waited, stage A waited "
                "%.1f%%, stage B busy %.1f%%\n",
                (draw_pipe->packets - last_packets) / seconds,
                (draw_pipe->drains - last_drains) / seconds,
                100.0 * (draw_pipe->drain_cycles - last_drain_cycles) / cycles,
                100.0 * (busy - last_busy) / cycles);
    std::printf("  drains by reason/s:");
    for (u32 r = 0; r < DrawPipe::NumReasons; ++r) {
        if (const u64 n = draw_pipe->drains_by_reason[r]) {
            static constexpr const char* names[] = {"ConstRam", "commands", "compute",
                                                    "submission end", "draw", "rasterizer"};
            const double share = 100.0 * draw_pipe->cycles_by_reason[r] / cycles;
            draw_pipe->cycles_by_reason[r] = 0;
            if (r < 256) {
                std::printf(" %s=%.0f (%.1f%%)",
                            magic_enum::enum_name(AmdGpu::PM4ItOpcode(r)).data(), n / seconds,
                            share);
            } else {
                std::printf(" %s=%.0f (%.1f%%)", names[r - 256], n / seconds, share);
            }
        }
    }
    std::printf("\n  stage A waits over 0.5%%:");
    for (const auto& [function, lines] : drain_sites) {
        for (const auto& [line, waited] : lines) {
            if (waited * 200 > cycles) {
                std::printf(" %s:%u %.1f%%", function, line, 100.0 * waited / cycles);
            }
        }
    }
    std::printf("\n");
    drain_sites.clear();
    draw_pipe->drains_by_reason = {};
    window = now;
    last_tsc = tsc;
    last_packets = draw_pipe->packets;
    last_drains = draw_pipe->drains;
    last_drain_cycles = draw_pipe->drain_cycles;
    last_busy = busy;
}

bool Rasterizer::FilterDrawPasses() const {
    // FilterDraw's checks without its side effects: false when it would skip the draw or run
    // a pass of its own (fast clear elimination, resolve, depth/stencil copy).
    const auto& regs = Regs();
    using Mode = AmdGpu::ColorControl::OperationMode;
    const auto mode = regs.color_control.mode;
    if (mode == Mode::EliminateFastClear || mode == Mode::FmaskDecompress ||
        mode == Mode::Resolve || regs.primitive_type == AmdGpu::PrimitiveType::None) {
        return false;
    }
    const bool depth_copy =
        regs.depth_render_override.force_z_dirty && regs.depth_render_override.force_z_valid &&
        regs.depth_buffer.DepthValid() && regs.depth_buffer.DepthWriteValid() &&
        regs.depth_buffer.DepthAddress() != regs.depth_buffer.DepthWriteAddress();
    const bool stencil_copy =
        regs.depth_render_override.force_stencil_dirty &&
        regs.depth_render_override.force_stencil_valid && regs.depth_buffer.StencilValid() &&
        regs.depth_buffer.StencilWriteValid() &&
        regs.depth_buffer.StencilAddress() != regs.depth_buffer.StencilWriteAddress();
    return !(mode == Mode::Disable && (depth_copy || stencil_copy));
}

// lbp3 F75 DRAWDIFF: per-draw signature for the real/extra and alternation detector (lbp3_drawdiff.h).
static u64 DrawDiffTextures(const Shader::Info* stage) {
    if (!stage) return 0;
    u64 h = 0;
    for (const auto& image : stage->images) {
        h = (h ^ image.GetSharp(*stage).Address()) * 0x100000001B3ull;
    }
    return h;
}
// Hash of the read-only buffers (constants) a stage binds: first 4 KB of each buffer up to 64 KB,
// read from guest memory at draw submission (only while a capture runs).
static u64 DrawDiffBuffers(const Shader::Info* stage, Core::MemoryManager* memory) {
    if (!stage || !Lbp3DrawDiff::CaptureActive()) return 0;
    u64 h = 0;
    for (const auto& desc : stage->buffers) {
        if (desc.IsSpecial()) continue;
        if (desc.is_written) { /* lbp3 F49b: written buffers (address/size) */
            static const bool shw = [] { const char* e = std::getenv("LBP3_F49B_SHASH"); return e && e[0] == '1'; }();
            if (shw) { const auto ws = desc.GetSharp(*stage); char sb[64]; std::snprintf(sb, sizeof(sb), " #w%llx:%llx", (unsigned long long)ws.base_address, (unsigned long long)ws.GetSize()); Lbp3DrawDiff::NoteExtra(sb); }
            continue;
        }
        const auto sharp = desc.GetSharp(*stage);
        const VAddr addr = sharp.base_address;
        const u64 size = std::min<u64>(sharp.GetSize(), 4096);
        if (!addr || !size || sharp.GetSize() > 65536 || !memory->IsValidMapping(addr, size)) continue;
        h = (h ^ XXH3_64bits(reinterpret_cast<const void*>(addr), size)) * 0x100000001B3ull;
        static const bool shash = [] { const char* e = std::getenv("LBP3_F49B_SHASH"); return e && e[0] == '1'; }();
        if (shash) { /* lbp3 F49b: every read-only buffer of the stage, whole (<= 64 KB) */
            char sb[80];
            std::snprintf(sb, sizeof(sb), " #b%llx:%llx:%08x", (unsigned long long)addr, (unsigned long long)sharp.GetSize(),
                          (u32)XXH3_64bits(reinterpret_cast<const void*>(addr), sharp.GetSize()));
            Lbp3DrawDiff::NoteExtra(sb);
        }
    }
    return h;
}
// lbp3 F49b: hash of the vertices this draw references (LBP3 vertices are world space, CPU-deformed), per stream:
// min..max index range of the index list, read at submission while a capture runs. vb0 = first stream's address.
static u64 DrawDiffVerts(const GraphicsPipeline* pipeline, const AmdGpu::Regs& regs, bool is_indexed, u32 index_offset,
                         Core::MemoryManager* memory, u64* vb0, u32* nverts) {
    *vb0 = 0; *nverts = 0;
    if (!Lbp3DrawDiff::CaptureActive() || !pipeline->GetFetchShader()) return 0;
    VertexInputs<vk::VertexInputAttributeDescription2EXT> attributes;
    VertexInputs<vk::VertexInputBindingDescription2EXT> bindings;
    VertexInputs<vk::VertexInputBindingDivisorDescriptionEXT> divisors;
    VertexInputs<AmdGpu::Buffer> guest_buffers;
    pipeline->GetVertexInputs(attributes, bindings, divisors, guest_buffers, regs.vgt_instance_step_rate_0,
                              regs.vgt_instance_step_rate_1);
    if (guest_buffers.empty()) return 0;
    const auto& vs = pipeline->GetStage(Shader::SwStage::Vertex);
    const auto [base_vertex, first_instance] = GetDrawOffsets(regs, vs, pipeline->GetFetchShader());
    u32 lo = 0, hi = regs.num_indices ? regs.num_indices - 1 : 0;
    if (is_indexed) {
        const u32 isz = regs.index_buffer_type.index_type == AmdGpu::IndexType::Index16 ? 2u : 4u;
        const VAddr ia = regs.index_base_address.Address<VAddr>() + u64(index_offset) * isz;
        const u32 n = regs.num_indices;
        if (!n || n > 4000000 || !memory->IsValidMapping(ia, u64(n) * isz)) return 0;
        lo = ~0u; hi = 0;
        for (u32 i = 0; i < n; ++i) {
            const u32 v = isz == 2 ? reinterpret_cast<const u16*>(ia)[i] : reinterpret_cast<const u32*>(ia)[i];
            if (isz == 2 ? v == 0xffff : v == 0xffffffff) continue;
            lo = std::min(lo, v); hi = std::max(hi, v);
        }
        if (lo > hi) return 0;
    }
    u64 h = 0;
    *nverts = hi - lo + 1;
    for (size_t k = 0; k < guest_buffers.size(); ++k) {
        const auto& vb = guest_buffers[k];
        const u32 stride = vb.GetStride();
        if (!stride || !vb.base_address) continue;
        const VAddr a = vb.base_address + u64(base_vertex + lo) * stride;
        const u64 size = u64(hi - lo + 1) * stride;
        if (k == 0) *vb0 = vb.base_address + u64(base_vertex) * stride;
        if (size > (64ull << 20) || !memory->IsValidMapping(a, size)) continue;
        { /* per-stream content hash (32 bits) and address */
            static const bool shash = [] { const char* e = std::getenv("LBP3_F49B_SHASH"); return e && e[0] == '1'; }();
            if (shash) { char sb[64]; std::snprintf(sb, sizeof(sb), " #h%zu:%llx:%08x:%u", k, (unsigned long long)a, (u32)XXH3_64bits(reinterpret_cast<const void*>(a), size), stride); Lbp3DrawDiff::NoteExtra(sb); }
        }
        if (k == 0) {
            h = XXH3_64bits(reinterpret_cast<const void*>(a), size); /* stream 0 (positions) alone */
            static const bool vdump = [] { const char* e = std::getenv("LBP3_F49B_VDUMP"); return e && e[0] == '1'; }();
            if (vdump) { /* first two and last vertex of the range, 4 floats each, with the stride */
                std::string txt; char b[48];
                std::snprintf(b, sizeof(b), " #s%u", stride); txt += b;
                const u64 offs[3] = {0, std::min<u64>(stride, size - stride), size - stride};
                for (u64 o : offs) for (int q = 0; q < 4 && o + 4 * q + 4 <= size; ++q) { std::snprintf(b, sizeof(b), " %.5g", *reinterpret_cast<const float*>(a + o + 4 * q)); txt += b; }
                Lbp3DrawDiff::NoteExtra(txt);
            }
        }
    }
    return h;
}
static bool DrawDiffDraw(const GraphicsPipeline* pipeline, const AmdGpu::Regs& regs, bool indirect,
                         Core::MemoryManager* memory, bool is_indexed = false, u32 index_offset = 0) {
    u64 vb0 = 0; u32 nverts = 0;
    const u64 vh = indirect ? 0 : DrawDiffVerts(pipeline, regs, is_indexed, index_offset, memory, &vb0, &nverts);
    Lbp3DrawDiff::NoteVerts(vh, vb0, nverts);
    { // lbp3 F49b: the VS constant buffers' floats (up to 128 per buffer) appended to the capture line
        static const bool cbdump = [] { const char* e = std::getenv("LBP3_F49B_CBDUMP"); return e && e[0] == '1'; }();
        if (cbdump && Lbp3DrawDiff::CaptureActive()) {
            const auto& vsi = pipeline->GetStage(Shader::SwStage::Vertex);
            std::string txt;
            for (const auto& desc : vsi.buffers) {
                if (desc.is_written || desc.IsSpecial()) continue;
                const auto sharp = desc.GetSharp(vsi);
                const VAddr addr = sharp.base_address;
                const u64 size = std::min<u64>(sharp.GetSize(), 192);
                if (!addr || !size || sharp.GetSize() > 65536 || !memory->IsValidMapping(addr, size)) continue;
                char b[64];
                std::snprintf(b, sizeof(b), " |%llx:%llu", (unsigned long long)addr, (unsigned long long)sharp.GetSize());
                txt += b;
                for (u64 o = 0; o + 4 <= size; o += 4) { std::snprintf(b, sizeof(b), " %.6g", *reinterpret_cast<const float*>(addr + o)); txt += b; }
            }
            // lbp3 F92: the PS constant buffers too, after a " PS" marker
            if (const Shader::Info* psi = pipeline->GetStages()[u32(Shader::SwStage::Fragment)]) {
                txt += " PS";
                for (const auto& desc : psi->buffers) {
                    if (desc.is_written || desc.IsSpecial()) continue;
                    const auto sharp = desc.GetSharp(*psi);
                    const VAddr addr = sharp.base_address;
                    const u64 size = std::min<u64>(sharp.GetSize(), 128);
                    if (!addr || !size || sharp.GetSize() > 65536 || !memory->IsValidMapping(addr, size)) continue;
                    char b[64];
                    std::snprintf(b, sizeof(b), " |%llx:%llu", (unsigned long long)addr, (unsigned long long)sharp.GetSize());
                    txt += b;
                    for (u64 o = 0; o + 4 <= size; o += 4) { std::snprintf(b, sizeof(b), " %.6g", *reinterpret_cast<const float*>(addr + o)); txt += b; }
                }
            }
            Lbp3DrawDiff::NoteExtra(txt);
        }
    }
    const auto stages = pipeline->GetStages();
    const Shader::Info* vs = stages[u32(Shader::SwStage::Vertex)];
    const Shader::Info* ps = stages[u32(Shader::SwStage::Fragment)];
    u32 blend0 = 0;
    std::memcpy(&blend0, &regs.blend_control[0], sizeof(blend0));
    return Lbp3DrawDiff::NoteDraw(vs ? vs->pgm_hash : 0, ps ? ps->pgm_hash : 0,
                                  regs.color_buffers[0] ? regs.color_buffers[0].Address() : 0,
                                  regs.color_buffers[1] ? regs.color_buffers[1].Address() : 0,
                                  regs.depth_buffer.DepthValid() ? regs.depth_buffer.DepthAddress() : 0,
                                  blend0, pipeline->GetGraphicsKey().mrt_mask,
                                  indirect ? 0 : regs.num_indices, regs.num_instances.NumInstances(),
                                  DrawDiffTextures(ps), indirect,
                                  DrawDiffBuffers(vs, memory) ^ (DrawDiffBuffers(ps, memory) * 3));
}
static bool DrawDiffDispatch(const ComputePipeline* pipeline, const AmdGpu::ComputeProgram& cs, bool indirect,
                             Core::MemoryManager* memory) {
    const Shader::Info* info = pipeline->GetStages()[0];
    return Lbp3DrawDiff::NoteDispatch(info ? info->pgm_hash : 0, indirect ? 0 : cs.dim_x, cs.dim_y, cs.dim_z,
                                      DrawDiffTextures(info), indirect, DrawDiffBuffers(info, memory));
}

void Rasterizer::Draw(bool is_indexed, u32 index_offset, const PreparedDraw* prepared) {
    RENDERER_TRACE;
    // (merge G1: BB_EARLY_SUBMIT, off by default, went with their draw pipe.)
    BbStats::draws.fetch_add(1, std::memory_order_relaxed);
    if (lbppc_particle_depth.load(std::memory_order_relaxed) > 0) {
        lbppc_particle_draws[0].fetch_add(1, std::memory_order_relaxed);
    }
    if (lbppc_pass_depth.load(std::memory_order_relaxed) > 0) {
        lbppc_pass_draws[0].fetch_add(1, std::memory_order_relaxed);
    }
    // lbppc diagnostics (#43): LBPPC_DISPATCH_LOG also counts particle draws (non-indexed quad lists) every 10 s.
    if (DispatchLogEnabled() && !is_indexed &&
        Regs().primitive_type == AmdGpu::PrimitiveType::QuadList) {
        static u64 draws = 0, vertices = 0;
        static auto window = std::chrono::steady_clock::now();
        ++draws;
        vertices += Regs().num_indices;
        const auto now = std::chrono::steady_clock::now();
        if (now - window >= std::chrono::seconds(10)) {
            window = now;
            std::printf("Dispatch log: quad-list draws %llu vertices %llu\n", (unsigned long long)draws,
                        (unsigned long long)vertices);
            draws = vertices = 0;
        }
    }

    // lbp3: with the draw pipeline this thread only selects the pipeline and hands the draw
    // to the recording thread (DrawRecord there); draws FilterDraw handles itself run here.
    const bool pipelined = UseDrawPipe();
    if (pipelined && !FilterDrawPasses() &&
        !Lbp3Toggle::Disabled(Lbp3Toggle::PipelinedMemoryWrites)) {
        PostDraw(nullptr, nullptr, false, 0);
        return;
    }
    if (!pipelined || !FilterDrawPasses()) {
        DrainDrawPipe(DrawPipe::ReasonDraw);
        FrameCapture::Poll();
        scheduler.PopPendingOperations();
        if (!FilterDraw()) {
            return;
        }
    }
    const GraphicsPipeline* pipeline = pipeline_cache.GetGraphicsPipeline({}, prepared);
    const PreparedDraw* used_prepared = pipeline_cache.UsedPrepared();
    if (prepared) {
        draw_prep->Count(pipeline != nullptr &&
                         prepared->state.load(std::memory_order_acquire) == PreparedDraw::Ready &&
                         prepared->reg_checksum == liverpool->gfx_reg_checksum);
    }
    if (!pipeline) {
        return;
    }
    // lbppc diagnostics: LBPPC_SKIP_STAGES=tess,gs skips draws with tessellation or geometry stages.
    static const char* skip_stages = std::getenv("LBPPC_SKIP_STAGES");
    if (skip_stages) {
        const auto stages = pipeline->GetStages();
        const bool tess = stages[u32(Shader::SwStage::TessellationControl)] ||
                          stages[u32(Shader::SwStage::TessellationEval)];
        const bool gs = stages[u32(Shader::SwStage::Geometry)] != nullptr;
        if ((tess && std::strstr(skip_stages, "tess")) || (gs && std::strstr(skip_stages, "gs"))) {
            return;
        }
    }
    // lbppc diagnostics: LBPPC_SKIP_SHADERS=<file> lists shader hashes (16 hex digits, any separators);
    // draws using any of them are skipped. Re-read 4 times a second, for finding a bad pass live.
    static const char* skip_shaders = std::getenv("LBPPC_SKIP_SHADERS");
    if (skip_shaders) {
        static std::vector<u64> skipped;
        static auto next_read = std::chrono::steady_clock::time_point{};
        const auto now = std::chrono::steady_clock::now();
        if (now >= next_read) {
            next_read = now + std::chrono::milliseconds(250);
            std::vector<u64> list;
            if (FILE* f = std::fopen(skip_shaders, "r")) {
                char token[64];
                while (std::fscanf(f, "%63s", token) == 1) {
                    if (std::strlen(token) == 16) list.push_back(std::strtoull(token, nullptr, 16));
                }
                std::fclose(f);
            }
            if (list != skipped) {
                std::printf("Runtime: skipping draws of %zu shaders\n", list.size());
                std::fflush(stdout);
                skipped = std::move(list);
            }
        }
        if (!skipped.empty()) {
            for (const auto* stage : pipeline->GetStages()) {
                if (stage && std::find(skipped.begin(), skipped.end(), stage->pgm_hash) != skipped.end()) {
                    return;
                }
            }
        }
    }
    if (Lbp3DrawDiff::Enabled() && DrawDiffDraw(pipeline, Regs(), false, memory, is_indexed, index_offset)) {
        return;
    }
    if (pipelined && FilterDrawPasses()) {
        PostDraw(pipeline, used_prepared, is_indexed, index_offset);
        return;
    }
    DrawRecord(pipeline, used_prepared, is_indexed, index_offset);
}

// lbp3 F64 SMALLJITTER: the jitter gate in DrawRecord skips draws of <= 6 indices (full-screen passes),
// but LBP3 also draws small scene geometry that way: the tape strips on the Popit Puzzles level
// board (4-index strips, depth-tested LEQUAL, blended) and 5-index strips writing depth. Drawn
// without the jitter over the jittered board depth they z-fought, the pattern changing with
// every jitter phase. Here a small draw is jittered when it is depth-tested world geometry drawn
// before the upscale: one of the scene's world-space vertex shaders (main 8af210a5, pre-pass
// ed24e101, level geometry 9d4e1cf1, ...; not the screen-space quads of d44ad72f, whose UVs
// would slide against the screen-aligned images they sample), clipping on, not a RectList.
// LBP3_SMALLJITTER=0 turns it off (toggle bit 56 in a running game).
bool Rasterizer::SmallSceneDrawJittered(const AmdGpu::Regs& regs, u64 vs_hash) const {
    static const bool on = [] {
        const char* env = std::getenv("LBP3_SMALLJITTER");
        const bool v = SceneProfile::UpscaleProfile() && !(env && env[0] == '0');
        std::printf("LBP3 F64 SMALLJITTER: %s (LBP3_SMALLJITTER)\n", v ? "on" : "off");
        return v;
    }();
    return on && !Lbp3Toggle::Disabled(Lbp3Toggle::SmallJitter) && !upscaler->Resolved() &&
           regs.depth_control.depth_enable && !regs.IsClipDisabled() &&
           (SceneProfile::ObjectMotionVs(vs_hash) || SceneProfile::CameraRole(vs_hash) != 0);
}

// lbp3 F83 (LBP3_F83=1), diagnostics for "Newton's face blown out to white":
// - pass dumps: while a frame capture records, the colour target of each pass (RGBA8/BGRA8)
//   whose guest address is in LBP3_F83_DUMP_ADDR (hex list, or "all"; default: scene colour
//   0x107ecc0000, bloom source 0x108eee8000, bloom 0x1080d60000 / 0x1080cb8000, light buffer
//   0x1085e08000) is copied when the pass ends (next pass, dispatch) to LBP3_DUMP_DIR as
//   f83_NN_<address>_ps<last ps>_<draws>_WxH_<format>.raw, at most LBP3_F83_DUMP_MAX (48);
// - LBP3_F83_SKIP_PS=<hex list>: draws with these pixel shaders are not drawn (A/B tests).
namespace {
struct F83DumpState {
    VideoCore::ImageId pending{};
    VAddr address = 0;
    u64 ps = 0;
    u32 draws = 0;
    u32 seq = 0;
    bool has = false;
};
F83DumpState f83_dump;

std::vector<u64> F83HexList(const char* env) {
    std::vector<u64> out;
    for (const char* c = env; c && *c;) {
        char* end{};
        const u64 v = std::strtoull(c, &end, 16);
        if (end == c) {
            ++c;
            continue;
        }
        out.push_back(v);
        c = end;
    }
    return out;
}

bool F83DumpAddress(VAddr address) {
    static const char* env = std::getenv("LBP3_F83_DUMP_ADDR");
    static const bool all = env && std::strcmp(env, "all") == 0;
    static const std::vector<u64> list =
        env && *env && !all ? F83HexList(env)
                            : std::vector<u64>{0x107ecc0000ull, 0x108eee8000ull, 0x1080d60000ull,
                                               0x1080cb8000ull, 0x1085e08000ull};
    return all || std::find(list.begin(), list.end(), u64(address)) != list.end();
}

bool F83SkipShader(u64 ps) {
    static const std::vector<u64> list = F83HexList(std::getenv("LBP3_F83_SKIP_PS"));
    return !list.empty() && std::find(list.begin(), list.end(), ps) != list.end();
}

void F83DumpImage(const Instance& instance, Scheduler& scheduler, Runtime& runtime,
                  VideoCore::Image& image, const F83DumpState& d) {
    static const u32 max_dumps = [] {
        const char* env = std::getenv("LBP3_F83_DUMP_MAX");
        return env ? u32(std::strtoul(env, nullptr, 10)) : 48u;
    }();
    static u32 dumped = 0;
    const auto fmt = image.info.pixel_format;
    const bool four = fmt == vk::Format::eR8G8B8A8Unorm || fmt == vk::Format::eR8G8B8A8Srgb ||
                      fmt == vk::Format::eB8G8R8A8Unorm || fmt == vk::Format::eB8G8R8A8Srgb;
    if (!four || image.info.props.is_depth || dumped >= max_dumps) {
        return;
    }
    ++dumped;
    const u32 w = image.info.size.width, h = image.info.size.height;
    const VkDeviceSize size = VkDeviceSize(w) * h * 4;
    const VkBufferCreateInfo buffer_ci{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                       .size = size,
                                       .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    const VmaAllocationCreateInfo alloc_ci{.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT |
                                                    VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT,
                                           .usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST};
    VkBuffer buffer{};
    VmaAllocation allocation{};
    VmaAllocationInfo info{};
    if (vmaCreateBuffer(instance.GetAllocator(), &buffer_ci, &alloc_ci, &buffer, &allocation,
                        &info) != VK_SUCCESS) {
        std::printf("F83 dump: no host memory\n");
        return;
    }
    scheduler.EndRendering();
    runtime.Transit(&image, vk::ImageLayout::eTransferSrcOptimal,
                    vk::PipelineStageFlagBits2::eCopy, vk::AccessFlagBits2::eTransferRead);
    runtime.FlushBarriers();
    const vk::BufferImageCopy region{
        .imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
        .imageExtent = {w, h, 1},
    };
    scheduler.Record(
        [src = image.GetImage(), dst = vk::Buffer(buffer), region](vk::CommandBuffer cmdbuf) {
            cmdbuf.copyImageToBuffer(src, vk::ImageLayout::eTransferSrcOptimal, dst, region);
        });
    static const std::string dir = [] {
        const char* env = std::getenv("LBP3_DUMP_DIR");
        return std::string{env && env[0] ? env : "out/dump"};
    }();
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    char path[512];
    std::snprintf(path, sizeof(path), "%s/f83_%02u_%llx_ps%016llx_%u_%ux%u_%s.raw", dir.c_str(),
                  d.seq, (unsigned long long)d.address, (unsigned long long)d.ps, d.draws, w, h,
                  vk::to_string(fmt).c_str());
    std::printf("F83 dump: %s\n", path);
    scheduler.DeferPriorityOperation([allocator = instance.GetAllocator(), buffer, allocation, info,
                                      size, file = std::string{path}] {
        vmaInvalidateAllocation(allocator, allocation, 0, VK_WHOLE_SIZE);
        if (FILE* f = std::fopen(file.c_str(), "wb")) {
            std::fwrite(info.pMappedData, 1, size, f);
            std::fclose(f);
        }
        vmaDestroyBuffer(allocator, buffer, allocation);
    });
}

// lbp3 F83 DRAWBOX (LBP3_F83=1 and LBP3_F83_DRAW_BOX=x0,y0,x1,y1 in 3840x2160 scene pixels,
// or "1"/"face" for 1480,860,2000,1300; scaled to the target's size): while a frame capture
// records, every draw into LBP3_F83_DRAW_TARGET (default the scene colour 0x107ecc0000, "all" =
// any 32-bit colour target) copies the box of its target right after the draw to LBP3_DUMP_DIR
// as f83d_NNNN_ps<hash>_idx<n>_WxH.raw (BGRA bytes) and writes one line per crop to
// f83d_index.txt: shaders, index count, and the raw GCN ROP/DB state of the draw (blend MRT0
// decoded incl. separate alpha and MIN/MAX, target/shader masks, SPI_SHADER_COL_FORMAT,
// CB_COLOR0_INFO, blend constants, depth/stencil), at most LBP3_F83_DRAW_MAX (600) crops.
struct F83Box {
    bool on = false;
    u32 x0 = 1480, y0 = 860, x1 = 2000, y1 = 1300;
};

const F83Box& F83DrawBox() {
    static const F83Box box = [] {
        F83Box b;
        const char* env = std::getenv("LBP3_F83_DRAW_BOX");
        if (!env || !*env || env[0] == '0') {
            return b;
        }
        b.on = true;
        u32 v[4];
        if (std::sscanf(env, "%u,%u,%u,%u", &v[0], &v[1], &v[2], &v[3]) == 4 && v[2] > v[0] &&
            v[3] > v[1]) {
            b.x0 = v[0], b.y0 = v[1], b.x1 = v[2], b.y1 = v[3];
        }
        std::printf("F83 DRAWBOX: %u,%u-%u,%u (3840x2160 scene pixels)\n", b.x0, b.y0, b.x1, b.y1);
        return b;
    }();
    return box;
}

bool F83DrawTarget(VAddr address) {
    static const char* env = std::getenv("LBP3_F83_DRAW_TARGET");
    static const bool all = env && std::strcmp(env, "all") == 0;
    static const u64 target = env && *env && !all ? std::strtoull(env, nullptr, 16) : 0x107ecc0000ull;
    return all || u64(address) == target;
}

void F83CropImage(const Instance& instance, Scheduler& scheduler, Runtime& runtime,
                  VideoCore::Image& image, u32 seq, u64 ps, u32 num_indices,
                  const std::string& line) {
    static const u32 max_crops = [] {
        const char* env = std::getenv("LBP3_F83_DRAW_MAX");
        return env ? u32(std::strtoul(env, nullptr, 10)) : 600u;
    }();
    const auto fmt = image.info.pixel_format;
    const bool four = fmt == vk::Format::eR8G8B8A8Unorm || fmt == vk::Format::eR8G8B8A8Srgb ||
                      fmt == vk::Format::eB8G8R8A8Unorm || fmt == vk::Format::eB8G8R8A8Srgb;
    if (!four || image.info.props.is_depth || seq >= max_crops) {
        return;
    }
    const auto& box = F83DrawBox();
    const u32 iw = image.info.size.width, ih = image.info.size.height;
    const u32 x0 = std::min(box.x0 * iw / 3840, iw - 1), y0 = std::min(box.y0 * ih / 2160, ih - 1);
    const u32 x1 = std::clamp(box.x1 * iw / 3840, x0 + 1, iw);
    const u32 y1 = std::clamp(box.y1 * ih / 2160, y0 + 1, ih);
    const u32 w = x1 - x0, h = y1 - y0;
    const VkDeviceSize size = VkDeviceSize(w) * h * 4;
    const VkBufferCreateInfo buffer_ci{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                       .size = size,
                                       .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    const VmaAllocationCreateInfo alloc_ci{.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT |
                                                    VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT,
                                           .usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST};
    VkBuffer buffer{};
    VmaAllocation allocation{};
    VmaAllocationInfo info{};
    if (vmaCreateBuffer(instance.GetAllocator(), &buffer_ci, &alloc_ci, &buffer, &allocation,
                        &info) != VK_SUCCESS) {
        std::printf("F83 DRAWBOX: no host memory\n");
        return;
    }
    // The pass is resumed by the next draw (the render-state memo is off while capturing, so
    // that draw transitions the target back and begins rendering with a load).
    scheduler.EndRendering();
    runtime.Transit(&image, vk::ImageLayout::eTransferSrcOptimal,
                    vk::PipelineStageFlagBits2::eCopy, vk::AccessFlagBits2::eTransferRead);
    runtime.FlushBarriers();
    const vk::BufferImageCopy region{
        .imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
        .imageOffset = {s32(x0), s32(y0), 0},
        .imageExtent = {w, h, 1},
    };
    scheduler.Record(
        [src = image.GetImage(), dst = vk::Buffer(buffer), region](vk::CommandBuffer cmdbuf) {
            cmdbuf.copyImageToBuffer(src, vk::ImageLayout::eTransferSrcOptimal, dst, region);
        });
    static const std::string dir = [] {
        const char* env = std::getenv("LBP3_DUMP_DIR");
        return std::string{env && env[0] ? env : "out/dump"};
    }();
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    char path[512];
    std::snprintf(path, sizeof(path), "%s/f83d_%04u_ps%016llx_idx%u_%ux%u.raw", dir.c_str(), seq,
                  (unsigned long long)ps, num_indices, w, h);
    if (FILE* f = std::fopen((dir + "/f83d_index.txt").c_str(), "a")) {
        std::fprintf(f, "%04u box %u,%u-%u,%u of %ux%u %s\n", seq, x0, y0, x1, y1, iw, ih,
                     line.c_str());
        std::fclose(f);
    }
    scheduler.DeferPriorityOperation([allocator = instance.GetAllocator(), buffer, allocation, info,
                                      size, file = std::string{path}] {
        vmaInvalidateAllocation(allocator, allocation, 0, VK_WHOLE_SIZE);
        if (FILE* f = std::fopen(file.c_str(), "wb")) {
            std::fwrite(info.pMappedData, 1, size, f);
            std::fclose(f);
        }
        vmaDestroyBuffer(allocator, buffer, allocation);
    });
}

// lbp3 F83 DRAWBOX: the GCN ROP/DB state of a draw, decoded where it matters for the result.
std::string F83DrawState(const AmdGpu::Regs& regs) {
    const auto r = [&](u32 index) { return regs.reg_array[index]; };
    const u32 bc = r(0xA1E0); // CB_BLEND0_CONTROL
    static constexpr const char* fn[] = {"add", "sub", "min", "max", "rsub", "?5", "?6", "?7"};
    const auto dec = [&](u32 v) {
        return std::format("c {}*src {} {}*dst | a {}*src {} {}*dst sep {} en {}", v & 31,
                           fn[(v >> 5) & 7], (v >> 8) & 31, (v >> 16) & 31, fn[(v >> 21) & 7],
                           (v >> 24) & 31, (v >> 29) & 1, (v >> 30) & 1);
    };
    return std::format(
        "blend0 {:08x} [{}] cbctl {:08x} tmask {:08x} smask {:08x} colfmt {:08x} "
        "zfmt {:08x} cb0info {:08x} const {:08x} {:08x} {:08x} {:08x} dbctl {:08x} "
        "stencil {:08x} ref {:08x}/{:08x} dbshd {:08x} a2m {:08x}",
        bc, dec(bc), r(0xA202), r(0xA08E), r(0xA08F), r(0xA1C5), r(0xA1C4), r(0xA31C),
        r(0xA105), r(0xA106), r(0xA107), r(0xA108), r(0xA200), r(0xA10B), r(0xA10C), r(0xA10D),
        r(0xA203), r(0xA2DC));
}
// lbp3 F83 TEXDUMP (LBP3_F83=1, LBP3_F83_TEXDUMP_PS=<hex pixel shader hashes>): while a
// capture records, mip 0 / layer 0 of every texture those shaders sample is copied once, as the
// texture cache holds it (BC blocks or texels, linear), to LBP3_DUMP_DIR as
// f83t_<address>_<format>_WxH.raw, to check a material texture's contents offline.
std::vector<VideoCore::ImageId> f83_tex_pending;

bool F83TexDumpShader(u64 hash) {
    static const std::vector<u64> list = F83HexList(std::getenv("LBP3_F83_TEXDUMP_PS"));
    return !list.empty() && std::find(list.begin(), list.end(), hash) != list.end();
}

void F83DumpTexture(const Instance& instance, Scheduler& scheduler, Runtime& runtime,
                    VideoCore::Image& image) {
    static std::vector<VAddr> done;
    if (std::find(done.begin(), done.end(), image.info.guest_address) != done.end() ||
        done.size() >= 64) {
        return;
    }
    done.push_back(image.info.guest_address);
    const auto fmt = image.info.pixel_format;
    const auto name = vk::to_string(fmt);
    u32 block = 1, bytes = 0;
    if (name.starts_with("Bc1") || name.starts_with("Bc4")) {
        block = 4, bytes = 8;
    } else if (name.starts_with("Bc")) {
        block = 4, bytes = 16;
    } else if (fmt == vk::Format::eR8G8B8A8Unorm || fmt == vk::Format::eR8G8B8A8Srgb ||
               fmt == vk::Format::eB8G8R8A8Unorm || fmt == vk::Format::eB8G8R8A8Srgb) {
        bytes = 4;
    } else if (fmt == vk::Format::eR8Unorm) {
        bytes = 1;
    }
    if (!bytes || image.info.props.is_depth) {
        std::printf("F83 TEXDUMP: %#llx %s skipped\n", (unsigned long long)image.info.guest_address,
                    name.c_str());
        return;
    }
    const u32 w = image.info.size.width, h = image.info.size.height;
    // lbp3 B1-RENDER: a volume is dumped whole (every depth slice).
    const u32 d = image.info.props.is_volume ? std::max(image.info.size.depth, 1u) : 1u;
    const VkDeviceSize size =
        VkDeviceSize((w + block - 1) / block) * ((h + block - 1) / block) * bytes * d;
    const VkBufferCreateInfo buffer_ci{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                       .size = size,
                                       .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    const VmaAllocationCreateInfo alloc_ci{.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT |
                                                    VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT,
                                           .usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST};
    VkBuffer buffer{};
    VmaAllocation allocation{};
    VmaAllocationInfo info{};
    if (vmaCreateBuffer(instance.GetAllocator(), &buffer_ci, &alloc_ci, &buffer, &allocation,
                        &info) != VK_SUCCESS) {
        return;
    }
    scheduler.EndRendering();
    runtime.Transit(&image, vk::ImageLayout::eTransferSrcOptimal,
                    vk::PipelineStageFlagBits2::eCopy, vk::AccessFlagBits2::eTransferRead);
    runtime.FlushBarriers();
    const vk::BufferImageCopy region{
        .imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
        .imageExtent = {w, h, d},
    };
    scheduler.Record(
        [src = image.GetImage(), dst = vk::Buffer(buffer), region](vk::CommandBuffer cmdbuf) {
            cmdbuf.copyImageToBuffer(src, vk::ImageLayout::eTransferSrcOptimal, dst, region);
        });
    static const std::string dir = [] {
        const char* env = std::getenv("LBP3_DUMP_DIR");
        return std::string{env && env[0] ? env : "out/dump"};
    }();
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    char path[512];
    std::snprintf(path, sizeof(path), "%s/f83t_%llx_%s_%ux%ux%u.raw", dir.c_str(),
                  (unsigned long long)image.info.guest_address, name.c_str(), w, h, d);
    std::printf("F83 TEXDUMP: %s (%u mips)\n", path, image.info.resources.levels);
    scheduler.DeferPriorityOperation([allocator = instance.GetAllocator(), buffer, allocation, info,
                                      size, file = std::string{path}] {
        vmaInvalidateAllocation(allocator, allocation, 0, VK_WHOLE_SIZE);
        if (FILE* f = std::fopen(file.c_str(), "wb")) {
            std::fwrite(info.pMappedData, 1, size, f);
            std::fclose(f);
        }
        vmaDestroyBuffer(allocator, buffer, allocation);
    });
}
} // namespace


// lbp3 F83: dumps the pass target remembered by DrawRecord once the next pass (another target)
// or a dispatch starts.
void Rasterizer::F83FlushDump(VideoCore::ImageId next_target) {
    if (!f83_dump.has || (next_target && next_target == f83_dump.pending)) {
        return;
    }
    f83_dump.has = false;
    F83DumpImage(instance, scheduler, runtime, texture_cache.GetImage(f83_dump.pending), f83_dump);
    ++f83_dump.seq;
}

void Rasterizer::F83CbLog(const GraphicsPipeline* pipeline, u32 num_indices) {
    static const std::vector<u64> ps_list = F83HexList(std::getenv("LBP3_F83_CBLOG"));
    static const std::vector<u32> idx_list = [] {
        std::vector<u32> out;
        const char* env = std::getenv("LBP3_F83_CBLOG_IDX");
        for (const char* c = env; c && *c;) {
            char* end{};
            const unsigned long v = std::strtoul(c, &end, 10);
            if (end == c) {
                ++c;
                continue;
            }
            out.push_back(u32(v));
            c = end;
        }
        return out;
    }();
    static const u32 every = [] {
        const char* env = std::getenv("LBP3_F83_CBLOG_EVERY");
        return env ? std::max(1u, u32(std::strtoul(env, nullptr, 10))) : 10u;
    }();
    if (ps_list.empty() && idx_list.empty()) {
        return;
    }
    const auto* ps = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
    if (!ps) {
        return;
    }
    const bool by_ps = std::find(ps_list.begin(), ps_list.end(), ps->pgm_hash) != ps_list.end();
    const bool by_idx =
        std::find(idx_list.begin(), idx_list.end(), num_indices) != idx_list.end();
    if (!by_ps && !by_idx) {
        return;
    }
    static std::unordered_map<u64, u32> counts;
    const u64 key = ps->pgm_hash ^ (u64(num_indices) << 1);
    if (counts[key]++ % every != 0) {
        return;
    }
    const auto& vs = pipeline->GetStage(Shader::SwStage::Vertex);
    if (ps->buffers.empty()) {
        std::printf("F83 CBLOG vs %016llx ps %016llx idx %u: no buffers\n",
                    (unsigned long long)vs.pgm_hash, (unsigned long long)ps->pgm_hash, num_indices);
        return;
    }
    const auto& desc = ps->buffers[0];
    if (desc.IsSpecial()) {
        std::printf("F83 CBLOG vs %016llx ps %016llx idx %u: buffer 0 is special (type %u)\n",
                    (unsigned long long)vs.pgm_hash, (unsigned long long)ps->pgm_hash, num_indices,
                    u32(desc.buffer_type));
        return;
    }
    const auto sharp = desc.GetSharp(*ps);
    const VAddr base = sharp.base_address;
    float f[12]{};
    const bool ok = base && memory->IsValidGpuMapping(base, sizeof(f));
    if (ok) {
        std::memcpy(f, reinterpret_cast<const void*>(base), sizeof(f));
    }
    std::printf("F83 CBLOG vs %016llx ps %016llx idx %u cb0 %#llx size %u%s: %g %g %g %g | %g %g "
                "%g %g | %g %g %g %g\n",
                (unsigned long long)vs.pgm_hash, (unsigned long long)ps->pgm_hash, num_indices,
                (unsigned long long)base, sharp.GetSize(), ok ? "" : " (unmapped)", f[0], f[1],
                f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9], f[10], f[11]);
    // The scan follows the first listed pixel shader (the disc shader), not an index count: the
    // same mesh is also drawn by shadow/depth shaders with other constants.
    if (by_ps && ok && ps->pgm_hash == ps_list[0]) {
        Lbp3F83::StartScan(&f[4], 3, base);
    }
}

void Rasterizer::DrawRecord(const GraphicsPipeline* pipeline, const PreparedDraw* used_prepared,
                            bool is_indexed, u32 index_offset) {
    const ImageReloadGuard image_reload_guard{*this};
    DREC_START();
    if (DrawPipe::OnStageB()) {
        FrameCapture::Poll();
        scheduler.PopPendingOperations();
    }
    // lbp3: F108: only the display pass draw itself reads the upscaled scene.
    // lbp3: F109: the display pass's draws (all into the display buffer): in levels the scene is
    // sampled by a later display-buffer draw than the first (LBP3_F109_SRDISPLAY=0: F108, the first only).
    {
        const auto& r = Regs();
        const bool to_display = TemporalUpscaler::SrDisplayOn() && r.color_buffers[0] &&
                                FrameCapture::IsDisplayBuffer(r.color_buffers[0].Address());
        if (!to_display) {
            upscaler->EndDisplayRedirect();
        }
        static const bool srlog = std::getenv("LBP3_F109_SRLOG") != nullptr;
        if (srlog && upscaler->SuperResolution() && r.color_buffers[0] &&
            FrameCapture::IsDisplayBuffer(r.color_buffers[0].Address())) {
            static u32 n = 0;
            if ((++n % 4000) < 12) {
                const auto* fs = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
                std::printf("F109 SRLOG: display-buffer draw ps %016llx vs %016llx indices %u\n",
                            (unsigned long long)(fs ? fs->pgm_hash : 0),
                            (unsigned long long)pipeline->GetStage(Shader::SwStage::Vertex).pgm_hash,
                            r.num_indices);
            }
        }
    }
    const auto& regs = Regs();
    // lbppc diagnostics (#43): LBPPC_PARTICLE_LOG (with BB_DRAW_PIPE=0, so the marker depth is this draw's): each
    // distinct set of programs drawn inside the game's particle passes, with draws and vertices every 10 s.
    {
        static const bool particle_log = std::getenv("LBPPC_PARTICLE_LOG") != nullptr;
        if (particle_log && lbppc_particle_depth.load(std::memory_order_relaxed) > 0) {
            u64 hashes[2] = {};
            for (const auto* stage : pipeline->GetStages()) {
                if (stage && stage->sw_stage == Shader::SwStage::Vertex) hashes[0] = stage->pgm_hash;
                if (stage && stage->sw_stage == Shader::SwStage::Fragment) hashes[1] = stage->pgm_hash;
            }
            static std::map<std::tuple<u64, u64, u32, bool>, std::pair<u64, u64>> seen;
            static auto window = std::chrono::steady_clock::now();
            auto& entry = seen[{hashes[0], hashes[1], u32(regs.primitive_type), is_indexed}];
            ++entry.first;
            entry.second += regs.num_indices;
            const auto now = std::chrono::steady_clock::now();
            // Drift: the centroid of each particle draw's first float stream (32-bit float x, y, z, up to 512
            // vertices) against the same-numbered particle draw of the previous frame (a frame = draws less than
            // 8 ms apart); mean change per frame, signed and absolute, every 10 s with the drift line.
            static std::vector<std::array<double, 3>> prev_centroids, cur_centroids;
            static auto last_draw = now;
            static double drift_sum[3] = {}, drift_abs[3] = {};
            static u64 drift_n = 0, cpu_streams = 0, gpu_streams = 0;
            // Wind (#43): per vertex slot, the change of the same slot in the same-numbered draw of the previous
            // frame (same programs, same vertex count). The median per draw (slots that respawn are outliers) is
            // a particle's velocity if the game keeps particles in fixed slots; "still" counts draws whose median
            // change is 0 on every axis. Windows are counted in particle frames from the first one (150 frames
            // each), so runs of the same route line up. Plume: mean vertex position of all matched draws.
            struct SlotDraw {
                u64 key;
                std::vector<std::array<float, 3>> pos;
            };
            static std::vector<SlotDraw> prev2_slots, prev_slots, cur_slots;
            // Per key (A7): the median per-slot second difference over three frames (an acceleration per
            // frame^2: gravity in the game's design gives a steady value, drift at a constant speed gives 0).
            static std::map<u64, std::array<double, 4>> accel_by_key; // key -> sum x, y, z, draws
            static u64 particle_frame = 0;
            static double wind_sum[3] = {}, plume_sum[3] = {};
            static u64 wind_n = 0, wind_still = 0, plume_n = 0;
            static std::map<u64, std::array<double, 5>> wind_by_key; // key -> sum x, y, z, draws, still
            if (now - last_draw > std::chrono::milliseconds(8)) {
                prev_centroids = std::move(cur_centroids);
                cur_centroids.clear();
                prev2_slots = std::move(prev_slots);
                prev_slots = std::move(cur_slots);
                cur_slots.clear();
                ++particle_frame;
                if (particle_frame % 150 == 0 && wind_n) {
                    const double n = double(wind_n);
                    std::printf("Particle wind: frames %llu-%llu, draws %llu, slot median mean %.4f %.4f %.4f, "
                                "still %.3f, plume %.2f %.2f %.2f\n",
                                (unsigned long long)(particle_frame - 149), (unsigned long long)particle_frame,
                                (unsigned long long)wind_n, wind_sum[0] / n, wind_sum[1] / n, wind_sum[2] / n,
                                double(wind_still) / n, plume_sum[0] / std::max<double>(1, plume_n),
                                plume_sum[1] / std::max<double>(1, plume_n),
                                plume_sum[2] / std::max<double>(1, plume_n));
                    for (const auto& [key, s] : wind_by_key) {
                        if (s[3] >= 50) {
                            std::printf("Particle wind key %016llx: draws %.0f, slot median mean %.4f %.4f %.4f, "
                                        "still %.3f\n",
                                        (unsigned long long)key, s[3], s[0] / s[3], s[1] / s[3], s[2] / s[3],
                                        s[4] / s[3]);
                        }
                    }
                    for (const auto& [key, s] : accel_by_key) {
                        if (s[3] >= 50) {
                            std::printf("Particle accel key %016llx: draws %.0f, slot median %.4f %.4f %.4f\n",
                                        (unsigned long long)key, s[3], s[0] / s[3], s[1] / s[3], s[2] / s[3]);
                        }
                    }
                    accel_by_key.clear();
                    wind_sum[0] = wind_sum[1] = wind_sum[2] = 0;
                    plume_sum[0] = plume_sum[1] = plume_sum[2] = 0;
                    wind_n = wind_still = plume_n = 0;
                    wind_by_key.clear();
                }
            }
            last_draw = now;
            std::vector<std::array<float, 3>> slot_pos;
            std::array<double, 3> centroid{NAN, NAN, NAN};
            if (const auto& fetch = pipeline->GetFetchShader(); fetch) {
                const auto& vs_info = pipeline->GetStage(Shader::SwStage::Vertex);
                for (const auto& a : fetch->attributes) {
                    const auto sharp = a.GetSharp(vs_info);
                    const u32 stride = u32(sharp.GetStride());
                    const auto dfmt = sharp.GetDataFmt();
                    if (!sharp.base_address || stride < 12 || sharp.GetNumberFmt() != AmdGpu::NumberFormat::Float ||
                        (dfmt != AmdGpu::DataFormat::Format32_32_32 &&
                         dfmt != AmdGpu::DataFormat::Format32_32_32_32)) {
                        continue;
                    }
                    // Only the vertices this draw uses (A7): the particle streams are a 65534-record ring with a
                    // new base per draw, and a draw has 4-160 vertices; the slots after them are other draws'.
                    const u32 n = std::min<u32>({sharp.num_records, 512u, is_indexed ? 512u : u32(regs.num_indices)});
                    if (!n || !memory->IsValidGpuMapping(sharp.base_address, u64(n) * stride)) {
                        continue;
                    }
                    (buffer_cache.IsRegionGpuModified(sharp.base_address, u64(n) * stride) ? gpu_streams
                                                                                            : cpu_streams)++;
                    double s[3] = {};
                    slot_pos.resize(n);
                    for (u32 k = 0; k < n; ++k) {
                        float f[3];
                        std::memcpy(f, reinterpret_cast<const void*>(sharp.base_address + u64(k) * stride), 12);
                        for (int c = 0; c < 3; ++c) s[c] += f[c];
                        slot_pos[k] = {f[0], f[1], f[2]};
                    }
                    centroid = {s[0] / n, s[1] / n, s[2] / n};
                    break;
                }
            }
            const size_t index = cur_centroids.size();
            cur_centroids.push_back(centroid);
            {
                const u64 key = hashes[0] ^ (hashes[1] * 31);
                // The slots both frames have (particles that spawn or die change the count).
                const size_t common = index < prev_slots.size() && prev_slots[index].key == key
                                          ? std::min(prev_slots[index].pos.size(), slot_pos.size())
                                          : 0;
                if (common >= 4) {
                    double median[3];
                    bool finite = true;
                    std::vector<float> d(common);
                    for (int c = 0; c < 3 && finite; ++c) {
                        for (size_t k = 0; k < common; ++k) {
                            d[k] = slot_pos[k][c] - prev_slots[index].pos[k][c];
                        }
                        std::nth_element(d.begin(), d.begin() + d.size() / 2, d.end());
                        median[c] = d[d.size() / 2];
                        finite = std::isfinite(median[c]) && std::fabs(median[c]) < 1e4;
                    }
                    const size_t common2 =
                        index < prev2_slots.size() && prev2_slots[index].key == key
                            ? std::min(common, prev2_slots[index].pos.size())
                            : 0;
                    if (finite && common2 >= 4) {
                        double accel[3];
                        bool ok = true;
                        std::vector<float> a(common2);
                        for (int c = 0; c < 3 && ok; ++c) {
                            for (size_t k = 0; k < common2; ++k) {
                                a[k] = slot_pos[k][c] - 2 * prev_slots[index].pos[k][c] +
                                       prev2_slots[index].pos[k][c];
                            }
                            std::nth_element(a.begin(), a.begin() + a.size() / 2, a.end());
                            accel[c] = a[a.size() / 2];
                            ok = std::isfinite(accel[c]) && std::fabs(accel[c]) < 1e4;
                        }
                        if (ok) {
                            auto& s = accel_by_key[key];
                            for (int c = 0; c < 3; ++c) s[c] += accel[c];
                            s[3] += 1;
                        }
                    }
                    if (finite) {
                        const bool still = median[0] == 0 && median[1] == 0 && median[2] == 0;
                        auto& s = wind_by_key[key];
                        for (int c = 0; c < 3; ++c) {
                            wind_sum[c] += median[c];
                            s[c] += median[c];
                        }
                        s[3] += 1;
                        s[4] += still;
                        ++wind_n;
                        wind_still += still;
                        for (const auto& p : slot_pos) {
                            if (std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]) &&
                                std::fabs(p[0]) + std::fabs(p[1]) + std::fabs(p[2]) < 1e6) {
                                for (int c = 0; c < 3; ++c) plume_sum[c] += p[c];
                                ++plume_n;
                            }
                        }
                    }
                }
                // LBPPC_PARTICLE_TRAP=<key hex>[:seconds] (#43 A7, with LBPPC_READ_TRAP_EXACT=1): from `seconds`
                // (default 70) after the first particle draw, every 10 s, this key's position stream (the draw's
                // first float stream) is handed to the exact read trap, so the CPU code that writes the particles'
                // vertices is named with its stack.
                static const char* trap_spec = std::getenv("LBPPC_PARTICLE_TRAP");
                if (trap_spec && !slot_pos.empty()) {
                    static const u64 trap_key = std::strtoull(trap_spec, nullptr, 16);
                    static const char* colon = std::strchr(trap_spec, ':');
                    static const auto trap_from =
                        now + std::chrono::seconds(colon ? std::strtoul(colon + 1, nullptr, 0) : 70);
                    static auto trap_next = trap_from;
                    if (key == trap_key && now >= trap_next) {
                        trap_next = now + std::chrono::seconds(10);
                        if (const auto& fetch = pipeline->GetFetchShader(); fetch) {
                            const auto& vs_info = pipeline->GetStage(Shader::SwStage::Vertex);
                            for (const auto& a : fetch->attributes) {
                                const auto sharp = a.GetSharp(vs_info);
                                if (!sharp.base_address || sharp.GetStride() < 12 ||
                                    sharp.GetNumberFmt() != AmdGpu::NumberFormat::Float) {
                                    continue;
                                }
                                const u64 size = u64(slot_pos.size()) * sharp.GetStride();
                                std::printf("Particle trap: key %016llx stream %#llx stride %u records %u, slot 0 "
                                            "%.3f %.3f %.3f\n",
                                            (unsigned long long)key, (unsigned long long)sharp.base_address,
                                            u32(sharp.GetStride()), u32(sharp.num_records), slot_pos[0][0],
                                            slot_pos[0][1], slot_pos[0][2]);
                                lbppc_read_trap_set(sharp.base_address, size);
                                break;
                            }
                        }
                    }
                }
                cur_slots.push_back({key, std::move(slot_pos)});
            }
            if (index < prev_centroids.size() && std::isfinite(centroid[0]) &&
                std::isfinite(prev_centroids[index][0])) {
                double d[3];
                for (int c = 0; c < 3; ++c) d[c] = centroid[c] - prev_centroids[index][c];
                if (std::fabs(d[0]) + std::fabs(d[1]) + std::fabs(d[2]) < 1e5) {
                    for (int c = 0; c < 3; ++c) {
                        drift_sum[c] += d[c];
                        drift_abs[c] += std::fabs(d[c]);
                    }
                    ++drift_n;
                }
            }
            if (now - window >= std::chrono::seconds(10) && drift_n) {
                const double n = double(drift_n);
                std::printf("Particle drift: %llu pairs, per frame mean %.3f %.3f %.3f, mean abs %.3f %.3f %.3f "
                            "(streams cpu %llu gpu %llu)\n",
                            (unsigned long long)drift_n, drift_sum[0] / n, drift_sum[1] / n, drift_sum[2] / n,
                            drift_abs[0] / n, drift_abs[1] / n, drift_abs[2] / n, (unsigned long long)cpu_streams,
                            (unsigned long long)gpu_streams);
                drift_sum[0] = drift_sum[1] = drift_sum[2] = 0;
                drift_abs[0] = drift_abs[1] = drift_abs[2] = 0;
                drift_n = cpu_streams = gpu_streams = 0;
            }
            if (now - window >= std::chrono::seconds(10)) {
                window = now;
                for (auto& [key, counts] : seen) {
                    if (counts.first) {
                        std::printf("Particle log: vs %016llx ps %016llx prim %u indexed %d draws %llu vertices %llu\n",
                                    (unsigned long long)std::get<0>(key), (unsigned long long)std::get<1>(key),
                                    std::get<2>(key), int(std::get<3>(key)), (unsigned long long)counts.first,
                                    (unsigned long long)counts.second);
                        counts = {};
                    }
                }
            }
        }
    }
    // lbppc: LBP3 draws into the display buffer several times a frame: the copy of the finished
    // frame, then the UI on top. The copy (the first after scene draws) ends the frame: its
    // camera and the frame generation inputs are taken; the next one is the first UI draw,
    // before which the display buffer holds the picture without UI.
    bool frame_start = true;
    lbp_draw_matrix = false;
    if (LbpCamera::Enabled() && regs.color_buffers[0] &&
        FrameCapture::IsDisplayBuffer(regs.color_buffers[0].Address())) {
        lbp_display_image = cb_descs[0].first;
        if (lbp_scene_ended) {
            // The camera and frame generation's depth were taken at the game's marker (LbpSceneEnd).
            lbp_scene_ended = false;
            lbp_hudless_pending = true;
        } else if (lbp_camera.HasScene()) {
            LbpEndScene();
            lbp_hudless_pending = true;
        } else {
            frame_start = false;
            // No frame starts without LbpCamera's scene draws (LBPPC_SR_UI_SWITCH's cam=0): the switch is read here.
            upscaler->ReadSrUiSwitch();
            // With the game's markers the picture before the UI is taken where FinalComp ends (LbpFinalCompEnd):
            // its second draw (a full-screen pass) came after this point, and the UI composition then counted
            // 68-78% of the frame as UI, so the generated frames showed this frame unchanged.
            if (lbp_hudless_pending && !lbp_final_comp_markers) {
                lbp_hudless_pending = false;
                upscaler->CaptureHudlessNow(cb_descs[0].first);
            }
        }
    }
    // bbport: the pass copying a finished frame to a display buffer; the previous draw's
    // target is that frame.
    if (frame_start && camera_motion->Enabled() && regs.color_buffers[0] &&
        FrameCapture::IsDisplayBuffer(regs.color_buffers[0].Address()) &&
        (!camera_motion->ViewProjectionMode() || profile_scene_seen)) {
        // lbp3 profiles: the game's UI is drawn into the display buffer too; only the first
        // display-buffer draw after scene geometry starts a frame.
        profile_scene_seen = false;
        scene_started = false;
        // LBP3 object motion: level geometry (vs 9d4e1cf1) is drawn into the scene depth
        // before the first main-shader draw names it; reuse last frame's scene depth until then.
        if (camera_motion->Depth()) {
            motion_last_depth = camera_motion->Depth();
        }
        // lbp3: F108 super resolution: the upscale to the output size (the display buffers), before
        // this frame's camera, depth and object motion are cleared; this display pass samples it.
        if (upscaler->Enabled() && upscaler->SuperResolution()) {
            upscaler->OnDisplayPass();
        }
        // lbp3 B5-CULL TRACE (diagnostic, LBP3_B5CULL_TRACE=<file>): once the file exists, the next 8 frames'
        // scene-depth draws are printed (B5TR lines) with their jitter.
        {
            static const char* trace_file = std::getenv("LBP3_B5CULL_TRACE");
            if (b5_trace_frames) --b5_trace_frames;
            if (trace_file && !b5_trace_frames && std::remove(trace_file) == 0) b5_trace_frames = 9;
            if (b5_trace_frames)
                std::printf("B5TR frame end: depth %u last %u jitter %.3f %.3f\n", camera_motion->Depth().index,
                            camera_motion->LastDepth().index, upscaler->Jitter()[0], upscaler->Jitter()[1]);
        }
        // lbppc diagnostics (UI and the upscaler): LBPPC_UI_TRACE=<file>: once the file exists, every draw of the
        // next 3 frames is printed (UITR lines): its marker scope, targets, viewport/scissor and jitter.
        {
            static const char* trace_file = std::getenv("LBPPC_UI_TRACE");
            if (ui_trace_frames) --ui_trace_frames;
            if (trace_file && !ui_trace_frames && std::remove(trace_file) == 0) ui_trace_frames = 4;
            if (ui_trace_frames)
                std::printf("UITR frame start (display draw into %u)\n", cb_descs[0].first.index);
        }
        camera_motion->OnDisplayPass(cb_descs[0].first);
        if (upscaler->OnFrameStart()) {
            object_motion->InvalidateHistory();
            camera_motion->InvalidateHistory();
        }
        camera_motion->SetJitter(upscaler->Jitter());
        object_motion->OnFrameStart();
        ++gas_frame; // lbppc gas (T3): vk_gas_depth.cpp
        NoteFrameStart();
        static const char* scene_debug = std::getenv("LBP3_SCENE_DEBUG");
        scene_debug_frame = scene_debug && std::remove(scene_debug) == 0;
        scene_targets->debug = scene_debug_frame;
    }
    // lbp3: profiles run the upscaler before the trigger pixel shader's first draw of a frame.
    if (upscaler->Profile() && upscaler->Enabled()) {
        if (const auto* ps = pipeline->GetStages()[u32(Shader::SwStage::Fragment)]) {
            upscaler->OnPixelShader(ps->pgm_hash);
        }
        // lbppc (LBPPC_SR_UI_AFTER): the first draw into the scene colour after the scene (the UI the game draws
        // there): the upscale runs before it and the tail draws at the output size.
        const auto& r = Regs();
        // lbppc (TWOSCENES): FinalComp into a texture: the game keeps this picture for a fade and draws another
        // whole scene in the same frame. The tail ends here, or that scene would be drawn as UI.
        if (std::exchange(lbp_final_comp_begins, false) && upscaler->SrTail() && r.color_buffers[0] &&
            !FrameCapture::IsDisplayBuffer(r.color_buffers[0].Address())) {
            upscaler->EndSrTailEarly();
        }
        if (r.color_buffers[0] && upscaler->SrTailStarts(r.color_buffers[0].Address())) {
            upscaler->OnSrTail();
        }
    }
    bind_prepared = used_prepared;
    motion_draw = pipeline->GetGraphicsKey().motion_vectors;
    motion_geometry = 0;

    DREC_MARK(0);
    PrepareRenderState(pipeline);
    if (SkipOutputlessDraw(pipeline)) { // bbport (BB_SKIP_EMPTY_DRAWS)
        bind_prepared = nullptr;
        ResetBindings(false);
        return;
    }
    // lbp3 F82 diagnostics (LBP3_F82_DIAG=rgb0 / a1): at the scene target's first draw of a
    // frame (ps 3c4e8791 into the image the last masked fill went to), zero its retained RGB or
    // set its retained alpha to 1, to test whether anything reads them before they are redrawn.
    { // lbp3 F111 diagnostics (LBP3_F111_PSADDR=1): guest address of the post / thumbnail shaders.
        static const bool on = [] { const char* e = std::getenv("LBP3_F111_PSADDR"); return e && e[0] == '1'; }();
        if (on) {
            static std::vector<u64> seen;
            const auto* ps = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
            static constexpr u64 watch[] = {0x7a58d99b4b3f15d3ull, 0xce4378df10812628ull, 0x8b720f447f83ca28ull,
                                            0xa456b9675e8d3f98ull, 0x3c4e87916d80c7ffull, 0x09b7d8b71251aa2bull,
                                            0x6d4d5238b13eadc4ull, 0x33c89263dcb0a389ull};
            if (ps && std::find(std::begin(watch), std::end(watch), ps->pgm_hash) != std::end(watch) &&
                std::find(seen.begin(), seen.end(), ps->pgm_hash) == seen.end()) {
                seen.push_back(ps->pgm_hash);
                std::printf("F111 PS %016llx at guest %#llx\n", (unsigned long long)ps->pgm_hash,
                            (unsigned long long)Regs().ProgramForStage(0)->Address<VAddr>());
                F111AddPsWatch(Regs().ProgramForStage(0)->Address<VAddr>());
                std::fflush(stdout);
            }
        }
    }
    static const char* f82 = std::getenv("LBP3_F82_DIAG");
    if (f82 && VideoCore::TextureCache::FillMaskedEnabled() && cb_descs[0].first &&
        cb_descs[0].first == texture_cache.LastMaskedFillImage()) {
        const auto* ps = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
        if (ps && ps->pgm_hash == 0x3c4e87916d80c7ffULL) {
            static u32 hits = 0;
            if (++hits % 300 == 1) {
                std::printf("F82 diag %s: %u frames\n", f82, hits);
            }
            if (f82[0] == 'r') {
                texture_cache.DiagMaskImage(cb_descs[0].first, 0x00ffffffU, 0);
            } else if (f82[0] == 'a') {
                texture_cache.DiagMaskImage(cb_descs[0].first, 0xff000000U, 0xff000000U);
            }
        }
    }
    // lbp3 F83 experiment (LBP3_F83=1, LBP3_F83_EXP=nofb): LBP3's bloom source (ps
    // 33c89263) adds the previous frame's bloom (its last blur target, ps 104fa781) back in. Zero
    // that image right before the bloom source draws, so the bloom of a frame is only its own
    // blurred source: A/B for "the face bloom is too strong", not a fix.
    static const bool f83_nofb = [] {
        const char* env = std::getenv("LBP3_F83_EXP");
        return FrameCapture::F83() && env && std::strcmp(env, "nofb") == 0;
    }();
    if (f83_nofb) {
        static VideoCore::ImageId last_blur{};
        if (const auto* ps = pipeline->GetStages()[u32(Shader::SwStage::Fragment)]) {
            if (ps->pgm_hash == Shader::RenderScale::ProgramKey(Shader::RenderScale::BloomBlurPs) && cb_descs[0].first) {
                last_blur = cb_descs[0].first;
            } else if (ps->pgm_hash == Shader::RenderScale::ProgramKey(Shader::RenderScale::PostCompositePs) && last_blur) {
                static u32 hits = 0;
                if (++hits % 600 == 1) {
                    std::printf("F83 nofb: bloom feedback zeroed (%u frames)\n", hits);
                }
                texture_cache.DiagMaskImage(last_blur, 0xffffffffU, 0);
            }
        }
    }
    // lbp3: F96 BLOOMTICK (LBP3_60FPS_BLOOMTICK=0 off; only with variable rate above 60 fixed):
    // the bloom source (ps 33c89263) adds the previous bloom (last blur target, ps 104fa781) with
    // a loop gain per frame (F82). The steady state S / (1 - g) does not depend on the rate, the
    // rise does: at 150 presents/s it settled 2.5x faster than at the 60 Seth approved. The source
    // now reads the bloom kept at the last 60 Hz tick of the wall clock (LBP3_60FPS_BLOOMHZ), in
    // every present: the same recurrence per tick as at 60, while the source term itself still
    // updates per present. LBP3_60FPS_BLOOMKICK=<file>: zero the bloom when the file appears, a
    // step for measuring the rise (at any rate; diagnostics).
    // lbp3 F103 HOTENV (LBP3_F103_HOTENV=1 on, default off): the block below acts only on the two bloom
    // pixel shaders, but it read two environment variables on every draw (CRT lock + scan of the
    // environment, ~1100 draws per frame). It now runs only for those shaders or a kick file.
    // lbppc (merge M-R8): ON by default. The host profile of the GPU thread (m8-p30, movie level, 30 fps) had 12.8 % of
    // its time in these two getenv calls (ucrtbase from the lines below), about +2.4 ms a frame: the merge's per-draw
    // cost over beta 4 (7.3 against 4.0 us a draw). The block only acts on the two bloom shaders (and a kick file),
    // so skipping it for other draws changes nothing else. LBPPC_F103_HOTENV=0 (or their LBP3_F103_HOTENV=0) brings
    // back the read on every draw.
    static const bool f103_hotenv = [] {
        const char* e = std::getenv("LBPPC_F103_HOTENV");
        const bool on = !(e && e[0] == '0');
        std::printf("F103 HOTENV: %s (LBPPC_F103_HOTENV)\n", on ? "on" : "off");
        return on;
    }();
    static const char* const f103_kick_file = std::getenv("LBP3_60FPS_BLOOMKICK");
    const auto* f103_ps = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
    if (!f103_hotenv || f103_kick_file ||
        (f103_ps && (f103_ps->pgm_hash == Shader::RenderScale::ProgramKey(Shader::RenderScale::BloomBlurPs) ||
                     f103_ps->pgm_hash == Shader::RenderScale::ProgramKey(Shader::RenderScale::PostCompositePs)))) {
        const double hold_ms = [] { // lbp3: F98: read per bloom draw (one per frame), so the runtime's LIVEFILE BLOOMTICK=0/1 can switch it
            const char* e = std::getenv("LBP3_60FPS_BLOOMTICK");
            if (e && e[0] == '0') {
                return 0.0;
            }
            const char* hz = std::getenv("LBP3_60FPS_BLOOMHZ");
            return 1000.0 / (hz && std::atof(hz) > 0.0 ? std::atof(hz) : 60.0);
        }();
        static const char* kick_file = std::getenv("LBP3_60FPS_BLOOMKICK");
        const bool hold_on = hold_ms > 0.0 && Libraries::VideoOut::g_lbp3_timed_flips.load(std::memory_order_relaxed);
        if (hold_on || kick_file) {
            static VideoCore::ImageId bloom_last{};
            static double bloom_next = 0.0;
            if (const auto* ps = pipeline->GetStages()[u32(Shader::SwStage::Fragment)]) {
                if (ps->pgm_hash == Shader::RenderScale::ProgramKey(Shader::RenderScale::BloomBlurPs) && cb_descs[0].first) {
                    bloom_last = cb_descs[0].first;
                } else if (ps->pgm_hash == Shader::RenderScale::ProgramKey(Shader::RenderScale::PostCompositePs) && bloom_last) {
                    const double now = std::chrono::duration<double, std::milli>(
                                           std::chrono::steady_clock::now().time_since_epoch())
                                           .count();
                    if (kick_file && std::remove(kick_file) == 0) {
                        std::printf("LBP3 F96: bloom kick at %.1f ms\n", now);
                        texture_cache.DiagMaskImage(bloom_last, 0xffffffffU, 0);
                        bloom_next = 0.0;
                    }
                    if (hold_on) {
                        const bool tick = now >= bloom_next;
                        if (tick) { // the credit keeps the average at the tick rate between ticks
                            bloom_next = now - bloom_next > hold_ms ? now + hold_ms
                                                                    : bloom_next + hold_ms;
                        }
                        texture_cache.BloomHold(bloom_last, tick);
                    }
                }
            }
        }
    }
    // lbp3: F105 BLOOM (F1 Display > Post-processing > Bloom; lbp3.ini bloom=0/1, LBP3_BLOOM; live).
    // LBP3's bloom: source ps 33c89263 (480x270), 9-tap blurs ps 104fa781 (H, then V into the
    // image the final composite reads), composite ps 5ed16706 (post) or 8f2b909c (post + depth
    // of field): c = 1.3 * scene + bloom, then grade and vignette (F81/F82). With bloom off, the
    // last blur target since the source is zeroed right before the composite draws, so the
    // composite adds 0 and everything else in it is unchanged. The source's feedback term
    // (previous bloom, F82) then reads 0 too; turning bloom on rebuilds it like a scene change.
    // Pixel shader hash compares only (no environment reads on this per-draw path, F103).
    if (f103_ps) {
        static VideoCore::ImageId f105_blur{};
        static bool f105_have = false;  // a blur ran since the last source (this frame's chain)
        static bool f105_known = false; // f105_blur was set once
        const u64 h = f103_ps->pgm_hash;
        const bool composite = (h >> 32) == 0x5ed16706ULL || (h >> 32) == 0x8f2b909cULL;
        if (h == Shader::RenderScale::ProgramKey(Shader::RenderScale::PostCompositePs)) {
            f105_have = false;
        } else if (h == Shader::RenderScale::ProgramKey(Shader::RenderScale::BloomBlurPs) && cb_descs[0].first) {
            f105_blur = cb_descs[0].first;
            f105_have = f105_known = true;
        }
        // LBP3_F105_DBG=1 (read once): one line whenever the display path changes (composite pixel
        // shader, and whether this frame ran the bloom chain before it), with the frame count.
        static const bool f105_dbg = std::getenv("LBP3_F105_DBG") != nullptr;
        if (f105_dbg && (composite || (h >> 32) == 0x4d3d6de4ULL)) {
            static u64 last_h = 0;
            static bool last_have = false;
            static u32 n = 0;
            ++n;
            if (h != last_h || f105_have != last_have) {
                std::printf("F105 path: composite ps %016llx bloom chain %s (after %u composites)\n",
                            (unsigned long long)h, f105_have ? "yes" : "no", n);
                last_h = h;
                last_have = f105_have;
                n = 0;
            }
        }
        if (composite && f105_known) {
            if (!Lbp3Settings::Get().bloom.load(std::memory_order_relaxed)) {
                static u32 f105_hits = 0;
                if (f105_hits++ % 1800 == 0) {
                    if (const auto* bi = texture_cache.TryGetImage(f105_blur, 0)) {
                        std::printf("F105 BLOOM off: bloom image 0x%llx %ux%u zeroed before composite ps %016llx (%u)\n",
                                    (unsigned long long)bi->info.guest_address, bi->info.size.width,
                                    bi->info.size.height, (unsigned long long)h, f105_hits);
                    }
                }
                texture_cache.DiagMaskImage(f105_blur, 0xffffffffU, 0);
            }
        }
        if (composite) {
            f105_have = false;
        }
    }
    // lbp3 F61: the first draw after the upscale tested against the scene depth (overlays).
    if (upscaler->Enabled() && upscaler->Resolved() && db_desc.first &&
        camera_motion->SceneDepth(db_desc.first)) {
        upscaler->OnPostDraw(cb_descs[0].first, db_desc.first);
    }
    if (upscaler->Enabled() && std::popcount(pipeline->GetGraphicsKey().mrt_mask) == 1) {
        const auto& viewport = Regs().viewports[0];
        upscaler->OnDraw(pipeline->GetStage(Shader::SwStage::Vertex).pgm_hash,
                         cb_descs[0].first, db_desc.first,
                         UiComposition::NativeViewport(viewport.xscale * 2, viewport.yscale * 2));
    }
    const PreparedDraw* draw_prepared = bind_prepared;
    // lbp3: vertex and index buffers are resolved while the helper binds textures (their
    // commands are recorded after BeginRendering, as before).
    draw_inputs = {pipeline, draw_prepared, index_offset, is_indexed, true, false};
    // lbppc diagnostics (#43): LBPPC_VOLUME_DRAW_LOG=<hex address>: draws into the colour target at that address
    // (the wind volume's slices) are logged with their state and vertex data; LBPPC_VOLUME_DRAW_DUMP=<n> dumps the
    // target (BB_DUMP_DIR/voldraw_<addr>.raw) right after the n-th run of such draws, in GPU order.
    static const VAddr volume_draw_addr = [] {
        const char* env = std::getenv("LBPPC_VOLUME_DRAW_LOG");
        return env ? VAddr(std::strtoull(env, nullptr, 16)) : VAddr(0);
    }();
    static u32 volume_draw_runs = 0;
    static bool volume_draw_last = false;
    static VideoCore::ImageId volume_draw_image{};
    const bool volume_draw = volume_draw_addr && regs.color_buffers[0] &&
                             regs.color_buffers[0].Address() == volume_draw_addr;
    if (volume_draw_addr && volume_draw_last && !volume_draw) {
        volume_draw_last = false;
        static const u32 dump_run = [] {
            const char* env = std::getenv("LBPPC_VOLUME_DRAW_DUMP");
            return env ? u32(std::strtoul(env, nullptr, 0)) : ~0u;
        }();
        if (volume_draw_runs == dump_run && volume_draw_image) {
            const char* dir = std::getenv("BB_DUMP_DIR");
            runtime.DumpImage(&texture_cache.GetImage(volume_draw_image),
                              std::format("{}/voldraw_{:x}.raw", dir && *dir ? dir : "out/dump", volume_draw_addr));
            std::printf("Volume draw: dumped after run %u\n", volume_draw_runs);
        }
        ++volume_draw_runs;
    }
    // lbppc gas (T3, vk_gas_depth.cpp): the diagnostic dump sees the gas depth as the game left it, then the scene
    // depth goes into it before the first gas face pass.
    GasDumpBeforeDraw(pipeline);
    GasDepthBeforeDraw(pipeline, Regs().depth_control.depth_write_enable);
    DREC_MARK(1);
    const bool bound = BindResources(pipeline);
    DREC_MARK(2);
    bind_prepared = nullptr; // indirect draws and dispatches bind without prepared sharps
    const bool inputs_resolved = draw_inputs.resolved;
    draw_inputs.pending = false;
    if (!bound) {
        return;
    }
    // lbp3 F83: LBP3_F83_SKIP_PS (with LBP3_F83=1) leaves these pixel shaders' draws out.
    if (FrameCapture::F83()) {
        if (const auto* skip_ps = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
            skip_ps && F83SkipShader(skip_ps->pgm_hash)) {
            return;
        }
    }
    // lbp3 F85 trace (LBP3_F85_TRACE=1): colour-target writes, and the images LBP3's final
    // composite (ps 5ed16706) or a draw into a display buffer samples.
    if (VideoCore::TextureCache::F85Trace()) {
        F85NoteDraw(pipeline);
    }
    const auto state = BeginRendering(pipeline);
    // lbppc diagnostics: LBPPC_PASS_LOG=<marker text> (with BB_DRAW_PIPE=0): the render state of draws inside the
    // game's passes of that name: targets, depth test, reduced (scene proxy) or native, depth attachment.
    if (lbppc_pass_depth.load(std::memory_order_relaxed) > 0) {
        static std::map<std::pair<u64, u64>, u64> seen;
        u64 hashes[2] = {};
        for (const auto* stage : pipeline->GetStages()) {
            if (stage && stage->sw_stage == Shader::SwStage::Vertex) hashes[0] = stage->pgm_hash;
            if (stage && stage->sw_stage == Shader::SwStage::Fragment) hashes[1] = stage->pgm_hash;
        }
        const u64 n = seen[{hashes[0], hashes[1]}]++;
        lbppc_pass_draws[1].fetch_add(1, std::memory_order_relaxed);
        static auto window = std::chrono::steady_clock::now();
        if (std::chrono::steady_clock::now() - window >= std::chrono::seconds(5)) {
            window = std::chrono::steady_clock::now();
            std::printf("Pass log: draws issued %llu, recorded %llu, programs %zu\n",
                        (unsigned long long)lbppc_pass_draws[0].exchange(0),
                        (unsigned long long)lbppc_pass_draws[1].exchange(0), seen.size());
        }
        if (n < 20 || n % 300 == 0) {
            const auto& dc = regs.depth_control;
            const auto& da = state.depth_stencil_attachment;
            std::string depth = "-";
            if (db_desc.first) {
                const auto& d = texture_cache.GetImage(db_desc.first);
                depth = fmt::format("{:#x} {}x{} {} proxy {}", d.info.guest_address, d.info.size.width,
                                    d.info.size.height, vk::to_string(d.info.pixel_format),
                                    d.scene_proxy ? 1 : 0);
            }
            std::string color = "-";
            if (cb_descs[0].first) {
                const auto& c = texture_cache.GetImage(cb_descs[0].first);
                color = fmt::format("{:#x} {}x{}x{} layers {} slice {} uid {} proxy {}", c.info.guest_address,
                                    c.info.size.width, c.info.size.height, c.info.size.depth,
                                    c.info.resources.layers, cb_descs[0].second.view_info.range.base.layer,
                                    c.image_uid, c.scene_proxy ? 1 : 0);
            }
            // The fragment program's first constant buffer, as guest memory holds it now.
            for (const auto sw : {Shader::SwStage::Vertex, Shader::SwStage::Fragment}) {
                const auto* info = pipeline->GetStages()[u32(sw)];
                if (!info) continue;
                u32 shown = 0;
                for (const auto& resource : info->buffers) {
                    if (resource.IsSpecial() || shown >= 3) continue;
                    const auto buffer = resource.GetSharp(*info);
                    if (!buffer.Valid() || buffer.base_address == 0 || buffer.GetSize() < 16) continue;
                    ++shown;
                    float c[4];
                    std::memcpy(c, reinterpret_cast<const void*>(buffer.base_address), sizeof(c));
                    std::printf("Pass log:   %s buffer at %#llx size %#x stride %u: %g %g %g %g\n",
                                sw == Shader::SwStage::Vertex ? "vs" : "ps",
                                (unsigned long long)buffer.base_address, buffer.GetSize(),
                                u32(buffer.GetStride()), c[0], c[1], c[2], c[3]);
                }
            }
            std::printf("Pass log: #%llu vs %016llx ps %016llx mrt %#x color %s depth %s | test %u write %u func %u "
                        "| attached %u clear %u | reduced %u state %ux%u blend %u | stencil %u bounds %u "
                        "%g..%g\n",
                        (unsigned long long)n, (unsigned long long)hashes[0], (unsigned long long)hashes[1],
                        pipeline->GetGraphicsKey().mrt_mask, color.c_str(), depth.c_str(), u32(dc.depth_enable),
                        u32(dc.depth_write_enable), u32(dc.depth_func), u32(da.has_depth),
                        u32(da.depth_clear), push_data.scene_size != 0 ? 1u : 0u, u32(state.width),
                        // (merge: their rasterizer has no UI redirect pass, so beta 4's "ui" field is gone)
                        u32(state.height), u32(regs.blend_control[0].enable),
                        u32(dc.stencil_enable), u32(dc.depth_bounds_enable), regs.depth_bounds_min,
                        regs.depth_bounds_max);
            // Gas G3: how fragment z is made (viewport 0's z transform, clip-space mode, depth clamp range).
            const auto& vp = regs.viewports[0];
            const auto& vc = regs.viewport_control;
            std::printf("Pass log:   viewport z scale %g offset %g (enable %u %u, z transformed %u) clip space %u "
                        "clip disable %u zclip near %u | z range %g..%g | x scale %g offset %g y scale %g offset %g\n",
                        vp.zscale, vp.zoffset, u32(vc.zscale_enable), u32(vc.zoffset_enable),
                        u32(vc.z_transformed), u32(regs.clipper_control.clip_space),
                        u32(regs.clipper_control.clip_disable), u32(!regs.clipper_control.zclip_near_disable),
                        regs.viewport_depths[0].zmin, regs.viewport_depths[0].zmax, vp.xscale, vp.xoffset,
                        vp.yscale, vp.yoffset);
        }
    }
    if (volume_draw) {
        volume_draw_last = true;
        volume_draw_image = cb_descs[0].first;
        const u32 run = volume_draw_runs;
        if (run < 2 || run % 100 == 0) {
            std::string cb1 = "-";
            if (regs.color_buffers[1]) {
                cb1 = fmt::format("{:#x} slice {}..{} fmt {} image {}", regs.color_buffers[1].Address(),
                                  regs.color_buffers[1].BaseSlice(), regs.color_buffers[1].NumSlices(),
                                  u32(regs.color_buffers[1].GetDataFmt()),
                                  cb_descs[1].first ? texture_cache.GetImage(cb_descs[1].first).image_uid : 0u);
            }
            u32 uid = 0, depth = 0;
            if (cb_descs[0].first) {
                const auto& c = texture_cache.GetImage(cb_descs[0].first);
                uid = c.image_uid;
                depth = c.info.size.depth;
            }
            const auto& vr = cb_descs[0].second.view_info.range;
            std::printf("Volume draw: run %u slice %u..%u (view layer %u count %u, image uid %u depth %u) cb1 %s | "
                        "target mask %#x shader mask %#x export %#x mode %u blend %u | prim %u indices %u indexed %u "
                        "| %ux%u\n",
                        run, regs.color_buffers[0].BaseSlice(), regs.color_buffers[0].NumSlices(), vr.base.layer,
                        vr.extent.layers, uid, depth, cb1.c_str(), regs.color_target_mask.raw,
                        regs.color_shader_mask.raw, regs.color_export_format.raw,
                        u32(regs.color_control.mode), u32(regs.blend_control[0].enable),
                        u32(regs.primitive_type), regs.num_indices, u32(is_indexed), u32(state.width),
                        u32(state.height));
            if (const auto& fetch = pipeline->GetFetchShader(); fetch && regs.color_buffers[0].BaseSlice() == 0) {
                const auto& vs_info = pipeline->GetStage(Shader::SwStage::Vertex);
                for (const auto& a : fetch->attributes) {
                    const auto sharp = a.GetSharp(vs_info);
                    std::string vals;
                    const u32 stride = u32(sharp.GetStride());
                    for (u32 k = 0; k < 4 && sharp.base_address && stride && k < sharp.num_records; ++k) {
                        u32 words[4] = {};
                        std::memcpy(words, reinterpret_cast<const void*>(sharp.base_address + u64(k) * stride),
                                    std::min<u32>(stride, 16));
                        vals += fmt::format(" ({:08x} {:08x} {:08x} {:08x})", words[0], words[1], words[2], words[3]);
                    }
                    std::printf("Volume draw:   attr %u vgpr %u V# %#llx stride %u records %u dfmt %u nfmt %u "
                                "gpu-modified %d:%s\n",
                                // (merge: their VertexAttribute has no semantic; its index in the list)
                                u32(&a - fetch->attributes.data()), a.dest_vgpr,
                                (unsigned long long)sharp.base_address, stride,
                                sharp.num_records, u32(sharp.GetDataFmt()), u32(sharp.GetNumberFmt()),
                                int(sharp.base_address && buffer_cache.IsRegionGpuModified(sharp.base_address,
                                                                                           4 * stride)),
                                vals.c_str());
                }
                std::string inputs;
                for (u32 i = 0; i < regs.num_interp; ++i) {
                    const auto& in = regs.ps_inputs[i];
                    inputs += fmt::format(" [{}: offset {} default {}/{} flat {}]", i, u32(in.input_offset),
                                          u32(in.use_default), u32(in.default_value), u32(in.flat_shade));
                }
                std::printf("Volume draw:   ps inputs %u:%s\n", u32(regs.num_interp), inputs.c_str());
                for (const auto sw : {Shader::SwStage::Vertex, Shader::SwStage::Fragment}) {
                    const auto* info = pipeline->GetStages()[u32(sw)];
                    if (!info) continue;
                    for (const auto& resource : info->buffers) {
                        if (resource.IsSpecial()) continue;
                        const auto buffer = resource.GetSharp(*info);
                        if (!buffer.Valid() || buffer.base_address == 0) continue;
                        const u32 n = std::min<u32>(buffer.GetSize() / 4, 32);
                        std::string words;
                        for (u32 k = 0; k < n; ++k) {
                            float f;
                            std::memcpy(&f, reinterpret_cast<const void*>(buffer.base_address + 4 * k), 4);
                            words += fmt::format(" {:g}", f);
                        }
                        std::printf("Volume draw:   %s constants %#llx gpu-modified %d:%s\n",
                                    sw == Shader::SwStage::Vertex ? "vs" : "ps",
                                    (unsigned long long)buffer.base_address,
                                    int(buffer_cache.IsRegionGpuModified(buffer.base_address, 4 * n)),
                                    words.c_str());
                    }
                }
            }
        }
    }
    DREC_MARK(3);

    if (!inputs_resolved) {
        ResolveVertexBuffers(pipeline, draw_prepared);
        if (is_indexed) {
            ResolveIndexBuffer(index_offset);
        }
    }
    EmitVertexBuffers();
    if (is_indexed) {
        EmitIndexBuffer();
    }

    if (needs_barrier) {
        runtime.FlushBarriers();
    }

    DREC_MARK(4);
    // lbp3: screen-space (clip disabled) draws into the upscaler's output-size images.
    push_data.xscale *= target_scale[0];
    push_data.xoffset *= target_scale[0];
    push_data.yscale *= target_scale[1];
    push_data.yoffset *= target_scale[1];
    if (SceneProfile::Lbp3ObjectMotion() && MotionLogActive() && db_desc.first &&
        (MotionSceneTarget() || motion_draw)) {
        const auto* ps = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
        std::printf("MVSCENE f%llu vs %016llx ps %016llx motion %d geometry %d scene %d n %u inst %u "
                    "targets %d depth %llx %ux%u\n",
                    (unsigned long long)object_motion->Frame(),
                    (unsigned long long)pipeline->GetStage(Shader::SwStage::Vertex).pgm_hash,
                    (unsigned long long)(ps ? ps->pgm_hash : 0), int(motion_draw),
                    int(motion_geometry != 0), int(MotionSceneTarget()), regs.num_indices,
                    regs.num_instances.NumInstances(),
                    int(std::popcount(pipeline->GetGraphicsKey().mrt_mask)),
                    (unsigned long long)texture_cache.GetImage(db_desc.first).info.guest_address,
                    texture_cache.GetImage(db_desc.first).info.size.width,
                    texture_cache.GetImage(db_desc.first).info.size.height);
    }
    if (motion_draw && !motion_geometry && SceneProfile::Lbp3ObjectMotion()) {
        // LBP3 EsGs draws may fetch without vertex buffer bindings: identity from the indices.
        motion_geometry = motion_layout = 1;
        motion_vb0 = motion_vb1 = 0;
    }
    if (motion_draw && motion_geometry) {
        const auto& vs = pipeline->GetStage(Shader::SwStage::Vertex);
        const auto [base_vertex, first_instance] =
            GetDrawOffsets(regs, vs, pipeline->GetFetchShader());
        const u32 index_size =
            regs.index_buffer_type.index_type == AmdGpu::IndexType::Index16 ? 2u : 4u;
        const VAddr index_address = is_indexed
            ? regs.index_base_address.Address<VAddr>() + u64(index_offset) * index_size : 0;
        // Without a character-size skeleton the draw is gated on its bone palette changing
        // since last frame (model constants follow the camera, the palette does not). The
        // check comes first: most gated draws are static world pieces with long index lists.
        static const bool all_motion = [] {
            const char* value = std::getenv("LBP3_OBJECT_MOTION_ALL");
            return value && value[0] == '1';
        }();
        // LittleBigPlanet 3: vertices are world space (CPU-deformed), the constants hold only
        // the camera: every scene draw stores its clip positions (no palette gate). Draws
        // outside the scene targets get no history (scratch attachment).
        const bool lbp3 = SceneProfile::Lbp3ObjectMotion();
        bool gated = !all_motion && !lbp3;
        u64 palette = 0;
        for (const auto& resource : vs.buffers) {
            if (lbp3) break;
            if (resource.IsSpecial()) continue;
            const auto buffer = resource.GetSharp(vs);
            const u32 size = buffer.GetSize();
            if (!buffer.Valid() || buffer.GetStride() != 16) continue;
            const auto role = Motion::ClassifyBuffer(size);
            if (role == Motion::BufferRole::Skeleton) {
                gated = false;
                break;
            }
            const VAddr address = buffer.base_address;
            if (role == Motion::BufferRole::SmallSkeleton &&
                memory->IsValidGpuMapping(address, 0) &&
                memory->ClampRangeSize(address, size) == size) {
                palette = XXH3_64bits_withSeed(reinterpret_cast<const void*>(address), size,
                                               palette);
            }
        }
        push_data.motion_param = 0;
        if (lbp3 && !MotionSceneTarget()) {
            gated = true; // no history outside the scene (palette 0: never "moving")
        }
        if (!gated || object_motion->Moving({.shader = vs.pgm_hash,
                                             .geometry = motion_geometry,
                                             .indices = index_address,
                                             .index_count = regs.num_indices,
                                             .instances = regs.num_instances.NumInstances(),
                                             .first_instance = first_instance},
                                            palette)) {
            Motion::VertexRange range{base_vertex, regs.num_indices};
            u64 topology = 0;
            if (is_indexed) {
                range = {};
                const u64 bytes = u64(regs.num_indices) * index_size;
                if (index_address && memory->IsValidGpuMapping(index_address, 0) &&
                    memory->ClampRangeSize(index_address, bytes) == bytes) {
                    const bool restart = regs.enable_primitive_restart != 0;
                    const u32 count = regs.num_indices;
                    const auto scanned = object_motion->IndexRange(
                        {index_address, count, index_size, s32(base_vertex), restart}, [&] {
                            const auto* data = reinterpret_cast<const void*>(index_address);
                            const auto scan_range =
                                index_size == 2
                                    ? Motion::IndexedRange(
                                          std::span(static_cast<const u16*>(data), count),
                                          s32(base_vertex), restart)
                                    : Motion::IndexedRange(
                                          std::span(static_cast<const u32*>(data), count),
                                          s32(base_vertex), restart);
                            return Motion::IndexRangeCache::Result{scan_range,
                                                                   XXH3_64bits(data, bytes)};
                        });
                    range = scanned.range;
                    topology = scanned.topology;
                }
            }
            // Debug view (F1 > Debug view = Motion vectors): mark draws whose vertex data
            // changed since last frame (LBP3 rewrites moving things' world-space vertices).
            bool moving = false;
            if (lbp3 && Lbp3Settings::Get().debug_view == Lbp3Settings::DebugMotion &&
                motion_vb0 && range.count) {
                const u64 stride = motion_vb_stride ? motion_vb_stride : 16;
                const VAddr start = motion_vb0 + u64(range.first) * stride;
                const u64 bytes = std::min<u64>(u64(range.count) * stride, 4u << 20);
                if (memory->IsValidGpuMapping(start, 0) &&
                    memory->ClampRangeSize(start, bytes) == bytes) {
                    const u64 key = XXH3_64bits_withSeed(&index_address, sizeof(index_address),
                                                         vs.pgm_hash ^ regs.num_indices);
                    const u64 hash = XXH3_64bits(reinterpret_cast<const void*>(start), bytes);
                    const u64 frame = object_motion->Frame();
                    auto& entry = motion_data_hashes[key];
                    moving = entry.frame + 1 == frame && entry.hash != hash;
                    if (entry.frame != frame) {
                        entry = {hash, frame};
                    }
                }
                if (motion_data_hashes.size() > 65536) {
                    motion_data_hashes.clear();
                }
            }
            // lbp3 LBP3: EsGs draws (Sackboy's body, vs 95fc9845) store the geometry shader's
            // emitted vertices: slot = input primitive * declared output vertices + emit index.
            u32 motion_instances = regs.num_instances.NumInstances();
            u32 motion_first_instance = first_instance;
            if (const auto* gs = pipeline->GetStages()[u32(Shader::SwStage::Geometry)]) {
                u32 prims = 0;
                switch (regs.primitive_type) {
                case AmdGpu::PrimitiveType::TriangleList:
                    prims = regs.num_indices / 3;
                    break;
                case AmdGpu::PrimitiveType::TriangleStrip:
                    prims = regs.num_indices >= 3 ? regs.num_indices - 2 : 0;
                    break;
                case AmdGpu::PrimitiveType::PointList:
                    prims = regs.num_indices;
                    break;
                case AmdGpu::PrimitiveType::LineList:
                    prims = regs.num_indices / 2;
                    break;
                case AmdGpu::PrimitiveType::AdjLineList: // LBP3 95fc9845: 12 vertices per line
                    prims = regs.num_indices / 4;
                    break;
                case AmdGpu::PrimitiveType::AdjTriangleList:
                    prims = regs.num_indices / 6;
                    break;
                default:
                    break;
                }
                // Primitive restart only matters for strips.
                const bool strip = regs.primitive_type == AmdGpu::PrimitiveType::TriangleStrip;
                const bool ok = gs->gs_output_vertices != 0 && prims != 0 && motion_instances == 1 &&
                                (!strip || regs.enable_primitive_restart == 0);
                range = ok ? Motion::VertexRange{0, prims * gs->gs_output_vertices}
                           : Motion::VertexRange{};
                static int gs_logged = 0;
                if (!ok && gs_logged < 8) {
                    ++gs_logged;
                    std::printf("Object motion: geometry draw skipped (prim %u, n %u, out vertices %u, "
                                "instances %u, restart %u)\n",
                                u32(regs.primitive_type), regs.num_indices, gs->gs_output_vertices,
                                motion_instances, u32(regs.enable_primitive_restart));
                }
                motion_first_instance = 0;
            }
            push_data.motion_param = object_motion->PrepareDraw({
                .shader = vs.pgm_hash,
                .geometry = lbp3 && MotionKeyNoAddress() ? motion_layout : motion_geometry,
                .indices = index_address,
                .topology = topology,
                .index_count = regs.num_indices,
                .instances = motion_instances,
                .first_instance = motion_first_instance,
                .vertices = range,
            }, moving);
            if (lbp3) {
                LogMotionDraw(vs.pgm_hash, index_address, regs.num_indices, base_vertex, range);
            }
        }
    }
    DREC_MARK(5);
    pipeline->BindResources(set_writes, push_data);
    DREC_MARK(6);
    // lbp3: jitter geometry drawn with the scene depth, not full-screen passes (a shifted
    // full-screen quad leaves an edge column unwritten).
    draw_jitter = {};
    if (upscaler->Enabled() && camera_motion->SceneDepth(db_desc.first) &&
        (regs.num_indices > 6 || regs.num_instances.NumInstances() > 1 ||
         SmallSceneDrawJittered(regs, pipeline->GetStage(Shader::SwStage::Vertex).pgm_hash))) {
        draw_jitter = upscaler->JitterFor(cb_descs[0].first, db_desc.first); // lbp3: F108
    }
    if (ui_trace_frames) {
        TraceUiDraw(pipeline, 0);
    }
    if (b5_trace_frames && db_desc.first) {
        const auto& di = texture_cache.GetImage(db_desc.first);
        if (di.info.size.width >= 640) {
            const auto* ps = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
            std::printf("B5TR vs %016llx ps %016llx col %u dep %u scene %d sd %u n %u inst %u dfunc %u dwr %u mask %x jit %.3f %.3f res %d\n",
                        (unsigned long long)pipeline->GetStage(Shader::SwStage::Vertex).pgm_hash,
                        (unsigned long long)(ps ? ps->pgm_hash : 0), cb_descs[0].first ? cb_descs[0].first.index : 0u,
                        db_desc.first.index, int(camera_motion->SceneDepth(db_desc.first)), camera_motion->Depth().index,
                        regs.num_indices, regs.num_instances.NumInstances(), u32(regs.depth_control.depth_func),
                        u32(regs.depth_control.depth_write_enable), pipeline->GetGraphicsKey().mrt_mask,
                        draw_jitter[0], draw_jitter[1], int(upscaler->Resolved()));
        }
    }
    // lbp3: F108 NOOPSKIP (LBP3_F108_NOOPSKIP=1): a draw with no colour or depth/stencil attachment, no pixel
    // shader and no shader writes (buffers, storage images, our object vectors) changes nothing; LBP3 draws
    // ~6 such rect draws per present (each began an empty 32768x32768 render pass). Not recorded.
    static const bool noop_skip = [] { const char* v = std::getenv("LBP3_F108_NOOPSKIP"); return v && v[0] == '1'; }();
    if (noop_skip && state.num_color_attachments == 0 && !state.depth_stencil_attachment.image_view &&
        !pipeline->GetStages()[u32(Shader::SwStage::Fragment)] && !pipeline->GetGraphicsKey().motion_vectors) {
        bool writes = false;
        for (const auto* stage : pipeline->GetStages()) {
            if (!stage) continue;
            writes |= stage->has_storage_images;
            for (const auto& b : stage->buffers) writes |= b.is_written;
            for (const auto& im : stage->images) writes |= im.is_written;
        }
        if (!writes) {
            static std::atomic<u64> skipped{0};
            const u64 n = skipped.fetch_add(1, std::memory_order_relaxed) + 1;
            if (n == 1 || n % 100000 == 0) {
                std::printf("F108 NOOPSKIP: %llu draws without attachments, pixel shader or writes not recorded "
                            "(vs %016llx)\n", static_cast<unsigned long long>(n),
                            static_cast<unsigned long long>(pipeline->GetStage(Shader::SwStage::Vertex).pgm_hash));
            }
            ResetBindings(false);
            DrawRecProfReport();
            return;
        }
    }
    UpdateDynamicState(pipeline, is_indexed);
    MarkPass(pipeline, state);
    scheduler.BeginRendering(state);
    ClearMovieBars(state);
    DREC_MARK(7);

    const auto& vs_info = pipeline->GetStage(Shader::SwStage::Vertex);
    const auto& fetch_shader = pipeline->GetFetchShader();
    const auto [vertex_offset, instance_offset] = GetDrawOffsets(regs, vs_info, fetch_shader);

    const vk::Pipeline handle = pipeline->Handle();
    const vk::Pipeline square = SquarePass(*pipeline);
    const u32 num_indices = regs.num_indices;
    const u32 num_instances = regs.num_instances.NumInstances();
    const u32 first_vertex = vertex_offset;
    const u32 first_instance = instance_offset;
    u32 crumb = 0;
    if (Crumbs::PerDraw()) {
        const auto* ps_stage = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
        crumb = Crumbs::Note("draw%s vs %016llx ps %016llx n %u inst %u first %u",
                             is_indexed ? "Indexed" : "", (unsigned long long)vs_info.pgm_hash,
                             (unsigned long long)(ps_stage ? ps_stage->pgm_hash : 0), num_indices,
                             num_instances, first_vertex);
    } else if (const u32 pass = scheduler.CrumbPass()) {
        // Light breadcrumbs: CPU note only (shader hashes of the pass), no GPU command.
        const auto* ps_stage = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
        Crumbs::NoteDraw(pass, 'i', vs_info.pgm_hash, ps_stage ? ps_stage->pgm_hash : 0,
                         num_indices);
    }
    scheduler.Record([=](vk::CommandBuffer cmdbuf) {
        if (crumb) {
            Crumbs::Mark(cmdbuf, crumb, false);
        }
        const auto draw = [&] {
            if (is_indexed) {
                cmdbuf.drawIndexed(num_indices, num_instances, 0, s32(first_vertex),
                                   first_instance);
            } else {
                cmdbuf.draw(num_indices, num_instances, first_vertex, first_instance);
            }
        };
        cmdbuf.bindPipeline(vk::PipelineBindPoint::eGraphics, handle);
        draw();
        if (square) [[unlikely]] {
            cmdbuf.bindPipeline(vk::PipelineBindPoint::eGraphics, square);
            draw();
        }
        if (crumb) {
            Crumbs::Mark(cmdbuf, crumb, true);
        }
    });
    // lbp3 F83 CBLOG (LBP3_F83=1): draws whose pixel shader is in LBP3_F83_CBLOG (hex
    // hashes) or whose index count is in LBP3_F83_CBLOG_IDX (decimal list) print the guest
    // address of the pixel shader's constant buffer 0 (V# base) and its dwords 0..11, every
    // LBP3_F83_CBLOG_EVERY (10) matches per key. The first draw of the first listed pixel shader
    // starts the LBP3_F83_SCAN memory scan for its dwords 4..6 (Newton's face emissive).
    if (FrameCapture::F83()) {
        F83CbLog(pipeline, num_indices);
        for (const auto id : f83_tex_pending) { // lbp3 F83 TEXDUMP, after the draw
            F83DumpTexture(instance, scheduler, runtime, texture_cache.GetImage(id));
        }
        f83_tex_pending.clear();
    }
    // lbp3 P6: DB_ALPHA_TO_MASK (0xA2DC) is not emulated (it sits in register padding).
    // Report each pixel shader that draws with it enabled, once.
    if (const u32 a2m = regs.reg_array[0xA2DC]; a2m & 1u) [[unlikely]] {
        const auto* a2m_ps = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
        static std::mutex a2m_mutex;
        static std::set<u64> a2m_seen;
        std::scoped_lock lock{a2m_mutex};
        if (a2m_seen.insert(a2m_ps ? a2m_ps->pgm_hash : 0).second) {
            LOG_WARNING(Render_Vulkan,
                        "Alpha-to-mask ignored: ps {:016x} DB_ALPHA_TO_MASK {:#010x} "
                        "AA_CONFIG {:#010x} blend0 {:#010x}",
                        a2m_ps ? a2m_ps->pgm_hash : 0, a2m, regs.reg_array[0xA2F8],
                        regs.reg_array[0xA1E0]);
        }
    }
    if (FrameCapture::Active()) {
        const auto* ps = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
        FrameCapture::Draw(vs_info.pgm_hash, ps ? ps->pgm_hash : 0, num_indices, num_instances);
        {
            // lbppc (debug, lights #9/#32): shader variants and clip state of the draw.
            const auto& gk = pipeline->GetGraphicsKey();
            auto perm = [](u64 base, u64 combined) -> int {
                for (int i = 0; i < 32; ++i) {
                    if (::HashCombine(base, u64(i)) == combined) {
                        return i;
                    }
                }
                return -1;
            };
            char note[200];
            std::snprintf(note, sizeof(note),
                          "\n  variants vs %d ps %d, user clip planes %#x, vs clip dist %u, cull dist %u, interp %u",
                          perm(vs_info.pgm_hash, gk.stage_hashes[u32(Shader::SwStage::Vertex)]),
                          ps ? perm(ps->pgm_hash, gk.stage_hashes[u32(Shader::SwStage::Fragment)]) : -2,
                          u32(regs.clipper_control.user_clip_plane_enable),
                          u32(regs.vs_output_control.clip_distance_enable),
                          u32(regs.vs_output_control.cull_distance_enable), u32(regs.num_interp));
            FrameCapture::Note(note);
            const auto& vp = regs.viewports[0];
            const auto& sc = regs.viewport_scissors[0];
            const auto& gs = regs.generic_scissor;
            const u32 isz = regs.index_buffer_type.index_type == AmdGpu::IndexType::Index16 ? 2u : 4u;
            const VAddr ia = is_indexed ? regs.index_base_address.Address<VAddr>() + u64(index_offset) * isz : 0;
            u32 idx[4]{};
            if (ia && memory->IsValidGpuMapping(ia, 0)) {
                for (u32 k = 0; k < 4; ++k) {
                    idx[k] = isz == 2 ? reinterpret_cast<const u16*>(ia)[k] : reinterpret_cast<const u32*>(ia)[k];
                }
            }
            char geom[300];
            std::snprintf(geom, sizeof(geom),
                          "\n  geom: indexed %d at %#llx (offset %u) first %u %u %u %u, vertex offset %u, vp scale %g,%g off %g,%g, "
                          "vp scissor %u,%u-%u,%u, generic %u,%u-%u,%u",
                          int(is_indexed), (unsigned long long)ia, index_offset, idx[0], idx[1], idx[2], idx[3],
                          vertex_offset, vp.xscale, vp.yscale, vp.xoffset, vp.yoffset, u32(sc.top_left_x),
                          u32(sc.top_left_y), u32(sc.bottom_right_x), u32(sc.bottom_right_y), u32(gs.top_left_x),
                          u32(gs.top_left_y), u32(gs.bottom_right_x), u32(gs.bottom_right_y));
            FrameCapture::Note(geom);
            const auto& cb0 = regs.color_buffers[0];
            std::snprintf(geom, sizeof(geom),
                          "\n  cb0: base %#llx slices %u..%u (base slice %u, count %u), linear_general %u, target mask %#x",
                          (unsigned long long)(u64(cb0.base_address) << 8), u32(cb0.view.slice_start),
                          u32(cb0.view.slice_max), cb0.BaseSlice(), cb0.NumSlices(), u32(cb0.info.linear_general),
                          u32(regs.color_target_mask.raw));
            FrameCapture::Note(geom);
        }
        // lbp3 F83: remember this pass's colour target (dumped when the pass ends).
        // The image's own address names the pass (the register copy may lag pipelined draws).
        if (FrameCapture::F83() && FrameCapture::IsRecording() && cb_descs[0].first &&
            F83DumpAddress(texture_cache.GetImage(cb_descs[0].first).info.guest_address)) {
            if (f83_dump.has && f83_dump.pending != cb_descs[0].first) {
                F83FlushDump({});
            }
            if (!f83_dump.has) {
                f83_dump.draws = 0;
            }
            f83_dump.pending = cb_descs[0].first;
            f83_dump.address = texture_cache.GetImage(cb_descs[0].first).info.guest_address;
            f83_dump.ps = ps ? ps->pgm_hash : 0;
            ++f83_dump.draws;
            f83_dump.has = true;
        }
        // lbp3 F83 DRAWBOX: the box of the target after this draw, plus the draw's ROP/DB state.
        if (FrameCapture::F83() && FrameCapture::IsRecording() && F83DrawBox().on &&
            cb_descs[0].first &&
            F83DrawTarget(texture_cache.GetImage(cb_descs[0].first).info.guest_address)) {
            static u32 crop_seq = 0;
            const auto& key = pipeline->GetGraphicsKey();
            const std::string line = std::format(
                "vs {:016x} ps {:016x} idx {} inst {} | {} | key blend en {} mask {:x} square {}",
                vs_info.pgm_hash, ps ? ps->pgm_hash : 0, num_indices, num_instances,
                F83DrawState(regs), u32(key.blend_controls[0].enable),
                u32(key.write_masks[0]), square ? 1 : 0);
            F83CropImage(instance, scheduler, runtime, texture_cache.GetImage(cb_descs[0].first),
                         crop_seq++, ps ? ps->pgm_hash : 0, num_indices, line);
        }
        if (const auto& bc = regs.blend_control[0]; bc.enable && regs.color_buffers[0]) {
            char note[128];
            std::snprintf(note, sizeof(note), "\n  blend ps %08x idx %u: src %u dst %u func %u z %u%u",
                          u32(ps ? ps->pgm_hash : 0), num_indices, u32(bc.color_src_factor),
                          u32(bc.color_dst_factor), u32(bc.color_func),
                          u32(regs.depth_control.depth_enable),
                          u32(regs.depth_control.depth_write_enable));
            FrameCapture::Note(note);
        }
        // lbp3 P6: raw ROP/DB state of every draw (blend MRT0-3, masks, A2M, stencil, cull,
        // poly offset fmt, EQAA, front-face encoding), to compare a glitching draw with HW docs.
        {
            const auto r = [&](u32 index) { return regs.reg_array[index]; };
            char note[384];
            std::snprintf(note, sizeof(note),
                          "\n  state ps %08x: blend %08x %08x %08x %08x tmask %08x smask %08x "
                          "colfmt %08x cbctl %08x dbctl %08x dbshd %08x a2m %08x stencil %08x "
                          "ref %08x/%08x su %08x pofmt %08x eqaa %08x aacfg %08x baryc %08x",
                          u32(ps ? ps->pgm_hash : 0), r(0xA1E0), r(0xA1E1), r(0xA1E2), r(0xA1E3),
                          r(0xA08E), r(0xA08F), r(0xA1C5), r(0xA202), r(0xA200), r(0xA203),
                          r(0xA2DC), r(0xA10B), r(0xA10C), r(0xA10D), r(0xA205), r(0xA2DE),
                          r(0xA201), r(0xA2F8), r(0xA1B8));
            FrameCapture::Note(note);
        }
        // Viewport 0 and the scissors of every draw (render-size bugs: a pass whose viewport or
        // scissor stays 1080p on a scaled target).
        {
            const auto& vp = regs.viewports[0];
            const auto& ss = regs.screen_scissor;
            const auto& gs = regs.generic_scissor;
            const auto& ws = regs.window_scissor;
            const auto& vs0 = regs.viewport_scissors[0];
            char note[256];
            std::snprintf(note, sizeof(note),
                          "\n  vp ps %08x: %.1f,%.1f %.1fx%.1f scr %d,%d-%d,%d gen %u,%u-%u,%u "
                          "win %u,%u-%u,%u vps %u,%u-%u,%u",
                          u32(ps ? ps->pgm_hash : 0), vp.xoffset - vp.xscale, vp.yoffset - vp.yscale,
                          2.0f * vp.xscale, 2.0f * vp.yscale, int(ss.top_left_x), int(ss.top_left_y),
                          int(ss.bottom_right_x), int(ss.bottom_right_y), u32(gs.top_left_x),
                          u32(gs.top_left_y), u32(gs.bottom_right_x), u32(gs.bottom_right_y),
                          u32(ws.top_left_x), u32(ws.top_left_y), u32(ws.bottom_right_x),
                          u32(ws.bottom_right_y), u32(vs0.top_left_x), u32(vs0.top_left_y),
                          u32(vs0.bottom_right_x), u32(vs0.bottom_right_y));
            FrameCapture::Note(note);
        }
    }
    DebugState.IncDrawCall();

    DREC_MARK(8);
    ResetBindings(false);
    scheduler.KickRecording();
    DREC_MARK(9);
    DrawRecProfReport();
}

void Rasterizer::DrawIndirect(bool is_indexed, VAddr arg_address, u32 offset, u32 stride,
                              u32 max_count, VAddr count_address, u16 vertex_sgpr_offset,
                              u16 instance_sgpr_offset) {
    RENDERER_TRACE;
    if (lbppc_particle_depth.load(std::memory_order_relaxed) > 0) {
        lbppc_particle_draws[1].fetch_add(1, std::memory_order_relaxed);
    }
    // bbport: like direct draws, handed to the recording thread after the pipeline selection
    // (else the GPU thread waited here for a whole frame of queued draws).
    const bool pipelined = UseDrawPipe() && FilterDrawPasses() &&
                           !Lbp3Toggle::Disabled(Lbp3Toggle::PipelinedIndirectDraws);
    if (!pipelined) {
        DrainDrawPipe();
        scheduler.PopPendingOperations();
        if (!FilterDraw()) {
            return;
        }
    }

    const DrawIndirectParams params = {
        .vertex_sgpr_offset = vertex_sgpr_offset,
        .instance_sgpr_offset = instance_sgpr_offset,
    };
    const GraphicsPipeline* pipeline = pipeline_cache.GetGraphicsPipeline(params, nullptr, true);
    if (!pipeline) {
        return;
    }
    if (Lbp3DrawDiff::Enabled() && DrawDiffDraw(pipeline, Regs(), true, memory)) {
        return;
    }
    const IndirectDraw indirect = {arg_address + offset, count_address, stride, max_count};
    if (pipelined) {
        PostDraw(pipeline, nullptr, is_indexed, 0, nullptr, &indirect);
        return;
    }
    DrawIndirectRecord(pipeline, is_indexed, indirect);
}

void Rasterizer::DrawIndirectRecord(const GraphicsPipeline* pipeline, bool is_indexed,
                                    const IndirectDraw& indirect) {
    const ImageReloadGuard image_reload_guard{*this};
    if (DrawPipe::OnStageB()) {
        FrameCapture::Poll();
        scheduler.PopPendingOperations();
    }
    const VAddr count_address = indirect.count;
    const u32 stride = indirect.stride;
    const u32 max_count = indirect.max_count;

    // Indirect arguments may be GPU-written: leave these draws on camera fallback.
    motion_draw = false;
    motion_geometry = 0;
    PrepareRenderState(pipeline);
    if (SkipOutputlessDraw(pipeline)) { // bbport (BB_SKIP_EMPTY_DRAWS)
        ResetBindings(false);
        return;
    }
    // lbp3 F61: the first draw after the upscale tested against the scene depth (overlays).
    if (upscaler->Enabled() && upscaler->Resolved() && db_desc.first &&
        camera_motion->SceneDepth(db_desc.first)) {
        upscaler->OnPostDraw(cb_descs[0].first, db_desc.first);
    }
    if (upscaler->Enabled() && std::popcount(pipeline->GetGraphicsKey().mrt_mask) == 1) {
        const auto& viewport = Regs().viewports[0];
        upscaler->OnDraw(pipeline->GetStage(Shader::SwStage::Vertex).pgm_hash,
                         cb_descs[0].first, db_desc.first,
                         UiComposition::NativeViewport(viewport.xscale * 2, viewport.yscale * 2));
    }
    if (!BindResources(pipeline)) {
        return;
    }
    const auto state = BeginRendering(pipeline);

    BindVertexBuffers(pipeline);
    if (is_indexed) {
        BindIndexBuffer(0, true);
    }

    const auto size = stride * max_count;
    const auto [buffer, base] = buffer_cache.ObtainBuffer(indirect.args, size, false);
    needs_barrier |= runtime.IsBufferAccessed(buffer, base, size);
    bound_buffers.emplace_back(buffer, base, size, vk::AccessFlagBits2::eIndirectCommandRead);

    const VideoCore::Buffer* count_buffer;
    u64 count_offset;
    if (count_address != 0) {
        std::tie(count_buffer, count_offset) = buffer_cache.ObtainBuffer(count_address, 4, false);
        needs_barrier |= runtime.IsBufferAccessed(count_buffer, count_offset, 4);
        bound_buffers.emplace_back(count_buffer, count_offset, 4,
                                   vk::AccessFlagBits2::eIndirectCommandRead);
    }

    if (needs_barrier) {
        runtime.FlushBarriers();
    }

    // lbp3: screen-space (clip disabled) draws into the upscaler's output-size images.
    push_data.xscale *= target_scale[0];
    push_data.xoffset *= target_scale[0];
    push_data.yscale *= target_scale[1];
    push_data.yoffset *= target_scale[1];
    pipeline->BindResources(set_writes, push_data);
    draw_jitter = {};
    if (upscaler->Enabled() && camera_motion->SceneDepth(db_desc.first)) {
        draw_jitter = upscaler->JitterFor(cb_descs[0].first, db_desc.first); // lbp3: F108
    }
    if (ui_trace_frames) {
        TraceUiDraw(pipeline, 1);
    }
    UpdateDynamicState(pipeline, is_indexed);
    MarkPass(pipeline, state);
    scheduler.BeginRendering(state);
    ClearMovieBars(state);

    ASSERT(stride == (is_indexed ? sizeof(VkDrawIndexedIndirectCommand)
                                 : sizeof(VkDrawIndirectCommand)));
    const vk::Pipeline handle = pipeline->Handle();
    const vk::Pipeline square = SquarePass(*pipeline);
    const vk::Buffer args = buffer->Handle();
    const u64 args_offset = base;
    const vk::Buffer counts = count_address != 0 ? count_buffer->Handle() : vk::Buffer{};
    const u64 counts_offset = count_address != 0 ? count_offset : 0;
    u32 crumb = 0;
    if (Crumbs::PerDraw()) {
        const auto* vs_stage = pipeline->GetStages()[u32(Shader::SwStage::Vertex)];
        const auto* ps_stage = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
        crumb = Crumbs::Note("drawIndirect%s vs %016llx ps %016llx max %u count %d",
                             is_indexed ? "Indexed" : "",
                             (unsigned long long)(vs_stage ? vs_stage->pgm_hash : 0),
                             (unsigned long long)(ps_stage ? ps_stage->pgm_hash : 0), max_count,
                             int(count_address != 0));
    } else if (const u32 pass = scheduler.CrumbPass()) {
        const auto* vs_stage = pipeline->GetStages()[u32(Shader::SwStage::Vertex)];
        const auto* ps_stage = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
        Crumbs::NoteDraw(pass, 'I', vs_stage ? vs_stage->pgm_hash : 0,
                         ps_stage ? ps_stage->pgm_hash : 0, max_count);
    }
    scheduler.Record([=](vk::CommandBuffer cmdbuf) {
        if (crumb) {
            Crumbs::Mark(cmdbuf, crumb, false);
        }
        for (const vk::Pipeline bound : {handle, square}) {
            if (!bound) {
                break;
            }
            cmdbuf.bindPipeline(vk::PipelineBindPoint::eGraphics, bound);
            if (is_indexed) {
                if (counts) {
                    cmdbuf.drawIndexedIndirectCount(args, args_offset, counts, counts_offset, max_count,
                                                    stride);
                } else {
                    cmdbuf.drawIndexedIndirect(args, args_offset, max_count, stride);
                }
            } else if (counts) {
                cmdbuf.drawIndirectCount(args, args_offset, counts, counts_offset, max_count, stride);
            } else {
                cmdbuf.drawIndirect(args, args_offset, max_count, stride);
            }
        }
        if (crumb) {
            Crumbs::Mark(cmdbuf, crumb, true);
        }
    });
    DebugState.IncDrawCall();

    ResetBindings(false);
    scheduler.KickRecording();
}

void Rasterizer::DispatchDirect() {
    RENDERER_TRACE;
    Lbp3Stats::dispatches.fetch_add(1, std::memory_order_relaxed);
    // lbp3: like draws, handed to the draw recording thread after the pipeline selection.
    const bool pipelined = UseDrawPipe() && !Lbp3Toggle::Disabled(Lbp3Toggle::PipelinedDispatch);
    if (!pipelined) {
        DrainDrawPipe();
    }
    const ComputePipeline* pipeline = pipeline_cache.GetComputePipeline();
    if (!pipeline) {
        return;
    }
    if (Lbp3DrawDiff::Enabled() && DrawDiffDispatch(pipeline, CsRegs(), false, memory)) {
        return;
    }
    // The queue is known here, not on the recording thread: a dispatch packet carries it in
    // its (otherwise unused) is_indexed field (sgdc3 3a4d9b0, MatchComputeSurfaceFill).
    const bool on_gfx = liverpool->IsProcessingGfxQueue();
    if (pipelined) {
        PostDraw(pipeline, nullptr, on_gfx, 0, &CsRegs());
        return;
    }
    dispatch_on_gfx = on_gfx;
    DispatchRecord(pipeline);
}

namespace {
/// lbppc (LBPPC_FILL_SYNC_SKIP): masked fills whose image skipped its sync but then took no fill.
std::atomic<u64> g_sync_skip_fallbacks{0};
} // namespace

void Rasterizer::DispatchRecord(const ComputePipeline* pipeline) {
    const ImageReloadGuard image_reload_guard{*this};
    FrameCapture::Poll();
    gbuffer_draw = false;
    profile_camera_draw = false;

    scheduler.PopPendingOperations();

    const auto& cs_program = CsRegs();

    const auto& cs = pipeline->GetStage(Shader::SwStage::Compute);
    // After the resource binding: its transfers (image uploads, downloads) mark themselves.
    const auto mark = [&] {
        if (auto* profiler = GpuProfiler::Get()) {
            profiler->Mark(cs.pgm_hash ^ 0xD15Aull, [&] {
                return fmt::format("dispatch cs {:016x} ({}x{}x{} groups)", cs.pgm_hash,
                                   cs_program.dim_x, cs_program.dim_y, cs_program.dim_z);
            });
        }
    };
    upscaler->EndDisplayRedirect(); // lbp3: F108
    if (upscaler->Enabled()) {
        upscaler->OnDispatch(cs.pgm_hash);
    }
    if (ExecuteShaderHLE(cs, Regs(), cs_program, *this)) {
        return;
    }

    // lbp3: lbp3 F80 (FILLHLE and FILLKEEP, default on; LBP3_FILL_HLE=0 / LBP3_FILL_KEEP=0 off): the guest's surface
    // fill, matched before the bindings (it only reads the sharps and its parameters).
    static const bool fill_hle_on = [] {
        const char* env = std::getenv("LBP3_FILL_HLE"); // lbp3 F80: default on (Seth OK), =0 off
        return !env || env[0] != '0';
    }();
    const bool fill_keep_on = VideoCore::TextureCache::FillKeepEnabled();
    VAddr exact_address{};
    u64 exact_size{};
    u32 exact_mask{};
    u32 exact_value{};
    const bool exact_fill =
        (fill_hle_on || fill_keep_on) &&
        MatchExactSurfaceFill(pipeline, exact_address, exact_size, exact_mask, exact_value);
    if (exact_fill && fill_keep_on) {
        texture_cache.BeginSurfaceFill(exact_address, exact_size, exact_mask, exact_value);
    }
    // lbp3 F111 THUMBWAIT (LBP3_F111_THUMBWAIT=0 off, default on): LBP3 renders the Pod save
    // thumbnail as an extra scene at the start of a frame, beginning with a full clear of the
    // image its capture copies from (the post target; in normal frames that clear comes late,
    // after the scene). Its draws use pipelines not compiled yet at the first saves, and the async
    // policy skipped them (348 pending draws in that window): black, then outlines, then a correct
    // picture only at the 3rd save. Until the capture targets are bound (at most 2 frames) every
    // draw waits for its pipeline and shaders: one compile hitch at a save instead.
    {
        static const bool thumbwait = [] {
            const char* e = std::getenv("LBP3_F111_THUMBWAIT");
            const bool on = !(e && e[0] == '0');
            std::printf("GPU: F111 THUMBWAIT %s (LBP3_F111_THUMBWAIT)\n", on ? "on" : "off");
            return on;
        }();
        static u64 frame_seen = ~0ull, draws_at_frame = 0;
        const u64 frame = Lbp3Stats::gpu_frames.load(std::memory_order_relaxed);
        const u64 draws = Lbp3Stats::draws.load(std::memory_order_relaxed);
        if (frame != frame_seen) {
            frame_seen = frame;
            draws_at_frame = draws;
        }
        if (thumbwait && exact_fill && exact_mask == 0xffffffffU && exact_address != 0 &&
            exact_address == texture_cache.CaptureSource() && draws - draws_at_frame < 16) {
            g_f111_wait_until_frame.store(frame + 2, std::memory_order_relaxed);
            static u32 armed = 0;
            if (armed++ < 32) {
                std::printf("F111 THUMBWAIT: armed at frame %llu (fill of %#llx after %llu draws)\n",
                            (unsigned long long)frame, (unsigned long long)exact_address,
                            (unsigned long long)(draws - draws_at_frame));
                std::fflush(stdout);
            }
        }
    }
    // lbp3: lbp3 F81 FILLMASKED (LBP3_FILL_MASKED=1): a fill with a partial mask keeps the
    // unmasked bits of the image's rendered contents (they never reach the arena).
    VideoCore::ImageId masked_target{};
    if (VideoCore::TextureCache::FillMaskedEnabled()) {
        VAddr m_address{};
        u64 m_size{};
        u32 m_mask{};
        u32 m_value{};
        const bool matched = exact_fill || MatchExactSurfaceFill(pipeline, m_address, m_size,
                                                                 m_mask, m_value);
        if (exact_fill) {
            m_address = exact_address, m_size = exact_size, m_mask = exact_mask;
            m_value = exact_value;
        }
        if (matched && m_mask != 0xffffffffU) {
            masked_target = texture_cache.MaskedFillTarget(m_address, m_size);
            if (masked_target) {
                exact_address = m_address, exact_size = m_size, exact_mask = m_mask;
                exact_value = m_value;
            }
        }
    }

    // lbppc (LBPPC_FILL_SYNC_SKIP): a full-mask fill overwrites every byte of the images wholly
    // inside its range (no write-back needed); a masked fill applied to its image (F81) leaves
    // that image holding the result (neither write-back nor reload needed).
    sync_fill_address = 0, sync_fill_size = 0, sync_fill_skip = {};
    if (exact_fill && VideoCore::TextureCache::FillSyncSkipEnabled() &&
        !BbToggle::Disabled(BbToggle::BufferWriteImageSync)) {
        if (exact_mask == 0xffffffffU) {
            sync_fill_address = exact_address, sync_fill_size = exact_size;
            sync_fill_skip.inside_address = exact_address;
            sync_fill_skip.inside_size = exact_size;
        }
    }
    if (masked_target && VideoCore::TextureCache::FillSyncSkipEnabled()) {
        sync_fill_address = exact_address, sync_fill_size = exact_size;
        sync_fill_skip = {};
        sync_fill_skip.image = masked_target;
    }
    u64 gas_index = 0;
    const bool gas_sample = LbppcGasSample(cs.pgm_hash, gas_index);
    // lbppc: LBPPC_FLUID_CPU=check compares a fluid step's written buffers with the CPU's values
    // (lbppc_fluid_cpu.cpp); the bindings are collected as for LBPPC_GAS_STATS.
    const bool fluid_check = FluidCpu::CheckWanted(cs.pgm_hash);
    lbppc_gas_collect = gas_sample || fluid_check;
    lbppc_gas_bindings.clear();
    const bool bound = BindResources(pipeline);
    sync_fill_address = 0, sync_fill_size = 0;
    const VideoCore::ImageId sync_skipped_image = sync_fill_skip.image;
    sync_fill_skip = {};
    if (!bound) {
        lbppc_gas_collect = false;
        if (exact_fill && fill_keep_on) {
            texture_cache.EndSurfaceFill(false);
        }
        return;
    }
    const bool gas_readback = gas_sample;
    lbppc_gas_collect = false;

    if (needs_barrier) {
        runtime.FlushBarriers();
    }

    F83FlushDump({}); // lbp3 F83: a pass before a dispatch is complete
    scheduler.EndRendering();
    const u32 dim_x = cs_program.dim_x, dim_y = cs_program.dim_y, dim_z = cs_program.dim_z;
    if (DispatchLogEnabled()) {
        DispatchLogCount(cs.pgm_hash, dim_x, dim_y, dim_z);
    }
    if (FrameCapture::Active()) {
        FrameCapture::Dispatch(cs.pgm_hash, dim_x, dim_y, dim_z);
    }
    // FILLHLE: with a full mask the shader writes `value` to every dword of the range (its
    // read-modify-write keeps nothing); vkCmdFillBuffer writes the same bytes without the
    // read. The bindings above did everything the dispatch has around it (guest data
    // synchronized, range marked GPU-modified, aliased images invalidated); Runtime::FillBuffer
    // adds the barriers for a transfer write, and ResetBindings still records the binding.
    // With FILLKEEP, a masked fill over arena contents known to be one value V also writes one
    // value, (mask & value) | (~mask & V), the shader's formula.
    u32 fill_write = exact_value;
    bool fill_write_known = exact_mask == 0xffffffffU;
    if (exact_fill && fill_hle_on && fill_keep_on && !fill_write_known) {
        u32 old_value{};
        if (texture_cache.ArenaHoldsValue(exact_address, exact_size, old_value)) {
            fill_write = (exact_mask & exact_value) | (~exact_mask & old_value);
            fill_write_known = true;
        }
    }
    const VideoCore::Buffer* fill_buffer = nullptr;
    u64 fill_offset = 0;
    if (exact_fill && fill_hle_on && fill_write_known) {
        u32 written = 0;
        for (const auto& bound : bound_buffers) {
            if (bound.src_access & vk::AccessFlagBits2::eShaderWrite) {
                ++written;
                if (bound.size == exact_size) {
                    fill_buffer = bound.buffer;
                    fill_offset = bound.offset;
                }
            }
        }
        if (written != 1 || fill_offset % 4 != 0) {
            fill_buffer = nullptr; // the destination is not identified: keep the dispatch
        }
    }
    // lbp3 F103 FILLSKIP (LBPPC_FILL_SKIP=1): FILLKEEP knows the arena range already holds
    // `fill_write` in every dword (the previous frame's fill of the same target, nothing written
    // since: renders never reach the arena with readbacks off). The fill would rewrite the same
    // bytes, so it is not recorded. LBPPC_FILL_SKIP=2: never skips, but checks that claim on the
    // GPU (copies the range back and compares, every 16th candidate; stalls, test only).
    u32 fill_skip_mode = F103FillSkipMode();
    bool fill_skipped = false;
    if (fill_buffer && fill_skip_mode && fill_keep_on) {
        u32 held = 0;
        if (texture_cache.ArenaHoldsValue(exact_address, exact_size, held) && held == fill_write) {
            if (fill_skip_mode == 1) {
                fill_skipped = true;
            } else {
                F103VerifyFill(fill_buffer, fill_offset, exact_size, fill_write, exact_address);
            }
        }
        F103FillSkipStats(fill_skipped, exact_size);
    }
    // lbp3 F113 MASKSKIP (LBPPC_F113_MASKSKIP=1): a masked fill the shader would run (the arena's
    // other bits are not one known value) over a range whose masked bits already hold `value`
    // (the same fill ran there and no arena write since): it rewrites the same bytes. Not
    // recorded. =2: recorded, and every 16th candidate is checked on the GPU before it.
    const u32 mask_skip_mode = VideoCore::TextureCache::MaskSkipMode();
    bool mask_skipped = false;
    if (mask_skip_mode && exact_fill && fill_keep_on && !fill_skipped && !fill_buffer &&
        exact_mask != 0xffffffffU) {
        const bool holds =
            texture_cache.MaskedArenaHolds(exact_address, exact_size, exact_mask, exact_value);
        if (holds && mask_skip_mode == 1) {
            mask_skipped = true;
        } else if (holds) {
            F113VerifyMaskedFill(exact_address, exact_size, exact_mask, exact_value);
        }
        F113MaskSkipStats(holds, mask_skipped, exact_size);
    }
    if (fill_skipped || mask_skipped) {
        // nothing recorded: the arena already holds these bytes
    } else if (fill_buffer) {
        if (auto* profiler = GpuProfiler::Get()) {
            profiler->Mark(cs.pgm_hash ^ 0xF111ull, [&] {
                return fmt::format("fill hle cs {:016x}", cs.pgm_hash);
            });
        }
        runtime.FillBuffer(fill_buffer, fill_offset, exact_size, fill_write);
    } else {
        mark();
        pipeline->BindResources(set_writes, push_data);

        const vk::Pipeline handle = pipeline->Handle();
        const u32 crumb = Crumbs::Enabled()
                              ? Crumbs::Note("dispatch cs %016llx %ux%ux%u",
                                             (unsigned long long)cs.pgm_hash, dim_x, dim_y, dim_z)
                              : 0;
        scheduler.Record([=](vk::CommandBuffer cmdbuf) {
            if (crumb) {
                Crumbs::Mark(cmdbuf, crumb, false);
            }
            cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, handle);
            cmdbuf.dispatch(dim_x, dim_y, dim_z);
            if (crumb) {
                Crumbs::Mark(cmdbuf, crumb, true);
            }
        });
    }
    if (exact_fill && fill_keep_on) {
        texture_cache.EndSurfaceFill(true);
    }
    if (masked_target) {
        const bool applied = texture_cache.ApplyMaskedFill(masked_target, exact_address,
                                                           exact_size, exact_mask, exact_value);
        if (!applied && sync_skipped_image == masked_target) {
            // Not applied after all: the image reloads from the buffer as without the skip.
            image_reloads.push_back(masked_target);
            ++g_sync_skip_fallbacks;
        }
    }
    if (exact_fill && fill_keep_on) { // lbp3 F113 MASKSKIP model (after ApplyMaskedFill's arena note)
        // A skipped fill left bytes that already matched it: the same state as a recorded one
        // (and ApplyMaskedFill's arena note just dropped the record).
        texture_cache.NoteMaskedArenaFill(exact_address, exact_size, exact_mask, exact_value, true);
    }
    DebugState.IncDispatch();

    // A surface-fill dispatch with a full write mask and a zero-alpha, non-zero colour is a
    // mid-frame overlay reset: the aliased image must see it before the next pass samples it,
    // while the deferred refresh would deliver it a frame late. Scratch zeroing, opaque
    // prefills and whole-target clears fall outside the signature and stay deferred.
    VAddr fill_address{};
    u64 fill_size{};
    u32 fill_mask{};
    u32 fill_value{};
    if (MatchComputeSurfaceFill(pipeline, fill_address, fill_size, fill_mask, fill_value) &&
        fill_mask == 0xffffffffU) {
        // lbp3 (F36): the filled images refresh by a clear (TextureCache::RefreshImage).
        texture_cache.NoteSurfaceFill(fill_address, fill_size, fill_value);
        if (dispatch_on_gfx && (fill_value >> 24) == 0 && (fill_value & 0xffffffU) != 0) {
            texture_cache.RefreshFillAlias(fill_address, fill_size);
        }
        // lbp3 F85 FILLNOW (LBP3_F85=1): images written earlier this frame take the fill now.
        if (VideoCore::TextureCache::FillNowEnabled()) {
            texture_cache.ApplyFullFill(fill_address, fill_size, dispatch_on_gfx);
        }
    }

    ResetBindings(true);
    // After ResetBindings: the dispatch's buffer accesses are tracked, so the copies get their barrier.
    if (fluid_check) {
        std::vector<FluidCpu::WrittenBinding> written;
        for (const auto& b : lbppc_gas_bindings) {
            if (b.written) {
                written.push_back({b.address, b.buffer, b.offset, b.size});
            }
        }
        FluidCpu::CheckAfterDispatch(runtime, scheduler, written);
    }
    if (gas_readback) {
        LbppcGasReadback(runtime, scheduler, cs.pgm_hash, gas_index, dim_x * dim_y * dim_z);
    }
    scheduler.KickRecording();
}

void Rasterizer::DispatchIndirect(VAddr address, u32 offset, u32 size) {
    RENDERER_TRACE;
    // lbp3: handed to the recording thread like direct dispatches.
    const bool pipelined = UseDrawPipe() && !Lbp3Toggle::Disabled(Lbp3Toggle::PipelinedIndirectDraws);
    if (!pipelined) {
        DrainDrawPipe();
    }
    const ComputePipeline* pipeline = pipeline_cache.GetComputePipeline();
    if (!pipeline) {
        return;
    }
    if (Lbp3DrawDiff::Enabled() && DrawDiffDispatch(pipeline, CsRegs(), true, memory)) {
        return;
    }
    if (pipelined) {
        const IndirectDraw indirect = {address + offset, 0, size, 1};
        PostDraw(pipeline, nullptr, false, 0, &CsRegs(), &indirect);
        return;
    }
    DispatchIndirectRecord(pipeline, address + offset, size);
}

void Rasterizer::DispatchIndirectRecord(const ComputePipeline* pipeline, VAddr address,
                                        u32 size) {
    const ImageReloadGuard image_reload_guard{*this};
    scheduler.PopPendingOperations();
    const u32 offset = 0;

    if (!BindResources(pipeline)) {
        return;
    }

    const auto [buffer, base] = buffer_cache.ObtainBuffer(address + offset, size, false);
    needs_barrier |= runtime.IsBufferAccessed(buffer, base, size);
    bound_buffers.emplace_back(buffer, base, size, vk::AccessFlagBits2::eIndirectCommandRead);

    if (needs_barrier) {
        runtime.FlushBarriers();
    }

    scheduler.EndRendering();
    // lbp3 (bbport 0.5-pre1): group counts checked on the GPU first (vk_indirect_guard.h),
    // recorded before the pipeline's bindings, which the check's own pipeline would disturb.
    vk::Buffer args = buffer->Handle();
    u64 args_offset = base;
    if (IndirectGuard::Enabled()) {
        if (!indirect_guard) {
            indirect_guard = std::make_unique<IndirectGuard>(instance, scheduler);
        }
        std::tie(args, args_offset) = indirect_guard->CheckArgs(*buffer, base);
    }
    pipeline->BindResources(set_writes, push_data);

    const vk::Pipeline handle = pipeline->Handle();
    const u32 crumb =
        Crumbs::Enabled()
            ? Crumbs::Note("dispatchIndirect cs %016llx",
                           (unsigned long long)pipeline->GetStage(Shader::SwStage::Compute).pgm_hash)
            : 0;
    scheduler.Record([=](vk::CommandBuffer cmdbuf) {
        if (crumb) {
            Crumbs::Mark(cmdbuf, crumb, false);
        }
        cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, handle);
        cmdbuf.dispatchIndirect(args, args_offset);
        if (crumb) {
            Crumbs::Mark(cmdbuf, crumb, true);
        }
    });
    DebugState.IncDispatch();

    ResetBindings(true);
    scheduler.KickRecording();
}

u64 Rasterizer::Flush() {
    DrainDrawPipe();
    const u64 current_tick = scheduler.CurrentTick();
    SubmitInfo info{};
    scheduler.Flush(info);
    return current_tick;
}

void Rasterizer::Finish() {
    DrainDrawPipe();
    scheduler.Finish();
}

void Rasterizer::OnSubmit() {
    const u64 start = Lbp3Stats::enabled ? Lbp3Stats::SteadyNs() : 0;
    DrainDrawPipe();
    const u64 drained = start ? Lbp3Stats::SteadyNs() : 0;
    if (start) { // lbp3 F43 (Step 0): the end-of-submit drain vs the ticks after it
        Lbp3Stats::retire_drain_ns.fetch_add(drained - start, std::memory_order_relaxed);
    }
    buffer_cache.TickFrame();
    texture_cache.ProcessDownloadImages();
    texture_cache.RunGarbageCollector();
    buffer_cache.RunArenaCollector(); // bbport: game memory released again (4 GB cards)
    runtime.TickFrame();
    if (start) {
        Lbp3Stats::retire_ticks_ns.fetch_add(Lbp3Stats::SteadyNs() - drained,
                                             std::memory_order_relaxed);
    }
}

void Rasterizer::OnFence() {
    // lbp3: drains the draw pipeline first (ProcessDownloadImages).
    ProcessDownloadImages();
}

const PreparedStage* Rasterizer::FindPreparedStage(const Shader::Info& stage) const {
    // Sharps a draw-preparation worker read from the same flattened user data.
    if (!bind_prepared || Lbp3Toggle::Disabled(Lbp3Toggle::PreparedResources)) {
        return nullptr;
    }
    for (u32 i = 0; i < bind_prepared->num_stages; ++i) {
        const auto& candidate = bind_prepared->stages[i];
        if (&candidate.program->info == &stage &&
            candidate.num_images == stage.images.size() &&
            candidate.num_samplers == stage.samplers.size() &&
            candidate.num_buffers == stage.buffers.size()) {
            return &candidate;
        }
    }
    return nullptr;
}

bool Rasterizer::BindHelperWanted() {
    // A spinning helper pays off only with cores to spare (the recording thread spins too).
    const char* env = std::getenv("LBP3_TEXTURE_HELPER");
    if (env && env[0]) {
        return env[0] == '1';
    }
    // Measured neutral on 16 threads (docs/parallel_gpu.md): opt-in.
    return false;
}

bool Rasterizer::HelperEligible(const Pipeline* pipeline) const {
    if (pipeline->IsCompute() || !bind_helper.Available() || FrameCapture::Active() ||
        Lbp3Toggle::Disabled(Lbp3Toggle::TextureBindHelper) ||
        Lbp3Toggle::Disabled(Lbp3Toggle::TextureBindingMemo) ||
        Lbp3Toggle::Disabled(Lbp3Toggle::UpdateImageFastPath)) {
        return false;
    }
    for (const auto* stage : pipeline->GetStages()) {
        if (!stage) {
            continue;
        }
        // Mip arrays make the descriptor layout depend on the T#s.
        for (const auto& image : stage->images) {
            if (image.mip_fallback_mode != Shader::MipStorageFallbackMode::None) {
                return false;
            }
        }
        // Storage writes invalidate cached images from the buffer side.
        for (const auto& buffer : stage->buffers) {
            if (!buffer.IsSpecial() && buffer.is_written) {
                return false;
            }
        }
    }
    return true;
}

bool Rasterizer::TexturesBindableOnHelper(const Shader::Info& stage,
                                          const PreparedStage* prepared) {
    const u64 generation = texture_cache.RegistryGeneration();
    for (u32 image_index = 0; image_index < stage.images.size(); ++image_index) {
        const auto& image_desc = stage.images[image_index];
        if (image_desc.is_written) {
            return false;
        }
        const auto tsharp =
            prepared ? prepared->image_sharps[image_index] : image_desc.GetSharp(stage);
        const auto data_fmt = tsharp.GetDataFmt();
        const auto num_fmt = tsharp.GetNumberFmt();
        if (tsharp.Address() == 0 || data_fmt == AmdGpu::DataFormat::FormatInvalid ||
            !memory->IsValidGpuMapping(tsharp.Address(), 0) ||
            !IsKnownFormat(data_fmt, num_fmt)) {
            continue; // null descriptor
        }
        const auto& entry =
            prepared ? CachedImageDescEntry(tsharp, image_desc, prepared->image_hashes[image_index])
                     : CachedImageDescEntry(tsharp, image_desc);
        if (entry.found_generation != generation) {
            return false;
        }
        VideoCore::ImageId image_id = entry.found_id;
        auto* image = &texture_cache.GetImage(image_id);
        if (const auto depth_image_id = texture_cache.GetAssociatedDepth(*image)) {
            image_id = depth_image_id;
            image = &texture_cache.GetImage(image_id);
        }
        // A color view of a depth image may need a staged stencil copy (records commands).
        if (image->info.props.is_depth &&
            entry.found_desc.view_info.format != image->info.pixel_format) {
            return false;
        }
        if (image->binding.needs_rebind || !texture_cache.IsUpToDate(image_id) ||
            scene_targets->Tracks(image->image_uid) ||
            (upscaler->Enabled() && upscaler->RedirectsSampled(image_id))) {
            return false;
        }
    }
    return true;
}

void Rasterizer::RunTextureTask(void* context) {
    auto& self = *static_cast<Rasterizer*>(context);
    auto& task = self.texture_task;
    for (u32 i = 0; i < task.count; ++i) {
        auto& stage = task.stages[i];
        if (!self.TexturesBindableOnHelper(*stage.info, stage.prepared)) {
            return;
        }
        auto binding = stage.binding;
        u32 write_index = stage.write_index;
        self.BindTextures(*stage.info, stage.prepared, binding, write_index, task.barrier, true);
        task.completed = i + 1;
    }
}

void Rasterizer::JoinBindHelper(void* context) {
    if (!BindHelper::OnHelper()) {
        static_cast<Rasterizer*>(context)->bind_helper.Join();
    }
}

bool Rasterizer::BindResources(const Pipeline* pipeline) {
    if (IsComputeImageCopy(pipeline) || IsComputeMetaClear(pipeline) ||
        IsComputeImageClear(pipeline)) {
        return false;
    }

    set_write_index = 0;
    set_writes.clear();
    buffer_infos.clear();
    image_infos.clear();
    // lbp3: G-buffer passes sample material textures for a scene rendered below the output
    // size; the temporal upscaler restores the detail of the output's mip level (FSR guide:
    // log2(render / output)). Shadows, post-processing and UI keep the guest's bias.
    sampler_lod_bias = 0.0f;
    if (!pipeline->IsCompute() && !Lbp3Toggle::Disabled(Lbp3Toggle::SceneMipBias) &&
        std::popcount(static_cast<const GraphicsPipeline*>(pipeline)->GetGraphicsKey().mrt_mask &
                      0xff) >= 5) {
        sampler_lod_bias = upscaler->SceneMipBias();
        static float reported = 0.0f;
        if (sampler_lod_bias != reported) {
            reported = sampler_lod_bias;
            std::printf("Upscaler: scene texture LOD bias %.2f\n", sampler_lod_bias);
        }
    }

    bool uses_dma = false;

    static const bool stats = std::getenv("LBP3_FRAME_STATS") != nullptr;
    if (stats && ((helper_full + helper_partial + helper_serial) & 1023) == 0) {
        static auto window = std::chrono::steady_clock::now();
        const auto now = std::chrono::steady_clock::now();
        if (now - window >= std::chrono::seconds(5)) {
            window = now;
            const double forks = std::max<double>(1, helper_full + helper_partial);
            std::printf("Texture helper: %llu binds in parallel, %llu partly, %llu serial; "
                        "per fork %.0f cycles helper task, %.0f cycles GPU thread wait\n",
                        static_cast<unsigned long long>(helper_full),
                        static_cast<unsigned long long>(helper_partial),
                        static_cast<unsigned long long>(helper_serial),
                        bind_helper.task_cycles.exchange(0) / forks,
                        bind_helper.wait_cycles / forks);
            bind_helper.wait_cycles = 0;
            helper_full = helper_partial = helper_serial = 0;
        }
    }

    // Bind resource buffers and textures.
    Shader::Backend::Bindings binding{};
    push_data = MakeUserData(Regs());
    if (!HelperEligible(pipeline)) {
        ++helper_serial;
        for (const auto* stage : pipeline->GetStages()) {
            if (!stage) {
                continue;
            }
            set_writes.resize(set_writes.size() + stage->buffers.size() + stage->images.size() +
                              stage->samplers.size());
            const PreparedStage* prepared = FindPreparedStage(*stage);
            BindBuffers(*stage, prepared, binding, push_data, set_write_index);
            BindTextures(*stage, prepared, binding, set_write_index, needs_barrier);
            uses_dma |= stage->uses_dma;
        }
    } else {
        // lbp3: textures on the helper, buffers here. Without mip arrays every stage's
        // descriptors are [buffers][images][samplers], one each, so both sides know their
        // binding numbers and descriptor write slots up front.
        struct BufferStage {
            const Shader::Info* info;
            const PreparedStage* prepared;
            Shader::Backend::Bindings binding;
            u32 write_index;
        };
        std::array<BufferStage, Shader::MaxStageTypes> buffer_stages;
        auto& task = texture_task;
        task.count = 0;
        task.completed = 0;
        task.barrier = false;
        for (const auto* stage : pipeline->GetStages()) {
            if (!stage) {
                continue;
            }
            const u32 num_buffers = static_cast<u32>(stage->buffers.size());
            const u32 num_descriptors =
                num_buffers + static_cast<u32>(stage->images.size() + stage->samplers.size());
            set_writes.resize(set_writes.size() + num_descriptors);
            const PreparedStage* prepared = FindPreparedStage(*stage);
            buffer_stages[task.count] = {stage, prepared, binding, set_write_index};
            auto texture_binding = binding;
            texture_binding.buffer += num_buffers;
            texture_binding.unified += num_buffers;
            task.stages[task.count] = {stage, prepared, texture_binding,
                                       set_write_index + num_buffers};
            ++task.count;
            binding.buffer += num_buffers;
            binding.unified += num_descriptors;
            set_write_index += num_descriptors;
            uses_dma |= stage->uses_dma;
        }
        bind_helper.Fork(&RunTextureTask, this);
        for (u32 i = 0; i < task.count; ++i) {
            auto& stage = buffer_stages[i];
            BindBuffers(*stage.info, stage.prepared, stage.binding, push_data, stage.write_index);
        }
        if (draw_inputs.pending && !Lbp3Toggle::Disabled(Lbp3Toggle::EarlyDrawInputs)) {
            ResolveVertexBuffers(draw_inputs.pipeline, draw_inputs.prepared);
            if (draw_inputs.is_indexed) {
                ResolveIndexBuffer(draw_inputs.index_offset);
            }
            draw_inputs.resolved = true;
        }
        bind_helper.Join();
        needs_barrier |= task.barrier;
        ++(task.completed == task.count ? helper_full
                                        : task.completed ? helper_partial : helper_serial);
        // Stages the helper left (an image needing work that records commands).
        for (u32 i = task.completed; i < task.count; ++i) {
            auto& stage = task.stages[i];
            u32 write_index = stage.write_index;
            BindTextures(*stage.info, stage.prepared, stage.binding, write_index, needs_barrier);
        }
    }

    if (uses_dma) {
        buffer_cache.SynchronizeDmaBuffers();
    }

    return true;
}

void Rasterizer::BindVertexBuffers(const GraphicsPipeline* pipeline, const PreparedDraw* prepared) {
    ResolveVertexBuffers(pipeline, prepared);
    EmitVertexBuffers();
}

void Rasterizer::EmitVertexBuffers() {
    // lbp3: only the used entries go into the recording chunk (the static vectors hold 32 of
    // each: ~3 KiB copied per draw).
    auto& v = vertex_binds;
    const bool dynamic_input = instance.IsVertexInputDynamicState();
    const u32 num_buffers = v.num_buffers;
    scheduler.ReserveRecordData(
        v.bindings.size() * sizeof(v.bindings[0]) + v.attributes.size() * sizeof(v.attributes[0]) +
        num_buffers * (sizeof(vk::Buffer) + 3 * sizeof(vk::DeviceSize)) + 128);
    if (dynamic_input) {
        scheduler.Record([bindings = scheduler.RecordData(std::span<const vk::VertexInputBindingDescription2EXT>{v.bindings.data(), v.bindings.size()}),
                          attributes = scheduler.RecordData(std::span<const vk::VertexInputAttributeDescription2EXT>{
                              v.attributes.data(), v.attributes.size()})](
                             vk::CommandBuffer cmdbuf) {
            cmdbuf.setVertexInputEXT(bindings, attributes);
        });
    }
    if (num_buffers == 0) {
        return;
    }
    const auto buffers = scheduler.RecordData(std::span<const vk::Buffer>{v.host_buffers.data(), num_buffers});
    const auto offsets = scheduler.RecordData(std::span<const vk::DeviceSize>{v.host_offsets.data(), num_buffers});
    if (dynamic_input) {
        scheduler.Record([num_buffers, buffers, offsets](vk::CommandBuffer cmdbuf) {
            if (RecordCheck::Enabled()) {
                RecordCheck::CheckBuffers(buffers.data(), num_buffers, "bindVertexBuffers");
            }
            cmdbuf.bindVertexBuffers(0, num_buffers, buffers.data(), offsets.data());
        });
        return;
    }
    const auto sizes = scheduler.RecordData(std::span<const vk::DeviceSize>{v.host_sizes.data(), num_buffers});
    const auto strides = scheduler.RecordData(std::span<const vk::DeviceSize>{v.host_strides.data(), num_buffers});
    scheduler.Record([num_buffers, buffers, offsets, sizes, strides](vk::CommandBuffer cmdbuf) {
        if (RecordCheck::Enabled()) {
            RecordCheck::CheckBuffers(buffers.data(), num_buffers, "bindVertexBuffers2");
        }
        cmdbuf.bindVertexBuffers2(0, num_buffers, buffers.data(), offsets.data(), sizes.data(),
                                  strides.data());
    });
}

void Rasterizer::ResolveVertexBuffers(const GraphicsPipeline* pipeline,
                                      const PreparedDraw* prepared) {
    const auto& regs = Regs();
    auto& v = vertex_binds;
    v.num_buffers = 0;
    v.host_buffers.clear();
    v.host_offsets.clear();
    v.host_sizes.clear();
    v.host_strides.clear();
    auto& attributes = v.attributes;
    auto& bindings = v.bindings;
    attributes.clear();
    bindings.clear();
    VertexInputs<vk::VertexInputBindingDivisorDescriptionEXT> divisors;
    VertexInputs<AmdGpu::Buffer> guest_buffers;
    // Inputs a draw-preparation worker read from the same registers and (verified) user data.
    const auto& fetch = pipeline->GetFetchShader();
    const PreparedVertexInputs* ready =
        prepared && prepared->vertex.valid && instance.IsVertexInputDynamicState() && fetch &&
                fetch->attributes.size() == prepared->vertex.count && !FrameCapture::Active() &&
                !Lbp3Toggle::Disabled(Lbp3Toggle::PreparedResources)
            ? &prepared->vertex
            : nullptr;
    if (ready) {
        attributes.assign(ready->attributes, ready->attributes + ready->count);
        bindings.assign(ready->bindings, ready->bindings + ready->count);
        guest_buffers.assign(ready->buffers, ready->buffers + ready->count);
    } else {
        pipeline->GetVertexInputs(attributes, bindings, divisors, guest_buffers,
                                  regs.vgt_instance_step_rate_0, regs.vgt_instance_step_rate_1);
    }

    if (bindings.empty()) {
        // merge M-R2 (VUID-vkCmdDrawIndexed-Input-07939, device lost on the Radeon iGPU): a
        // vertex shader with a fetch shader but no vertex inputs here; once per pipeline.
        if (!fetch) {
        } else if (const auto& vs = pipeline->GetStage(Shader::SwStage::Vertex); vs.has_fetch_shader) {
            static std::mutex seen_mutex;
            static std::unordered_set<const GraphicsPipeline*> seen;
            std::scoped_lock lk{seen_mutex};
            if (seen.insert(pipeline).second) {
                std::printf("lbppc: vertex shader %016llx has a fetch shader but no vertex inputs "
                            "(host fetch data %s, %zu attributes)\n",
                            (unsigned long long)vs.pgm_hash, fetch ? "present" : "missing",
                            fetch ? fetch->attributes.size() : std::size_t{0});
                std::fflush(stdout);
            }
        }
        // If there are no bindings, there is nothing further to do.
        return;
    }
    if (motion_draw && !guest_buffers.empty()) {
        // Include every stream: identical position buffers can be paired with different
        // skinning/instance data. Index topology and base offsets are matched separately.
        motion_geometry = ready ? ready->buffers_hash
                                : XXH3_64bits(guest_buffers.data(),
                                              guest_buffers.size() * sizeof(AmdGpu::Buffer));
        // lbp3 LBP3 diagnostics / address-free key (LBP3_OBJ_MV_KEY=layout): the stream
        // layout without base addresses, and the first stream's address.
        u64 layout = guest_buffers.size();
        for (const auto& vb : guest_buffers) {
            layout = layout * 0x100000001b3ull ^ (u64(vb.GetStride()) << 32 | u32(vb.GetSize()));
        }
        motion_layout = layout;
        motion_vb0 = guest_buffers[0].base_address;
        motion_vb1 = guest_buffers.size() > 1 ? guest_buffers[1].base_address : 0;
        motion_vb_size = u32(guest_buffers[0].GetSize());
        motion_vb_stride = u32(guest_buffers[0].GetStride());
    }
    // Object motion research: vertex streams of G-buffer draws.
    // lbppc (debug, lights #9/#32): every draw's vertex streams, with their first values as guest memory holds them.
    if (FrameCapture::Active() && !gbuffer_draw) {
        if (fetch) {
            const auto& vs_fetch_info = pipeline->GetStage(Shader::SwStage::Vertex);
            if (vs_fetch_info.has_fetch_shader) {
                const u32* code = Shader::Gcn::GetFetchShaderCode(vs_fetch_info, vs_fetch_info.fetch_shader_sgpr_base);
                std::string words = "\n  fetch code:";
                for (u32 i = 0; i < std::min<u32>(fetch->size, 48); ++i) {
                    words += std::format(" {:08x}", code[i]);
                }
                FrameCapture::Note(words.c_str());
            }
            for (const auto& a : fetch->attributes) {
                const auto& vs_info = pipeline->GetStage(Shader::SwStage::Vertex);
                const auto sharp = a.GetSharp(vs_info);
                char note[200];
                std::snprintf(note, sizeof(note),
                              "\n  attr %u: vgpr %u, %u elements, V# at %#llx stride %u dfmt %u nfmt %u, inst offset %u, "
                              "typed %u/%u, instance %u, sgpr %u dword %u",
                              u32(&a - fetch->attributes.data()), a.dest_vgpr, a.num_elements,
                              (unsigned long long)sharp.base_address, u32(sharp.GetStride()),
                              u32(sharp.GetDataFmt()), u32(sharp.GetNumberFmt()), a.inst_offset, a.data_format,
                              a.num_format, a.instance_data, a.sgpr_base, a.dword_offset);
                FrameCapture::Note(note);
            }
        }
        for (u32 i = 0; i < guest_buffers.size(); ++i) {
            const auto& vb = guest_buffers[i];
            if (vb.base_address != 0 && vb.GetSize() != 0) {
                FrameCapture::Buffer(0xffffffff00000000ULL | i, vb.GetStride(), vb.base_address,
                                     reinterpret_cast<const void*>(vb.base_address),
                                     std::min<u64>(vb.GetSize(), 256));
            }
        }
    }
    if (FrameCapture::Active() && gbuffer_draw) {
        for (const auto& vb : guest_buffers) {
            char note[128];
            std::snprintf(note, sizeof(note), "\n  gb vb at %#llx size %u stride %u",
                          (unsigned long long)vb.base_address, u32(vb.GetSize()),
                          u32(vb.GetStride()));
            FrameCapture::Note(note);
        }
    }

    struct BufferRange {
        VAddr base_address;
        VAddr end_address;
        const VideoCore::Buffer* buffer;
        u64 offset;

        [[nodiscard]] size_t GetSize() const {
            return end_address - base_address;
        }
    };

    // Build list of ranges covering the requested buffers
    VertexInputs<BufferRange> ranges{};
    VertexInputs<BufferRange> ranges_merged{};
    if (ready) {
        for (u32 i = 0; i < ready->num_ranges; ++i) {
            ranges_merged.emplace_back(ready->ranges[i].base, ready->ranges[i].end);
        }
    } else {
        for (const auto& buffer : guest_buffers) {
            if (buffer.base_address != 0 && buffer.GetSize() > 0) {
                ranges.emplace_back(buffer.base_address, buffer.base_address + buffer.GetSize());
            }
        }
    }

    // Merge connecting ranges together
    if (!ranges.empty()) {
        std::ranges::sort(ranges, [](const BufferRange& lhv, const BufferRange& rhv) {
            return lhv.base_address < rhv.base_address;
        });
        ranges_merged.emplace_back(ranges[0]);
        for (auto range : ranges) {
            auto& prev_range = ranges_merged.back();
            if (prev_range.end_address < range.base_address) {
                ranges_merged.emplace_back(range);
            } else {
                prev_range.end_address = std::max(prev_range.end_address, range.end_address);
            }
        }
    }

    // Map buffers for merged ranges
    for (auto& range : ranges_merged) {
        const u64 size = memory->ClampRangeSize(range.base_address, range.GetSize());
        std::tie(range.buffer, range.offset) =
            buffer_cache.ObtainBuffer(range.base_address, size, false);
        needs_barrier |= runtime.IsBufferAccessed(range.buffer, range.offset, size);
        bound_buffers.emplace_back(range.buffer, range.offset, size,
                                   vk::AccessFlagBits2::eVertexAttributeRead);
    }

    // Bind vertex buffers
    auto& host_buffers = v.host_buffers;
    auto& host_offsets = v.host_offsets;
    auto& host_sizes = v.host_sizes;
    auto& host_strides = v.host_strides;
    u32 stream_with_memory = 0;
    for (const auto& buffer : guest_buffers) {
        if (buffer.base_address != 0 && buffer.GetSize() > 0) {
            const auto host_buffer_info =
                ready ? ranges_merged.begin() + ready->range_index[stream_with_memory++]
                      : std::ranges::find_if(ranges_merged, [&](const BufferRange& range) {
                            return buffer.base_address >= range.base_address &&
                                   buffer.base_address < range.end_address;
                        });
            ASSERT(host_buffer_info != ranges_merged.cend());
            host_buffers.emplace_back(host_buffer_info->buffer->Handle());
            host_offsets.push_back(host_buffer_info->offset + buffer.base_address -
                                   host_buffer_info->base_address);
        } else {
            host_buffers.emplace_back(VK_NULL_HANDLE);
            host_offsets.push_back(0);
        }
        host_sizes.push_back(buffer.GetSize());
        host_strides.push_back(buffer.GetStride());
    }

    v.num_buffers = static_cast<u32>(guest_buffers.size());
}

void Rasterizer::BindIndexBuffer(u32 index_offset, bool is_indirect) {
    ResolveIndexBuffer(index_offset, is_indirect);
    EmitIndexBuffer();
}

void Rasterizer::EmitIndexBuffer() {
    // A null buffer is valid with maintenance6 (upstream #5278: unmapped index memory).
    scheduler.Record([handle = index_bind.handle, offset = index_bind.offset,
                      size = index_bind.size, type = index_bind.type,
                      maintenance5 = instance.IsMaintenance5Supported()](vk::CommandBuffer cmdbuf) {
        if (RecordCheck::Enabled()) {
            RecordCheck::CheckBuffers(&handle, 1, "bindIndexBuffer");
        }
        if (maintenance5) {
            cmdbuf.bindIndexBuffer2KHR(handle, offset, size, type);
        } else {
            cmdbuf.bindIndexBuffer(handle, offset, type);
        }
    });
}

void Rasterizer::ResolveIndexBuffer(u32 index_offset, bool is_indirect) {
    const auto& regs = Regs();

    // Figure out index type and size.
    const bool is_index16 = regs.index_buffer_type.index_type == AmdGpu::IndexType::Index16;
    const vk::IndexType index_type = is_index16 ? vk::IndexType::eUint16 : vk::IndexType::eUint32;
    const u32 index_size = is_index16 ? sizeof(u16) : sizeof(u32);
    const VAddr index_address =
        regs.index_base_address.Address<VAddr>() + u64(index_offset) * index_size;

    // Bind index buffer.
    // Indirect draws read up to the index buffer capacity (INDEX_BUFFER_SIZE); the range is
    // clamped to mapped memory (upstream #5278).
    const u32 num_indices =
        is_indirect ? regs.max_index_size : std::min(regs.num_indices, regs.max_index_size);
    const u64 requested_size = u64(num_indices) * index_size;
    const u64 mapped_size = memory->ClampRangeSize(index_address, requested_size);
    const u32 index_buffer_size = static_cast<u32>(Common::AlignDown(mapped_size, index_size));
    index_bind = {vk::Buffer{}, 0, index_type, 0};
    if (index_buffer_size != 0) {
        const auto [buffer, offset] =
            buffer_cache.ObtainBuffer(index_address, index_buffer_size, false);
        needs_barrier |= runtime.IsBufferAccessed(buffer, offset, index_buffer_size);
        bound_buffers.emplace_back(buffer, offset, index_buffer_size,
                                   vk::AccessFlagBits2::eIndexRead);
        index_bind = {buffer->Handle(), offset, index_type, index_buffer_size};
    }
}

// bbport: drops draws that cannot change anything: no color target (mask 0 or color
// disabled), no depth/stencil target (both tests off), and no shader stage that writes memory.
// On the PS4 such draws only feed occlusion counters, which this port answers with fixed
// values (EventWrite ZpassDone in liverpool.cpp), so the host GPU would rasterize and shade
// them for nothing. The GPU profile shows them as "pass ... [] depth -". On by default;
// BB_SKIP_EMPTY_DRAWS=0 draws them. With BB_FRAME_STATS=1 each new shader pair that
// qualifies is printed once, skipped or not.
bool Rasterizer::SkipOutputlessDraw(const GraphicsPipeline* pipeline) {
    static const bool skip = [] {
        const char* value = std::getenv("BB_SKIP_EMPTY_DRAWS");
        return !value || value[0] != '0';
    }();
    if ((!skip && !Lbp3Stats::enabled) || db_desc.first) {
        return false;
    }
    const auto& key = pipeline->GetGraphicsKey();
    for (u32 cb = 0; cb < u32(std::bit_width(key.mrt_mask)); ++cb) {
        if (cb_descs[cb].first) {
            return false;
        }
    }
    for (const auto* stage : pipeline->GetStages()) {
        if (!stage) {
            continue;
        }
        if (stage->uses_dma) {
            return false;
        }
        for (const auto& buffer : stage->buffers) {
            if (buffer.is_written) {
                return false;
            }
        }
        for (const auto& image : stage->images) {
            if (image.is_written || image.is_atomic) {
                return false;
            }
        }
    }
    if (Lbp3Stats::enabled) {
        const auto& regs = Regs();
        const auto* ps = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
        const u64 vs_hash = pipeline->GetStage(Shader::SwStage::Vertex).pgm_hash;
        const u64 ps_hash = ps ? ps->pgm_hash : 0;
        static std::mutex mutex;
        static std::set<std::pair<u64, u64>> seen;
        std::scoped_lock lock{mutex};
        if (seen.emplace(vs_hash, ps_hash).second) {
            std::printf("Empty draw (%s): vs %016llx ps %016llx, %u indices x %u instances, "
                        "mrt_mask %#x, color mode %u, cb0 %s mask %#x, depth test %u (valid %u), "
                        "stencil %u (valid %u)\n",
                        skip ? "skipped" : "drawn", static_cast<unsigned long long>(vs_hash),
                        static_cast<unsigned long long>(ps_hash), regs.num_indices,
                        regs.num_instances.NumInstances(), u32(key.mrt_mask),
                        u32(regs.color_control.mode), regs.color_buffers[0] ? "set" : "unset",
                        regs.color_target_mask.GetMask(0), u32(regs.depth_control.depth_enable),
                        u32(regs.depth_buffer.DepthValid()),
                        u32(regs.depth_control.stencil_enable),
                        u32(regs.depth_buffer.StencilValid()));
        }
    }
    return skip;
}

void Rasterizer::ResetBindings(bool is_compute) {
    for (auto& image_id : bound_images) {
        texture_cache.GetImage(image_id).binding = {};
    }
    for (const auto [buffer, offset, size, src_access] : bound_buffers) {
        const auto dst_stage = is_compute ? vk::PipelineStageFlagBits2::eComputeShader
                                          : vk::PipelineStageFlagBits2::eAllGraphics;
        runtime.AccessBuffer(buffer, offset, size, dst_stage, src_access);
    }
    bound_images.clear();
    bound_buffers.clear();
    needs_barrier = false;
}

bool Rasterizer::IsComputeMetaClear(const Pipeline* pipeline) {
    if (!pipeline->IsCompute()) {
        return false;
    }

    // Most of the time when a metadata is updated with a shader it gets cleared. It means
    // we can skip the whole dispatch and update the tracked state instead. Also, it is not
    // intended to be consumed and in such rare cases (e.g. HTile introspection, CRAA) we
    // will need its full emulation anyways.
    const auto& info = pipeline->GetStage(Shader::SwStage::Compute);

    // Assume if a shader reads metadata, it is a copy shader.
    for (const auto& desc : info.buffers) {
        const VAddr address = desc.GetSharp(info).base_address;
        if (!desc.IsSpecial() && !desc.is_written && texture_cache.IsMeta(address)) {
            return false;
        }
    }

    // Metadata surfaces are tiled and thus need address calculation to be written properly.
    // If a shader wants to encode HTILE, for example, from a depth image it will have to compute
    // proper tile address from dispatch invocation id. This address calculation contains an xor
    // operation so use it as a heuristic for metadata writes that are probably not clears.
    if (!info.has_bitwise_xor) {
        // Assume if a shader writes metadata without address calculation, it is a clear shader.
        for (const auto& desc : info.buffers) {
            const VAddr address = desc.GetSharp(info).base_address;
            if (!desc.IsSpecial() && desc.is_written && texture_cache.ClearMeta(address)) {
                // Assume all slices were updates
                LOG_TRACE(Render_Vulkan, "Metadata update skipped");
                return true;
            }
        }
    }
    return false;
}

bool Rasterizer::IsComputeImageCopy(const Pipeline* pipeline) {
    if (!pipeline->IsCompute()) {
        return false;
    }

    // Ensure shader only has 2 bound buffers
    const auto& cs_pgm = CsRegs();
    const auto& info = pipeline->GetStage(Shader::SwStage::Compute);
    if (cs_pgm.num_thread_x.full != 64 || info.buffers.size() < 2 || info.buffers.size() > 3 ||
        !info.images.empty()) {
        return false;
    }

    // Those 2 buffers must both be formatted. One must be source and another destination.
    const auto& desc0 = info.buffers[0];
    const auto& desc1 = info.buffers[1];
    if (!desc0.is_formatted || !desc1.is_formatted || desc0.is_written == desc1.is_written) {
        return false;
    }
    if (info.buffers.size() == 3 && info.buffers[2].buffer_type != Shader::BufferType::Flatbuf) {
        return false;
    }

    // Buffers must have the same size and each thread of the dispatch must copy 1 dword of data
    const AmdGpu::Buffer buf0 = desc0.GetSharp(info);
    const AmdGpu::Buffer buf1 = desc1.GetSharp(info);
    if (buf0.GetSize() != buf1.GetSize() || cs_pgm.dim_x != (buf0.GetSize() / 256)) {
        return false;
    }

    // Find images the buffer alias
    const auto image0_id = texture_cache.FindImageFromRange(buf0.base_address, buf0.GetSize());
    if (!image0_id) {
        return false;
    }
    const auto image1_id =
        texture_cache.FindImageFromRange(buf1.base_address, buf1.GetSize(), false);
    if (!image1_id) {
        return false;
    }

    // Image copy must be valid
    VideoCore::Image& image0 = texture_cache.GetImage(image0_id);
    VideoCore::Image& image1 = texture_cache.GetImage(image1_id);
    if (image0.info.guest_size != image1.info.guest_size ||
        image0.info.pitch != image1.info.pitch || image0.info.guest_size != buf0.GetSize() ||
        image0.info.num_bits != image1.info.num_bits) {
        return false;
    }

    // Perform image copy
    VideoCore::Image& src_image = desc0.is_written ? image1 : image0;
    VideoCore::Image& dst_image = desc0.is_written ? image0 : image1;
    runtime.CopyColorAndDepth(&src_image, &dst_image);
    return true;
}

// Matches the four-buffer surface-fill compute: a raw 16-byte parameter block, one written
// dword-stride surface sized to the grid, and two single-dword parameter buffers. On success
// returns the written range; the dispatch itself always runs.
bool Rasterizer::MatchComputeSurfaceFill(const Pipeline* pipeline, VAddr& out_address,
                                         u64& out_size, u32& out_mask, u32& out_value) {
    if (!pipeline->IsCompute() || !VideoCore::TextureCache::TheirFillMatch()) {
        return false; // lbppc (merge G1, M-R4): LBPPC_FILL_MATCH=0 turns their fill path off (A2)
    }
    const auto& cs_pgm = CsRegs();
    const auto& info = pipeline->GetStage(Shader::SwStage::Compute);
    if (cs_pgm.num_thread_x.full != 64 || cs_pgm.num_thread_y.full != 1 ||
        cs_pgm.num_thread_z.full != 1 || !info.images.empty()) {
        return false;
    }

    // Classify the four guest buffers.
    s32 value_idx = -1;
    s32 surf_idx = -1;
    u32 num_guest_buffers = 0;
    for (s32 i = 0; i < static_cast<s32>(info.buffers.size()); ++i) {
        const auto& desc = info.buffers[i];
        if (desc.IsSpecial()) {
            continue;
        }
        ++num_guest_buffers;
        const AmdGpu::Buffer sharp = desc.GetSharp(info);
        if (desc.is_written) {
            if (!desc.is_formatted || surf_idx >= 0) {
                return false;
            }
            surf_idx = i;
        } else if (!desc.is_formatted) {
            if (sharp.GetSize() != 16 || value_idx >= 0) {
                return false;
            }
            value_idx = i;
        } else if (sharp.GetSize() != 4) {
            return false;
        }
    }
    if (num_guest_buffers != 4 || value_idx < 0 || surf_idx < 0) {
        return false;
    }

    // One thread fills exactly one dword of the surface.
    const AmdGpu::Buffer surf = info.buffers[surf_idx].GetSharp(info);
    if (surf.GetStride() != 4 || u64(cs_pgm.dim_x) * 64ULL * 4ULL != surf.GetSize()) {
        return false;
    }
    out_address = surf.base_address;
    out_size = surf.GetSize();

    // The raw buffer holds {dword_count, ...}; the two single-dword buffers are, in binding
    // order, the write mask and the packed fill value.
    std::array<u32, 2> params{};
    u32 pi = 0;
    for (s32 i = 0; i < static_cast<s32>(info.buffers.size()); ++i) {
        if (i == value_idx || i == surf_idx || info.buffers[i].IsSpecial()) {
            continue;
        }
        const u32* pp = reinterpret_cast<const u32*>(info.buffers[i].GetSharp(info).base_address);
        params[pi++] = pp ? *pp : 0;
    }
    out_mask = params[0];
    out_value = params[1];
    return true;
}

// lbp3: lbp3 F80. The fill shader (decompiled in work/research/PERF_F80_compute_upload.md):
//   i = group.x * 64 + local.x; if (raw[0] > i) { j = raw[1] & i; m = mask[j];
//   if (i < dst records) dst[i] = (m & value[j]) | (~m & dst[i]); }
// Beyond MatchComputeSurfaceFill this checks what makes the effect one formula over the
// whole range: the shader hash, a 1-D grid, count >= threads, a one-dword pattern (j == 0),
// 32-bit integer formats whose first component is the dword (LBP3: 32/Uint on all three), and
// parameters the GPU never wrote (the values are read from guest memory here).
bool Rasterizer::MatchExactSurfaceFill(const Pipeline* pipeline, VAddr& out_address,
                                       u64& out_size, u32& out_mask, u32& out_value) {
    constexpr u64 FillShaderHash = 0x5c5e1be6e0ada38cull;
    if (!MatchComputeSurfaceFill(pipeline, out_address, out_size, out_mask, out_value)) {
        return false;
    }
    const auto& cs_pgm = CsRegs();
    const auto& info = pipeline->GetStage(Shader::SwStage::Compute);
    if (info.pgm_hash != FillShaderHash || cs_pgm.dim_y != 1 || cs_pgm.dim_z != 1 ||
        out_address % 4 != 0 || out_size % 4 != 0 || out_size == 0 ||
        memory->ClampRangeSize(out_address, out_size) != out_size) {
        return false;
    }
    const u64 threads = u64(cs_pgm.dim_x) * 64ULL;
    for (const auto& desc : info.buffers) {
        if (desc.IsSpecial()) {
            continue;
        }
        const AmdGpu::Buffer sharp = desc.GetSharp(info);
        if (desc.is_formatted) {
            const auto nfmt = sharp.GetNumberFmt();
            if (sharp.GetDataFmt() != AmdGpu::DataFormat::Format32 ||
                (nfmt != AmdGpu::NumberFormat::Uint && nfmt != AmdGpu::NumberFormat::Sint) ||
                (!desc.is_written && sharp.DstSelect().r != AmdGpu::CompSwizzle::Red)) {
                static std::atomic<int> logged{0};
                if (logged.fetch_add(1) < 4) {
                    std::printf("FillHLE: fill %#llx not exact: format %u/%u sel %u\n",
                                (unsigned long long)out_address, u32(sharp.GetDataFmt()),
                                u32(nfmt), u32(sharp.DstSelect().r));
                }
                return false;
            }
            if (desc.is_written) {
                continue;
            }
        }
        // Parameter buffers: the dispatch reads what the GPU sees; that is guest memory only
        // when no GPU write is newer.
        if (sharp.base_address == 0 ||
            buffer_cache.IsRegionGpuModified(sharp.base_address, sharp.GetSize())) {
            return false;
        }
        if (!desc.is_formatted) {
            const u32* raw = reinterpret_cast<const u32*>(sharp.base_address);
            if (u64(raw[0]) < threads || raw[1] != 0) {
                return false;
            }
        }
    }
    static std::atomic<int> logged{0};
    if (logged.fetch_add(1) < 1) {
        for (const auto& desc : info.buffers) {
            if (!desc.IsSpecial() && desc.is_formatted) {
                const AmdGpu::Buffer sharp = desc.GetSharp(info);
                std::printf("FillHLE: fill buffer %#llx written %d format %u/%u\n",
                            (unsigned long long)sharp.base_address, int(desc.is_written),
                            u32(sharp.GetDataFmt()), u32(sharp.GetNumberFmt()));
            }
        }
    }
    return true;
}

bool Rasterizer::IsComputeImageClear(const Pipeline* pipeline) {
    if (!pipeline->IsCompute()) {
        return false;
    }

    // Ensure shader only has 2 bound buffers
    const auto& cs_pgm = CsRegs();
    const auto& info = pipeline->GetStage(Shader::SwStage::Compute);
    if (cs_pgm.num_thread_x.full != 64 || info.buffers.size() < 2 || info.buffers.size() > 3 ||
        !info.images.empty()) {
        return false;
    }

    // From those 2 buffers, first must hold the clear vector and second the image being cleared
    const auto& desc0 = info.buffers[0];
    const auto& desc1 = info.buffers[1];
    if (desc0.is_formatted || !desc1.is_formatted || desc0.is_written || !desc1.is_written) {
        return false;
    }
    if (info.buffers.size() == 3 && info.buffers[2].buffer_type != Shader::BufferType::Flatbuf) {
        return false;
    }

    // First buffer must have size of vec4 and second the size of a single layer
    const AmdGpu::Buffer buf0 = desc0.GetSharp(info);
    const AmdGpu::Buffer buf1 = desc1.GetSharp(info);
    const u32 buf1_bpp = AmdGpu::NumBitsPerBlock(buf1.GetDataFmt());
    if (buf0.GetSize() != 16 || (cs_pgm.dim_x * 128ULL * (buf1_bpp / 8)) != buf1.GetSize()) {
        return false;
    }

    // Find image the buffer alias
    const auto image1_id =
        texture_cache.FindImageFromRange(buf1.base_address, buf1.GetSize(), false);
    if (!image1_id) {
        return false;
    }

    // Image clear must be valid
    VideoCore::Image& image1 = texture_cache.GetImage(image1_id);
    if (image1.info.guest_size != buf1.GetSize() || image1.info.num_bits != buf1_bpp ||
        image1.info.props.is_depth) {
        return false;
    }

    // Perform image clear
    const float* values = reinterpret_cast<float*>(buf0.base_address);
    const vk::ClearValue clear = {
        .color = {.float32 = std::array<float, 4>{values[0], values[1], values[2], values[3]}},
    };
    const VideoCore::SubresourceRange range = {
        .base =
            {
                .level = 0,
                .layer = 0,
            },
        .extent = image1.info.resources,
    };
    runtime.ClearImage(&image1, range, clear);
    return true;
}

// lbppc diagnostics (LBPPC_CAMERA_SCAN): a 4x4 perspective projection, in rows (row 3 is
// 0 0 +-1 0) or transposed, at any 16-byte offset of a constant buffer.
static void ScanForProjection(u64 pgm_hash, u32 slot, VAddr address, u32 size) {
    static std::mutex mutex;
    static std::set<std::tuple<u64, u32, u32, u32>> seen;
    static u32 printed = 0;
    const auto* f = reinterpret_cast<const float*>(address);
    const auto is_projection = [](const float* m) {
        const auto zero = [&](int i) { return std::fabs(m[i]) < 1e-4f; };
        for (int i : {1, 3, 4, 7, 8, 9, 12, 13, 15}) {
            if (!zero(i)) {
                return false;
            }
        }
        return std::fabs(std::fabs(m[14]) - 1.0f) < 1e-3f && std::fabs(m[0]) > 0.1f &&
               std::fabs(m[0]) < 20.0f && std::fabs(m[5]) > 0.1f && std::fabs(m[5]) < 20.0f &&
               std::fabs(m[2]) < 0.2f && std::fabs(m[6]) < 0.2f && !zero(10);
    };
    for (u32 offset = 0; offset + 64 <= size; offset += 16) {
        const float* m = f + offset / 4;
        float t[16];
        for (int r = 0; r < 4; ++r) {
            for (int c = 0; c < 4; ++c) {
                t[r * 4 + c] = m[c * 4 + r];
            }
        }
        // A view-projection: row 3 is the camera's forward direction (unit) and a distance.
        const auto is_view_projection = [](const float* m) {
            const float forward = std::sqrt(m[12] * m[12] + m[13] * m[13] + m[14] * m[14]);
            const float x = std::sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
            const float y = std::sqrt(m[4] * m[4] + m[5] * m[5] + m[6] * m[6]);
            return std::fabs(forward - 1.0f) < 1e-3f && x > 0.1f && x < 20.0f && y > 0.1f &&
                   y < 20.0f && std::isfinite(m[15]);
        };
        bool rows = is_projection(m), columns = !rows && is_projection(t);
        const char* kind = "projection";
        if (!rows && !columns) {
            rows = is_view_projection(m);
            columns = !rows && is_view_projection(t);
            kind = "view-projection";
        }
        if (!rows && !columns) {
            continue;
        }
        std::scoped_lock lk{mutex};
        if (!seen.emplace(pgm_hash, slot, size, offset).second || printed >= 300) {
            continue;
        }
        ++printed;
        const float* p = rows ? m : t;
        std::printf("lbppc: %s in vs %016llx slot %u size %u offset %u (%s): %g %g %g %g | "
                    "%g %g %g %g | %g %g %g %g | %g %g %g %g\n",
                    kind, (unsigned long long)pgm_hash, slot, size, offset, rows ? "rows" : "columns",
                    p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7], p[8], p[9], p[10], p[11],
                    p[12], p[13], p[14], p[15]);
    }
}

bool Rasterizer::LbpCameraSceneDepth(u32 width, u32 height) const {
    // lbppc: LBPPC_LBP_CAMERA_SIZE: which depth targets LbpCamera takes draws from. 1 (default): the scene depth is
    // the game's render size (LBPPC_RENDER_RES, 1920x1080 without it), at any upscaler preset. 0: as before 0.2.1,
    // depth targets at least 1280 wide, which at 1080p output with Performance (960x540) and Balanced (1129x635)
    // left no camera at all. LBPPC_SR_UI_SWITCH's "cam=N" overrides it at run time (diagnostics).
    static const int configured = [] {
        const char* env = std::getenv("LBPPC_LBP_CAMERA_SIZE");
        const int mode = env && *env ? std::atoi(env) : 1;
        std::printf("LBP camera: scene depth %s (LBPPC_LBP_CAMERA_SIZE=%d)\n",
                    mode == 0 ? "at least 1280 wide" : "the render size", mode);
        return mode;
    }();
    static const std::pair<u32, u32> render = [] {
        u32 w = 1920, h = 1080;
        if (const char* env = std::getenv("LBPPC_RENDER_RES"); env && *env) {
            u32 rw = 0, rh = 0;
            if (std::sscanf(env, "%ux%u", &rw, &rh) == 2 && rw && rh) {
                w = rw;
                h = rh;
            }
        }
        return std::pair{w, h};
    }();
    const int sw = upscaler->SwLbpCameraSize();
    const int mode = sw >= 0 ? sw : configured;
    if (mode == 0) {
        return width >= 1280;
    }
    return width == render.first && height == render.second;
}

void Rasterizer::LbpRecordMatrix(const Shader::Info& stage, const float* wvp) {
    // The first vertex shader buffer of a draw into a color and a full-size depth target that
    // starts with a world-view-projection (shadow maps, without color, have the light's).
    if (lbp_draw_matrix || !cb_descs[0].first || !db_desc.first) {
        return;
    }
    LbpCamera::Affine vw;
    LbpCamera::Proj proj;
    if (!LbpCamera::Decompose(wvp, vw, proj)) {
        return;
    }
    const auto& depth = texture_cache.GetImage(db_desc.first);
    const bool scene = LbpCameraSceneDepth(depth.info.size.width, depth.info.size.height);
    static const bool census = [] {
        const char* env = std::getenv("LBPPC_LBP_CAMERA_TARGETS");
        return env && env[0] == '1';
    }();
    if (census) {
        // lbppc diagnostics: LBPPC_LBP_CAMERA_TARGETS=1: the targets of draws whose first vertex buffer holds a
        // world-view-projection, by depth and colour size and colour format: the 1st, 16th, 256th, ... draw.
        const auto& color = texture_cache.GetImage(cb_descs[0].first);
        static std::map<std::tuple<u32, u32, u32, u32, u32>, u64> seen;
        static std::mutex seen_mutex;
        std::scoped_lock lk{seen_mutex};
        const u64 n = ++seen[{depth.info.size.width, depth.info.size.height, color.info.size.width,
                              color.info.size.height, u32(color.info.pixel_format)}];
        if ((n & (n - 1)) == 0 && (n == 1 || std::countr_zero(n) % 4 == 0)) {
            std::printf("LBP camera targets: depth %ux%u colour %ux%u %s vs %016llx: %llu draws; scene %d, "
                        "1280 cutoff %d\n",
                        depth.info.size.width, depth.info.size.height, color.info.size.width,
                        color.info.size.height, vk::to_string(color.info.pixel_format).c_str(),
                        (unsigned long long)stage.pgm_hash, (unsigned long long)n, int(scene),
                        int(depth.info.size.width >= 1280));
        }
    }
    if (!scene) {
        return;
    }
    lbp_draw_matrix = true;
    const auto& regs = Regs();
    const u64 index_address =
        draw_inputs.is_indexed ? regs.index_base_address.Address<VAddr>() +
                                     u64(draw_inputs.index_offset) * 4
                               : 0;
    const u64 key = stage.pgm_hash ^ (index_address * 0x9e3779b97f4a7c15ull) ^
                    (u64(regs.num_indices) << 40);
    // After LbpSceneEnd took this frame's camera, the frame's tail (the Pod's planets, drawn with their own
    // camera after the depth clear) must not count towards the next frame's camera.
    if (lbp_scene_ended) {
        return;
    }
    lbp_camera.OnSceneDraw(key, wvp, db_desc.first);
}

void Rasterizer::BindBuffers(const Shader::Info& stage, const PreparedStage* prepared,
                             Shader::Backend::Bindings& binding,
                             Shader::PushData& push_data, u32& write_index) {
    const u64 alignment = instance.StorageMinAlignment();
    for (u32 buffer_index = 0; buffer_index < stage.buffers.size(); ++buffer_index) {
        const auto& desc = stage.buffers[buffer_index];
        const auto src_access =
            vk::AccessFlagBits2::eShaderRead |
            (desc.is_written ? vk::AccessFlagBits2::eShaderWrite : vk::AccessFlagBits2::eNone);
        const RingBinding* ring = num_ring_stages ? FindRingBinding(stage, buffer_index) : nullptr;
        if (ring) {
            // Copied by the GPU command thread into the constant ring (read-only).
            if (FrameCapture::Active() && memory->IsValidGpuMapping(ring->address, 0)) {
                FrameCapture::Buffer(stage.pgm_hash, buffer_index, ring->address,
                                     reinterpret_cast<const void*>(ring->address), ring->size);
            }
            if (!desc.IsSpecial()) {
                if (VpDumpHash() && stage.pgm_hash == VpDumpHash() && stage.sw_stage == Shader::SwStage::Vertex &&
                    memory->IsValidGpuMapping(ring->address, 0))
                    VpDump(stage.pgm_hash, buffer_index, ring->address, ring->size);
                // lbp3 F114 diagnostic (LBP3_F114_RECTLOG=<vs hash>): the gooey clip rects
                // (floats 16..27 of buffer 0) of draws whose rect is not the "infinite" one.
                static const u64 f114_rect_vs = [] { const char* e = std::getenv("LBP3_F114_RECTLOG"); return e ? std::strtoull(e, nullptr, 16) : 0ull; }();
                if (f114_rect_vs && stage.pgm_hash == f114_rect_vs && buffer_index == 0 &&
                    ring->size >= 112 && memory->IsValidGpuMapping(ring->address, 0)) {
                    const float* f = reinterpret_cast<const float*>(ring->address);
                    static u32 lines = 0;
                    static const bool all = std::getenv("LBP3_F114_RECTALL") != nullptr;
                    if (all && f[1] != 0.0f && lines++ < 200000) {
                        std::printf("F114 ROT:");
                        for (u32 i = 0; i < std::min<u32>(u32(ring->size / 4), 44); ++i) std::printf(" %g", f[i]);
                        std::printf("\n");
                    }
                    if ((f[20] > -900000.f || f[24] > -900000.f) && lines++ < 20000) {
                        std::printf("F114 RECT: %g %g %g %g | %g %g %g %g | %g %g %g %g\n", f[16], f[17],
                                    f[18], f[19], f[20], f[21], f[22], f[23], f[24], f[25], f[26], f[27]);
                        if (f[26] == 1280.f && f[27] == 720.f) {
                            std::printf("F114 MAT:");
                            for (u32 i = 0; i < std::min<u32>(u32(ring->size / 4), 44); ++i) std::printf(" %g", f[i]);
                            std::printf("\n");
                        }
                    }
                }
                if (ring->size == 864 && gbuffer_draw &&
                    memory->IsValidGpuMapping(ring->address, 0)) {
                    camera_motion->OnConstants(reinterpret_cast<const float*>(ring->address));
                }
                if (LbpCamera::Enabled() && stage.sw_stage == Shader::SwStage::Vertex &&
                    ring->size >= 64 && memory->IsValidGpuMapping(ring->address, 0)) {
                    LbpRecordMatrix(stage, reinterpret_cast<const float*>(ring->address));
                }
                static const bool camera_scan = std::getenv("LBPPC_CAMERA_SCAN") != nullptr;
                if (camera_scan && stage.sw_stage == Shader::SwStage::Vertex && ring->size >= 64 &&
                    ring->size <= 65536 && memory->IsValidGpuMapping(ring->address, 0)) {
                    ScanForProjection(stage.pgm_hash, binding.buffer, ring->address, ring->size);
                }
                if (vp_log_draw && stage.sw_stage == Shader::SwStage::Vertex && ring->size >= 64 &&
                    memory->IsValidGpuMapping(ring->address, 0)) {
                    vp_log_draw = false;
                    camera_motion->LogViewProjection(reinterpret_cast<const float*>(ring->address),
                                                     stage.pgm_hash);
                }
                if (profile_camera_draw && stage.sw_stage == Shader::SwStage::Vertex &&
                    ring->size >= 64 && memory->IsValidGpuMapping(ring->address, 0)) {
                    profile_camera_draw = false; // the first constant buffer only
                    camera_motion->OnViewProjection(
                        reinterpret_cast<const float*>(ring->address));
                }
                push_data.AddOffset(binding.buffer, 0);
            }
            buffer_infos.emplace_back(constant_ring->Handle(), ring->offset, ring->size);
        } else if (desc.IsSpecial()) {
            if (desc.buffer_type == Shader::BufferType::GdsBuffer) {
                const auto* gds_buf = buffer_cache.GetGdsBuffer();
                buffer_infos.emplace_back(gds_buf->Handle(), 0, gds_buf->SizeBytes());
                needs_barrier |=
                    runtime.IsBufferAccessed(gds_buf, 0, gds_buf->SizeBytes(), desc.is_written);
                bound_buffers.emplace_back(gds_buf, 0, gds_buf->SizeBytes(), src_access);
            } else if (desc.buffer_type == Shader::BufferType::Flatbuf) {
                auto& vk_buffer = buffer_cache.GetStreamBuffer();
                const u32 ubo_size = stage.FlatUserData().size() * sizeof(u32);
                if (FrameCapture::Active()) {
                    FrameCapture::Buffer(stage.pgm_hash, binding.buffer, 0,
                                         stage.FlatUserData().data(), ubo_size);
                }
                const u64 offset =
                    vk_buffer.Copy(stage.FlatUserData().data(), ubo_size, alignment);
                buffer_infos.emplace_back(vk_buffer.Handle(), offset, ubo_size);
            } else if (desc.buffer_type == Shader::BufferType::ClipPlanes) {
                // Permutations compiled without enabled planes never read the buffer, so the
                // declared binding is satisfied with a null descriptor instead of a copy.
                if (Regs().clipper_control.user_clip_plane_enable == 0) {
                    buffer_infos.emplace_back(VK_NULL_HANDLE, 0, VK_WHOLE_SIZE);
                } else {
                    auto& vk_buffer = buffer_cache.GetStreamBuffer();
                    std::array<float, AmdGpu::NUM_CLIP_PLANES * 4> planes{};
                    for (u32 i = 0; i < AmdGpu::NUM_CLIP_PLANES; ++i) {
                        const auto& plane = Regs().clip_user_data[i];
                        planes[i * 4 + 0] = std::bit_cast<float>(plane.data_x);
                        planes[i * 4 + 1] = std::bit_cast<float>(plane.data_y);
                        planes[i * 4 + 2] = std::bit_cast<float>(plane.data_z);
                        planes[i * 4 + 3] = std::bit_cast<float>(plane.data_w);
                    }
                    const u32 ubo_size = static_cast<u32>(sizeof(planes));
                    const u64 offset = vk_buffer.Copy(planes.data(), ubo_size, alignment);
                    buffer_infos.emplace_back(vk_buffer.Handle(), offset, ubo_size);
                }
            } else if (desc.buffer_type == Shader::BufferType::BdaPagetable) {
                const auto* bda_buffer = buffer_cache.GetBdaPageTableBuffer();
                buffer_infos.emplace_back(bda_buffer->Handle(), 0, bda_buffer->SizeBytes());
            } else if (desc.buffer_type == Shader::BufferType::FaultBuffer) {
                const auto* fault_buffer = buffer_cache.GetFaultBuffer();
                buffer_infos.emplace_back(fault_buffer->Handle(), 0, fault_buffer->SizeBytes());
            } else if (desc.buffer_type == Shader::BufferType::SharedMemory) {
                auto& lds_buffer = buffer_cache.GetStreamBuffer();
                const auto& cs_program = CsRegs();
                const u64 lds_size =
                    u64{cs_program.SharedMemSize()} * std::max(cs_program.NumWorkgroups(), 1u);
                if (lds_size > lds_buffer.SizeBytes() / 4) {
                    // lbp3 (cf. shadPS4 #4816): a large emulated LDS would fail Map() of the
                    // stream buffer (null pointer); it gets its own zero-filled GPU allocation.
                    static std::atomic<u32> warnings{0};
                    if (warnings.fetch_add(1, std::memory_order_relaxed) < 4) {
                        std::printf("GPU: WARNING emulated LDS of %llu bytes (%u groups) does "
                                    "not fit the stream buffer; using a staging allocation\n",
                                    static_cast<unsigned long long>(lds_size),
                                    cs_program.NumWorkgroups());
                    }
                    const auto lds = runtime.GetStagingPool().Request(
                        lds_size, VideoCore::MemoryType::DeviceLocal, alignment);
                    runtime.FillBuffer(lds.buffer, lds.offset, lds_size, 0);
                    needs_barrier |= runtime.IsBufferAccessed(lds.buffer, lds.offset, lds_size,
                                                              true);
                    bound_buffers.emplace_back(lds.buffer, lds.offset, lds_size, src_access);
                    buffer_infos.emplace_back(lds.buffer->Handle(), lds.offset, lds_size);
                } else {
                    const auto [data, offset] = lds_buffer.Map(lds_size, alignment);
                    std::memset(data, 0, lds_size);
                    lds_buffer.Commit();
                    buffer_infos.emplace_back(lds_buffer.Handle(), offset, lds_size);
                }
            } else {
                UNREACHABLE_MSG("Unexpected buffer type {}", u32(desc.buffer_type));
            }
        } else {
            const auto vsharp =
                prepared ? prepared->buffer_sharps[buffer_index] : desc.GetSharp(stage);
            // lbppc diagnostics (#43): LBPPC_VOLUME_READERS=1: buffers over a 64x32x16 volume's memory.
            if (lbppc_volume_reader_range[0] && vsharp.base_address &&
                vsharp.base_address < lbppc_volume_reader_range[1] &&
                vsharp.base_address + vsharp.GetSize() > lbppc_volume_reader_range[0]) {
                static std::set<std::pair<u64, u32>> said;
                if (said.insert({stage.pgm_hash, buffer_index}).second) {
                    std::printf("Volume reader: buffer %s %016llx slot %u at %#llx size %#x stride %u written %d "
                                "(volume %#llx)\n",
                                stage.sw_stage == Shader::SwStage::Compute ? "cs" : "gfx",
                                (unsigned long long)stage.pgm_hash, buffer_index,
                                (unsigned long long)vsharp.base_address, u32(vsharp.GetSize()),
                                u32(vsharp.GetStride()), int(desc.is_written),
                                (unsigned long long)lbppc_volume_reader_range[0]);
                }
            }
            if (LbppcBufferRangeHit(vsharp.base_address, vsharp.GetSize())) {
                static std::set<std::tuple<u64, u32, VAddr>> said_range;
                if (said_range.size() < 120 &&
                    said_range.insert({stage.pgm_hash, buffer_index, vsharp.base_address}).second)
                    std::printf("Buffer range: buffer %s %016llx slot %u at %#llx size %#x written %d\n",
                                stage.sw_stage == Shader::SwStage::Compute ? "cs" : "gfx",
                                (unsigned long long)stage.pgm_hash, buffer_index,
                                (unsigned long long)vsharp.base_address, u32(vsharp.GetSize()),
                                int(desc.is_written));
            }
            if (VpDumpHash() && stage.pgm_hash == VpDumpHash() && stage.sw_stage == Shader::SwStage::Vertex &&
                !desc.IsSpecial() && vsharp.base_address != 0 && memory->IsValidGpuMapping(vsharp.base_address, 0))
                VpDump(stage.pgm_hash, buffer_index, vsharp.base_address, vsharp.GetSize());
            if (vsharp.GetSize() == 864 && gbuffer_draw &&
                memory->IsValidGpuMapping(vsharp.base_address, 0)) {
                camera_motion->OnConstants(reinterpret_cast<const float*>(vsharp.base_address));
            }
            // lbppc diagnostics: LBPPC_CAMERA_SCAN=1 logs vertex shader constant buffers holding a
            // perspective projection (either layout), once per shader, slot, size and offset.
            if (LbpCamera::Enabled() && stage.sw_stage == Shader::SwStage::Vertex &&
                vsharp.base_address && vsharp.GetSize() >= 64 &&
                memory->IsValidGpuMapping(vsharp.base_address, 0)) {
                LbpRecordMatrix(stage, reinterpret_cast<const float*>(vsharp.base_address));
            }
            // lbppc diagnostics: LBPPC_CONST_SCAN=1 also names constant buffer words (<= 4 KiB buffers)
            // equal to a quarter, half or full 1080p size or its reciprocal, once per program,
            // buffer slot and word (numbers only).
            static const bool const_scan = std::getenv("LBPPC_CONST_SCAN") != nullptr;
            if (const_scan && vsharp.base_address && vsharp.GetSize() <= 4096 &&
                memory->IsValidGpuMapping(vsharp.base_address, 0)) {
                static std::set<std::tuple<u64, u32, u32>> said;
                static std::mutex said_mutex;
                std::scoped_lock said_lock{said_mutex};
                static constexpr float values[] = {1920.f, 1080.f, 960.f, 540.f, 480.f, 270.f,
                                                   1.f / 1920, 1.f / 1080, 1.f / 960, 1.f / 540,
                                                   1.f / 480, 1.f / 270};
                const u32* words = reinterpret_cast<const u32*>(vsharp.base_address);
                const u32 count = u32(memory->ClampRangeSize(vsharp.base_address, vsharp.GetSize()) / 4);
                for (u32 w = 0; w < count; ++w) {
                    for (const float value : values) {
                        u32 bits;
                        std::memcpy(&bits, &value, 4);
                        if (words[w] == bits && said.emplace(stage.pgm_hash, buffer_index, w).second) {
                            std::printf("Const scan: %016llx buffer %u word %u = %g (size %u)\n",
                                        (unsigned long long)stage.pgm_hash, buffer_index, w, value,
                                        u32(vsharp.GetSize()));
                        }
                    }
                }
            }
            static const bool camera_scan = std::getenv("LBPPC_CAMERA_SCAN") != nullptr;
            if (camera_scan && stage.sw_stage == Shader::SwStage::Vertex && vsharp.base_address &&
                vsharp.GetSize() >= 64 && vsharp.GetSize() <= 65536 &&
                memory->IsValidGpuMapping(vsharp.base_address, 0)) {
                ScanForProjection(stage.pgm_hash, binding.buffer, vsharp.base_address,
                                  u32(vsharp.GetSize()));
            }
            if (vp_log_draw && stage.sw_stage == Shader::SwStage::Vertex && !desc.IsSpecial() &&
                vsharp.base_address != 0 && vsharp.GetSize() >= 64 &&
                memory->IsValidGpuMapping(vsharp.base_address, 0)) {
                vp_log_draw = false;
                camera_motion->LogViewProjection(reinterpret_cast<const float*>(vsharp.base_address),
                                                 stage.pgm_hash);
            }
            if (profile_camera_draw && stage.sw_stage == Shader::SwStage::Vertex &&
                !desc.IsSpecial() && vsharp.base_address != 0 && vsharp.GetSize() >= 64 &&
                memory->IsValidGpuMapping(vsharp.base_address, 0)) {
                profile_camera_draw = false; // the first constant buffer only
                camera_motion->OnViewProjection(
                    reinterpret_cast<const float*>(vsharp.base_address));
            }
            // Object motion research: the vertex shader buffers of G-buffer draws.
            if (FrameCapture::Active() && gbuffer_draw && stage.sw_stage == Shader::SwStage::Vertex &&
                vsharp.base_address != 0 && memory->IsValidGpuMapping(vsharp.base_address, 0)) {
                const auto* f = reinterpret_cast<const float*>(vsharp.base_address);
                char note[192];
                std::snprintf(note, sizeof(note),
                              "\n  gb vs %08x slot %u at %#llx size %u stride %u: %g %g %g %g",
                              u32(stage.pgm_hash), binding.buffer,
                              (unsigned long long)vsharp.base_address, u32(vsharp.GetSize()),
                              u32(vsharp.GetStride()), f[0], f[1], f[2], f[3]);
                FrameCapture::Note(note);
            }
            if (FrameCapture::Active() && vsharp.base_address != 0 && vsharp.GetSize() != 0 &&
                memory->IsValidGpuMapping(vsharp.base_address, 0)) {
                FrameCapture::Buffer(stage.pgm_hash, binding.buffer, vsharp.base_address,
                                     reinterpret_cast<const void*>(vsharp.base_address),
                                     memory->ClampRangeSize(vsharp.base_address, vsharp.GetSize()));
            }
            if (DispatchLogEnabled() && stage.sw_stage == Shader::SwStage::Compute) {
                DispatchLogResource(stage.pgm_hash, 'b', buffer_index, vsharp.base_address,
                                    vsharp.GetSize(), desc.is_written,
                                    u32(vsharp.GetStride()) | u32(desc.is_formatted) << 16);
            }
            if (vsharp.base_address == 0 || vsharp.GetSize() == 0) {
                buffer_infos.emplace_back(VK_NULL_HANDLE, 0, VK_WHOLE_SIZE);
            } else {
                const u64 size = memory->ClampRangeSize(vsharp.base_address, vsharp.GetSize());
                if (size != vsharp.GetSize()) {
                    LOG_ERROR(Render, "Clamped size from {} to {} for stage {:#x}",
                              vsharp.GetSize(), size, stage.pgm_hash);
                }
                // lbppc: a write over images' memory reaches them (BbToggle::BufferWriteImageSync): what
                // the GPU drew into them goes into the buffer first, and they reload from it after the
                // draw or dispatch (ApplyImageReloads).
                const bool image_sync =
                    desc.is_written && !BbToggle::Disabled(BbToggle::BufferWriteImageSync);
                // The surface fill's own destination: what the fill makes unnecessary is skipped.
                const bool fill_binding = image_sync && sync_fill_size != 0 &&
                                          vsharp.base_address == sync_fill_address &&
                                          size == sync_fill_size;
                if (image_sync) {
                    VideoCore::TextureCache::image_sync_shader = stage.pgm_hash;
                    image_sync_written_back += buffer_cache.WriteBackImages(
                        vsharp.base_address, size, fill_binding ? &sync_fill_skip : nullptr);
                }
                const auto [buffer, offset] = buffer_cache.ObtainBuffer(
                    vsharp.base_address, size, desc.is_written, desc.is_formatted);
                if (image_sync) {
                    texture_cache.ImagesUnderBufferWrite(
                        vsharp.base_address, size, false, image_reloads,
                        fill_binding ? sync_fill_skip : VideoCore::ImageSyncSkip{});
                }
                const u64 offset_aligned = Common::AlignDown(offset, alignment);
                const u64 adjust = offset - offset_aligned;
                if (adjust % 4 != 0) {
                    LOG_WARNING(Render_Vulkan, "Buffer binding in shader {:#x} isn't dword aligned",
                                stage.pgm_hash);
                }
                push_data.AddOffset(binding.buffer, adjust);
                buffer_infos.emplace_back(buffer->Handle(), offset_aligned, size + adjust);
                bound_buffers.emplace_back(buffer, offset, size, src_access);
                if (lbppc_gas_collect) {
                    // Guest memory only where the GPU holds no newer data (a read there would fault into a
                    // download on this thread): gh 0 / gz all ones = not read.
                    u64 guest_hash = 0, guest_zero = ~0ull;
                    if (memory->IsValidGpuMapping(vsharp.base_address, 0) &&
                        !buffer_cache.IsRegionGpuModified(vsharp.base_address, size)) {
                        const auto* guest = reinterpret_cast<const u8*>(vsharp.base_address);
                        guest_hash = XXH3_64bits(guest, size);
                        guest_zero = 0;
                        for (u64 i = 0; i + 4 <= size; i += 4) {
                            u32 w;
                            std::memcpy(&w, guest + i, 4);
                            guest_zero += (w & 0x7fffffff) == 0;
                        }
                    }
                    lbppc_gas_bindings.push_back({buffer_index, vsharp.base_address, buffer, offset, size,
                                                  desc.is_written, u32(vsharp.GetDataFmt()),
                                                  u32(vsharp.GetNumberFmt()), guest_hash, guest_zero});
                }
                static const bool keep_images = std::getenv("LBPPC_NO_BUFFER_IMAGE_INVALIDATE") != nullptr;
                // lbppc: LBP3 overwrites render targets' memory with a compute shader that binds no images (run.py).
                // The images are kept, so remember it: BeginRenderingFull applies it as a clear where it matters.
                if (keep_images && !image_sync && desc.is_written && stage.images.empty() &&
                    texture_cache.FindImageFromRange(vsharp.base_address, size, false)) {
                    pending_target_clears[vsharp.base_address] = {stage.pgm_hash, size};
                }
                // A shader that also binds images isn't taken for a clear: said once, for reports.
                if (keep_images && !image_sync && desc.is_written && !stage.images.empty()) {
                    static std::set<std::pair<u64, VAddr>> reported;
                    if (reported.insert({stage.pgm_hash, vsharp.base_address}).second &&
                        texture_cache.FindImageFromRange(vsharp.base_address, size, false)) {
                        std::printf("Clear warning: shader %016llx with images writes over the image at %llx "
                                    "(size %llx); not taken for a clear\n",
                                    (unsigned long long)stage.pgm_hash,
                                    (unsigned long long)vsharp.base_address, (unsigned long long)size);
                    }
                }
                if (desc.is_written && !keep_images && !image_sync) {
                    // Raw storage-buffer writes can also make an aliased cached image stale.
                    texture_cache.InvalidateMemoryFromGPU(vsharp.base_address, size, stage.pgm_hash);
                }
                needs_barrier |= runtime.IsBufferAccessed(buffer, offset, size, desc.is_written);
            }
        }

        auto& set_write = set_writes[write_index++];
        set_write.dstSet = VK_NULL_HANDLE;
        set_write.dstBinding = binding.unified++;
        set_write.dstArrayElement = 0;
        set_write.descriptorCount = 1;
        set_write.descriptorType = vk::DescriptorType::eStorageBuffer;
        set_write.pBufferInfo = &buffer_infos.back();
        ++binding.buffer;
    }
}

void Rasterizer::ApplyImageReloads() {
    if (!image_reloads.empty()) {
        std::sort(image_reloads.begin(), image_reloads.end());
        image_reloads.erase(std::unique(image_reloads.begin(), image_reloads.end()), image_reloads.end());
        texture_cache.MarkImagesGpuDirty(image_reloads);
        image_sync_reloaded += image_reloads.size();
        image_reloads.clear();
    }
    // Every 30 s while it happens: how many images buffer writes reached.
    static auto window = std::chrono::steady_clock::now();
    if (image_sync_reloaded && std::chrono::steady_clock::now() - window > std::chrono::seconds(30)) {
        std::printf("Image sync in the last 30 s: %llu images written back before buffer writes, %llu "
                    "marked to reload after, %llu reloaded (%llu MB); fills spared %llu write-backs, "
                    "%llu reloads (%llu fallbacks)\n",
                    (unsigned long long)image_sync_written_back, (unsigned long long)image_sync_reloaded,
                    (unsigned long long)VideoCore::gpu_dirty_uploads.exchange(0),
                    (unsigned long long)(VideoCore::gpu_dirty_upload_bytes.exchange(0) >> 20),
                    (unsigned long long)VideoCore::TextureCache::sync_skipped_writebacks.exchange(0),
                    (unsigned long long)VideoCore::TextureCache::sync_skipped_reloads.exchange(0),
                    (unsigned long long)g_sync_skip_fallbacks.exchange(0));
        image_sync_written_back = image_sync_reloaded = 0;
        window = std::chrono::steady_clock::now();
    }
    if (VideoCore::TextureCache::ImageSyncTraceOn()) {
        VideoCore::TextureCache::ImageSyncTraceReport();
    }
}

Rasterizer::ImageDescCacheEntry& Rasterizer::CachedImageDescEntry(const AmdGpu::Image& sharp,
                                                                   const Shader::ImageResource& res,
                                                                   u64 hash) {
    std::array<u64, 4> key;
    std::memcpy(key.data(), &sharp, sizeof(key));
    const u32 flags = u32(res.is_written) | u32(res.is_depth) << 1 | u32(res.is_array) << 2;
    // Two-way set associative: a frame binds a few thousand distinct T#s.
    auto* set = &image_desc_cache[(hash % (image_desc_cache.size() / 2)) * 2];
    const auto matches = [&](const ImageDescCacheEntry& e) {
        return e.flags == flags && e.sharp == key;
    };
    const bool disabled = Lbp3Toggle::Disabled(Lbp3Toggle::ImageDescCache);
    ImageDescCacheEntry* slot = nullptr;
    if (!disabled && matches(set[0])) {
        slot = &set[0];
    } else if (!disabled && matches(set[1])) {
        slot = &set[1];
    } else {
        // Replace the least recently used way that no binding of this call points at.
        slot = set[0].last_use <= set[1].last_use ? &set[0] : &set[1];
        if (slot->pinned == bind_epoch) {
            slot = slot == &set[0] ? &set[1] : &set[0];
        }
        if (slot->pinned == bind_epoch) {
            slot = &image_desc_overflow.emplace_back();
        }
    }
    slot->last_use = ++desc_use_counter;
    auto& entry = *slot;
    if (entry.flags != flags || entry.sharp != key ||
        Lbp3Toggle::Disabled(Lbp3Toggle::ImageDescCache)) {
        entry.desc = VideoCore::TextureCache::ImageDesc{sharp, res};
        entry.sharp = key;
        entry.flags = flags;
        entry.found_generation = ~0ULL;
        entry.view_memo = {};
    }
    return entry;
}

void Rasterizer::BindTextures(const Shader::Info& stage, const PreparedStage* prepared,
                              Shader::Backend::Bindings& binding, u32& write_index,
                              bool& barrier, bool on_helper) {
    const u32 first_image_idx = image_infos.size();
    TextureSet* set_slot = nullptr;
    if (!on_helper && BindTexturesFromSet(stage, prepared, first_image_idx, barrier, set_slot)) {
        // Descriptor writes: one per image (no mip arrays in a memoized set).
        for (u32 i = 0; i < stage.images.size(); ++i) {
            auto& set_write = set_writes[write_index++];
            set_write.dstSet = VK_NULL_HANDLE;
            set_write.dstBinding = binding.unified++;
            set_write.dstArrayElement = 0;
            set_write.descriptorCount = 1;
            set_write.descriptorType = vk::DescriptorType::eSampledImage;
            set_write.pImageInfo = &image_infos[first_image_idx + i];
        }
        BindSamplers(stage, prepared, binding, write_index);
        return;
    }
    image_bindings.clear();
    image_binding_entries.clear();
    image_desc_overflow.clear();
    image_desc_storage.clear();
    ++bind_epoch;
    // To emulate storing to explicit mip levels, build a descriptor array with each mip level.
    boost::container::small_vector<u32, 8> image_descriptor_array_sizes;
    // TextureSetMemo: what this call resolves, to remember when the set qualifies.
    std::array<TextureSetEntry, TextureSet::MaxImages> resolved{};
    bool set_ok = set_slot != nullptr;
    // SampleSceneProxies: bindings that may read a reduced scene proxy instead of the native
    // image (normalized sampling only; see Shader::ImageResource::needs_native).
    boost::container::small_vector<bool, 16> binding_proxy_ok;
    const bool sample_proxies = !Lbp3Toggle::Disabled(Lbp3Toggle::SampleSceneProxies) &&
                                !on_helper && scene_targets->Reduced();

    for (u32 image_index = 0; image_index < stage.images.size(); ++image_index) {
        const auto& image_desc = stage.images[image_index];
        const auto tsharp =
            prepared ? prepared->image_sharps[image_index] : image_desc.GetSharp(stage);
        // lbp3: a hash lookup per texture per draw for a diagnostic only.
        static const bool warn_meta = std::getenv("LBP3_WARN_META_TEXTURE") != nullptr;
        if (warn_meta && texture_cache.IsMeta(tsharp.Address())) {
            LOG_WARNING(Render_Vulkan, "Unexpected metadata read by a shader (texture)");
        }

        // lbp3 F83: the raw T# of every texture read while a capture records (what the shader
        // asked for, before the texture cache builds its view: data/number format, dst_sel).
        if (FrameCapture::F83() && FrameCapture::Active()) {
            // dst_sel codes: 0 = ZERO, 1 = ONE, 4..7 = X/Y/Z/W; "sel" is the remapped
            // DstSelect() the view's vk::ComponentMapping is built from (image_view.cpp:71).
            static constexpr char sel_names[] = "01??rgba";
            const auto sel = tsharp.DstSelect();
            char sel_text[5]{};
            for (u32 c = 0; c < 4; ++c) {
                sel_text[c] = sel_names[u32(sel.array[c]) & 7];
            }
            std::array<u32, 8> words{};
            std::memcpy(words.data(), &tsharp, std::min(sizeof(words), sizeof(tsharp)));
            const std::string vkfmt = vk::to_string(
                Vulkan::LiverpoolToVK::SurfaceFormat(tsharp.GetDataFmt(), tsharp.GetNumberFmt()));
            char raw[400];
            std::snprintf(raw, sizeof(raw),
                          "\n  T#raw %016llx i%u addr %#llx dfmt %u nfmt %u dst_sel %u%u%u%u "
                          "sel %s vkfmt %s type %u tile %u %ux%u depth %u pitch %u "
                          "levels %u-%u | %08x %08x %08x %08x %08x %08x %08x %08x",
                          static_cast<unsigned long long>(stage.pgm_hash), image_index,
                          static_cast<unsigned long long>(tsharp.Address()),
                          u32(tsharp.data_format), u32(tsharp.num_format), u32(tsharp.dst_sel_x),
                          u32(tsharp.dst_sel_y), u32(tsharp.dst_sel_z), u32(tsharp.dst_sel_w),
                          sel_text, vkfmt.c_str(), u32(tsharp.type), u32(tsharp.tiling_index),
                          u32(tsharp.width) + 1, u32(tsharp.height) + 1, u32(tsharp.depth) + 1,
                          u32(tsharp.pitch) + 1, u32(tsharp.base_level), u32(tsharp.last_level),
                          words[0], words[1], words[2], words[3], words[4], words[5], words[6],
                          words[7]);
            FrameCapture::Note(raw);
        }
        const auto data_fmt = tsharp.GetDataFmt();
        const auto num_fmt = tsharp.GetNumberFmt();
        if (tsharp.Address() == 0 || data_fmt == AmdGpu::DataFormat::FormatInvalid) {
            image_bindings.emplace_back(VideoCore::ImageId{}, &image_desc_storage.emplace_back());
            image_binding_entries.push_back(nullptr);
            binding_proxy_ok.push_back(false);
            image_descriptor_array_sizes.push_back(1);
            continue;
        }

        if (!memory->IsValidGpuMapping(tsharp.Address(), 0) ||
            !IsKnownFormat(data_fmt, num_fmt)) {
            LOG_WARNING(Render_Vulkan,
                        "Rejecting invalid T# address={:#x}, pitch={}, width={}, "
                        "data_format={}, num_format={}",
                        tsharp.Address(), tsharp.pitch, tsharp.width, static_cast<u32>(data_fmt),
                        static_cast<u32>(num_fmt));
            image_bindings.emplace_back(VideoCore::ImageId{}, &image_desc_storage.emplace_back());
            image_binding_entries.push_back(nullptr);
            binding_proxy_ok.push_back(false);
            image_descriptor_array_sizes.push_back(1);
            continue;
        }

        // lbppc test (#43 E5): LBPPC_WIND_FILL=<hex byte>: when the wind copy (7ad93aea) is bound, the guest memory
        // of its written volume is filled with that byte now, before any later label; its download is filled
        // with the same byte (texture_cache.cpp), so every CPU read of that copy sees the byte.
        if (stage.sw_stage == Shader::SwStage::Compute && stage.pgm_hash == 0x7ad93aea7bcde6e5ull &&
            image_desc.is_written && tsharp.GetType() == AmdGpu::ImageType::Color3D) {
            static const int wind_fill = [] {
                const char* env = std::getenv("LBPPC_WIND_FILL");
                return env && *env ? int(std::strtol(env, nullptr, 16)) & 0xff : -1;
            }();
            if (wind_fill >= 0) {
                const u64 bytes = memory->ClampRangeSize(
                    tsharp.Address(), u64(tsharp.width + 1) * (tsharp.height + 1) * (tsharp.depth + 1) * 4);
                static std::vector<u8> fill;
                fill.assign(bytes, u8(wind_fill));
                Core::Memory::Instance()->TryWriteBacking(std::bit_cast<u8*>(tsharp.Address()), fill.data(),
                                                          bytes);
                static u32 fills = 0;
                if (fills++ % 300 == 0) {
                    std::printf("Wind fill: %#x into %#llx bytes %llu (fill %u)\n", wind_fill,
                                (unsigned long long)tsharp.Address(), (unsigned long long)bytes, fills);
                }
            }
        }
        if (DispatchLogEnabled() && stage.sw_stage == Shader::SwStage::Compute) {
            DispatchLogResource(stage.pgm_hash, 'i', image_index, tsharp.Address(),
                                u64(tsharp.width + 1) | u64(tsharp.height + 1) << 16 |
                                    u64(tsharp.depth + 1) << 32,
                                image_desc.is_written,
                                u32(data_fmt) | u32(num_fmt) << 8 | u32(tsharp.GetType()) << 16);
            // The guest memory under a written volume, as the CPU would read it: zero bytes, channel means, hash.
            static u32 volume_calls = 0;
            if (image_desc.is_written && tsharp.GetType() == AmdGpu::ImageType::Color3D &&
                volume_calls++ % 150 == 0) {
                const u64 bytes = memory->ClampRangeSize(
                    tsharp.Address(), u64(tsharp.width + 1) * (tsharp.height + 1) * (tsharp.depth + 1) * 4);
                const u8* p = reinterpret_cast<const u8*>(tsharp.Address());
                u64 zeros = 0, sum[4] = {};
                for (u64 k = 0; k < bytes; ++k) {
                    zeros += p[k] == 0;
                    sum[k & 3] += p[k];
                }
                const double n = double(std::max<u64>(bytes / 4, 1));
                std::printf("Dispatch log: volume %#llx guest bytes %llu zero %llu means %.1f %.1f %.1f %.1f "
                            "hash %016llx tile %u\n",
                            (unsigned long long)tsharp.Address(), (unsigned long long)bytes,
                            (unsigned long long)zeros, sum[0] / n, sum[1] / n, sum[2] / n, sum[3] / n,
                            (unsigned long long)XXH3_64bits(p, bytes), u32(tsharp.tiling_index));
            }
        }
        const Shader::MipStorageFallbackMode mip_fallback_mode = image_desc.mip_fallback_mode;
        // Same as image_desc.NumBindings(stage), without fetching the T# again.
        const u32 num_bindings =
            mip_fallback_mode == Shader::MipStorageFallbackMode::DynamicIndex
                ? static_cast<u32>(tsharp.last_level - tsharp.base_level + 1)
                : 1u;
        const bool proxy_candidate = sample_proxies && num_bindings == 1 &&
                                     !image_desc.needs_native && !image_desc.is_written &&
                                     mip_fallback_mode == Shader::MipStorageFallbackMode::None;

        auto& desc_entry =
            prepared ? CachedImageDescEntry(tsharp, image_desc, prepared->image_hashes[image_index])
                     : CachedImageDescEntry(tsharp, image_desc);
        // LBP3_SCENE_DEBUG: proxied scene targets this binding reads at the native size, and why.
        const auto debug_native = [&](const VideoCore::Image& image) {
            // lbppc diagnostics: LBPPC_IMAGE_LOG=<program hash>: the images that program binds (first 24).
            // (several hashes, comma separated: each one's first 24 binds; the dump is the first one's)
            static const std::vector<u64> image_log_hashes = [] {
                std::vector<u64> hashes;
                for (const char* c = std::getenv("LBPPC_IMAGE_LOG"); c && *c;) {
                    char* end = nullptr;
                    const u64 v = std::strtoull(c, &end, 16);
                    if (end == c) break;
                    hashes.push_back(v);
                    c = *end == ',' ? end + 1 : end;
                }
                return hashes;
            }();
            static const u64 image_log_first = image_log_hashes.empty() ? 0ull : image_log_hashes[0];
            const u64 image_log_hash =
                std::ranges::find(image_log_hashes, stage.pgm_hash) != image_log_hashes.end() ? stage.pgm_hash
                                                                                               : image_log_first;
            static std::map<u64, u32> image_logged_per;
            static u32 image_logged = 0;
            // LBPPC_IMAGE_LOG_DUMP=<n>: after n logged binds, each binding's image is dumped once as that program
            // binds it (BB_DUMP_DIR/imglog_<binding>_<addr>_<W>x<H>.raw), in GPU order.
            static const u32 image_dump_after = [] {
                const char* env = std::getenv("LBPPC_IMAGE_LOG_DUMP");
                return env ? u32(std::strtoul(env, nullptr, 0)) : ~0u;
            }();
            static std::set<u32> image_dumped;
            // lbppc diagnostics (#43): LBPPC_VOLUME_READERS=1: each program that binds a 64x32x16 volume (the wind
            // volume and its linear copy), once per program, binding and address.
            if (LbppcBufferRangeHit(image.info.guest_address, image.info.guest_size)) {
                static std::set<std::pair<u64, u32>> said_range;
                if (said_range.insert({stage.pgm_hash, image_index}).second)
                    std::printf("Buffer range: image %s %016llx binding %u at %#llx size %#llx %ux%ux%u written %d\n",
                                stage.sw_stage == Shader::SwStage::Compute ? "cs" : "gfx",
                                (unsigned long long)stage.pgm_hash, image_index,
                                (unsigned long long)image.info.guest_address,
                                (unsigned long long)image.info.guest_size, image.info.size.width,
                                image.info.size.height, image.info.size.depth, int(image_desc.is_written));
            }
            static const bool volume_readers = std::getenv("LBPPC_VOLUME_READERS") != nullptr;
            if (volume_readers && image.info.props.is_volume && image.info.size.width == 64 &&
                image.info.size.height == 32 && image.info.size.depth == 16) {
                static std::set<std::tuple<u64, u32, VAddr>> readers;
                if (!image.info.props.is_tiled) {
                    lbppc_volume_reader_range[0] = image.info.guest_address;
                    lbppc_volume_reader_range[1] = image.info.guest_address + image.info.guest_size;
                }
                if (readers.insert({stage.pgm_hash, image_index, image.info.guest_address}).second) {
                    std::printf("Volume reader: %s %016llx binding %u %#llx tiled %d written %d T# dfmt %u nfmt %u "
                                "dst_sel %u%u%u%u type %u\n",
                                stage.sw_stage == Shader::SwStage::Compute ? "cs" : "gfx",
                                (unsigned long long)stage.pgm_hash, image_index,
                                (unsigned long long)image.info.guest_address, int(image.info.props.is_tiled),
                                int(image_desc.is_written), u32(tsharp.GetDataFmt()), u32(tsharp.GetNumberFmt()),
                                u32(tsharp.dst_sel_x), u32(tsharp.dst_sel_y), u32(tsharp.dst_sel_z),
                                u32(tsharp.dst_sel_w), u32(tsharp.GetType()));
                }
            }
            u32& image_logged_n = image_log_hash == image_log_first ? image_logged : image_logged_per[image_log_hash];
            // The other listed programs dump their bindings at their next binds after the first one dumped (the
            // same frame when they run after it).
            static bool image_dump_started = false;
            static std::set<std::pair<u64, u32>> image_dumped_other;
            const bool dump_now =
                image_log_hash && stage.pgm_hash == image_log_hash &&
                (image_log_hash == image_log_first
                     ? image_logged >= image_dump_after && image_dumped.insert(image_index).second
                     : image_dump_started && image_dumped_other.insert({image_log_hash, image_index}).second);
            if (dump_now) {
                image_dump_started = true;
                const char* dir = std::getenv("BB_DUMP_DIR");
                runtime.DumpImage(const_cast<VideoCore::Image*>(&image),
                                  std::format("{}/imglog_{:x}_{}_{:x}_{}x{}.raw", dir && *dir ? dir : "out/dump",
                                              image_log_hash >> 48, image_index, image.info.guest_address,
                                              image.info.size.width, image.info.size.height));
                std::printf("Image log: dumped %016llx binding %u (%s)\n", (unsigned long long)image_log_hash,
                            image_index, vk::to_string(image.info.pixel_format).c_str());
            }
            if (image_log_hash && stage.pgm_hash == image_log_hash && image_logged_n++ < 24) {
                std::printf("Image log: %016llx binding %u %#llx %ux%ux%u layers %u volume %d tiled %d %s written %d "
                            "gpu-modified %d cpu-dirty %d uid %llu\n",
                            (unsigned long long)stage.pgm_hash, image_index,
                            (unsigned long long)image.info.guest_address, image.info.size.width,
                            image.info.size.height, image.info.size.depth, image.info.resources.layers,
                            int(image.info.props.is_volume), int(image.info.props.is_tiled),
                            vk::to_string(image.info.pixel_format).c_str(), int(image_desc.is_written),
                            int(True(image.flags & VideoCore::ImageFlagBits::GpuModified)),
                            int(True(image.flags & VideoCore::ImageFlagBits::CpuDirty)),
                            (unsigned long long)image.image_uid);
                // The T#'s own format and component selects (#c gas: which channel a depth texture is read from).
                std::printf("Image log:   T# dfmt %u nfmt %u dst_sel %u%u%u%u base level %u array %u depth-desc %d\n",
                            u32(tsharp.GetDataFmt()), u32(tsharp.GetNumberFmt()), u32(tsharp.dst_sel_x),
                            u32(tsharp.dst_sel_y), u32(tsharp.dst_sel_z), u32(tsharp.dst_sel_w),
                            u32(tsharp.base_level), u32(tsharp.base_array), int(image_desc.is_depth));
            }
            // lbppc: with BB_SCENE_DEBUG_ALL, every image each pass reads (size, address).
            static const bool debug_reads = std::getenv("BB_SCENE_DEBUG_ALL") != nullptr;
            if (scene_debug_frame && debug_reads) {
                std::printf("Scene read: %s %016llx %s %ux%u at %#llx level %u\n",
                            stage.sw_stage == Shader::SwStage::Compute ? "cs" : "gfx",
                            (unsigned long long)stage.pgm_hash,
                            vk::to_string(image.info.pixel_format).c_str(), image.info.size.width,
                            image.info.size.height, (unsigned long long)image.info.guest_address,
                            u32(tsharp.base_level));
            }
            if (!scene_debug_frame || proxy_candidate || !image.scene_proxy) return;
            std::printf("Scene native read: %s %016llx %s %ux%u needs_native %d written %d "
                        "bindings %u mip_fallback %d\n",
                        stage.sw_stage == Shader::SwStage::Compute ? "cs" : "gfx",
                        (unsigned long long)stage.pgm_hash,
                        vk::to_string(image.info.pixel_format).c_str(), image.info.size.width,
                        image.info.size.height, int(image_desc.needs_native),
                        int(image_desc.is_written), num_bindings, int(mip_fallback_mode));
        };
        // sgdc3 553bcf9: a color T# over a depth/stencil image reads the stencil plane; it is
        // served from a staged color copy (refreshed after depth-target binds). Sets holding such
        // a copy are not memoized: a memo hit would skip the refresh.
        const auto redirect_stencil_alias = [&](VideoCore::ImageId& image_id,
                                                VideoCore::Image*& image,
                                                const VideoCore::TextureCache::ImageDesc& desc) {
            // LBP3_ALIAS_TRACE=1: report (once per shader, address, image kind) which image a
            // texture read of a depth-aliased address resolved to.
            static const bool alias_trace = [] {
                const char* env = std::getenv("LBP3_ALIAS_TRACE");
                return env && env[0] == '1';
            }();
            if (alias_trace && !on_helper) {
                static std::mutex seen_mutex;
                static std::set<std::tuple<u64, VAddr, u32>> seen;
                std::scoped_lock lk{seen_mutex};
                const u32 kind = u32(image->info.props.is_depth) | u32(image->info.pixel_format) << 1;
                if ((image->info.props.is_depth || image->usage.depth_target) && seen.size() < 256 &&
                    seen.emplace(stage.pgm_hash, image->info.guest_address, kind).second) {
                    std::printf("AliasTrace: %s %016llx reads %#llx as %s %ux%u -> image %s "
                                "depth %d (db z %#llx)\n",
                                stage.sw_stage == Shader::SwStage::Compute ? "cs" : "ps",
                                (unsigned long long)stage.pgm_hash,
                                (unsigned long long)image->info.guest_address,
                                vk::to_string(desc.view_info.format).c_str(), desc.info.size.width,
                                desc.info.size.height,
                                vk::to_string(image->info.pixel_format).c_str(),
                                int(image->info.props.is_depth),
                                (unsigned long long)Regs().depth_buffer.DepthAddress());
                }
            }
            if (!image->info.props.is_depth || on_helper) {
                return;
            }
            // LBP3_STENCIL_ALIAS=0: no staged stencil copy (A/B of sgdc3 553bcf9).
            static const bool stencil_alias_off = [] {
                const char* env = std::getenv("LBP3_STENCIL_ALIAS");
                return env && env[0] == '0';
            }();
            if (stencil_alias_off) {
                return;
            }
            if (const auto copy_id = texture_cache.FindStencilAliasColorCopy(image_id, desc)) {
                image_id = copy_id;
                image = &texture_cache.GetImage(image_id);
                set_ok = false;
            }
        };
        // LBP3_SHADER_TRACE=<hex hash>[,<hash>...]: report (once per binding, image and format)
        // which image each texture binding of these shaders resolved to, and the bound targets.
        const auto trace_binding = [&](const VideoCore::Image& image,
                                       const VideoCore::TextureCache::ImageDesc& desc) {
            static const std::vector<u64> hashes = [] {
                std::vector<u64> list;
                if (const char* env = std::getenv("LBP3_SHADER_TRACE")) {
                    for (const char* c = env; *c;) {
                        char* end{};
                        const u64 h = std::strtoull(c, &end, 16);
                        if (end == c) break;
                        list.push_back(h);
                        c = *end ? end + 1 : end;
                    }
                }
                return list;
            }();
            if (hashes.empty() || on_helper ||
                std::find(hashes.begin(), hashes.end(), stage.pgm_hash) == hashes.end()) {
                return;
            }
            static std::mutex seen_mutex;
            static std::set<std::tuple<u64, u32, VAddr, u64>> seen;
            std::scoped_lock lk{seen_mutex};
            const auto& regs = Regs();
            if (seen.size() > 512 ||
                !seen.emplace(stage.pgm_hash, image_index, desc.info.guest_address,
                              u64(image.info.guest_address) ^ (u64(image.info.pixel_format) << 48) ^
                                  (u64(regs.color_buffers[0].Address()) << 8)).second) {
                return;
            }
            std::printf("ShaderTrace: %016llx tex %u T# %#llx %s %ux%u -> image %#llx %s %ux%u "
                        "depth %d rt %d dt %d | cb0 %#llx db z %#llx\n",
                        (unsigned long long)stage.pgm_hash, image_index,
                        (unsigned long long)desc.info.guest_address,
                        vk::to_string(desc.view_info.format).c_str(), desc.info.size.width,
                        desc.info.size.height, (unsigned long long)image.info.guest_address,
                        vk::to_string(image.info.pixel_format).c_str(), image.info.size.width,
                        image.info.size.height, int(image.info.props.is_depth),
                        int(image.usage.render_target), int(image.usage.depth_target),
                        (unsigned long long)regs.color_buffers[0].Address(),
                        (unsigned long long)regs.depth_buffer.DepthAddress());
        };
        for (auto i = 0; i < num_bindings; i++) {
            // lbp3: a plain binding (no mip override) of the same T# resolves to the same image
            // while no image was registered or unregistered.
            if (mip_fallback_mode == Shader::MipStorageFallbackMode::None &&
                desc_entry.found_generation == texture_cache.RegistryGeneration() &&
                !Lbp3Toggle::Disabled(Lbp3Toggle::TextureBindingMemo)) {
                desc_entry.pinned = bind_epoch;
                auto& [image_id, _] =
                    image_bindings.emplace_back(desc_entry.found_id, &desc_entry.found_desc);
                image_binding_entries.push_back(&desc_entry);
                binding_proxy_ok.push_back(proxy_candidate);
                texture_cache.MarkFound(image_id);
                auto* image = &texture_cache.GetImage(image_id);
                if (auto depth_image_id = texture_cache.GetAssociatedDepth(*image)) {
                    image_id = depth_image_id;
                    image = &texture_cache.GetImage(image_id);
                }
                redirect_stencil_alias(image_id, image, desc_entry.found_desc);
                trace_binding(*image, desc_entry.found_desc);
                debug_native(*image);
                if (image->binding.is_bound) {
                    image->binding.force_general |= image_desc.is_written;
                }
                image->binding.is_bound = 1u;
                continue;
            }
            auto& desc = image_desc_storage.emplace_back(desc_entry.desc);
            auto& [image_id, _] = image_bindings.emplace_back(VideoCore::ImageId{}, &desc);
            image_binding_entries.push_back(nullptr);
            binding_proxy_ok.push_back(proxy_candidate);

            if (mip_fallback_mode == Shader::MipStorageFallbackMode::ConstantIndex) {
                ASSERT(num_bindings == 1);
                desc.view_info.range.base.level += image_desc.constant_mip_index;
                desc.view_info.range.extent.levels = 1;
            } else if (mip_fallback_mode == Shader::MipStorageFallbackMode::DynamicIndex) {
                desc.view_info.range.base.level += i;
                desc.view_info.range.extent.levels = 1;
            }

            const u64 generation = texture_cache.RegistryGeneration();
            image_id = texture_cache.FindImage(desc);
            if (mip_fallback_mode == Shader::MipStorageFallbackMode::None &&
                generation == texture_cache.RegistryGeneration() &&
                desc_entry.pinned != bind_epoch) {
                desc_entry.found_generation = generation;
                desc_entry.found_id = image_id;
                desc_entry.found_desc = desc;
                desc_entry.view_memo = {};
            }
            auto* image = &texture_cache.GetImage(image_id);
            if (auto depth_image_id = texture_cache.GetAssociatedDepth(*image)) {
                // If this image has an associated depth image, it's a stencil attachment.
                // Redirect the access to the actual depth-stencil buffer.
                image_id = depth_image_id;
                image = &texture_cache.GetImage(image_id);
            }
            redirect_stencil_alias(image_id, image, desc);
            trace_binding(*image, desc);
            debug_native(*image);
            if (image->binding.is_bound) {
                // The image is already bound. In case if it is about to be used as storage we
                // need to force general layout on it.
                image->binding.force_general |= image_desc.is_written;
            }
            image->binding.is_bound = 1u;
        }

        image_descriptor_array_sizes.push_back(num_bindings);
    }

    // Second pass to re-bind images that were updated after binding
    for (u32 binding_index = 0; binding_index < image_bindings.size(); ++binding_index) {
        auto& [image_id, desc_ptr] = image_bindings[binding_index];
        auto* memo_entry = image_binding_entries[binding_index];
        const auto& desc = *desc_ptr;
        bool is_storage = desc.type == VideoCore::TextureCache::BindingType::Storage;
        if (!image_id) {
            image_infos.emplace_back(VK_NULL_HANDLE, VK_NULL_HANDLE, vk::ImageLayout::eGeneral);
        } else {
            if (auto& old_image = texture_cache.GetImage(image_id);
                old_image.binding.needs_rebind) {
                old_image.binding = {};
                auto& rebind_desc = image_desc_storage.emplace_back(desc);
                desc_ptr = &rebind_desc;
                image_id = texture_cache.FindImage(rebind_desc);
                memo_entry = nullptr;
                set_ok = false;
            }

            bound_images.emplace_back(image_id);

            auto& image = texture_cache.GetImage(image_id);
            auto& image_view = texture_cache.FindTexture(
                image_id, desc, memo_entry ? &memo_entry->view_memo : nullptr, !on_helper);
            const auto binding = image.binding;

            // lbp3: a proxied scene image sampled with normalized coordinates reads the proxy:
            // no resample to the native size (the native image is not touched).
            if (binding_proxy_ok[binding_index] && !is_storage && !binding.force_general &&
                !binding.is_target &&
                !(upscaler->Enabled() && upscaler->RedirectsSampled(image_id))) {
                if (const auto proxy = scene_targets->SampleProxy(image, desc.view_info)) {
                    image.usage.texture = 1u;
                    image_infos.emplace_back(VK_NULL_HANDLE, proxy->view, proxy->layout);
                    if (set_ok && binding_index < resolved.size()) {
                        resolved[binding_index] = {image_id, proxy->view, image.backing,
                                                   desc.view_info.range, true};
                    }
                    ++proxy_samples;
                    continue;
                }
            }
            // The image is either bound as storage in a separate descriptor or bound as render
            // target in feedback loop. Depth images are excluded because they can't be bound as
            // storage and feedback loop doesn't make sense for them
            if ((binding.force_general || binding.is_target) && !image.info.props.is_depth) {
                if (instance.IsAttachmentFeedbackLoopLayoutSupported() && image.binding.is_target) {
                    barrier |= runtime.Transit(
                        &image, vk::ImageLayout::eAttachmentFeedbackLoopOptimalEXT,
                        vk::PipelineStageFlagBits2::eAllGraphics, vk::AccessFlagBits2::eShaderRead);
                } else {
                    barrier |= runtime.Transit(
                        &image, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eAllCommands,
                        vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite,
                        desc.view_info.range);
                }
            } else {
                if (is_storage) {
                    barrier |= runtime.Transit(
                        &image, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eAllCommands,
                        vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite,
                        desc.view_info.range);
                } else {
                    const auto new_layout = image.info.props.is_depth
                                                ? vk::ImageLayout::eDepthStencilReadOnlyOptimal
                                                : vk::ImageLayout::eShaderReadOnlyOptimal;
                    barrier |= runtime.Transit(
                        &image, new_layout, vk::PipelineStageFlagBits2::eAllCommands,
                        vk::AccessFlagBits2::eShaderRead, desc.view_info.range);
                }
            }
            image.usage.storage |= is_storage;
            image.usage.texture |= !is_storage;
            if (FrameCapture::Active()) {
                FrameCapture::Sampled(image.info, is_storage);
                if (FrameCapture::F83() && FrameCapture::IsRecording() && !is_storage &&
                    F83TexDumpShader(stage.pgm_hash)) { // lbp3 F83 TEXDUMP
                    f83_tex_pending.push_back(image_id);
                }
                if (FrameCapture::F83()) { // lbp3 F83: the view the T# asked for
                    const auto& m = desc.view_info.mapping;
                    FrameCapture::SampledView(static_cast<u32>(desc.view_info.format),
                                              u32(m.r) | (u32(m.g) << 8) | (u32(m.b) << 16) |
                                                  (u32(m.a) << 24));
                }
                // lbp3 P6: the T# asked for something other than what the cache resolved
                // (sibling/containing image, mip range, address): sub-rect or alias suspects.
                if (desc.info.size.width != image.info.size.width ||
                    desc.info.size.height != image.info.size.height ||
                    desc.info.guest_address != image.info.guest_address ||
                    desc.view_info.range.base.level != 0) {
                    char note[192];
                    std::snprintf(note, sizeof(note),
                                  "\n  T# stage %016llx %#llx %ux%u mips %u base %u -> image %#llx %ux%u mips %u",
                                  static_cast<unsigned long long>(stage.pgm_hash),
                                  static_cast<unsigned long long>(desc.info.guest_address),
                                  desc.info.size.width, desc.info.size.height,
                                  desc.info.resources.levels, desc.view_info.range.base.level,
                                  static_cast<unsigned long long>(image.info.guest_address),
                                  image.info.size.width, image.info.size.height,
                                  image.info.resources.levels);
                    FrameCapture::Note(note);
                }
            }

            vk::ImageView view = *image_view.image_view;
            vk::ImageLayout layout = image.backing->state.layout;
            if (upscaler->Enabled()) {
                // lbp3: the display pass reads the upscaled frame (scaled presets).
                upscaler->RedirectSampled(image_id, image_view.info, view, layout);
            }
            image_infos.emplace_back(VK_NULL_HANDLE, view, layout);
            if (set_ok && binding_index < resolved.size()) {
                resolved[binding_index] = {image_id, *image_view.image_view, image.backing,
                                           desc.view_info.range};
                set_ok = !is_storage && !binding.force_general && !binding.is_target;
            }
        }
    }
    if (set_ok && image_bindings.size() == stage.images.size()) {
        // Remember the set: the same T#s resolve the same way while no image is (un)registered.
        set_slot->generation = texture_cache.RegistryGeneration();
        set_slot->scene_generation = scene_targets->Generation();
        set_slot->count = static_cast<u32>(stage.images.size());
        std::copy_n(resolved.begin(), set_slot->count, set_slot->entries.begin());
    } else if (set_slot) {
        set_slot->key = 0;
    }

    u32 image_info_idx = first_image_idx;
    u32 image_binding_idx = 0;
    for (u32 array_size : image_descriptor_array_sizes) {
        const auto& desc = *image_bindings[image_binding_idx].second;
        const bool is_storage = desc.type == VideoCore::TextureCache::BindingType::Storage;
        auto& set_write = set_writes[write_index++];
        set_write.dstSet = VK_NULL_HANDLE;
        set_write.dstBinding = binding.unified;
        set_write.dstArrayElement = 0;
        set_write.descriptorCount = array_size;
        set_write.descriptorType =
            is_storage ? vk::DescriptorType::eStorageImage : vk::DescriptorType::eSampledImage;
        set_write.pImageInfo = &image_infos[image_info_idx];

        image_info_idx += array_size;
        image_binding_idx += array_size;
        binding.unified += array_size;
    }

    BindSamplers(stage, prepared, binding, write_index);
}

void Rasterizer::BindSamplers(const Shader::Info& stage, const PreparedStage* prepared,
                              Shader::Backend::Bindings& binding, u32& write_index) {
    for (u32 sampler_index = 0; sampler_index < stage.samplers.size(); ++sampler_index) {
        const auto& sampler = stage.samplers[sampler_index];
        auto ssharp =
            prepared ? prepared->sampler_sharps[sampler_index] : sampler.GetSharp(stage);
        // Bind a default sampler for an S# with undefined fields (upstream #5137).
        if (!ssharp.Valid() || (ssharp.border_color_type.Value() == AmdGpu::BorderColor::Custom &&
                                Regs().ta_bc_base.Address() == 0)) {
            LOG_WARNING(Render_Vulkan,
                        "Rejecting invalid S# max_aniso={}, filter_mode={}, mip_filter={}, "
                        "border_color_type={}, border_color_base={:#x}",
                        static_cast<u32>(ssharp.max_aniso.Value()),
                        static_cast<u32>(ssharp.filter_mode.Value()),
                        static_cast<u32>(ssharp.mip_filter.Value()),
                        static_cast<u32>(ssharp.border_color_type.Value()),
                        Regs().ta_bc_base.Address());
            ssharp = AmdGpu::Sampler{};
        }
        const auto vk_sampler = texture_cache.GetSampler(
            ssharp, Regs().ta_bc_base, sampler.is_depth, sampler.is_depth ? 0.0f : sampler_lod_bias);
        if (FrameCapture::Active()) {
            // lbp3 P6: the S# of each binding (clamp/filter/trunc/unnormalized/border/aniso).
            char note[224];
            std::snprintf(note, sizeof(note),
                          "\n  S# %016llx s%u clamp %u/%u/%u mag %u min %u mip %u fmode %u trunc %u "
                          "unnorm %u border %u aniso %u bias %.3f lod %.2f-%.2f depth %u",
                          static_cast<unsigned long long>(stage.pgm_hash), sampler_index,
                          u32(ssharp.clamp_x.Value()), u32(ssharp.clamp_y.Value()),
                          u32(ssharp.clamp_z.Value()), u32(ssharp.xy_mag_filter.Value()),
                          u32(ssharp.xy_min_filter.Value()), u32(ssharp.mip_filter.Value()),
                          u32(ssharp.filter_mode.Value()), u32(ssharp.trunc_coord.Value()),
                          u32(ssharp.force_unnormalized.Value()),
                          u32(ssharp.border_color_type.Value()), u32(ssharp.max_aniso.Value()),
                          ssharp.LodBias(), ssharp.MinLod(), ssharp.MaxLod(), u32(sampler.is_depth));
            FrameCapture::Note(note);
            // lbp3 F83: the S# bits shadPS4 does not translate (degamma, aniso threshold, ...).
            if (FrameCapture::F83()) {
                char raw[160];
                std::snprintf(raw, sizeof(raw),
                              "\n  S#raw %016llx s%u force_degamma %u dwords %08x %08x %08x %08x",
                              static_cast<unsigned long long>(stage.pgm_hash), sampler_index,
                              u32(ssharp.force_degamma.Value()), u32(ssharp.raw0),
                              u32(ssharp.raw0 >> 32), u32(ssharp.raw1),
                              u32(ssharp.raw1 >> 32));
                FrameCapture::Note(raw);
            }
        }
        image_infos.emplace_back(vk_sampler, VK_NULL_HANDLE, vk::ImageLayout::eGeneral);
        auto& set_write = set_writes[write_index++];
        set_write.dstSet = VK_NULL_HANDLE;
        set_write.dstBinding = binding.unified++;
        set_write.dstArrayElement = 0;
        set_write.descriptorCount = 1;
        set_write.descriptorType = vk::DescriptorType::eSampler;
        set_write.pImageInfo = &image_infos.back();
    }
}

Rasterizer::BeginSignature Rasterizer::MakeBeginSignature(const GraphicsPipeline* pipeline) const {
    const auto& key = pipeline->GetGraphicsKey();
    const auto& regs = Regs();
    BeginSignature sig;
    const u32 num_color = std::bit_width(key.mrt_mask);
    for (u32 cb = 0; cb < num_color && cb < AmdGpu::NUM_COLOR_BUFFERS; ++cb) {
        sig.ids[cb] = cb_descs[cb].first;
        if (cb_descs[cb].first) {
            sig.views[cb] = cb_descs[cb].second.view_info;
        }
        sig.color_samples[cb] = key.color_samples[cb];
    }
    sig.ids[AmdGpu::NUM_COLOR_BUFFERS] = db_desc.first;
    if (db_desc.first) {
        sig.views[AmdGpu::NUM_COLOR_BUFFERS] = db_desc.second.view_info;
    }
    sig.mrt_mask = key.mrt_mask;
    sig.num_samples = key.num_samples;
    sig.motion = key.motion_vectors;
    sig.scene_started = scene_started;
    sig.raster_scaling = upscaler->RasterScaling();
    sig.upscaler_state = upscaler->RedirectState();
    sig.generation = texture_cache.RegistryGeneration();
    std::memcpy(&sig.depth_control, &regs.depth_control, sizeof(u32));
    sig.depth_valid = regs.depth_buffer.DepthValid();
    sig.stencil_valid = regs.depth_buffer.StencilValid();
    return sig;
}

bool Rasterizer::BindTexturesFromSet(const Shader::Info& stage, const PreparedStage* prepared,
                                     u32 first_image_idx, bool& barrier, TextureSet*& slot) {
    const u32 count = static_cast<u32>(stage.images.size());
    if (!prepared || count == 0 || count > TextureSet::MaxImages ||
        Lbp3Toggle::Disabled(Lbp3Toggle::TextureSetMemo) || FrameCapture::Active()) {
        return false;
    }
    for (const auto& image : stage.images) {
        if (image.is_written || image.mip_fallback_mode != Shader::MipStorageFallbackMode::None) {
            return false;
        }
    }
    u64 key = XXH3_64bits_withSeed(prepared->image_hashes, count * sizeof(u64),
                                   reinterpret_cast<u64>(&stage));
    key |= 1; // 0 marks an empty slot
    auto& set = texture_sets[key % texture_sets.size()];
    slot = &set;
    const u64 generation = texture_cache.RegistryGeneration();
    const bool match = set.key == key && set.stage == &stage && set.count == count &&
                       set.generation == generation &&
                       set.scene_generation == scene_targets->Generation() &&
                       std::equal(set.hashes.begin(), set.hashes.begin() + count,
                                  prepared->image_hashes);
    if (!match) {
        ++texture_set_why[set.key != key ? 0 : set.generation != generation ? 1 : 3];
        ++texture_set_misses;
        set.key = key;
        set.stage = &stage;
        set.count = 0;
        set.generation = ~0ull;
        std::copy_n(prepared->image_hashes, count, set.hashes.begin());
        return false;
    }
    // Every image still has the backing its view belongs to and needs no refresh.
    for (u32 i = 0; i < count; ++i) {
        const auto& entry = set.entries[i];
        if (!entry.id) {
            continue;
        }
        const auto& image = texture_cache.GetImage(entry.id);
        // Proxy entries need a current proxy; native entries of a proxied image go through
        // BindTextures, which may sample the proxy instead.
        const bool proxies_on = !Lbp3Toggle::Disabled(Lbp3Toggle::SampleSceneProxies);
        if (image.backing != entry.backing || image.binding.needs_rebind ||
            image.binding.is_target || !texture_cache.IsUpToDate(entry.id) ||
            image.atlas_dirty || // lbp3 B1-RENDER ATLAS: tiles to copy in first
            (entry.proxy ? !proxies_on ||
                               !scene_targets->ProxyCurrent(image, entry.range.base.level,
                                                            entry.range.extent.levels)
                         : image.scene_proxy && proxies_on) ||
            (upscaler->Enabled() && upscaler->RedirectsSampled(entry.id))) {
            ++texture_set_why[2];
            ++texture_set_misses;
            set.generation = ~0ull;
            return false;
        }
    }
    ++texture_set_hits;
    slot = nullptr;
    for (u32 i = 0; i < count; ++i) {
        const auto& entry = set.entries[i];
        if (!entry.id) {
            image_infos.emplace_back(VK_NULL_HANDLE, VK_NULL_HANDLE, vk::ImageLayout::eGeneral);
            continue;
        }
        texture_cache.MarkFound(entry.id);
        auto& image = texture_cache.GetImage(entry.id);
        image.binding.is_bound = 1u;
        bound_images.emplace_back(entry.id);
        image.usage.texture = 1u;
        if (entry.proxy) {
            image_infos.emplace_back(VK_NULL_HANDLE, entry.view,
                                     scene_targets->PrepareSample(image, entry.range.base.level));
            ++proxy_samples;
            continue;
        }
        const auto new_layout = image.info.props.is_depth
                                    ? vk::ImageLayout::eDepthStencilReadOnlyOptimal
                                    : vk::ImageLayout::eShaderReadOnlyOptimal;
        barrier |= runtime.Transit(&image, new_layout, vk::PipelineStageFlagBits2::eAllCommands,
                                   vk::AccessFlagBits2::eShaderRead, entry.range);
        image_infos.emplace_back(VK_NULL_HANDLE, entry.view, image.backing->state.layout);
    }
    (void)first_image_idx;
    return true;
}

RenderState Rasterizer::BeginRendering(const GraphicsPipeline* pipeline) {
    // lbp3: RenderStateMemo (see BeginMemo).
    const bool memo_on = !Lbp3Toggle::Disabled(Lbp3Toggle::RenderStateMemo) && !FrameCapture::Active();
    if (Lbp3Stats::enabled && ((begin_memo_hits + begin_memo_misses) & 0x3FFFF) == 0x3FFFF) {
        std::printf("Render state memo: %llu hits, %llu misses; texture sets: %llu hits, %llu "
                    "misses\n",
                    static_cast<unsigned long long>(begin_memo_hits),
                    static_cast<unsigned long long>(begin_memo_misses),
                    static_cast<unsigned long long>(texture_set_hits),
                    static_cast<unsigned long long>(texture_set_misses));
        std::printf("  texture set misses: other key %llu, generation %llu, image check %llu, "
                    "other %llu\n",
                    (unsigned long long)texture_set_why[0], (unsigned long long)texture_set_why[1],
                    (unsigned long long)texture_set_why[2], (unsigned long long)texture_set_why[3]);
        std::printf("  scene proxies sampled directly: %llu bindings\n",
                    static_cast<unsigned long long>(proxy_samples));
        proxy_samples = 0;
        texture_set_why = {};
        begin_memo_hits = begin_memo_misses = texture_set_hits = texture_set_misses = 0;
    }
    BeginSignature signature;
    if (memo_on) {
        signature = MakeBeginSignature(pipeline);
        const auto& regs = Regs();
        bool usable = begin_memo.valid && scheduler.IsRenderingWith(begin_memo.state) &&
                      !regs.depth_render_control.depth_clear_enable &&
                      !regs.depth_render_control.stencil_clear_enable &&
                      signature == begin_memo.signature;
        for (const auto id : signature.ids) {
            if (usable && id) {
                const auto& image = texture_cache.GetImage(id);
                usable = !image.binding.is_bound && !image.binding.needs_rebind;
            }
        }
        if (usable) {
            ++begin_memo_hits;
            attachment_feedback_loop = false;
            push_data.scene_size = begin_memo.scene_size;
            target_scale = begin_memo.target_scale;
            return begin_memo.state;
        }
        ++begin_memo_misses;
    }
    begin_memo.valid = false;
    RenderState state = BeginRenderingFull(pipeline);
    if (memo_on && !attachment_feedback_loop) {
        // (is_clear of the depth attachment shares its bytes with has_depth.)
        bool clears = state.depth_stencil_attachment.depth_clear ||
                      state.depth_stencil_attachment.stencil_clear;
        for (u32 i = 0; i < state.num_color_attachments; ++i) {
            clears |= state.color_attachments[i].is_clear != 0;
        }
        if (!clears) {
            // Recomputed after the full path: it may have started the scene (scene_started).
            begin_memo = {true, MakeBeginSignature(pipeline), state, push_data.scene_size,
                          target_scale};
        }
    }
    return state;
}

void Rasterizer::F116Audit(const GraphicsPipeline* pipeline, const RenderState& state,
                           bool color_redirected, bool depth_redirected) {
    const auto& regs = Regs();
    const auto& key = pipeline->GetGraphicsKey();
    static std::set<u64> seen;
    u32 max_w = 0, max_h = 0, min_w = ~0u, min_h = ~0u;
    std::string att;
    for (u32 cb = 0; cb < state.num_color_attachments; ++cb) {
        if (!cb_descs[cb].first) continue;
        const auto& info = texture_cache.GetImage(cb_descs[cb].first).info;
        const u32 mip = cb_descs[cb].second.view_info.range.base.level;
        const u32 w = std::max(info.size.width >> mip, 1u), h = std::max(info.size.height >> mip, 1u);
        max_w = std::max(max_w, w), max_h = std::max(max_h, h);
        min_w = std::min(min_w, w), min_h = std::min(min_h, h);
        att += fmt::format(" c{} {:#x} {}x{}{} {}", cb, info.guest_address, w, h,
                           mip ? fmt::format(" mip{}", mip) : std::string{},
                           vk::to_string(info.pixel_format));
    }
    if (db_desc.first) {
        const auto& info = texture_cache.GetImage(db_desc.first).info;
        max_w = std::max(max_w, info.size.width), max_h = std::max(max_h, info.size.height);
        min_w = std::min(min_w, info.size.width), min_h = std::min(min_h, info.size.height);
        att += fmt::format(" d {:#x} {}x{}", info.guest_address, info.size.width, info.size.height);
    }
    const auto& vp = regs.viewports[0];
    const bool clip_off = regs.IsClipDisabled();
    const float vx1 = clip_off ? 0.0f : (vp.xoffset + std::abs(vp.xscale)) * target_scale[0];
    const float vy1 = clip_off ? 0.0f : (vp.yoffset + std::abs(vp.yscale)) * target_scale[1];
    const float sx1 = float(regs.screen_scissor.bottom_right_x) * target_scale[0];
    const float sy1 = float(regs.screen_scissor.bottom_right_y) * target_scale[1];
    const bool mismatch = max_w && (min_w != max_w || min_h != max_h);
    const bool clamped = max_w && (state.width < max_w || state.height < max_h);
    const bool vp_over = vx1 > float(state.width) + 1.0f || vy1 > float(state.height) + 1.0f;
    const bool sc_over = (sx1 > float(state.width) + 1.0f || sy1 > float(state.height) + 1.0f) &&
                         regs.screen_scissor.bottom_right_x < 16384;
    if (!(mismatch || clamped || vp_over || sc_over)) {
        return;
    }
    const u64 vs = pipeline->GetStage(Shader::SwStage::Vertex).pgm_hash;
    const u64 ps = key.mrt_mask ? pipeline->GetStage(Shader::SwStage::Fragment).pgm_hash : 0;
    const u64 k = XXH3_64bits(att.data(), att.size()) ^ vs * 31 ^ ps * 131 ^
                  (u64(mismatch) | u64(clamped) << 1 | u64(vp_over) << 2 | u64(sc_over) << 3) << 60;
    if (seen.size() >= 2000 || !seen.insert(k).second) {
        return;
    }
    std::printf("F116 AUDIT%s%s%s%s vs %016llx ps %016llx area %ux%u vp %.0fx%.0f scissor %.0fx%.0f "
                "scale %.3f %.3f redirected c%d d%d:%s\n",
                mismatch ? " MISMATCH" : "", clamped ? " CLAMPED" : "", vp_over ? " VP>AREA" : "",
                sc_over ? " SCISSOR>AREA" : "", (unsigned long long)vs, (unsigned long long)ps,
                state.width, state.height, vx1, vy1, sx1, sy1, target_scale[0], target_scale[1],
                int(color_redirected), int(depth_redirected), att.c_str());
}

RenderState Rasterizer::BeginRenderingFull(const GraphicsPipeline* pipeline) {
    F83FlushDump(cb_descs[0].first); // lbp3 F83: the previous pass's target, now complete
    attachment_feedback_loop = false;
    using VulkanUpscalerTarget = TemporalUpscaler::Target;
    VulkanUpscalerTarget redirect{};
    bool color_redirected = false, depth_redirected = false;
    std::pair<u32, u32> guest_extent{1, 1};
    std::pair<vk::ImageView, vk::ImageLayout> original_color{};
    const auto& regs = Regs();
    const auto& key = pipeline->GetGraphicsKey();
    if (std::popcount(key.mrt_mask & 0x7f) >= 5 && db_desc.first &&
        scene_targets->EligibleScene(texture_cache.GetImage(db_desc.first))) scene_started = true;
    // A proxy attachment cannot represent MSAA or a feedback loop that reads the
    // same image through the guest's native descriptor during this draw.
    bool reduced = scene_started && upscaler->RasterScaling() && key.num_samples == 1;
    // LBP3_SCENE_DEBUG=<file>: once the file exists, why the passes of one frame keep the
    // native size (see NoteFrameStart).
    // lbppc: BB_SCENE_DEBUG_ALL=1 lists every pass of that frame (the UI's too), with its viewport.
    static const bool debug_all = std::getenv("BB_SCENE_DEBUG_ALL") != nullptr;
    const bool debug_pass = scene_debug_frame && (scene_started || debug_all);
    std::string why;
    if (debug_pass) {
        const auto& vp = regs.viewports[0];
        why = fmt::format("pass vs {:08x} ps {:08x} mrt {:#x} samples {} raster_scaling {} "
                          "viewport {:.0f}x{:.0f} at {:.0f},{:.0f} clip {}:",
                          pipeline->GetStage(Shader::SwStage::Vertex).pgm_hash,
                          key.mrt_mask ? pipeline->GetStage(Shader::SwStage::Fragment).pgm_hash
                                       : 0,
                          key.mrt_mask, u32(key.num_samples), upscaler->RasterScaling(),
                          vp.xscale * 2, vp.yscale * 2, vp.xoffset, vp.yoffset,
                          regs.IsClipDisabled() ? "off" : "on");
    }
    // Only this pass's attachments: slots past the mask's width keep earlier passes' targets,
    // often the G-buffer images the lighting passes sample (bound), which kept those native.
    const u32 num_attachments = Lbp3Toggle::Disabled(Lbp3Toggle::SceneAttachmentsOnly)
                                    ? u32(cb_descs.size())
                                    : u32(std::bit_width(key.mrt_mask));
    // All attachments of a reduced pass share one proxy size (scene or half resolution).
    std::optional<SceneResolution::Size> pass_size;
    const auto same_size = [&](const VideoCore::Image& image, u32 level) {
        const auto proxy = scene_targets->ProxySize(image, level);
        if (!pass_size) pass_size = proxy;
        return *pass_size == proxy;
    };
    for (u32 cb = 0; cb < num_attachments; ++cb) {
        const auto& [id, desc] = cb_descs[cb];
        if (id) {
            const auto& image = texture_cache.GetImage(id);
            // Mip levels of eligible chains have their own proxies (SceneTargets::Get).
            if (!scene_targets->Eligible(image) || image.binding.is_bound ||
                image.binding.needs_rebind || desc.view_info.range.base.layer ||
                !same_size(image, desc.view_info.range.base.level)) reduced = false;
            if (debug_pass) {
                why += fmt::format(" [{} {}x{} at {:#x} eligible {} bound {} rebind {} level {} layer {}]",
                                   vk::to_string(image.info.pixel_format), image.info.size.width,
                                   image.info.size.height, image.info.guest_address,
                                   scene_targets->Eligible(image),
                                   u32(image.binding.is_bound), u32(image.binding.needs_rebind),
                                   desc.view_info.range.base.level,
                                   desc.view_info.range.base.layer);
            }
        }
    }
    if (db_desc.first && (!scene_targets->Eligible(texture_cache.GetImage(db_desc.first)) ||
                          !same_size(texture_cache.GetImage(db_desc.first), 0))) {
        reduced = false;
    }
    if (debug_pass) {
        if (db_desc.first) {
            const auto& depth = texture_cache.GetImage(db_desc.first);
            why += fmt::format(" depth [{} {}x{} eligible {}]",
                               vk::to_string(depth.info.pixel_format), depth.info.size.width,
                               depth.info.size.height, scene_targets->Eligible(depth));
        }
        std::printf("Scene pass: reduced %d %s\n", reduced, why.c_str());
    }
    push_data.scene_size = reduced ? SceneResolution::Pack(scene_targets->Size()) : 0;
    if (Lbp3Stats::enabled) {
        Lbp3Stats::reduced_draws.fetch_add(reduced, std::memory_order_relaxed);
        Lbp3Stats::scene_draws.fetch_add(scene_started, std::memory_order_relaxed);
    }
    RenderState state;
    state.width = instance.GetMaxFramebufferWidth();
    state.height = instance.GetMaxFramebufferHeight();
    state.num_layers = std::numeric_limits<u16>::max();
    state.num_color_attachments = std::bit_width(key.mrt_mask);
    for (auto cb = 0u; cb < state.num_color_attachments; ++cb) {
        auto& [image_id, desc] = cb_descs[cb];
        if (!image_id) {
            state.color_attachments[cb] = {};
            continue;
        }
        auto* image = &texture_cache.GetImage(image_id);
        if (image->binding.needs_rebind) {
            last_targets[cb].generation = ~0ULL; // FindImage may rewrite the description
            image_id = bound_images.emplace_back(texture_cache.FindImage(desc));
            image = &texture_cache.GetImage(image_id);
        }
        texture_cache.UpdateImage(image_id);
        runtime.SetBackingSamples(image, key.color_samples[cb]);
        const auto& image_view = texture_cache.FindRenderTarget(image_id, desc);
        const auto slice = image_view.info.range.base.layer;
        const auto mip = image_view.info.range.base.level;

        const auto& col_buf = regs.color_buffers[cb];
        // lbppc: a compute clear counts only for a target whose next draw adds to it, where a lost clear piles up
        // from frame to frame (huge orange shapes in effects). The same shader also runs over targets, such as the
        // scene, whose contents must stay.
        const auto& target_blend = regs.blend_control[cb];
        const auto pending_it = pending_target_clears.find(col_buf.Address());
        const bool clear_requested = pending_it != pending_target_clears.end();
        const PendingClear pending_write = clear_requested ? pending_it->second : PendingClear{};
        if (clear_requested) {
            pending_target_clears.erase(pending_it);
        }
        // Only a write that covers the target as drawn: one into memory where a smaller picture lay before
        // (e60000 bytes, 2560x1440) said nothing about a 256x8192 image drawn there now.
        const bool write_covers = pending_write.size >= image->info.guest_size;
        const bool pending_clear =
            clear_requested && write_covers && !BbToggle::Disabled(BbToggle::TargetClears) && target_blend.enable &&
            target_blend.color_src_factor == AmdGpu::BlendControl::BlendFactor::One &&
            target_blend.color_dst_factor == AmdGpu::BlendControl::BlendFactor::One &&
            target_blend.color_func == AmdGpu::BlendControl::BlendFunc::Add;
        if (clear_requested) {
            // Each decision once, for reports: a dropped clear on a blended target could also pile up.
            // (per target, shader and decision; with the shader, the size it wrote and the target's size)
            static std::set<std::tuple<VAddr, u64, bool>> reported;
            if (reported.insert({col_buf.Address(), pending_write.shader, pending_clear}).second) {
                std::printf("Clear: target %llx %ux%u next draw blend %u src %u dst %u func %u, written by %016llx "
                            "(%llx bytes): %s\n",
                            (unsigned long long)col_buf.Address(), image->info.size.width,
                            image->info.size.height, u32(target_blend.enable),
                            u32(target_blend.color_src_factor), u32(target_blend.color_dst_factor),
                            u32(target_blend.color_func), (unsigned long long)pending_write.shader,
                            (unsigned long long)pending_write.size,
                            pending_clear   ? "applied"
                            : !write_covers ? "dropped (the write does not cover it)"
                            : (target_blend.enable ? "dropped (blended: check this one)" : "dropped"));
            }
            // How often each target is cleared, every 30 s: a live log shows which ones are being cleared now.
            static std::map<VAddr, u64> applied;
            static auto window = std::chrono::steady_clock::now();
            if (pending_clear) {
                ++applied[col_buf.Address()];
            }
            if (std::chrono::steady_clock::now() - window > std::chrono::seconds(30) && !applied.empty()) {
                std::string line = "Clears in the last 30 s:";
                for (const auto& [address, count] : applied) {
                    char item[48];
                    std::snprintf(item, sizeof(item), " %llx x%llu", (unsigned long long)address,
                                  (unsigned long long)count);
                    line += item;
                }
                std::printf("%s\n", line.c_str());
                applied.clear();
                window = std::chrono::steady_clock::now();
            }
        }
        const bool is_clear =
            pending_clear || texture_cache.IsMetaCleared(col_buf.CmaskAddress(), slice);
        // lbppc diagnostics (#43): LBPPC_WATCH_ADDR: a target at that address: slice, clear state, blend.
        {
            static const VAddr watch = [] {
                const char* env = std::getenv("LBPPC_WATCH_ADDR");
                return env ? VAddr(std::strtoull(env, nullptr, 16)) : VAddr(0);
            }();
            static u32 told = 0;
            if (watch && col_buf.Address() == watch && told < 80) {
                ++told;
                const auto& blend = regs.blend_control[cb];
                std::printf("Watch target: slice %u clear %d pending %d fast_clear %d cmask %#llx words %#x %#x "
                            "blend %d src %u dst %u func %u mask %#x\n",
                            slice, int(is_clear), int(pending_clear), int(col_buf.info.fast_clear),
                            (unsigned long long)col_buf.CmaskAddress(), col_buf.clear_word0,
                            col_buf.clear_word1, int(blend.enable), u32(blend.color_src_factor),
                            u32(blend.color_dst_factor), u32(blend.color_func),
                            u32(regs.color_target_mask.raw));
            }
        }
        texture_cache.TouchMeta(col_buf.CmaskAddress(), slice, false);

        if (reduced) {
            // The native image is resolved lazily when a shader/copy actually reads it.
        } else if (image->binding.is_bound) {
            ASSERT_MSG(!image->binding.force_general,
                       "Having image both as storage and render target is unsupported");
            runtime.FlushBarriers();
            needs_barrier |=
                runtime.Transit(image,
                                instance.IsAttachmentFeedbackLoopLayoutSupported()
                                    ? vk::ImageLayout::eAttachmentFeedbackLoopOptimalEXT
                                    : vk::ImageLayout::eGeneral,
                                vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                                vk::AccessFlagBits2::eColorAttachmentWrite |
                                    vk::AccessFlagBits2::eColorAttachmentRead);
            attachment_feedback_loop = true;
        } else {
            needs_barrier |= runtime.Transit(image, vk::ImageLayout::eColorAttachmentOptimal,
                                             vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                                             vk::AccessFlagBits2::eColorAttachmentWrite |
                                                 vk::AccessFlagBits2::eColorAttachmentRead,
                                             desc.view_info.range);
        }

        state.width = std::min<u32>(state.width, std::max(image->info.size.width >> mip, 1u));
        state.height = std::min<u32>(state.height, std::max(image->info.size.height >> mip, 1u));
        state.num_layers = std::min<u32>(state.num_layers, image_view.info.range.extent.layers);

        const auto clear_value =
            is_clear && !pending_clear ? LiverpoolToVK::ColorBufferClearValue(col_buf) : vk::ClearValue{};
        auto& attachment = state.color_attachments[cb];
        attachment.image_view = *image_view.image_view;
        attachment.image_layout = image->backing->state.layout;
        attachment.clear_value = clear_value.color.uint32;
        attachment.is_clear = is_clear;

        if (reduced) {
            const auto target = scene_targets->Attachment(image_id, desc.view_info);
            attachment.image_view = target.view;
            attachment.image_layout = target.layout;
        }
        image->usage.render_target = 1u;
        if (cb == 0 && upscaler->Enabled()) {
            color_redirected = upscaler->RedirectColor(image_id, desc.view_info, redirect);
            if (color_redirected) {
                guest_extent = {image->info.size.width, image->info.size.height};
                original_color = {attachment.image_view, attachment.image_layout};
                attachment.image_view = redirect.view;
                attachment.image_layout = redirect.layout;
            }
        }
    }
    for (u32 cb = state.num_color_attachments; cb < state.color_attachments.size(); ++cb) {
        state.color_attachments[cb] = {};
    }

    if (auto image_id = db_desc.first; image_id) {
        auto& desc = db_desc.second;
        const auto htile_address = regs.depth_htile_data_base.GetAddress();
        const auto& image_view = texture_cache.FindDepthTarget(image_id, desc);
        auto& image = texture_cache.GetImage(image_id);

        const auto slice = image_view.info.range.base.layer;
        const bool is_depth_clear =
            (regs.depth_render_control.depth_clear_enable && regs.depth_control.depth_enable &&
             regs.depth_control.depth_write_enable) ||
            texture_cache.IsMetaCleared(htile_address, slice);
        // lbppc diagnostics: LBPPC_DEPTH_LOG=<address>: that depth target's clears (first 400).
        static const u64 depth_log_address = [] {
            const char* env = std::getenv("LBPPC_DEPTH_LOG");
            return env ? std::strtoull(env, nullptr, 16) : 0ull;
        }();
        if (depth_log_address && image.info.guest_address == depth_log_address && is_depth_clear) {
            static u32 logged = 0;
            if (logged++ < 400) {
                u64 ps = 0;
                for (const auto* stage : pipeline->GetStages()) {
                    if (stage && stage->sw_stage == Shader::SwStage::Fragment) ps = stage->pgm_hash;
                }
                std::printf("Depth log: cleared by ps %016llx htile %#llx (meta cleared %d) | clear enable %d "
                            "test %d write %d func %u value %g\n",
                            (unsigned long long)ps, (unsigned long long)htile_address,
                            int(texture_cache.IsMetaCleared(htile_address, slice)),
                            int(regs.depth_render_control.depth_clear_enable),
                            int(regs.depth_control.depth_enable), int(regs.depth_control.depth_write_enable),
                            u32(regs.depth_control.depth_func), regs.depth_clear);
            }
        }
        const bool is_stencil_clear = regs.depth_render_control.stencil_clear_enable;
        texture_cache.TouchMeta(htile_address, slice, false);
        ASSERT(desc.view_info.range.extent.levels == 1 && !image.binding.needs_rebind);

        const bool has_stencil = image.info.props.has_stencil;
        // Stencil writes can be enabled while depth writes are off.
        const bool stencil_write =
            has_stencil && regs.depth_control.stencil_enable && !desc.view_info.is_storage;
        const auto new_layout = desc.view_info.is_storage
                                    ? has_stencil ? vk::ImageLayout::eDepthStencilAttachmentOptimal
                                                  : vk::ImageLayout::eDepthAttachmentOptimal
                                : stencil_write
                                    ? vk::ImageLayout::eDepthReadOnlyStencilAttachmentOptimal
                                : has_stencil ? vk::ImageLayout::eDepthStencilReadOnlyOptimal
                                              : vk::ImageLayout::eDepthReadOnlyOptimal;
        // lbp3 F114 UIDEPTH: super resolution: a UI pass into the output-size display buffer with
        // the render-size scene depth gets an output-size copy of that depth (the render area was
        // the smaller depth: no UI right of / below the render size in output pixels).
        VulkanUpscalerTarget sr_ui_depth{};
        bool sr_ui = false;
        if (upscaler->Enabled() && upscaler->SuperResolution() && !reduced &&
            state.num_color_attachments == 1 && cb_descs[0].first && !color_redirected &&
            !is_depth_clear && !is_stencil_clear && !desc.view_info.is_storage) {
            const auto& color = texture_cache.GetImage(cb_descs[0].first);
            if (FrameCapture::IsDisplayBuffer(color.info.guest_address) &&
                (color.info.size.width > image.info.size.width ||
                 color.info.size.height > image.info.size.height)) {
                sr_ui = upscaler->SrDisplayDepth(image_id, color.info.size.width,
                                                 color.info.size.height, sr_ui_depth);
            }
        }
        if (!reduced && !sr_ui) needs_barrier |= runtime.Transit(&image, new_layout,
                                         vk::PipelineStageFlagBits2::eEarlyFragmentTests |
                                             vk::PipelineStageFlagBits2::eLateFragmentTests,
                                         vk::AccessFlagBits2::eDepthStencilAttachmentWrite |
                                             vk::AccessFlagBits2::eDepthStencilAttachmentRead,
                                         desc.view_info.range);

        state.width = std::min<u32>(state.width, sr_ui ? sr_ui_depth.width : image.info.size.width);
        state.height = std::min<u32>(state.height, sr_ui ? sr_ui_depth.height : image.info.size.height);
        state.num_layers = std::min<u32>(state.num_layers, image_view.info.range.extent.layers);

        auto& attachment = state.depth_stencil_attachment;
        attachment.image_view = *image_view.image_view;
        attachment.image_layout = image.backing->state.layout;
        attachment.clear_value = {};
        attachment.is_clear = 0;

        if (regs.depth_buffer.DepthValid()) {
            attachment.clear_value[0] = is_depth_clear ? std::bit_cast<u32>(regs.depth_clear) : 0u;
            attachment.has_depth = true;
            attachment.depth_clear = is_depth_clear;
            scene_drawn = true;
        }
        if (regs.depth_buffer.StencilValid()) {
            attachment.clear_value[1] = is_stencil_clear ? regs.stencil_clear : 0u;
            attachment.has_stencil = true;
            attachment.stencil_clear = is_stencil_clear;
        }

        if (reduced) {
            const auto target = scene_targets->Attachment(image_id, desc.view_info);
            attachment.image_view = target.view;
            attachment.image_layout = target.layout;
        }
        image.usage.depth_target = true;
        if (sr_ui) {
            attachment.image_view = sr_ui_depth.view;
            attachment.image_layout = sr_ui_depth.layout;
        } else if (upscaler->Enabled()) {
            VulkanUpscalerTarget depth_redirect;
            // LBPPC_SR_UI_AFTER: the scene depth goes to the output size only with the pass's colour (or without
            // one); another target drawn with the scene depth keeps both at the render size.
            bool any_color = false;
            for (u32 cb = 0; cb < state.num_color_attachments; ++cb) {
                any_color |= bool(state.color_attachments[cb].image_view);
            }
            depth_redirected =
                upscaler->RedirectDepth(image_id, depth_redirect, color_redirected || !any_color);
            if (depth_redirected) {
                guest_extent = {image.info.size.width, image.info.size.height};
                attachment.image_view = depth_redirect.view;
                attachment.image_layout = depth_redirect.layout;
                redirect = depth_redirect;
            } else if (vk::ImageView stable; upscaler->StableDepth(image_id, stable)) {
                // lbp3 F51: after the upscale, the scene depth without the jitter (same size).
                attachment.image_view = stable;
                attachment.image_layout = vk::ImageLayout::eGeneral;
            }
        }
    } else {
        state.depth_stencil_attachment = {};
    }

    // lbp3: a pass drawn into the upscaler's output-size images (UI, display pass): every
    // attachment must be redirected, viewports and scissors are scaled.
    target_scale = {1.0f, 1.0f};
    if (color_redirected || depth_redirected) {
        u32 color_targets = 0;
        for (u32 cb = 0; cb < state.num_color_attachments; ++cb) {
            color_targets += state.color_attachments[cb].image_view ? 1 : 0;
        }
        const bool has_depth = bool(db_desc.first);
        if ((color_targets > 0 && !color_redirected) || (has_depth && !depth_redirected) ||
            color_targets > 1) {
            static u32 warned = 0;
            if (warned < 8) {
                ++warned;
                const auto describe = [&](VideoCore::ImageId id) {
                    if (!id) {
                        return std::string{"-"};
                    }
                    const auto& info = texture_cache.GetImage(id).info;
                    return fmt::format("{:#x} {}x{} {}", info.guest_address, info.size.width,
                                       info.size.height, vk::to_string(info.pixel_format));
                };
                std::printf("Upscaler: pass not redirected (color %s: %s, depth %s: %s, %u "
                            "targets)\n",
                            color_redirected ? "yes" : "no", describe(cb_descs[0].first).c_str(),
                            depth_redirected ? "yes" : "no", describe(db_desc.first).c_str(),
                            state.num_color_attachments);
            }
            if (color_redirected) {
                state.color_attachments[0].image_view = original_color.first;
                state.color_attachments[0].image_layout = original_color.second;
            }
            if (depth_redirected) {
                auto& depth_image = texture_cache.GetImage(db_desc.first);
                state.depth_stencil_attachment.image_view =
                    *texture_cache.FindDepthTarget(db_desc.first, db_desc.second).image_view;
                state.depth_stencil_attachment.image_layout = depth_image.backing->state.layout;
            }
        } else {
            state.width = redirect.width;
            state.height = redirect.height;
            // The UI movie viewport is now 1920x1080 even when the scene is 960x540.
            // A native viewport (or native window-space UI vertices) must not be doubled
            // again. The final display copy still uses the guest render-size coordinates.
            const auto& viewport = regs.viewports[0];
            const bool native_coordinates = redirect.native_ui &&
                (UiComposition::NativeViewport(viewport.xscale * 2, viewport.yscale * 2) ||
                 (regs.IsClipDisabled() && !regs.viewport_control.xscale_enable &&
                  !regs.viewport_control.yscale_enable));
            target_scale = UiComposition::Scale(guest_extent.first, guest_extent.second,
                                                redirect.width, redirect.height,
                                                native_coordinates);
        }
    }

    if (state.num_layers == std::numeric_limits<u16>::max()) {
        state.num_layers = 1;
    }

    if (reduced) {
        // Half-resolution passes keep the scene's factor (proxy / native = scene / 1920).
        const auto size = scene_targets->Size();
        const auto proxy = pass_size.value_or(size);
        state.width = proxy.width;
        state.height = proxy.height;
        target_scale = {float(size.width) / 1920.0f, float(size.height) / 1080.0f};
    }
    // lbp3 F116 AUDIT (LBP3_F116_AUDIT=1, diagnostic): in super resolution, every distinct pass whose
    // attachments differ in size, or whose render area is smaller than an attachment or than its
    // (scaled) viewport / screen scissor, is printed once ("F116 AUDIT ...").
    static const bool f116_audit = [] { const char* v = std::getenv("LBP3_F116_AUDIT"); return v && v[0] == '1'; }();
    if (f116_audit && upscaler->Enabled() && upscaler->SuperResolution()) {
        F116Audit(pipeline, state, color_redirected, depth_redirected);
    }
    if (FrameCapture::Active()) {
        std::array<const VideoCore::ImageInfo*, AmdGpu::NUM_COLOR_BUFFERS> colors{};
        for (u32 cb = 0; cb < state.num_color_attachments; ++cb) {
            if (cb_descs[cb].first) {
                colors[cb] = &texture_cache.GetImage(cb_descs[cb].first).info;
            }
        }
        const auto* depth =
            db_desc.first ? &texture_cache.GetImage(db_desc.first).info : nullptr;
        FrameCapture::BeginPass(colors.data(), state.num_color_attachments, depth);
    }
    // lbp3: object motion vector attachment of G-buffer pipelines.
    if (key.motion_vectors) {
        // LittleBigPlanet 3: the main vertex shader also draws bakes and render-to-texture
        // passes; only the scene depth's draws write the frame's motion image.
        if (!SceneProfile::Lbp3ObjectMotion() || MotionSceneTarget()) {
            object_motion->Attach(state, state.width, state.height);
        } else {
            object_motion->AttachScratch(state, state.width, state.height);
        }
    }
    return state;
}

bool Rasterizer::MotionSceneTarget() const {
    const auto depth = camera_motion->Depth() ? camera_motion->Depth() : motion_last_depth;
    return db_desc.first && db_desc.first == depth;
}

bool Rasterizer::MotionKeyNoAddress() {
    static const bool on = [] {
        // LBP3 writes every vertex (world space) into a per-frame ring each frame: the same
        // batch sits at the same offset of another ring buffer, its index buffer stays put.
        // LBP3_OBJ_MV_KEY=address keeps the addresses in the key (matches nothing in LBP3).
        const char* env = std::getenv("LBP3_OBJ_MV_KEY");
        return !(env && std::strcmp(env, "address") == 0);
    }();
    return on;
}

// LBP3_OBJ_MV_LOG=<trigger file>: when the file appears, every scene draw of the next
// LBP3_OBJ_MV_LOG_FRAMES (default 3) frames is printed with its streams, indices, a hash of
// its referenced vertex data and whether it found last frame's positions.
bool Rasterizer::MotionLogActive() {
    static const char* trigger = std::getenv("LBP3_OBJ_MV_LOG");
    if (!trigger) return false;
    static u64 until = 0, polls = 0, start = 0;
    const u64 frame = object_motion->Frame();
    if (frame >= until) {
        if (++polls % 64 != 0 || std::remove(trigger) != 0) return false;
        const char* n = std::getenv("LBP3_OBJ_MV_LOG_FRAMES");
        start = frame + 1; // whole frames only
        until = start + (n ? std::max(1, std::atoi(n)) : 3);
    }
    return frame >= start;
}

void Rasterizer::LogMotionDraw(u64 vs_hash, VAddr index_address, u32 num_indices,
                               u32 base_vertex, const Motion::VertexRange& range) {
    if (!MotionLogActive()) return;
    const u64 frame = object_motion->Frame();
    u64 data_hash = 0;
    const u64 stride = motion_vb_stride ? motion_vb_stride : 16;
    const VAddr start = motion_vb0 + u64(range.first) * stride;
    const u64 bytes = std::min<u64>(u64(range.count) * stride, 1u << 20);
    if (motion_vb0 && bytes && memory->IsValidGpuMapping(start, 0) &&
        memory->ClampRangeSize(start, bytes) == bytes) {
        data_hash = XXH3_64bits(reinterpret_cast<const void*>(start), bytes);
    }
    std::printf("MVDRAW f%llu vs %016llx vb0 %llx vb1 %llx size %u stride %u idx %llx n %u base %u "
                "range %u+%u data %016llx flags %u\n",
                (unsigned long long)frame, (unsigned long long)vs_hash,
                (unsigned long long)motion_vb0, (unsigned long long)motion_vb1, motion_vb_size,
                motion_vb_stride, (unsigned long long)index_address, num_indices, base_vertex,
                range.first, range.count, (unsigned long long)data_hash,
                object_motion->LastFlags());
}

void Rasterizer::Resolve() {
    const auto& mrt0_hint = CbExtent(0);
    const auto& mrt1_hint = CbExtent(1);
    VideoCore::TextureCache::ImageDesc mrt0_desc{Regs().color_buffers[0], mrt0_hint};
    VideoCore::TextureCache::ImageDesc mrt1_desc{Regs().color_buffers[1], mrt1_hint};
    auto& mrt0_image = texture_cache.GetImage(texture_cache.FindImage(mrt0_desc, true));
    auto& mrt1_image = texture_cache.GetImage(texture_cache.FindImage(mrt1_desc, true));

    ScopeMarkerBegin(fmt::format("Resolve:MRT0={:#x}:MRT1={:#x}",
                                 Regs().color_buffers[0].Address(),
                                 Regs().color_buffers[1].Address()));
    runtime.ResolveImage(&mrt0_image, &mrt1_image, mrt0_desc.view_info.range,
                         mrt1_desc.view_info.range);
    ScopeMarkerEnd();
}

void Rasterizer::DepthStencilCopy(bool is_depth, bool is_stencil) {
    auto& regs = Regs();

    auto read_desc = VideoCore::TextureCache::ImageDesc(
        regs.depth_buffer, regs.depth_view, regs.depth_control,
        regs.depth_htile_data_base.GetAddress(), DbExtent(), false);
    auto write_desc = VideoCore::TextureCache::ImageDesc(
        regs.depth_buffer, regs.depth_view, regs.depth_control,
        regs.depth_htile_data_base.GetAddress(), DbExtent(), true);

    auto& read_image = texture_cache.GetImage(texture_cache.FindImage(read_desc));
    const auto write_id = texture_cache.FindImage(write_desc);
    auto& write_image = texture_cache.GetImage(write_id);
    // The copy destination is never bound as a target, so its stencil plane is linked here.
    texture_cache.AssociateStencil(write_id, write_desc.info);

    VideoCore::SubresourceRange sub_range;
    sub_range.base.layer = Regs().depth_view.slice_start;
    sub_range.extent.layers = Regs().depth_view.NumSlices() - sub_range.base.layer;

    ScopeMarkerBegin(fmt::format(
        "DepthStencilCopy:DR={:#x}:SR={:#x}:DW={:#x}:SW={:#x}", regs.depth_buffer.DepthAddress(),
        regs.depth_buffer.StencilAddress(), regs.depth_buffer.DepthWriteAddress(),
        regs.depth_buffer.StencilWriteAddress()));

    runtime.CopyDepthStencil(&read_image, &write_image, sub_range);

    ScopeMarkerEnd();
}

void Rasterizer::FillBuffer(VAddr address, u32 num_bytes, u32 value, bool is_gds) {
    DrainDrawPipe();
    ASSERT_MSG(address % 4 == 0 && num_bytes % 4 == 0,
               "FillBuffer address and size must be a multiple of 4 bytes");
    if (!is_gds) {
        texture_cache.ClearMeta(address);
        if (!buffer_cache.IsRegionGpuModified(address, num_bytes)) {
            u32* buffer = std::bit_cast<u32*>(address);
            std::fill(buffer, buffer + (num_bytes / sizeof(u32)), value);
            return;
        }
    }
    const auto [buffer, offset] = [&] -> std::pair<const VideoCore::Buffer*, u64> {
        if (is_gds) {
            return {buffer_cache.GetGdsBuffer(), address};
        }
        return buffer_cache.ObtainBuffer(address, num_bytes, true);
    }();
    runtime.FillBuffer(buffer, offset, num_bytes, value);
}

void Rasterizer::CopyBuffer(VAddr dst, VAddr src, u32 num_bytes, bool dst_gds, bool src_gds) {
    DrainDrawPipe();
    if (!dst_gds && !buffer_cache.IsRegionGpuModified(dst, num_bytes)) {
        if (!src_gds && !buffer_cache.IsRegionGpuModified(src, num_bytes) &&
            !texture_cache.FindImageFromRange(src, num_bytes)) {
            // Both buffers were not transferred to GPU yet. Can safely copy in host memory.
            std::memcpy(std::bit_cast<void*>(dst), std::bit_cast<void*>(src), num_bytes);
            return;
        }
    }
    texture_cache.InvalidateMemoryFromGPU(dst, num_bytes, 0xC0B7ull);
    const auto* gds_buffer = buffer_cache.GetGdsBuffer();
    const auto [src_buffer, src_offset] = [&] -> std::pair<const VideoCore::Buffer*, u64> {
        if (src_gds) {
            return {gds_buffer, src};
        }
        return buffer_cache.ObtainBuffer(src, num_bytes, false, true);
    }();
    const auto [dst_buffer, dst_offset] = [&] -> std::pair<const VideoCore::Buffer*, u64> {
        if (dst_gds) {
            return {gds_buffer, dst};
        }
        return buffer_cache.ObtainBuffer(dst, num_bytes, true, true);
    }();
    const vk::BufferCopy copy = {
        .srcOffset = src_offset,
        .dstOffset = dst_offset,
        .size = num_bytes,
    };
    runtime.CopyBuffer(src_buffer, dst_buffer, std::span{&copy, 1});
}

u32 Rasterizer::ReadDataFromGds(u32 gds_offset) {
    DrainDrawPipe();
    auto* gds_buf = buffer_cache.GetGdsBuffer();
    u32 value;
    std::memcpy(&value, gds_buf->mapped_data.data() + gds_offset, sizeof(u32));
    return value;
}

bool Rasterizer::InvalidateMemory(VAddr addr, u64 size, bool assume_locks) {
    DrainDrawPipe();
    if (!IsMapped(addr, size)) {
        // Not GPU mapped memory, can skip invalidation logic entirely.
        return false;
    }
    texture_cache.ResolveReadbacks(addr, size, assume_locks, VideoCore::ReadbackSource::CpuWrite);
    buffer_cache.InvalidateMemory(addr, size, assume_locks);
    texture_cache.InvalidateMemory(addr, size);
    return true;
}

bool Rasterizer::OnWriteFault(VAddr addr, bool assume_locks) {
    // lbppc (diagnostics, LBPPC_FAULT_TRACE=1): write faults by 1 MiB region every 5 s, largest first.
    static const bool fault_trace = [] {
        const char* env = std::getenv("LBPPC_FAULT_TRACE");
        return env && env[0] == '1';
    }();
    if (fault_trace) {
        static std::mutex trace_mutex;
        static std::map<u64, u64> regions;
        static auto window = std::chrono::steady_clock::now();
        std::scoped_lock lk{trace_mutex};
        ++regions[addr >> 20];
        if (std::chrono::steady_clock::now() - window >= std::chrono::seconds(5)) {
            window = std::chrono::steady_clock::now();
            std::vector<std::pair<u64, u64>> sorted(regions.begin(), regions.end());
            std::sort(sorted.begin(), sorted.end(),
                      [](const auto& a, const auto& b) { return a.second > b.second; });
            u64 total = 0;
            for (const auto& [k, n] : sorted) {
                total += n;
            }
            std::string line = fmt::format("Fault trace: {} write faults in 5 s:", total);
            for (size_t i = 0; i < sorted.size() && i < 10; ++i) {
                line += fmt::format(" {:#x}: {}", sorted[i].first << 20, sorted[i].second);
            }
            std::puts(line.c_str());
            regions.clear();
        }
    }
    DrainDrawPipe();
    if (!InvalidateMemory(addr, 8, assume_locks)) {
        return false;
    }
    buffer_cache.ExtendWriteFault(addr);
    return true;
}

bool Rasterizer::ReadMemory(VAddr addr, u64 size, bool assume_locks) {
    DrainDrawPipe();
    if (!IsMapped(addr, size)) {
        // Not GPU mapped memory, can skip invalidation logic entirely.
        return false;
    }
    const bool image_readback =
        texture_cache.ResolveReadbacks(addr, size, assume_locks, VideoCore::ReadbackSource::CpuRead);
    if (!image_readback || buffer_cache.IsRegionGpuModified(addr, size)) {
        buffer_cache.ReadMemory(addr, size, false, assume_locks);
    }
    return true;
}

void Rasterizer::ProcessDownloadImages() {
    DrainDrawPipe();
    texture_cache.ProcessDownloadImages();
}

bool Rasterizer::IsMapped(VAddr addr, u64 size) {
    if (size == 0) {
        // There is no memory, so not mapped.
        return false;
    }
    if (static_cast<u64>(addr) > std::numeric_limits<u64>::max() - size) {
        // Memory range wrapped the address space, cannot be mapped.
        return false;
    }
    const auto range = decltype(mapped_ranges)::interval_type::right_open(addr, addr + size);

    Common::RecursiveSharedLock lock{mapped_ranges_mutex};
    return boost::icl::contains(mapped_ranges, range);
}

void Rasterizer::MapMemory(VAddr addr, u64 size) {
    {
        std::scoped_lock lock{mapped_ranges_mutex};
        mapped_ranges += decltype(mapped_ranges)::interval_type::right_open(addr, addr + size);
    }
}

void Rasterizer::RegisterMemory(VAddr addr, u64 size) {
    page_manager.OnGpuMap(addr, size);
}

void Rasterizer::UnmapMemory(VAddr addr, u64 size) {
    DrainDrawPipe();
    buffer_cache.InvalidateMemory(addr, size);
    texture_cache.UnmapMemory(addr, size);
    {
        std::scoped_lock lock{mapped_ranges_mutex};
        mapped_ranges -= decltype(mapped_ranges)::interval_type::right_open(addr, addr + size);
    }
}

// lbppc: the bars beside a movie frame drawn in its 16:9 area (UpdateViewportScissorState) are cleared black: the
// game draws the movie over the whole screen and clears nothing else there.
void Rasterizer::ClearMovieBars(const RenderState& state) {
    if (!movie_bars_set) {
        return;
    }
    movie_bars_set = false;
    if (state.num_color_attachments == 0) {
        return;
    }
    std::array<vk::ClearRect, 2> rects{};
    u32 count = 0;
    for (const auto& bar : movie_bars) {
        vk::Rect2D r = bar;
        if (u32(r.offset.x) >= state.width || u32(r.offset.y) >= state.height) {
            continue;
        }
        r.extent.width = std::min<u32>(r.extent.width, state.width - u32(r.offset.x));
        r.extent.height = std::min<u32>(r.extent.height, state.height - u32(r.offset.y));
        if (r.extent.width && r.extent.height) {
            rects[count++] = vk::ClearRect{r, 0, 1};
        }
    }
    if (!count) {
        return;
    }
    scheduler.Record([rects, count](vk::CommandBuffer cmdbuf) {
        const vk::ClearAttachment black{vk::ImageAspectFlagBits::eColor, 0,
                                        vk::ClearValue{vk::ClearColorValue{std::array<float, 4>{0.0f, 0.0f, 0.0f, 1.0f}}}};
        cmdbuf.clearAttachments(black, vk::ArrayProxy<const vk::ClearRect>(count, rects.data()));
    });
}

void Rasterizer::UpdateDynamicState(const GraphicsPipeline* pipeline, const bool is_indexed) const {
    // lbppc: movies (Bink: the logos, the intro) are drawn over the whole screen, so on a screen wider than 16:9
    // they came out stretched. A movie frame drawn with no 3D scene in the frame goes into a centred 16:9 area
    // instead (UpdateViewportScissorState); the subtitles over it keep the full width. Cutscenes drawn in 3D and
    // videos shown inside a level have the scene in their frame and are left alone. LBPPC_MOVIE_PILLARBOX=0 turns it off.
    {
        static const bool on = [] {
            const char* env = std::getenv("LBPPC_MOVIE_PILLARBOX");
            return !(env && env[0] == '0');
        }();
        static const std::vector<u64> extra = F83HexList(std::getenv("LBPPC_MOVIE_PS"));
        static const bool log = std::getenv("LBPPC_MOVIE_PS_LOG") != nullptr;
        const auto* ps = pipeline ? pipeline->GetStages()[u32(Shader::SwStage::Fragment)] : nullptr;
        movie_pillarbox_draw = false;
        if (ps && !scene_drawn) {
            const u64 hash = ps->pgm_hash;
            // The game's movie pixel shader (Bink frames, CUSA00473 1.28); LBPPC_MOVIE_PS=<hex,...> adds others.
            constexpr u64 bink_ps = 0x7af25469640e1c33ull;
            const bool movie = hash == bink_ps || std::find(extra.begin(), extra.end(), hash) != extra.end();
            movie_pillarbox_draw = on && movie;
            if (log) {
                static std::vector<u64> seen;
                if (seen.size() < 256 && std::find(seen.begin(), seen.end(), hash) == seen.end()) {
                    seen.push_back(hash);
                    const auto& vp = Regs().viewports[0];
                    std::printf("Movie PS log: ps %016llx viewport %.0fx%.0f at %.0f,%.0f clip %s\n",
                                (unsigned long long)hash, vp.xscale * 2, vp.yscale * 2, vp.xoffset,
                                vp.yoffset, Regs().IsClipDisabled() ? "off" : "on");
                }
            }
        }
    }
    UpdateViewportScissorState();
    UpdateDepthStencilState();
    UpdatePrimitiveState(is_indexed);
    UpdateRasterizationState();
    UpdateColorBlendingState(pipeline);

    auto& dynamic_state = scheduler.GetDynamicState();
    // lbp3 F114 diagnostic: LBP3_F114_NOZ_PS=<hex ps hashes> draws them without the depth test
    // (LBP3_F114_NOZ_OFF=1: keep it); LBP3_F114_ZLOG=1 logs their depth state (every 200th).
    {
        static const std::vector<u64> noz = F83HexList(std::getenv("LBP3_F114_NOZ_PS"));
        static const bool zlog = std::getenv("LBP3_F114_ZLOG") != nullptr;
        static const bool keep = std::getenv("LBP3_F114_NOZ_OFF") != nullptr;
        const auto* ps = pipeline ? pipeline->GetStages()[u32(Shader::SwStage::Fragment)] : nullptr;
        if (ps && !noz.empty() && std::find(noz.begin(), noz.end(), ps->pgm_hash) != noz.end()) {
            const auto& r = Regs();
            if (zlog) {
                static u32 n = 0;
                if (n++ % 200 == 0) {
                    const auto* db = db_desc.first ? &const_cast<VideoCore::TextureCache&>(texture_cache).GetImage(db_desc.first).info : nullptr;
                    std::printf("F114 ZLOG: ps %016llx z %u%u func %u vp z %.6f %.6f clip %08x db %#llx %ux%u\n",
                                (unsigned long long)ps->pgm_hash, u32(r.depth_control.depth_enable),
                                u32(r.depth_control.depth_write_enable),
                                u32(r.depth_control.depth_func), r.viewports[0].zoffset,
                                r.viewports[0].zscale, r.reg_array[0xA204],
                                db ? (unsigned long long)db->guest_address : 0ull,
                                db ? db->size.width : 0u, db ? db->size.height : 0u);
                }
            }
            if (!keep) {
                dynamic_state.SetDepthTestEnabled(false);
            }
        }
    }
    dynamic_state.CommitWith(instance.IsDepthBoundsSupported(),
                             instance.IsDynamicColorWriteMaskSupported(),
                             instance.IsAttachmentFeedbackLoopLayoutSupported(),
                             [&](auto&& command) { scheduler.Record(std::move(command)); });
}

void Rasterizer::UpdateViewportScissorState() const {
    const auto& regs = Regs();

    const auto combined_scissor_value_tl = [](s16 scr, s16 win, s16 gen, s16 win_offset) {
        return std::max({scr, s16(win + win_offset), s16(gen + win_offset)});
    };
    const auto combined_scissor_value_br = [](s16 scr, s16 win, s16 gen, s16 win_offset) {
        return std::min({scr, s16(win + win_offset), s16(gen + win_offset)});
    };
    const bool enable_offset = !regs.window_scissor.window_offset_disable;

    AmdGpu::Scissor scsr{};
    scsr.top_left_x = combined_scissor_value_tl(
        regs.screen_scissor.top_left_x, s16(regs.window_scissor.top_left_x),
        s16(regs.generic_scissor.top_left_x),
        enable_offset ? regs.window_offset.window_x_offset : 0);
    scsr.top_left_y = combined_scissor_value_tl(
        regs.screen_scissor.top_left_y, s16(regs.window_scissor.top_left_y),
        s16(regs.generic_scissor.top_left_y),
        enable_offset ? regs.window_offset.window_y_offset : 0);
    scsr.bottom_right_x = combined_scissor_value_br(
        regs.screen_scissor.bottom_right_x, regs.window_scissor.bottom_right_x,
        regs.generic_scissor.bottom_right_x,
        enable_offset ? regs.window_offset.window_x_offset : 0);
    scsr.bottom_right_y = combined_scissor_value_br(
        regs.screen_scissor.bottom_right_y, regs.window_scissor.bottom_right_y,
        regs.generic_scissor.bottom_right_y,
        enable_offset ? regs.window_offset.window_y_offset : 0);

    boost::container::static_vector<vk::Viewport, AmdGpu::NUM_VIEWPORTS> viewports;
    boost::container::static_vector<vk::Rect2D, AmdGpu::NUM_VIEWPORTS> scissors;

    if (regs.polygon_control.enable_window_offset &&
        (regs.window_offset.window_x_offset != 0 || regs.window_offset.window_y_offset != 0)) {
        LOG_ERROR(Render_Vulkan,
                  "PA_SU_SC_MODE_CNTL.VTX_WINDOW_OFFSET_ENABLE support is not yet implemented.");
    }

    const auto& vp_ctl = regs.viewport_control;
    for (u32 i = 0; i < AmdGpu::NUM_VIEWPORTS; i++) {
        const auto& vp = regs.viewports[i];
        const auto& vp_d = regs.viewport_depths[i];
        if (vp.xscale == 0) {
            continue;
        }

        const auto zoffset = vp_ctl.zoffset_enable ? vp.zoffset : 0.f;
        const auto zscale = vp_ctl.zscale_enable ? vp.zscale : 1.f;

        vk::Viewport viewport{};

        // https://gitlab.freedesktop.org/mesa/mesa/-/blob/209a0ed/src/amd/vulkan/radv_pipeline_graphics.c#L688-689
        // https://gitlab.freedesktop.org/mesa/mesa/-/blob/209a0ed/src/amd/vulkan/radv_cmd_buffer.c#L3103-3109
        // When the clip space is ranged [-1...1], the zoffset is centered.
        // By reversing the above viewport calculations, we get the following:
        if (regs.clipper_control.clip_space == AmdGpu::ClipSpace::MinusWToW) {
            viewport.minDepth = zoffset - zscale;
            viewport.maxDepth = zoffset + zscale;
        } else {
            viewport.minDepth = zoffset;
            viewport.maxDepth = zoffset + zscale;
        }

        if (!instance.IsDepthRangeUnrestrictedSupported()) {
            // Unrestricted depth range not supported by device. Restrict to valid range.
            viewport.minDepth = std::max(viewport.minDepth, 0.f);
            viewport.maxDepth = std::min(viewport.maxDepth, 1.f);
        }

        if (regs.IsClipDisabled()) {
            // In case if clipping is disabled we patch the shader to convert vertex position
            // from screen space coordinates to NDC by defining a render space as full hardware
            // window range [0..16383, 0..16383] and setting the viewport to its size.
            viewport.x = 0.f;
            viewport.y = 0.f;
            viewport.width = float(std::min<u32>(instance.GetMaxViewportWidth(), 16_KB));
            viewport.height = float(std::min<u32>(instance.GetMaxViewportHeight(), 16_KB));
        } else {
            const auto xoffset = vp_ctl.xoffset_enable ? vp.xoffset : 0.f;
            const auto xscale = vp_ctl.xscale_enable ? vp.xscale : 1.f;
            const auto yoffset = vp_ctl.yoffset_enable ? vp.yoffset : 0.f;
            const auto yscale = vp_ctl.yscale_enable ? vp.yscale : 1.f;

            // lbp3: sub-pixel jitter of scene geometry for the temporal upscaler; the same
            // shift as jittering the projection.
            viewport.x = (xoffset - xscale) * target_scale[0] + draw_jitter[0];
            viewport.y = (yoffset - yscale) * target_scale[1] + draw_jitter[1];
            viewport.width = xscale * 2.0f * target_scale[0];
            viewport.height = yscale * 2.0f * target_scale[1];
            // lbppc: a movie frame on a wide screen: the centred 16:9 part of the viewport.
            if (movie_pillarbox_draw && i == 0 &&
                viewport.width * 9.0f > std::abs(viewport.height) * 16.0f + 9.0f) {
                const float width = std::abs(viewport.height) * 16.0f / 9.0f;
                const float left = viewport.x, right = viewport.x + viewport.width;
                viewport.x += (viewport.width - width) * 0.5f;
                viewport.width = width;
                const s32 top = s32(std::lround(std::min(viewport.y, viewport.y + viewport.height)));
                const u32 height = u32(std::lround(std::abs(viewport.height)));
                const s32 x0 = s32(std::lround(left)), x1 = s32(std::lround(viewport.x));
                const s32 x2 = s32(std::lround(viewport.x + width)), x3 = s32(std::lround(right));
                movie_bars[0] = vk::Rect2D{{std::max(x0, 0), std::max(top, 0)}, {u32(std::max(x1 - std::max(x0, 0), 0)), height}};
                movie_bars[1] = vk::Rect2D{{std::max(x2, 0), std::max(top, 0)}, {u32(std::max(x3 - std::max(x2, 0), 0)), height}};
                movie_bars_set = true;
            }
        }

        viewports.push_back(viewport);

        auto vp_scsr = scsr;
        if (regs.mode_control.vport_scissor_enable) {
            vp_scsr.top_left_x =
                std::max(vp_scsr.top_left_x, s16(regs.viewport_scissors[i].top_left_x));
            vp_scsr.top_left_y =
                std::max(vp_scsr.top_left_y, s16(regs.viewport_scissors[i].top_left_y));
            vp_scsr.bottom_right_x = std::min(AmdGpu::Scissor::Clamp(vp_scsr.bottom_right_x),
                                              regs.viewport_scissors[i].bottom_right_x);
            vp_scsr.bottom_right_y = std::min(AmdGpu::Scissor::Clamp(vp_scsr.bottom_right_y),
                                              regs.viewport_scissors[i].bottom_right_y);
        }
        if (target_scale[0] != 1.0f || target_scale[1] != 1.0f) {
            const auto scale = [](s32 v, float f) { return s32(std::lround(float(v) * f)); };
            const s32 x0 = scale(vp_scsr.top_left_x, target_scale[0]);
            const s32 y0 = scale(vp_scsr.top_left_y, target_scale[1]);
            const s32 x1 = scale(vp_scsr.top_left_x + s32(vp_scsr.GetWidth()), target_scale[0]);
            const s32 y1 = scale(vp_scsr.top_left_y + s32(vp_scsr.GetHeight()), target_scale[1]);
            scissors.push_back({
                .offset = {x0, y0},
                .extent = {u32(std::max(x1 - x0, 0)), u32(std::max(y1 - y0, 0))},
            });
        } else {
            scissors.push_back({
                .offset = {vp_scsr.top_left_x, vp_scsr.top_left_y},
                .extent = {vp_scsr.GetWidth(), vp_scsr.GetHeight()},
            });
        }
    }

    if (viewports.empty()) {
        // Vulkan requires providing at least one viewport.
        constexpr vk::Viewport empty_viewport = {
            .x = -1.0f,
            .y = -1.0f,
            .width = 1.0f,
            .height = 1.0f,
            .minDepth = 0.0f,
            .maxDepth = 1.0f,
        };
        constexpr vk::Rect2D empty_scissor = {
            .offset = {0, 0},
            .extent = {1, 1},
        };
        viewports.push_back(empty_viewport);
        scissors.push_back(empty_scissor);
    }

    auto& dynamic_state = scheduler.GetDynamicState();
    dynamic_state.SetViewports(viewports);
    dynamic_state.SetScissors(scissors);
}

vk::Pipeline Rasterizer::SquarePass(const GraphicsPipeline& pipeline) const {
    const vk::Pipeline square = pipeline.SquarePassHandle();
    static const bool enabled = [] {
        const char* env = std::getenv("LBP3_SQUARE_PASS");
        return !env || env[0] != '0';
    }();
    if (!square || !enabled) [[likely]] {
        return {};
    }
    // MIN(s * s, d * d) = MIN(s, d)^2: the second draw needs the first one's coverage, which a
    // depth or stencil write would change.
    const auto& regs = Regs();
    const bool depth_write = regs.depth_control.depth_enable &&
                             regs.depth_control.depth_write_enable && regs.depth_buffer.DepthValid();
    if (depth_write || regs.depth_control.stencil_enable) {
        static bool warned = false;
        if (!std::exchange(warned, true)) {
            LOG_WARNING(Render_Vulkan, "Scaled MIN/MAX blend not squared: the draw writes depth "
                                       "or stencil");
        }
        return {};
    }
    return square;
}

void Rasterizer::UpdateDepthStencilState() const {
    const auto& regs = Regs();
    auto& dynamic_state = scheduler.GetDynamicState();

    const auto depth_stencil = GetEffectiveDepthStencilState(regs);
    bool depth_test_enabled = depth_stencil.depth_test_enable;
    // F51 diagnostic (toggle bit 62): post-upscaler draws ignore the (jittered) scene depth.
    if (depth_test_enabled && Lbp3Toggle::Disabled(1ull << 62) && upscaler->Enabled() &&
        upscaler->Resolved() && camera_motion->SceneDepth(db_desc.first)) {
        depth_test_enabled = false;
    }
    dynamic_state.SetDepthTestEnabled(depth_test_enabled);
    dynamic_state.SetDepthWriteEnabled(depth_stencil.depth_write_enable &&
                                       !regs.depth_render_control.depth_clear_enable);
    if (depth_test_enabled) {
        dynamic_state.SetDepthCompareOp(LiverpoolToVK::CompareOp(regs.depth_control.depth_func));
    }

    const bool depth_bounds_test_enabled = depth_stencil.depth_bounds_enable;
    dynamic_state.SetDepthBoundsTestEnabled(depth_bounds_test_enabled);
    if (depth_bounds_test_enabled) {
        dynamic_state.SetDepthBounds(regs.depth_bounds_min, regs.depth_bounds_max);
    }

    const auto depth_bias_enabled = regs.polygon_control.NeedsBias();
    dynamic_state.SetDepthBiasEnabled(depth_bias_enabled);
    if (depth_bias_enabled) {
        const bool front = regs.polygon_control.enable_polygon_offset_front;
        dynamic_state.SetDepthBias(
            front ? regs.poly_offset.front_offset : regs.poly_offset.back_offset,
            regs.poly_offset.depth_bias,
            (front ? regs.poly_offset.front_scale : regs.poly_offset.back_scale) / 16.f);
    }

    const bool stencil_test_enabled = depth_stencil.stencil_test_enable;
    dynamic_state.SetStencilTestEnabled(stencil_test_enabled);
    if (stencil_test_enabled) {
        const StencilOps front_ops{
            .fail_op = LiverpoolToVK::StencilOp(regs.stencil_control.stencil_fail_front),
            .pass_op = LiverpoolToVK::StencilOp(regs.stencil_control.stencil_zpass_front),
            .depth_fail_op = LiverpoolToVK::StencilOp(regs.stencil_control.stencil_zfail_front),
            .compare_op = LiverpoolToVK::CompareOp(regs.depth_control.stencil_ref_func),
        };
        const StencilOps back_ops = regs.depth_control.backface_enable ? StencilOps{
            .fail_op = LiverpoolToVK::StencilOp(regs.stencil_control.stencil_fail_back),
            .pass_op = LiverpoolToVK::StencilOp(regs.stencil_control.stencil_zpass_back),
            .depth_fail_op = LiverpoolToVK::StencilOp(regs.stencil_control.stencil_zfail_back),
            .compare_op = LiverpoolToVK::CompareOp(regs.depth_control.stencil_bf_func),
        } : front_ops;
        dynamic_state.SetStencilOps(front_ops, back_ops);

        const bool stencil_clear = regs.depth_render_control.stencil_clear_enable;
        const auto front = regs.stencil_ref_front;
        const auto back =
            regs.depth_control.backface_enable ? regs.stencil_ref_back : regs.stencil_ref_front;
        // GCN REPLACE_OP writes DB_STENCILREFMASK.STENCILOPVAL, so a face whose stencil ops
        // include ReplaceOp takes its Vulkan reference from op_val.
        const auto& sc = regs.stencil_control;
        const auto uses_op_val = [](AmdGpu::StencilFunc fail, AmdGpu::StencilFunc zpass,
                                    AmdGpu::StencilFunc zfail) {
            return fail == AmdGpu::StencilFunc::ReplaceOp ||
                   zpass == AmdGpu::StencilFunc::ReplaceOp ||
                   zfail == AmdGpu::StencilFunc::ReplaceOp;
        };
        const bool front_op =
            uses_op_val(sc.stencil_fail_front, sc.stencil_zpass_front, sc.stencil_zfail_front);
        const bool back_op =
            regs.depth_control.backface_enable
                ? uses_op_val(sc.stencil_fail_back, sc.stencil_zpass_back, sc.stencil_zfail_back)
                : front_op;
        const auto ref_conflict = [](AmdGpu::CompareFunc func, const AmdGpu::StencilRefMask& ref) {
            return func != AmdGpu::CompareFunc::Always && func != AmdGpu::CompareFunc::Never &&
                   ref.stencil_test_val != ref.stencil_op_val;
        };
        if ((front_op && ref_conflict(regs.depth_control.stencil_ref_func, front)) ||
            (back_op && regs.depth_control.backface_enable &&
             ref_conflict(regs.depth_control.stencil_bf_func, back))) {
            LOG_WARNING(Render_Vulkan, "Stencil test requires test_val while ReplaceOp requires "
                                       "op_val; the stencil test will use op_val");
        }
        dynamic_state.SetStencilReferences(front_op ? front.stencil_op_val : front.stencil_test_val,
                                           back_op ? back.stencil_op_val : back.stencil_test_val);
        dynamic_state.SetStencilWriteMasks(!stencil_clear ? front.stencil_write_mask : 0U,
                                           !stencil_clear ? back.stencil_write_mask : 0U);
        dynamic_state.SetStencilCompareMasks(front.stencil_mask, back.stencil_mask);
    }
}

void Rasterizer::UpdatePrimitiveState(const bool is_indexed) const {
    const auto& regs = Regs();
    auto& dynamic_state = scheduler.GetDynamicState();

    const auto is_list_topology = [](const AmdGpu::PrimitiveType type) {
        const auto topology = LiverpoolToVK::PrimitiveType(type);
        return topology == vk::PrimitiveTopology::ePointList ||
               topology == vk::PrimitiveTopology::eLineList ||
               topology == vk::PrimitiveTopology::eTriangleList ||
               topology == vk::PrimitiveTopology::eLineListWithAdjacency ||
               topology == vk::PrimitiveTopology::eTriangleListWithAdjacency;
    };
    const auto is_patch_list_topology = [](const AmdGpu::PrimitiveType type) {
        // Quad and rect lists are emulated using tessellation.
        return type == AmdGpu::PrimitiveType::PatchPrimitive ||
               type == AmdGpu::PrimitiveType::QuadList || type == AmdGpu::PrimitiveType::RectList;
    };

    const auto prim_restart =
        (regs.enable_primitive_restart & 1) != 0 &&
        (instance.IsListRestartSupported() || !is_list_topology(regs.primitive_type)) &&
        (instance.IsPatchListRestartSupported() || !is_patch_list_topology(regs.primitive_type));
    ASSERT_MSG(!is_indexed || !prim_restart || regs.primitive_restart_index == 0xFFFF ||
                   regs.primitive_restart_index == 0xFFFFFFFF,
               "Primitive restart index other than -1 is not supported yet");

    const auto cull_mode = LiverpoolToVK::IsPrimitiveCulled(regs.primitive_type)
                               ? LiverpoolToVK::CullMode(regs.polygon_control.CullingMode())
                               : vk::CullModeFlagBits::eNone;
    const auto front_face = LiverpoolToVK::FrontFace(regs.polygon_control.front_face);

    dynamic_state.SetPrimitiveRestartEnabled(prim_restart);
    dynamic_state.SetRasterizerDiscardEnabled(regs.clipper_control.dx_rasterization_kill);
    dynamic_state.SetCullMode(cull_mode);
    dynamic_state.SetFrontFace(front_face);
}

void Rasterizer::UpdateRasterizationState() const {
    const auto& regs = Regs();
    auto& dynamic_state = scheduler.GetDynamicState();
    dynamic_state.SetLineWidth(regs.line_control.Width());
}

void Rasterizer::UpdateColorBlendingState(const GraphicsPipeline* pipeline) const {
    const auto& regs = Regs();
    auto& dynamic_state = scheduler.GetDynamicState();
    dynamic_state.SetBlendConstants(regs.blend_constants);
    // lbp3 F83 diagnostic (LBP3_F83=1, LBP3_F83_EXP=bloomalpha1): the pixel shaders in
    // LBP3_F83_BA1_PS (default Newton's face: discs ef919a02, filaments 57e4917f) do not write
    // alpha, so the scene keeps the alpha below them (opaque, about 1) and LBP3's bloom source
    // (0.7 * (1 - alpha) * scene) takes no glow from the face. Colour is unchanged and the final
    // composite reads alpha 0 after the masked fill either way. Needs a dynamic write mask.
    static const std::vector<u64> ba1 = [this] {
        const char* exp = std::getenv("LBP3_F83_EXP");
        if (!FrameCapture::F83() || !exp || std::strcmp(exp, "bloomalpha1") != 0) {
            return std::vector<u64>{};
        }
        const char* env = std::getenv("LBP3_F83_BA1_PS");
        auto list = env && *env ? F83HexList(env)
                                : std::vector<u64>{0xef919a02941a908dull, 0x57e4917fbf436552ull};
        std::printf("F83 bloomalpha1: %zu pixel shaders without alpha writes (dynamic mask %s)\n",
                    list.size(),
                    instance.IsDynamicColorWriteMaskSupported() ? "yes" : "NO: no effect");
        return list;
    }();
    auto masks = pipeline->GetGraphicsKey().write_masks;
    if (!ba1.empty()) {
        const auto* ps = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
        if (ps && std::find(ba1.begin(), ba1.end(), ps->pgm_hash) != ba1.end()) {
            masks[0] &= ~vk::ColorComponentFlags(vk::ColorComponentFlagBits::eA);
        }
    }
    dynamic_state.SetColorWriteMasks(masks);
    dynamic_state.SetAttachmentFeedbackLoopEnabled(attachment_feedback_loop);
}

void Rasterizer::LbpEndScene() {
    LbpCamera::Result camera;
    if (lbp_camera.EndFrame(camera)) {
        const auto& depth = texture_cache.GetImage(camera.depth);
        camera_motion->SetCamera(camera.view, camera.inv_view, camera.proj,
                                 {depth.info.size.width, depth.info.size.height}, camera.continuous);
        camera_motion->OnGBufferPass(camera.depth);
        upscaler->CaptureFrameGenNow();
        upscaler->OnCameraTaken(); // LBPPC_SR_UI_AFTER: the upscale may run before the frame's tail
    }
}

void Rasterizer::LbpSceneEnd() {
    // LBPPC_FG_DEPTH_AT=display: the camera and depth taken at the first display draw, as before 0.1.6.
    static const bool at_display = [] {
        const char* env = std::getenv("LBPPC_FG_DEPTH_AT");
        return env && std::strcmp(env, "display") == 0;
    }();
    if (at_display || !LbpCamera::Enabled()) {
        return;
    }
    DrainDrawPipe();
    if (!lbp_camera.HasScene()) {
        return;
    }
    static bool reported = false;
    if (!reported) {
        reported = true;
        std::printf("Frame generation: the scene's depth is taken before the game clears it (marker)\n");
    }
    LbpEndScene();
    lbp_scene_ended = true;
}

void Rasterizer::TraceUiDraw(const GraphicsPipeline* pipeline, int kind) {
    const auto& r = Regs();
    const auto* ps = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
    const auto color = cb_descs[0].first;
    u32 cw = 0, ch = 0, dw = 0;
    if (color) {
        const auto& image = texture_cache.GetImage(color);
        cw = image.info.size.width;
        ch = image.info.size.height;
    }
    if (db_desc.first) {
        dw = texture_cache.GetImage(db_desc.first).info.size.width;
    }
    const auto& vp = r.viewports[0];
    const auto& ss = r.screen_scissor;
    const auto scene = upscaler->SrSceneColor();
    const bool samples_scene = scene && texture_cache.GetImage(scene).binding.is_bound;
    const std::string& scope = lbppc_marker_names.empty() ? std::string{} : lbppc_marker_names.back();
    const std::string& outer = lbppc_marker_names.size() < 2 ? std::string{}
                                                              : lbppc_marker_names[lbppc_marker_names.size() - 2];
    std::printf("UITR %c vs %016llx ps %016llx col %u %ux%u disp %d scol %d dep %u w%u scenedep %d n %u inst %u "
                "blend %u mrt %x vp %.0f,%.0f %.0fx%.0f sc %u,%u-%u,%u jit %.3f %.3f res %d ztest %u stencil %u "
                "sampscene %d tail %d scope %s < %s\n",
                kind ? 'I' : 'D', (unsigned long long)pipeline->GetStage(Shader::SwStage::Vertex).pgm_hash,
                (unsigned long long)(ps ? ps->pgm_hash : 0), color.index, cw, ch,
                int(r.color_buffers[0] && FrameCapture::IsDisplayBuffer(r.color_buffers[0].Address())),
                int(color && color == upscaler->SrSceneColor()), db_desc.first.index, dw,
                int(camera_motion->SceneDepth(db_desc.first)), r.num_indices, r.num_instances.NumInstances(),
                u32(r.blend_control[0].enable), pipeline->GetGraphicsKey().mrt_mask, vp.xoffset - std::fabs(vp.xscale),
                vp.yoffset - std::fabs(vp.yscale), 2 * std::fabs(vp.xscale), 2 * std::fabs(vp.yscale),
                u32(ss.top_left_x), u32(ss.top_left_y), u32(ss.bottom_right_x), u32(ss.bottom_right_y),
                draw_jitter[0], draw_jitter[1], int(upscaler->Resolved()), u32(r.depth_control.depth_enable),
                u32(r.depth_control.stencil_enable), int(samples_scene), int(upscaler->SrTail()), scope.c_str(),
                outer.c_str());
}

void Rasterizer::DumpUiHudless() {
    // lbppc diagnostics (UI and the upscaler): LBPPC_UI_HUDLESS_DUMP=1 with the presenter's frame dump
    // (BB_FRAME_DUMP_TRIGGER, BB_FRAME_DUMP_COUNT): the display buffer where FinalComp ends (the picture before the
    // UI) of the same frames, as BB_DUMP_DIR/hudless_NNN_WxH_<format>.raw; the UI's pixels are where it differs from
    // the presenter's display_NNN dump. Numbers only.
    static const bool on = [] {
        const char* env = std::getenv("LBPPC_UI_HUDLESS_DUMP");
        return env && env[0] == '1';
    }();
    static const char* trigger = std::getenv("BB_FRAME_DUMP_TRIGGER");
    static int remaining = 0, index = 0;
    if (!on || !trigger || !lbp_display_image) {
        return;
    }
    if (remaining == 0) {
        std::error_code ec;
        if (!std::filesystem::exists(trigger, ec)) {
            return;
        }
        const char* count = std::getenv("BB_FRAME_DUMP_COUNT");
        remaining = count ? std::max(1, std::atoi(count)) : 1;
        index = 0;
    }
    --remaining;
    DrainDrawPipe();
    auto& image = texture_cache.GetImage(lbp_display_image);
    const auto fmt = image.info.pixel_format;
    const u32 w = image.info.size.width, h = image.info.size.height;
    const VkDeviceSize size = VkDeviceSize(w) * h * 4;
    const VkBufferCreateInfo buffer_ci{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                       .size = size,
                                       .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    const VmaAllocationCreateInfo alloc_ci{.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT |
                                                    VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT,
                                           .usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST};
    VkBuffer buffer{};
    VmaAllocation allocation{};
    VmaAllocationInfo info{};
    if (vmaCreateBuffer(instance.GetAllocator(), &buffer_ci, &alloc_ci, &buffer, &allocation, &info) !=
        VK_SUCCESS) {
        return;
    }
    scheduler.EndRendering();
    runtime.Transit(&image, vk::ImageLayout::eTransferSrcOptimal, vk::PipelineStageFlagBits2::eCopy,
                    vk::AccessFlagBits2::eTransferRead);
    runtime.FlushBarriers();
    const vk::BufferImageCopy region{
        .imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
        .imageExtent = {w, h, 1},
    };
    scheduler.CommandBuffer().copyImageToBuffer(image.GetImage(), vk::ImageLayout::eTransferSrcOptimal,
                                                vk::Buffer(buffer), region);
    const char* dir = std::getenv("BB_DUMP_DIR");
    char path[512];
    std::snprintf(path, sizeof(path), "%s/hudless_%03d_%ux%u_%s.raw", dir && *dir ? dir : "out/dump", index++, w,
                  h, vk::to_string(fmt).c_str());
    std::printf("UI hudless dump: %s\n", path);
    scheduler.DeferPriorityOperation([allocator = instance.GetAllocator(), buffer, allocation, info, size,
                                      file = std::string{path}] {
        vmaInvalidateAllocation(allocator, allocation, 0, VK_WHOLE_SIZE);
        if (FILE* f = std::fopen(file.c_str(), "wb")) {
            std::fwrite(info.pMappedData, 1, size, f);
            std::fclose(f);
        }
        vmaDestroyBuffer(allocator, buffer, allocation);
    });
}

void Rasterizer::LbpFinalCompBegin() {
    if (!upscaler->SuperResolution() || !TemporalUpscaler::SrTwoScenesOn()) {
        return;
    }
    DrainDrawPipe();
    lbp_final_comp_begins = true;
}

void Rasterizer::LbpFinalCompEnd() {
    DumpUiHudless();
    // LBPPC_FG_HUDLESS_AT=draw: the picture before the UI taken at the second display draw, as before 0.1.6.
    static const bool at_draw = [] {
        const char* env = std::getenv("LBPPC_FG_HUDLESS_AT");
        return env && std::strcmp(env, "draw") == 0;
    }();
    if (at_draw || !LbpCamera::Enabled()) {
        return;
    }
    DrainDrawPipe();
    if (!lbp_final_comp_markers) {
        lbp_final_comp_markers = true;
        std::printf("Frame generation: the picture before the UI is taken where the game's FinalComp ends\n");
    }
    if (lbp_hudless_pending && lbp_display_image) {
        lbp_hudless_pending = false;
        upscaler->CaptureHudlessNow(lbp_display_image);
    }
}

void Rasterizer::ScopeMarkerBegin(const std::string_view& str, bool from_guest) {
    DrainDrawPipe();
    if ((from_guest && !EmulatorSettings.IsVkGuestMarkersEnabled()) ||
        (!from_guest && !EmulatorSettings.IsVkHostMarkersEnabled())) {
        return;
    }
    const auto cmdbuf = scheduler.CommandBuffer();
    cmdbuf.beginDebugUtilsLabelEXT(vk::DebugUtilsLabelEXT{
        .pLabelName = str.data(),
    });
}

void Rasterizer::ScopeMarkerEnd(bool from_guest) {
    DrainDrawPipe();
    if ((from_guest && !EmulatorSettings.IsVkGuestMarkersEnabled()) ||
        (!from_guest && !EmulatorSettings.IsVkHostMarkersEnabled())) {
        return;
    }
    const auto cmdbuf = scheduler.CommandBuffer();
    cmdbuf.endDebugUtilsLabelEXT();
}

void Rasterizer::ScopedMarkerInsert(const std::string_view& str, bool from_guest) {
    DrainDrawPipe();
    if ((from_guest && !EmulatorSettings.IsVkGuestMarkersEnabled()) ||
        (!from_guest && !EmulatorSettings.IsVkHostMarkersEnabled())) {
        return;
    }
    const auto cmdbuf = scheduler.CommandBuffer();
    cmdbuf.insertDebugUtilsLabelEXT(vk::DebugUtilsLabelEXT{
        .pLabelName = str.data(),
    });
}

void Rasterizer::ScopedMarkerInsertColor(const std::string_view& str, const u32 color,
                                         bool from_guest) {
    DrainDrawPipe();
    if ((from_guest && !EmulatorSettings.IsVkGuestMarkersEnabled()) ||
        (!from_guest && !EmulatorSettings.IsVkHostMarkersEnabled())) {
        return;
    }
    const auto cmdbuf = scheduler.CommandBuffer();
    cmdbuf.insertDebugUtilsLabelEXT(vk::DebugUtilsLabelEXT{
        .pLabelName = str.data(),
        .color = std::array<f32, 4>(
            {(f32)((color >> 16) & 0xff) / 255.0f, (f32)((color >> 8) & 0xff) / 255.0f,
             (f32)(color & 0xff) / 255.0f, (f32)((color >> 24) & 0xff) / 255.0f})});
}

std::thread::id Rasterizer::GetGpuCommandProcessorThread() {
    return liverpool->GetGpuCommandProcessorThread();
}

#if defined(__linux__) || defined(_WIN32)
u32 Rasterizer::GetGpuCommandProcessorThreadId() {
    return liverpool->GetGpuCommandProcessorThreadId();
}
#endif

} // namespace Vulkan

namespace Vulkan {

// lbp3 F103 FILLSKIP: see DispatchRecord.
// lbppc: on by default, as LittleBigPlanet 3 PC 0.1.1's runner set it (LBP3_FILL_SKIP=1; LBPPC's run.py never did).
// LBPPC_FILL_SKIP=0 off, =2 verify only.
u32 Rasterizer::F103FillSkipMode() {
    static const u32 mode = [] {
        const char* env = std::getenv("LBPPC_FILL_SKIP");
        const u32 value = !env || !env[0] ? 1u : env[0] == '1' || env[0] == '2' ? u32(env[0] - '0') : 0u;
        std::printf("FillSkip: %s (LBPPC_FILL_SKIP)\n",
                    value == 1 ? "on" : value == 2 ? "verify only" : "off");
        return value;
    }();
    return mode;
}

void Rasterizer::F103FillSkipStats(bool skipped, u64 size) {
    static u64 candidates = 0, skips = 0, skipped_bytes = 0;
    static auto last = std::chrono::steady_clock::now();
    ++candidates;
    if (skipped) {
        ++skips;
        skipped_bytes += size;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now - last >= std::chrono::seconds(5)) {
        last = now;
        std::printf("FillSkip: %llu of %llu fills skipped (%.1f MiB) in 5 s\n",
                    (unsigned long long)skips, (unsigned long long)candidates,
                    double(skipped_bytes) / 1048576.0);
        candidates = skips = skipped_bytes = 0;
    }
}

void Rasterizer::F113MaskSkipStats(bool candidate, bool skipped, u64 size) {
    static u64 dispatches = 0, holds = 0, skips = 0, bytes = 0;
    static auto last = std::chrono::steady_clock::now();
    ++dispatches;
    holds += candidate;
    if (skipped) {
        ++skips;
        bytes += size;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now - last >= std::chrono::seconds(5)) {
        last = now;
        std::printf("F113 MASKSKIP: %llu of %llu masked shader fills skipped (%llu known, %.1f MiB) in 5 s\n",
                    (unsigned long long)skips, (unsigned long long)dispatches,
                    (unsigned long long)holds, double(bytes) / 1048576.0);
        dispatches = holds = skips = bytes = 0;
    }
}

// lbp3 F113 MASKSKIP=2: before a masked fill the model says is a no-op, copy its arena range back
// (GPU copy, stalls) and check every dword's masked bits against the value.
void Rasterizer::F113VerifyMaskedFill(VAddr address, u64 size, u32 mask, u32 value) {
    static u64 seen = 0, checked = 0, bad_fills = 0;
    if ((seen++ % 16) != 0) {
        return;
    }
    VideoCore::Buffer* buffer = nullptr;
    u64 offset = 0;
    for (const auto& bound : bound_buffers) {
        if ((bound.src_access & vk::AccessFlagBits2::eShaderWrite) && bound.size == size) {
            buffer = const_cast<VideoCore::Buffer*>(bound.buffer);
            offset = bound.offset;
        }
    }
    if (!buffer) {
        std::printf("F113 MASKSKIP verify: destination not found\n");
        return;
    }
    static VkBuffer host = VK_NULL_HANDLE;
    static VmaAllocation host_alloc{};
    static void* host_mapped = nullptr;
    static u64 host_size = 0;
    if (size > host_size) {
        scheduler.Finish();
        if (host) {
            vmaDestroyBuffer(instance.GetAllocator(), host, host_alloc);
            host = VK_NULL_HANDLE;
        }
        const VkBufferCreateInfo ci{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                    .size = size,
                                    .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
        VmaAllocationCreateInfo ai{.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT |
                                            VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT,
                                   .usage = VMA_MEMORY_USAGE_AUTO};
        VmaAllocationInfo info{};
        if (vmaCreateBuffer(instance.GetAllocator(), &ci, &ai, &host, &host_alloc, &info) !=
            VK_SUCCESS) {
            host = VK_NULL_HANDLE;
            host_size = 0;
            return;
        }
        host_mapped = info.pMappedData;
        host_size = size;
    }
    scheduler.EndRendering();
    runtime.FlushBarriers();
    scheduler.Record([src = buffer->Handle(), dst = vk::Buffer(host), offset,
                      size](vk::CommandBuffer cmd) {
        const vk::MemoryBarrier2 before{.srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
                                        .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
                                        .dstStageMask = vk::PipelineStageFlagBits2::eCopy,
                                        .dstAccessMask = vk::AccessFlagBits2::eTransferRead};
        cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &before});
        const vk::BufferCopy region{.srcOffset = offset, .dstOffset = 0, .size = size};
        cmd.copyBuffer(src, dst, 1, &region);
        const vk::MemoryBarrier2 after{.srcStageMask = vk::PipelineStageFlagBits2::eCopy,
                                       .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
                                       .dstStageMask = vk::PipelineStageFlagBits2::eHost,
                                       .dstAccessMask = vk::AccessFlagBits2::eHostRead};
        cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &after});
    });
    scheduler.WaitSubmitted();
    scheduler.Finish();
    vmaInvalidateAllocation(instance.GetAllocator(), host_alloc, 0, size);
    const u32* words = static_cast<const u32*>(host_mapped);
    u64 wrong = 0;
    long long first_bad = -1;
    for (u64 i = 0, n = size / 4; i < n; ++i) {
        if ((words[i] & mask) != (value & mask)) {
            if (first_bad < 0) first_bad = (long long)i;
            ++wrong;
        }
    }
    ++checked;
    if (wrong) {
        ++bad_fills;
    }
    std::printf("F113 MASKSKIP verify: %#llx+%#llx mask %#x value %#x: %llu of %llu dwords differ "
                "(first %lld; %llu of %llu checks bad)\n",
                (unsigned long long)address, (unsigned long long)size, mask, value,
                (unsigned long long)wrong, (unsigned long long)(size / 4), first_bad,
                (unsigned long long)bad_fills, (unsigned long long)checked);
}

void Rasterizer::F103VerifyFill(const VideoCore::Buffer* buffer, u64 offset, u64 size, u32 value,
                                VAddr address) {
    static u64 seen = 0, checked = 0, bad_fills = 0;
    if ((seen++ % 16) != 0) {
        return;
    }
    static VkBuffer host = VK_NULL_HANDLE;
    static VmaAllocation host_alloc{};
    static void* host_mapped = nullptr;
    static u64 host_size = 0;
    if (size > host_size) {
        scheduler.Finish();
        if (host) {
            vmaDestroyBuffer(instance.GetAllocator(), host, host_alloc);
            host = VK_NULL_HANDLE;
        }
        const VkBufferCreateInfo ci{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                    .size = size,
                                    .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
        VmaAllocationCreateInfo ai{.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT |
                                            VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT,
                                   .usage = VMA_MEMORY_USAGE_AUTO};
        VmaAllocationInfo info{};
        if (vmaCreateBuffer(instance.GetAllocator(), &ci, &ai, &host, &host_alloc, &info) !=
            VK_SUCCESS) {
            std::printf("FillSkip verify: no host buffer\n");
            host = VK_NULL_HANDLE;
            host_size = 0;
            return;
        }
        host_mapped = info.pMappedData;
        host_size = size;
    }
    scheduler.EndRendering();
    runtime.FlushBarriers();
    scheduler.Record([src = buffer->Handle(), dst = vk::Buffer(host), offset,
                      size](vk::CommandBuffer cmd) {
        const vk::MemoryBarrier2 before{.srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
                                        .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
                                        .dstStageMask = vk::PipelineStageFlagBits2::eCopy,
                                        .dstAccessMask = vk::AccessFlagBits2::eTransferRead};
        cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &before});
        const vk::BufferCopy region{.srcOffset = offset, .dstOffset = 0, .size = size};
        cmd.copyBuffer(src, dst, 1, &region);
        const vk::MemoryBarrier2 after{.srcStageMask = vk::PipelineStageFlagBits2::eCopy,
                                       .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
                                       .dstStageMask = vk::PipelineStageFlagBits2::eHost,
                                       .dstAccessMask = vk::AccessFlagBits2::eHostRead};
        cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &after});
    });
    scheduler.WaitSubmitted();
    scheduler.Finish();
    vmaInvalidateAllocation(instance.GetAllocator(), host_alloc, 0, size);
    const u32* words = static_cast<const u32*>(host_mapped);
    u64 wrong = 0, first_bad = ~0ull;
    for (u64 i = 0, n = size / 4; i < n; ++i) {
        if (words[i] != value) {
            if (first_bad == ~0ull) first_bad = i;
            ++wrong;
        }
    }
    ++checked;
    if (wrong) {
        ++bad_fills;
    }
    std::printf("FillSkip verify: %#llx+%#llx value %#x: %llu of %llu dwords differ (first %lld; "
                "%llu of %llu checks bad)\n",
                (unsigned long long)address, (unsigned long long)size, value,
                (unsigned long long)wrong, (unsigned long long)(size / 4),
                wrong ? (long long)first_bad : -1ll, (unsigned long long)bad_fills,
                (unsigned long long)checked);
}

void Rasterizer::MarkPass(const GraphicsPipeline* pipeline, const RenderState& state) {
    auto* profiler = GpuProfiler::Get();
    if (!profiler || !scheduler.WillBeginRendering(state)) {
        return;
    }
    const auto& vs = pipeline->GetStage(Shader::SwStage::Vertex);
    const auto* ps = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
    std::array<u64, AmdGpu::NUM_COLOR_BUFFERS + 6> parts{};
    parts[0] = state.width | u64(state.height) << 32;
    parts[1] = vs.pgm_hash;
    parts[2] = ps ? ps->pgm_hash : 0;
    parts[3] = db_desc.first ? u64(texture_cache.GetImage(db_desc.first).info.pixel_format) : 0;
    for (u32 cb = 0; cb < state.num_color_attachments && cb < AmdGpu::NUM_COLOR_BUFFERS; ++cb) {
        parts[4 + cb] = cb_descs[cb].first
                            ? u64(texture_cache.GetImage(cb_descs[cb].first).info.pixel_format) + 1
                            : 0;
    }
    const u64 key = XXH3_64bits(parts.data(), sizeof(parts));
    profiler->Mark(key, [&] {
        std::string targets;
        for (u32 cb = 0; cb < state.num_color_attachments; ++cb) {
            targets += cb_descs[cb].first
                           ? vk::to_string(texture_cache.GetImage(cb_descs[cb].first).info.pixel_format)
                           : std::string{"-"};
            targets += ' ';
        }
        return fmt::format("pass {}x{} [{}] depth {} vs {:016x} ps {:016x}", state.width,
                           state.height, targets,
                           db_desc.first ? vk::to_string(
                                               texture_cache.GetImage(db_desc.first).info.pixel_format)
                                         : std::string{"-"},
                           vs.pgm_hash, ps ? ps->pgm_hash : 0);
    });
}

void Rasterizer::F85NoteDraw(const GraphicsPipeline* pipeline) {
    const auto* ps = pipeline->GetStages()[u32(Shader::SwStage::Fragment)];
    const u64 ps_hash = ps ? ps->pgm_hash : 0;
    bool display = false;
    for (const auto& [id, desc] : cb_descs) {
        if (id) {
            auto& image = texture_cache.GetImage(id);
            texture_cache.F85Op(image, 'R', ps_hash ? ps_hash : 0xffffffffULL << 32);
            display |= FrameCapture::IsDisplayBuffer(image.info.guest_address);
        }
    }
    // 4d3d6de4: LBP3's blurred panel-layer composite (UI drawn into 0x109e7e0000, then into
    // the scene target over its alpha-reset texels).
    const bool composite = ps_hash == 0x5ed16706fc9e0eb1ULL || ps_hash == 0x4d3d6de48b31b76aULL;
    if (!composite && !display) {
        return;
    }
    for (const auto id : bound_images) {
        if (!id) {
            continue;
        }
        const auto& image = texture_cache.GetImage(id);
        if (image.binding.is_target || image.info.props.is_depth ||
            (!composite && image.info.size.width < 640)) {
            continue;
        }
        texture_cache.F85Composite(ps_hash, id,
                                   upscaler->Enabled() && upscaler->RedirectsSampled(id));
    }
}

void Rasterizer::NoteFrameStart() {
    if (auto* profiler = GpuProfiler::Get()) {
        profiler->BeginFrame();
    }
    // lbppc (BB_FRAME_STATS): the GPU busy frame boundary is at the flip (VideoOutDriver::SubmitFlip),
    // not here: this runs only with camera motion on (not with BB_UPSCALER=none).
    const u64 frame = Lbp3Stats::gpu_frames.fetch_add(1, std::memory_order_relaxed) + 1;
    // LBP3_BUFFER_STATS=1: how many earlier frames the GPU has not finished when the GPU thread
    // starts a frame — the lag that decides whether guest memory can be read in place.
    static const bool stats = [] {
        const char* value = std::getenv("LBP3_BUFFER_STATS");
        return value && value[0] == '1';
    }();
    if (!stats) {
        return;
    }
    static std::array<u64, 16> frame_ticks{};
    static std::array<u64, 17> lag_histogram{};
    u32 lag = 0;
    for (u32 back = 1; back < frame_ticks.size() && back < frame; ++back) {
        const u64 tick = frame_ticks[(frame - back) % frame_ticks.size()];
        if (tick && !scheduler.IsFree(tick)) {
            lag = back;
        }
    }
    ++lag_histogram[lag];
    frame_ticks[frame % frame_ticks.size()] = scheduler.CurrentTick();
    if (frame % 600 == 0) {
        std::printf("GPU lag at frame start (frames not finished: count):");
        for (u32 i = 0; i < lag_histogram.size(); ++i) {
            if (lag_histogram[i]) {
                std::printf(" %u:%llu", i, static_cast<unsigned long long>(lag_histogram[i]));
            }
        }
        std::printf("\n");
        lag_histogram = {};
    }
}

} // namespace Vulkan
