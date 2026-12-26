// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <shared_mutex>
#include <variant>
#include <boost/container/static_vector.hpp>
#include <tsl/robin_map.h>
#include "shader_recompiler/frontend/fetch_shader.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/recompiler.h"
#include "shader_recompiler/specialization.h"
#include "video_core/renderer_vulkan/vk_compute_pipeline.h"
#include "video_core/renderer_vulkan/vk_graphics_pipeline.h"
#include "video_core/renderer_vulkan/vk_resource_pool.h"

template <>
struct std::hash<vk::ShaderModule> {
    std::size_t operator()(const vk::ShaderModule& module) const noexcept {
        return std::hash<size_t>{}(reinterpret_cast<size_t>((VkShaderModule)module));
    }
};

namespace AmdGpu {
class Liverpool;
}

namespace Serialization {
struct Archive;
}

namespace Shader {
struct Info;
}

namespace Vulkan {

class Instance;
class Scheduler;
class ShaderCache;

struct Program {
    struct Module {
        vk::ShaderModule module;
        Shader::StageSpecialization spec;
    };
    static constexpr size_t MaxPermutations = 8;
    using ModuleList = boost::container::small_vector<Module, MaxPermutations>;

    Shader::Info info;
    ModuleList modules{};
    size_t last_used = 0; ///< bbport: permutation of the previous lookup, compared first
    /// bbport: `info` as translated, for draw-preparation workers (they must not read `info`,
    /// whose user data the GPU thread rewrites every draw). Guarded by programs_mutex.
    std::unique_ptr<Shader::Info> info_template;

    Program() = default;
    Program(Shader::HwStage stage, Shader::SwStage l_stage, Shader::ShaderParams params)
        : info{stage, l_stage, params} {}

    void AddPermut(vk::ShaderModule module, Shader::StageSpecialization&& spec) {
        modules.emplace_back(module, std::move(spec));
    }

    void InsertPermut(vk::ShaderModule module, Shader::StageSpecialization&& spec,
                      size_t perm_idx) {
        modules.resize(std::max(modules.size(), perm_idx + 1)); // <-- beware of realloc
        modules[perm_idx] = {module, std::move(spec)};
    }
};

struct DrawIndirectParams {
    u16 vertex_sgpr_offset;
    u32 instance_sgpr_offset;
};

/// lbppc (#39): some of LBP3's screen passes have the 1080p screen size (or the quarter-size
/// targets' 480x270) built into their code. With LBPPC_RENDER_RES those constants of the listed
/// programs become the session's sizes in the module given to the driver (`spv` unchanged, the
/// stored binary stays the game's). Returns `spv` or `scratch` holding the scaled copy.
std::span<const u32> ScaleScreenConstants(std::span<const u32> spv, u64 pgm_hash,
                                          std::vector<u32>& scratch);

} // namespace Vulkan

namespace AmdGpu {
union Regs;
}

namespace Vulkan {

/// bbport: state of one graphics/compute pipeline selection. The GPU thread owns one
/// (PipelineCache::sel); draw-preparation workers use their own with their register copies.
struct PipelineSelection {
    const AmdGpu::Regs* regs{};
    std::array<Shader::RuntimeInfo, MaxShaderStages> runtime_infos{};
    std::array<const Shader::Info*, MaxShaderStages> infos{};
    std::array<vk::ShaderModule, MaxShaderStages> modules{};
    std::optional<Shader::Gcn::FetchShaderData> fetch_shader{};
    GraphicsPipelineKey graphics_key{};
    bool motion = false;
    DrawIndirectParams draw_indirect_params{};
    struct PrepWorker* worker{}; ///< set: read-only selection for a draw-preparation worker
};

/// bbport: a draw-preparation worker's own program state (see vk_draw_prep.h).
struct PrepWorker {
    struct Stage {
        const Program* program;
        u64 hash;
        Shader::HwStage hw_stage;
        VAddr pgm_base;
        const std::vector<u32>* flat;
    };
    // Node-based: stages keep pointers to these Infos while later stages are inserted.
    std::unordered_map<const Program*, Shader::Info> infos;
    boost::container::static_vector<Stage, MaxShaderStages> stages;
    bool failed = false;
};

struct PreparedDraw;

class PipelineCache {
public:
    explicit PipelineCache(const Instance& instance, Scheduler& scheduler,
                           AmdGpu::Liverpool* liverpool, u32 sparse_page_shift);
    ~PipelineCache();

    void WarmUp();
    void Sync();

    /// bbport: the driver's own pipeline cache (its compiled GPU code), kept on disk next to the
    /// shader cache: a pipeline the driver built once is not compiled again on the next start.
    void CreateDriverCache();
    void SaveDriverCache();

    bool LoadComputePipeline(Serialization::Archive& ar);
    bool LoadGraphicsPipeline(Serialization::Archive& ar);
    bool LoadPipelineStage(Serialization::Archive& ar, size_t stage,
                           const std::vector<u32>* made = nullptr);

    /// `indirect` (merge G1): their rasterizer passes it for their async policy (A4); LBPPC's
    /// background builds do not use it.
    const GraphicsPipeline* GetGraphicsPipeline(const DrawIndirectParams params = {},
                                                const PreparedDraw* prepared = nullptr,
                                                bool indirect = false);

    /// bbport: worker side of draw preparation: selects the pipeline key for `sel.regs` without
    /// creating anything. False when a program or permutation does not exist yet.
    bool PrepareGraphicsPipeline(PipelineSelection& sel);

    /// bbport: GPU-thread side: the pipeline for a prepared draw after checking that registers
    /// and flattened user data match; null to take the regular path.
    const GraphicsPipeline* TryPreparedPipeline(const PreparedDraw& prepared);

    /// bbport: the prepared draw the last GetGraphicsPipeline used, or null (regular path).
    [[nodiscard]] const PreparedDraw* UsedPrepared() const noexcept {
        return used_prepared;
    }

    const ComputePipeline* GetComputePipeline();

    using Result = std::tuple<const Shader::Info*, vk::ShaderModule,
                              std::optional<Shader::Gcn::FetchShaderData>, u64>;
    Result GetProgram(PipelineSelection& sel, Shader::HwStage stage, Shader::SwStage l_stage,
                      const Shader::ShaderParams& params, Shader::Backend::Bindings& binding);

    std::optional<vk::ShaderModule> ReplaceShader(vk::ShaderModule module,
                                                  std::span<const u32> spv_code);

    static std::string GetShaderName(Shader::HwStage stage, u64 hash,
                                     std::optional<size_t> perm = {});

    auto& GetProfile() const {
        return profile;
    }

private:
    bool RefreshGraphicsKey(PipelineSelection& sel);
    bool RefreshGraphicsStages(PipelineSelection& sel);
    bool RefreshComputeKey();

    void DumpShader(std::span<const u32> code, u64 hash, Shader::HwStage stage, size_t perm_idx,
                    std::string_view ext);
    std::optional<std::vector<u32>> GetShaderPatch(u64 hash, Shader::HwStage stage, size_t perm_idx,
                                                   std::string_view ext);
    vk::ShaderModule CompileModule(Shader::Info& info, Shader::RuntimeInfo& runtime_info,
                                   const std::span<const u32>& code, size_t perm_idx,
                                   Shader::Backend::Bindings& binding);
    const Shader::RuntimeInfo& BuildRuntimeInfo(PipelineSelection& sel, Shader::HwStage stage,
                                                Shader::SwStage l_stage);

    [[nodiscard]] bool IsPipelineCacheDirty() const {
        return num_new_pipelines > 0;
    }

private:
    const Instance& instance;
    Scheduler& scheduler;
    AmdGpu::Liverpool* liverpool;
    DescriptorHeap desc_heap;
    vk::UniquePipelineCache pipeline_cache;
    vk::UniquePipelineLayout pipeline_layout;
    Shader::Profile profile{};
    Shader::Pools pools;
    tsl::robin_map<size_t, std::unique_ptr<Program>> program_cache;
    /// bbport: exclusive for program/permutation insertions, shared for worker lookups.
    std::shared_mutex programs_mutex;
    u64 prepared_hits = 0, prepared_misses = 0;
    const PreparedDraw* used_prepared = nullptr;
    tsl::robin_map<ComputePipelineKey, std::unique_ptr<ComputePipeline>> compute_pipelines;
    tsl::robin_map<GraphicsPipelineKey, std::unique_ptr<GraphicsPipeline>> graphics_pipelines;
    PipelineSelection sel{}; ///< GPU thread selection state
    ComputePipelineKey compute_key{};
    std::atomic<u32> num_new_pipelines{}; // new pipelines added to the cache since the game start

    /// bbport: preloaded pipelines are collected first and then built on all CPU cores.
    struct PreloadJob;
    std::vector<PreloadJob>* preload_jobs{};
    u32 BuildPreloaded(std::vector<PreloadJob>& jobs); ///< the number that failed

    /// lbppc: the shader list (pipelines recorded in play: their state and shader metadata, no
    /// game code; shipped with LBPPC, or a newer one the launcher downloaded): the shaders it
    /// names are translated from the player's own game files into the cache, once per list, so
    /// the preload builds them before play. BB_SHADER_LIST names one or more lists (';' between
    /// them on Windows, ':' elsewhere): the first that is for this build and passes its checks
    /// (video_core/shader_list.h) is used.
    struct ListChoice;
    void InstallShaderList(ListChoice& choice);

    /// lbppc: lists come from other players, so a list that ends the game while its entries are
    /// translated or built is not used again (and a cache that ends the game in its preload is
    /// rebuilt): a guard file (user/cache/shader_list_guard.txt) is there while that work runs;
    /// one found at the next start is a strike, two in a row act (ListGuardAtStart).
    void ListGuardAtStart();
    void ListGuard(const char* phase, bool on);
    u64 list_fingerprint = 0; ///< of the list in use, 0 for none
    u32 listed_builds = 0;    ///< listed pipelines building in the background (GPU thread)
    bool list_guard_on = false;

    /// lbppc: the list's shaders and pipelines that could not be prepared at the start, because
    /// the game makes the shader's code in memory (its vertex shaders are in no file). When the
    /// game first uses such a program, its recorded permutations are translated from the code
    /// in memory (InstallListedProgram), at their recorded indices, and the list's pipelines
    /// that are then complete are built in the background (BuildListedPipelines).
    std::unordered_map<u64, std::vector<std::vector<u8>>> list_metas; ///< by program hash
    std::vector<std::vector<u8>> list_keys;
    std::unordered_set<u64> list_ready; ///< permutation hashes with metadata and SPIR-V cached

    /// lbppc (A10): the permutation hashes the pipeline keys on disk name (read by the preload),
    /// and the index a new permutation is saved under (never another specialization's files).
    std::unordered_set<u64> key_perms;
    size_t ChoosePermIndex(u64 pgm_hash, const Program* program,
                           const Shader::StageSpecialization& spec, bool& cacheable);
    bool list_build_pending = false;
    std::filesystem::path list_code_dir; ///< the game's code of such programs, kept by the player
    std::unordered_map<u64, Shader::Gcn::RecordedSharps> list_sharps; ///< by permutation hash
    std::vector<u32> TranslateRecorded(std::span<const u32> code, Shader::Info& recorded,
                                       Shader::StageSpecialization& spec,
                                       const Shader::Gcn::RecordedSharps* sharps);
    void InstallListedProgram(const Shader::ShaderParams& params);
    /// lbppc (0.2.1): a listed program first used, its permutations translated a few per frame
    /// (TranslateListedPrograms, within a budget) from a copy of its code.
    struct ListedProgram {
        u64 hash{};
        std::vector<u32> code;
        std::vector<std::vector<u8>> blobs;
        size_t next = 0;
        u32 translated = 0, loaded = 0, skipped = 0;
        std::chrono::steady_clock::time_point first_used{};
    };
    std::deque<ListedProgram> list_programs; ///< GPU thread
    void TranslateListedPrograms();
    /// lbppc (0.2.1): the shader list's in-play budgets are per guest frame (OnGuestFlip), not per
    /// 33 ms of wall time: a long frame no longer gets a fresh budget every 33 ms (a cold start
    /// with a list made one frame 972 ms long that way). GPU thread.
    u64 guest_frame = 0;
    /// Where a permutation the cache loaded is (program, index): a pipeline whose stages are all
    /// loaded is set up from the program cache, without reading the stages from disk again.
    std::unordered_map<u64, std::pair<u64, size_t>> loaded_perms;
    bool StageFromProgramCache(u64 perm_hash, size_t stage);
    bool ListStageReady(u64 perm_hash) const;
    std::chrono::steady_clock::duration list_stage_time{}, list_pipeline_time{};
public:
    void OnGuestFlip() {
        ++guest_frame;
    }
private:
    void BuildListedPipelines();
    void SubmitBackgroundBuild(GraphicsPipeline* pipeline); ///< on the build workers

    std::filesystem::path driver_cache_file;
    std::atomic<u32> driver_cache_changes{}; ///< pipelines made since the last save
    std::mutex driver_cache_mutex;
    std::condition_variable_any driver_cache_cv;
    std::jthread driver_cache_saver;

    /// bbport: BB_ASYNC_PIPELINES=1: a new graphics pipeline is set up on the GPU thread and
    /// built by the driver on worker threads; its draws are skipped until it is ready (no
    /// stutter, objects can appear a moment late). GPU thread only, except the counter.
    struct AsyncBuild {
        GraphicsPipelineKey key;
        u64 hash;
        GraphicsPipeline::SerializationSupport sdata;
        GraphicsPipeline* pipeline;
        bool listed = false; ///< from the shader list (BuildListedPipelines)
    };
    std::vector<AsyncBuild> async_builds;
    std::atomic<u32> async_done{};
    u32 async_seen{};
    void FinishAsyncBuilds();
    /// lbppc (#68): a pass whose pipeline stays unusable (building, or refused by the driver) is
    /// not drawn, and its target keeps what was there before: the picture can turn into another
    /// pass's output (red and green anti-aliasing edges). Said once per pipeline in the log when
    /// its draws have been skipped for seconds. GPU thread only.
    struct Unusable {
        std::chrono::steady_clock::time_point first, last;
    };
    std::unordered_map<u64, Unusable> unusable_since;
    std::unordered_set<u64> unusable_reported;
    std::unordered_set<u64> retried_pipelines; ///< lbppc (#68): made again once (GPU thread)
    std::unordered_set<u64> cache_suspects; ///< lbppc (#68): unusable as loaded from the cache
    std::unordered_set<u64> cache_healed;   ///< lbppc (#68): their stages' metadata removed
    void NoteUnusable(const GraphicsPipelineKey& key, const GraphicsPipeline* pipeline);
    /// lbppc (#76): a draw whose pipeline is still building in the background waits for it a
    /// little (a budget per 33 ms, LBPPC_PIPELINE_WAIT_MS), so new things are drawn the first
    /// time instead of popping in a moment later. Counts per second in the log. GPU thread only.
    bool WaitForBuild(const GraphicsPipeline* pipeline);
    std::chrono::steady_clock::time_point wait_window{}, wait_report{};
    std::chrono::steady_clock::duration wait_spent{};
    u32 wait_count{}, wait_made{}, skipped_building{};
    u64 wait_us{};
    struct BuildWorkers;
    std::unique_ptr<BuildWorkers> build_workers; ///< last: stopped before the pipelines go

    // Only if Config::collectShadersForDebug()
    tsl::robin_map<vk::ShaderModule,
                   std::vector<std::variant<GraphicsPipelineKey, ComputePipelineKey>>>
        module_related_pipelines;
};

} // namespace Vulkan
