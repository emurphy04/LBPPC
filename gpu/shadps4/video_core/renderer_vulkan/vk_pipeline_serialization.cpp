// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include <miniz.h>

#include "common/serdes.h"
#include "core/emulator_settings.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/backend/spirv/emit_spirv_quad_rect.h"
#include "shader_recompiler/frontend/fetch_shader.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/recompiler.h"
#include "shader_recompiler/specialization.h"
#include "video_core/cache_integrity.h"
#include "video_core/cache_pairing.h"
#include "video_core/cache_storage.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "video_core/shader_build.h"
#include "video_core/shader_list.h"

namespace Serialization {
/* You should increment versions below once corresponding serialization scheme is changed. */
// bbport: above every version a release has used (1.9.2: 11, 8, 6), never back to an old one: the
// GPU rollback to 1.8.2's code took them back to 7, 7, 5, and a cache another build wrote into
// the same folder then passed as this build's.
// Projection jitter needs recompiled vertex shaders, including for existing caches.
// lbppc merge G1: LittleBigPlanet 3 PC's vendored recompiler (upstream 0fe263a + sgdc3; their
// binary 20, meta 9, key 6): every version above both trees' so neither build's cache passes.
// lbppc merge M-R3 (on beta 4): 22 / 11 / 9: caches of the beta-2-based merge builds held geometry
// modules with gl_InvocationID listed twice and vertex stages without fetch data (M-R2); beta 4's
// code-hash trailer (BLPSPVH1) then checks every pair written from here on.
static constexpr u32 ShaderBinaryVersion = 22u; // lbppc: 22, merge M-R3 (21: G1; 14: geometry shaders split)
static constexpr u32 ShaderMetaVersion = 11u;   // lbppc: 11, merge M-R3 (10: G1, their Info layout)
static constexpr u32 PipelineKeyVersion = 9u;   // lbppc: 9, merge M-R3 (8: G1)

// bbport: shader binaries carry no version of their own, so their names do: a build with another
// version writes its binaries beside these instead of over them (where a shader's metadata
// passed its version check and then loaded the other build's binary).
static std::string ShaderBinaryName(u64 pgm_hash, size_t perm_idx) {
    return CachePairing::SpvName(pgm_hash, perm_idx, ShaderBinaryVersion);
}
} // namespace Serialization

namespace Vulkan {

namespace {
// lbppc (#68, A10): the code RegisterShaderBinary kept, saved with the meta right after it.
struct PendingBinary {
    u64 pgm_hash{};
    std::vector<u32> spv{};
    bool valid{};
};
thread_local PendingBinary pending_binary{};
u32 cache_entries_refused = 0; // loads run on one thread (the preload, then the GPU thread)

// LBPPC_CACHE_VERIFY=0: cached code is loaded whatever its meta's trailer says (the old way).
bool CacheVerify() {
    static const bool on = [] {
        const char* env = std::getenv("LBPPC_CACHE_VERIFY");
        return !(env && env[0] == '0');
    }();
    return on;
}
} // namespace

void RegisterPipelineData(const ComputePipelineKey& key,
                          ComputePipeline::SerializationSupport& sdata) {
    if (!Storage::DataBase::Instance().IsOpened()) {
        return;
    }

    Serialization::Archive ar{};
    Serialization::Writer pldata{ar};

    pldata.Write(Serialization::PipelineKeyVersion);
    pldata.Write(u32{1}); // compute

    key.Serialize(ar);
    sdata.Serialize(ar);

    Storage::DataBase::Instance().Save(Storage::BlobType::PipelineKey,
                                       fmt::format("c_{:#018x}", key.value), ar.TakeOff());
}

void RegisterPipelineData(const GraphicsPipelineKey& key, u64 hash,
                          GraphicsPipeline::SerializationSupport& sdata) {
    if (!Storage::DataBase::Instance().IsOpened()) {
        return;
    }

    Serialization::Archive ar{};
    Serialization::Writer pldata{ar};

    pldata.Write(Serialization::PipelineKeyVersion);
    pldata.Write(u32{0}); // graphics

    key.Serialize(ar);
    sdata.Serialize(ar);

    Storage::DataBase::Instance().Save(Storage::BlobType::PipelineKey,
                                       fmt::format("g_{:#018x}", hash), ar.TakeOff());
}

void RegisterShaderMeta(const Shader::Info& info,
                        const std::optional<Shader::Gcn::FetchShaderData>& fetch_shader_data,
                        const Shader::StageSpecialization& spec, size_t perm_hash,
                        size_t perm_idx) {
    if (!Storage::DataBase::Instance().IsOpened()) {
        return;
    }

    Serialization::Archive ar;
    Serialization::Writer meta{ar};

    meta.Write(Serialization::ShaderMetaVersion);
    meta.Write(Serialization::ShaderBinaryVersion);

    meta.Write(perm_hash);
    meta.Write(perm_idx);

    spec.Serialize(ar);
    info.Serialize(ar);

    // lbppc (#68): the code this meta goes with (RegisterShaderBinary kept it), checked when the
    // cache is loaded (LoadPipelineStage). A10: the two are saved as one write, code first, under
    // this index (ChoosePermIndex); a meta without its code is not saved at all.
    auto pending = std::move(pending_binary);
    pending_binary = {};
    if (!pending.valid || pending.pgm_hash != info.pgm_hash) {
        return;
    }
    auto blob = ar.TakeOff();
    CacheIntegrity::AppendTrailer(blob, CacheIntegrity::SpirvHash(pending.spv));
    Storage::DataBase::Instance().SavePair(
        Serialization::ShaderBinaryName(info.pgm_hash, perm_idx), std::move(pending.spv),
        CachePairing::MetaName(perm_hash), std::move(blob));
}

void RegisterShaderBinary(std::vector<u32>&& spv, u64 pgm_hash, size_t /*perm_idx*/) {
    if (!Storage::DataBase::Instance().IsOpened()) {
        return;
    }
    pending_binary = {pgm_hash, std::move(spv), true};
}

void DiscardShaderBinary() {
    pending_binary = {};
}

void RegisterAttribSharps(const Shader::Info& info,
                          const std::optional<Shader::Gcn::FetchShaderData>& fetch_shader_data,
                          size_t perm_hash) {
    if (!Storage::DataBase::Instance().IsOpened() || !fetch_shader_data ||
        fetch_shader_data->attributes.empty()) {
        return;
    }
    // u32 count, then count x (u32 key: sgpr_base << 8 | dword_offset, 16 bytes of V#).
    std::vector<u8> blob(4);
    u32 count = 0;
    for (const auto& attrib : fetch_shader_data->attributes) {
        const auto sharp = attrib.RawSharp(info);
        const u32 key = u32(attrib.sgpr_base) << 8 | attrib.dword_offset;
        const size_t at = blob.size();
        blob.resize(at + 4 + sizeof(sharp));
        std::memcpy(&blob[at], &key, 4);
        std::memcpy(&blob[at + 4], &sharp, sizeof(sharp));
        ++count;
    }
    std::memcpy(blob.data(), &count, 4);
    Storage::DataBase::Instance().Save(Storage::BlobType::ShaderMeta,
                                       fmt::format("{:#018x}_vs", perm_hash), std::move(blob));
}

bool LoadShaderMeta(Serialization::Archive& ar, Shader::Info& info,
                    std::optional<Shader::Gcn::FetchShaderData>& fetch_shader_data,
                    Shader::StageSpecialization& spec, size_t& perm_idx,
                    u64* spv_hash = nullptr) {
    const u8* start = ar.CurrPtr(); // a fresh archive: offset 0
    Serialization::Reader meta{ar};

    u32 meta_version{};
    meta.Read(meta_version);
    if (meta_version != Serialization::ShaderMetaVersion) {
        return false;
    }

    u32 binary_version{};
    meta.Read(binary_version);
    if (binary_version != Serialization::ShaderBinaryVersion) {
        return false;
    }

    u64 perm_hash_ar{};
    meta.Read(perm_hash_ar);
    meta.Read(perm_idx);

    spec.Deserialize(ar);
    info.Deserialize(ar);
    if (spv_hash) {
        // lbppc (#68): the trailer RegisterShaderMeta adds (0: none, an older meta or the list's).
        const size_t used = size_t(ar.CurrPtr() - start);
        *spv_hash = used <= ar.SizeBytes()
                        ? CacheIntegrity::ParseTrailer(ar.CurrPtr(), ar.SizeBytes() - used)
                        : 0;
    }

    // Motion vertex shaders embed session-local buffer device addresses. They must be
    // recompiled for the current allocation, never loaded from a previous process.
    if (info.hw_stage == Shader::HwStage::Vertex && spec.runtime_info.hw.vs.motion_vectors) {
        return false;
    }

    // lbppc: the stages of a pipeline are loaded in turn into one fetch shader slot, and the
    // geometry stage comes after the vertex stage: it replaced the vertex shader's fetch shader
    // with none. Preloaded geometry shader pipelines then bound no vertex buffers, and drew
    // their vertices from garbage (LBP3: dark lines across every level, only with a warm cache).
    if (!spec.fetch_shader_data.Empty()) {
        fetch_shader_data = spec.fetch_shader_data;
    }
    return true;
}

void ComputePipelineKey::Serialize(Serialization::Archive& ar) const {
    Serialization::Writer key{ar};
    key.Write(value);
}

bool ComputePipelineKey::Deserialize(Serialization::Archive& ar) {
    Serialization::Reader key{ar};
    key.Read(value);
    return true;
}

void ComputePipeline::SerializationSupport::Serialize(Serialization::Archive& ar) const {
    // Nothing here yet
    return;
}

bool ComputePipeline::SerializationSupport::Deserialize(Serialization::Archive& ar) {
    // Nothing here yet
    return true;
}

struct PipelineCache::PreloadJob {
    bool compute{};
    ComputePipelineKey compute_key{};
    GraphicsPipelineKey graphics_key{};
    std::array<const Shader::Info*, MaxShaderStages> infos{};
    std::array<Shader::RuntimeInfo, MaxShaderStages> runtime_infos{};
    std::array<vk::ShaderModule, MaxShaderStages> modules{};
    std::optional<Shader::Gcn::FetchShaderData> fetch_shader{};
    GraphicsPipeline::SerializationSupport graphics_sdata{};
    ComputePipeline::SerializationSupport compute_sdata{};
    std::unique_ptr<GraphicsPipeline> graphics;
    std::unique_ptr<ComputePipeline> compute_pipeline;
};

bool PipelineCache::LoadComputePipeline(Serialization::Archive& ar) {
    compute_key.Deserialize(ar);
    key_perms.insert(compute_key.value); // A10: its stage's permutation (ChoosePermIndex)

    ComputePipeline::SerializationSupport sdata{};
    sdata.Deserialize(ar);

    std::vector<u8> meta_blob;
    Storage::DataBase::Instance().Load(Storage::BlobType::ShaderMeta,
                                       fmt::format("{:#018x}", compute_key.value), meta_blob);
    if (meta_blob.empty()) {
        return false;
    }

    Serialization::Archive meta_ar{std::move(meta_blob)};

    if (!LoadPipelineStage(meta_ar, 0)) {
        return false;
    }

    const auto [it, is_new] = compute_pipelines.try_emplace(compute_key);
    ASSERT(is_new);

    if (preload_jobs) {
        auto& job = preload_jobs->emplace_back();
        job.compute = true;
        job.compute_key = compute_key;
        job.infos = sel.infos;
        job.modules = sel.modules;
        sel.infos.fill(nullptr);
        sel.modules.fill(nullptr);
        return true;
    }

    it.value() =
        std::make_unique<ComputePipeline>(instance, scheduler, desc_heap, profile, *pipeline_cache,
                                          compute_key, *sel.infos[0], sel.modules[0], sdata, true);

    sel.infos.fill(nullptr);
    sel.modules.fill(nullptr);

    // bbport: a cached pipeline the driver cannot create (a new driver, or one saved by a build
    // that stopped on it) stopped every start here. It is compiled again when the game uses it.
    if (!it.value()->IsValid()) {
        compute_pipelines.erase(compute_key);
        return false;
    }
    return true;
}

void GraphicsPipelineKey::Serialize(Serialization::Archive& ar) const {
    Serialization::Writer key{ar};

    key.Write(this, sizeof(*this));
}

bool GraphicsPipelineKey::Deserialize(Serialization::Archive& ar) {
    Serialization::Reader key{ar};

    key.Read(this, sizeof(*this));
    return true;
}

void GraphicsPipeline::SerializationSupport::Serialize(Serialization::Archive& ar) const {
    Serialization::Writer sdata{ar};

    sdata.Write(&vertex_attributes, sizeof(vertex_attributes));
    sdata.Write(&vertex_bindings, sizeof(vertex_bindings));
    sdata.Write(&divisors, sizeof(divisors));
    sdata.Write(multisampling);
    sdata.Write(tcs);
    sdata.Write(tes);
}

bool GraphicsPipeline::SerializationSupport::Deserialize(Serialization::Archive& ar) {
    Serialization::Reader sdata{ar};

    sdata.Read(&vertex_attributes, sizeof(vertex_attributes));
    sdata.Read(&vertex_bindings, sizeof(vertex_bindings));
    sdata.Read(&divisors, sizeof(divisors));
    sdata.Read(multisampling);
    sdata.Read(tcs);
    sdata.Read(tes);
    return true;
}

bool PipelineCache::LoadGraphicsPipeline(Serialization::Archive& ar) {
    // bbport: a pipeline that failed to load (a stale stage) returned with the stages it had
    // already loaded still selected, and the next one kept them for the stages it does not have:
    // a shadow pipeline (no fragment shader) was built with another pipeline's fragment shader,
    // and cast striped shadows (Chalice Dungeons, NVIDIA, a cache with stale entries).
    sel.infos.fill(nullptr);
    sel.modules.fill(nullptr);
    sel.fetch_shader.reset();
    sel.graphics_key.Deserialize(ar);
    // A10: the permutations a key on disk was made for keep their indices (ChoosePermIndex),
    // also when the key is not loaded (motion vectors, a stage missing or refused).
    for (const u64 hash : sel.graphics_key.stage_hashes) {
        if (hash) {
            key_perms.insert(hash);
        }
    }

    // bbport: motion-vector pipelines are never preloaded. Their vertex shader embeds session-
    // local buffer addresses (see LoadShaderMeta), and the shader metadata is stored once per
    // program, not per permutation: the meta found for a motion pipeline's stages could be the
    // plain permutation, so LoadShaderMeta's motion check missed it and the preload built the
    // 8-attachment motion key with plain shaders. The AMD driver refused some of these
    // (ErrorUnknown: the startup crash), and the ones it accepted were registered under the
    // motion key without motion output. Built at first use instead, like the vertex shaders.
    if (sel.graphics_key.motion_vectors) {
        return false;
    }

    GraphicsPipeline::SerializationSupport sdata{};
    sdata.Deserialize(ar);

    for (int stage_idx = 0; stage_idx < MaxShaderStages; ++stage_idx) {
        const auto& hash = sel.graphics_key.stage_hashes[stage_idx];
        if (!hash) {
            continue;
        }
        // lbppc (0.2.1): a stage the cache already loaded comes from the program cache (the
        // shader list's pipelines in play read 4 files a pipeline before: 2.3 s of setup in 9 s).
        if (StageFromProgramCache(hash, stage_idx)) {
            continue;
        }

        std::vector<u8> meta_blob;
        Storage::DataBase::Instance().Load(Storage::BlobType::ShaderMeta,
                                           fmt::format("{:#018x}", hash), meta_blob);
        if (meta_blob.empty()) {
            return false;
        }

        Serialization::Archive meta_ar{std::move(meta_blob)};

        if (!LoadPipelineStage(meta_ar, stage_idx)) {
            return false;
        }
    }

    const auto [it, is_new] = graphics_pipelines.try_emplace(sel.graphics_key);
    ASSERT(is_new);

    if (preload_jobs) {
        auto& job = preload_jobs->emplace_back();
        job.graphics_key = sel.graphics_key;
        job.infos = sel.infos;
        job.runtime_infos = sel.runtime_infos;
        job.modules = sel.modules;
        job.fetch_shader = sel.fetch_shader;
        job.graphics_sdata = sdata;
        sel.infos.fill(nullptr);
        sel.modules.fill(nullptr);
        sel.fetch_shader.reset();
        return true;
    }

    it.value() = std::make_unique<GraphicsPipeline>(
        instance, scheduler, desc_heap, profile, sel.graphics_key, *pipeline_cache, sel.infos,
        sel.runtime_infos, sel.fetch_shader, sel.modules, sdata, true);

    sel.infos.fill(nullptr);
    sel.modules.fill(nullptr);
    sel.fetch_shader.reset();

    // bbport: as for compute pipelines, a failed one is left to compile when the game uses it.
    if (!it.value()->IsValid()) {
        graphics_pipelines.erase(sel.graphics_key);
        return false;
    }
    return true;
}

bool PipelineCache::LoadPipelineStage(Serialization::Archive& ar, size_t stage,
                                      const std::vector<u32>* made) {
    auto program = std::make_unique<Program>();
    Shader::StageSpecialization spec{};
    spec.info = &program->info;
    size_t perm_idx{};
    u64 expected_spv{};
    if (!LoadShaderMeta(ar, program->info, sel.fetch_shader, spec, perm_idx, &expected_spv)) {
        return false;
    }

    // lbppc (0.2.1): `made`: code this process just translated for this meta (the shader list in
    // play), used as it is instead of read back from the cache.
    std::vector<u32> spv{};
    if (made) {
        spv = *made;
    } else {
        Storage::DataBase::Instance().Load(
            Storage::BlobType::ShaderBinary,
            Serialization::ShaderBinaryName(program->info.pgm_hash, perm_idx), spv);
    }
    if (spv.empty()) {
        return false;
    }
    // lbppc (#68/#82/#46): code that is not SPIR-V, or not the code its meta was written with (a
    // meta and code from different writes: the write queue cut short at exit, or a pruned half),
    // is refused; the permutation compiles from the game's code in play and is saved again.
    if (CacheVerify() && !made) {
        const auto verdict = CacheIntegrity::Check(expected_spv, spv);
        if (verdict == CacheIntegrity::Verdict::Mismatch ||
            verdict == CacheIntegrity::Verdict::NotSpirv) {
            ++cache_entries_refused;
            if (cache_entries_refused <= 20) {
                std::printf("Pipeline cache: shader %016llx permutation %zu refused (%s): compiled "
                            "in play instead (LBPPC_CACHE_VERIFY=0: load it)\n",
                            (unsigned long long)program->info.pgm_hash, perm_idx,
                            verdict == CacheIntegrity::Verdict::NotSpirv
                                ? "its code is not SPIR-V"
                                : "its code is not the code its metadata was saved with");
            }
            return false;
        }
    }

    // Permutation hash depends on shader variation index. To prevent collisions, we need insert it
    // at the exact position rather than append

    vk::ShaderModule module{};
    std::vector<u32> scaled; // lbppc (#39): ScaleScreenConstants
    const u64 pgm_hash = program->info.pgm_hash;

    auto [it_pgm, new_program] = program_cache.try_emplace(program->info.pgm_hash);
    if (new_program) {
        module = CompileSPV(ScaleScreenConstants(spv, pgm_hash, scaled), instance.GetDevice());
        it_pgm.value() = std::move(program);
    } else {
        const auto& it = std::ranges::find(it_pgm.value()->modules, spec, &Program::Module::spec);
        if (it != it_pgm.value()->modules.end()) {
            // A matching permutation is valid only at its original index. A different index means
            // the store holds entries from more than one cache generation, so this pipeline is
            // left to compile at runtime.
            const auto idx = std::distance(it_pgm.value()->modules.begin(), it);
            if (perm_idx != idx) {
                LOG_WARNING(Render_Vulkan,
                            "Cached permutation {} of {}_{:x} conflicts with index {}, skipping "
                            "preload",
                            perm_idx, program->info.hw_stage, program->info.pgm_hash, idx);
                return false;
            }
            module = it->module;
        } else {
            module = CompileSPV(ScaleScreenConstants(spv, pgm_hash, scaled), instance.GetDevice());
        }
    }
    it_pgm.value()->InsertPermut(module, std::move(spec), perm_idx);
    loaded_perms[CachePairing::PermHash(pgm_hash, perm_idx)] = {pgm_hash, perm_idx};

    sel.infos[stage] = &it_pgm.value()->info;
    sel.modules[stage] = module;

    return true;
}

bool PipelineCache::ListStageReady(u64 perm_hash) const {
    const auto it = loaded_perms.find(perm_hash);
    if (it == loaded_perms.end()) {
        return false;
    }
    const auto program = program_cache.find(it->second.first);
    if (program == program_cache.end()) {
        return false;
    }
    const auto& modules = program.value()->modules;
    const size_t idx = it->second.second;
    return idx < modules.size() && modules[idx].spec.Valid() && modules[idx].module;
}

bool PipelineCache::StageFromProgramCache(u64 perm_hash, size_t stage) {
    const auto it = loaded_perms.find(perm_hash);
    if (it == loaded_perms.end()) {
        return false;
    }
    const auto program = program_cache.find(it->second.first);
    if (program == program_cache.end()) {
        return false;
    }
    const auto& modules = program.value()->modules;
    const size_t idx = it->second.second;
    if (idx >= modules.size() || !modules[idx].spec.Valid() || !modules[idx].module) {
        return false;
    }
    // As LoadPipelineStage leaves the selection for this stage, without reading it from disk.
    sel.infos[stage] = &program.value()->info;
    sel.modules[stage] = modules[idx].module;
    if (!modules[idx].spec.fetch_shader_data.Empty()) {
        sel.fetch_shader = modules[idx].spec.fetch_shader_data;
    }
    return true;
}

// lbppc (A10, #68/#82/#46): the index a new permutation is saved under. It used to be the number
// of permutations this session had (0 for a program the preload did not load: one used only by
// motion-vector pipelines, or with a stage refused or pruned), and the new specialization was
// written over the files of another one: a write cut at exit, a pruned half or a key made for the
// old one then paired metadata and code from different writes. Now an index whose metadata holds
// another specialization, or that a pipeline key on disk names, is never given to a new one.
size_t PipelineCache::ChoosePermIndex(u64 pgm_hash, const Program* program,
                                      const Shader::StageSpecialization& spec, bool& cacheable) {
    auto& storage = Storage::DataBase::Instance();
    // A reader (another game holds the folder) saves nothing, so its indices need no disk check.
    const bool look =
        storage.IsOpened() && storage.IsWriter() && !EmulatorSettings.IsPipelineCacheArchived();
    const auto choice = CachePairing::ChooseIndex(
        [&](size_t i) {
            return program && i < program->modules.size() && program->modules[i].spec.Valid();
        },
        [&](size_t i) {
            const u64 perm_hash = CachePairing::PermHash(pgm_hash, i);
            const bool named_by_key = key_perms.contains(perm_hash);
            if (!look) {
                return CachePairing::Classify(false, false, named_by_key);
            }
            std::vector<u8> blob;
            storage.Load(Storage::BlobType::ShaderMeta, CachePairing::MetaName(perm_hash), blob);
            if (blob.empty()) {
                return CachePairing::Classify(false, false, named_by_key);
            }
            Serialization::Archive ar{std::move(blob)};
            Serialization::Reader meta{ar};
            u32 meta_version{}, binary_version{};
            u64 perm_hash_ar{};
            size_t perm_idx_ar{};
            meta.Read(meta_version);
            meta.Read(binary_version);
            if (meta_version != Serialization::ShaderMetaVersion ||
                binary_version != Serialization::ShaderBinaryVersion) {
                return CachePairing::Slot::Taken;
            }
            meta.Read(perm_hash_ar);
            meta.Read(perm_idx_ar);
            Shader::Info disk_info{};
            Shader::StageSpecialization disk_spec{};
            disk_spec.info = &disk_info;
            disk_spec.Deserialize(ar);
            // operator== indexes the other's lists by this one's sizes: a meta from another
            // shader layout (or damaged) must not be read past its lists.
            const bool same_sizes = disk_spec.buffers.size() == spec.buffers.size() &&
                                    disk_spec.images.size() == spec.images.size() &&
                                    disk_spec.samplers.size() == spec.samplers.size();
            return CachePairing::Classify(
                true, perm_idx_ar == i && same_sizes && disk_spec == spec, named_by_key);
        });
    cacheable = choice.cacheable;
    return choice.index;
}

namespace {

// lbppc: the shader list (tools/shader_list.py and the launcher's sharing write it; format and
// checks: video_core/shader_list.h, scripts/shader_list_format.py). Metadata and keys are cache
// blobs as this build writes them, except that a metadata blob has no SRT walker (x86 code the
// recompiler made from the shader's code): it ends with the SRT info, walker size 0. The shaders'
// code, and the walkers made from it, come from the player's files.
using ShaderLocation = ShaderList::Location;

std::vector<u8> ReadWholeFile(const std::filesystem::path& path) {
    std::ifstream in{path, std::ios::binary};
    if (!in) {
        return {};
    }
    in.seekg(0, std::ios::end);
    std::vector<u8> data(size_t(in.tellg()));
    in.seekg(0);
    in.read(reinterpret_cast<char*>(data.data()), std::streamsize(data.size()));
    return in ? data : std::vector<u8>{};
}

// LittleBigPlanet resources are zlib streams after a small header: every stream found, unpacked
// and joined (as tools/shader_list.py does, so the offsets it records match).
std::vector<u8> UnpackResource(const std::vector<u8>& data) {
    std::vector<u8> out;
    size_t i = 0;
    std::vector<u8> chunk;
    while (i + 2 <= data.size()) {
        const u8* found = nullptr;
        for (size_t j = i; j + 1 < data.size(); ++j) {
            if (data[j] == 0x78 && data[j + 1] == 0xda) {
                found = &data[j];
                i = j;
                break;
            }
        }
        if (!found) {
            break;
        }
        mz_stream s{};
        if (mz_inflateInit(&s) != MZ_OK) {
            break;
        }
        s.next_in = found;
        s.avail_in = mz_uint32(data.size() - i);
        chunk.clear();
        int status = MZ_OK;
        u8 buffer[65536];
        while (status == MZ_OK) {
            s.next_out = buffer;
            s.avail_out = sizeof(buffer);
            status = mz_inflate(&s, MZ_NO_FLUSH);
            chunk.insert(chunk.end(), buffer, buffer + (sizeof(buffer) - s.avail_out));
            if (status == MZ_BUF_ERROR && s.avail_in == 0) {
                break; // the data ends inside the stream: keep what it gave
            }
        }
        const size_t used = s.total_in;
        mz_inflateEnd(&s);
        if (status == MZ_STREAM_END || (status == MZ_BUF_ERROR && s.avail_in == 0)) {
            out.insert(out.end(), chunk.begin(), chunk.end());
            if (status != MZ_STREAM_END) {
                break;
            }
            i += used;
        } else {
            ++i; // not a stream after all
        }
    }
    return out;
}

/// The player's game files, read as the shaders are needed: archive tables, unpacked resources.
class GameFiles {
public:
    /// `update`: the 1.28 update's own folder (empty when it is in the game's): its files replace the game's.
    GameFiles(std::filesystem::path game_, std::filesystem::path update_)
        : game{std::move(game_)}, update{std::move(update_)} {}

    /// The bytes that hold a shader: the unpacked resource, or the whole file. Null if missing.
    const std::vector<u8>* Source(const ShaderLocation& where) {
        const bool raw = std::all_of(where.sha1.begin(), where.sha1.end(), [](u8 b) { return !b; });
        std::string id = where.file;
        if (!raw) {
            id.append(reinterpret_cast<const char*>(where.sha1.data()), where.sha1.size());
        }
        if (const auto it = sources.find(id); it != sources.end()) {
            return it->second.empty() ? nullptr : &it->second;
        }
        auto& slot = sources[id];
        if (raw) {
            slot = ReadWholeFile(Path(where.file));
        } else if (const auto entry = FindResource(where.file, where.sha1)) {
            std::vector<u8> packed(entry->second);
            std::ifstream in{Path(where.file), std::ios::binary};
            in.seekg(std::streamoff(entry->first));
            in.read(reinterpret_cast<char*>(packed.data()), std::streamsize(packed.size()));
            if (in) {
                slot = UnpackResource(packed);
            }
        }
        if (sources.size() > 64 && !raw) {
            Trim(id);
        }
        return slot.empty() ? nullptr : &slot;
    }

private:
    using Sha1 = std::array<u8, 20>;
    struct Sha1Hash {
        size_t operator()(const Sha1& s) const {
            size_t h;
            std::memcpy(&h, s.data(), sizeof(h));
            return h;
        }
    };
    using Table = std::unordered_map<Sha1, std::pair<u64, u32>, Sha1Hash>;

    std::optional<std::pair<u64, u32>> FindResource(const std::string& file, const Sha1& sha1) {
        auto [it, is_new] = tables.try_emplace(file);
        if (is_new) {
            // The table is at the end: n entries of SHA-1, offset and size (big-endian), then n
            // and "FARC".
            std::ifstream in{Path(file), std::ios::binary};
            in.seekg(0, std::ios::end);
            const auto size = u64(in.tellg());
            u8 tail[8];
            if (size >= 8 && in.seekg(std::streamoff(size - 8)) &&
                in.read(reinterpret_cast<char*>(tail), 8) && std::memcmp(tail + 4, "FARC", 4) == 0) {
                const u32 n = u32(tail[0]) << 24 | u32(tail[1]) << 16 | u32(tail[2]) << 8 | tail[3];
                if (u64(n) * 28 + 8 <= size) {
                    std::vector<u8> table(size_t(n) * 28);
                    in.seekg(std::streamoff(size - 8 - table.size()));
                    in.read(reinterpret_cast<char*>(table.data()), std::streamsize(table.size()));
                    const auto be = [](const u8* b) {
                        return u32(b[0]) << 24 | u32(b[1]) << 16 | u32(b[2]) << 8 | b[3];
                    };
                    for (u32 k = 0; in && k < n; ++k) {
                        const u8* e = &table[size_t(k) * 28];
                        Sha1 key;
                        std::memcpy(key.data(), e, 20);
                        it->second[key] = {be(e + 20), be(e + 24)};
                    }
                }
            }
        }
        const auto found = it->second.find(sha1);
        if (found == it->second.end()) {
            return std::nullopt;
        }
        return found->second;
    }

    void Trim(const std::string& keep) {
        // Shaders are listed by resource, so a resource is rarely needed again once passed.
        for (auto it = sources.begin(); it != sources.end();) {
            it = it->first != keep && it->first.size() > 20 ? sources.erase(it) : std::next(it);
        }
    }

    /// Where a game file is read from, as the game reads it: the update's copy, else the game's.
    std::filesystem::path Path(const std::string& file) const {
        std::error_code error;
        if (!update.empty() && std::filesystem::is_regular_file(update / file, error)) {
            return update / file;
        }
        return game / file;
    }

    std::filesystem::path game, update;
    std::unordered_map<std::string, Table> tables;
    std::unordered_map<std::string, std::vector<u8>> sources;
};

/// A shader's code from the bytes holding it: its footer ("OrbShdr", the program hash at +16)
/// at the recorded offset, or found by the hash; the code starts (length/8 - 1 in its first
/// instruction, s_mov_b32 vcc_hi) that far before the footer.
std::vector<u32> ShaderCode(const std::vector<u8>& data, u32 footer_at, u64 hash) {
    const auto footer_ok = [&](size_t at) {
        u64 h;
        return at + 24 <= data.size() && std::memcmp(&data[at], "OrbShdr", 7) == 0 &&
               (std::memcpy(&h, &data[at + 16], 8), h == hash);
    };
    size_t footer = footer_at;
    if (!footer_ok(footer)) {
        static constexpr std::string_view sig{"OrbShdr"};
        footer = SIZE_MAX;
        for (auto it = std::search(data.begin(), data.end(), sig.begin(), sig.end());
             it != data.end(); it = std::search(it + 1, data.end(), sig.begin(), sig.end())) {
            if (footer_ok(size_t(it - data.begin()))) {
                footer = size_t(it - data.begin());
                break;
            }
        }
        if (footer == SIZE_MAX) {
            return {};
        }
    }
    for (size_t length = 8; length <= footer && length <= (4u << 20); length += 8) {
        u32 head[2];
        std::memcpy(head, &data[footer - length], 8);
        if (head[0] == 0xBEEB03FF && (u64(head[1]) + 1) * 8 == length) {
            // The code is the footer's length (as GetParams takes it in play); what follows it,
            // up to the footer, is other data.
            u32 bits;
            std::memcpy(&bits, &data[footer + 8], 4);
            const size_t code_bytes = bits >> 8;
            if (code_bytes == 0 || code_bytes > length || code_bytes % 4) {
                return {};
            }
            std::vector<u32> code(code_bytes / 4);
            std::memcpy(code.data(), &data[footer - length], code_bytes);
            return code;
        }
    }
    return {};
}

/// The persistent part of an Info as Info::Serialize writes it (its fields, padding and unused
/// resource slots zero).
std::vector<u8> PersistentBytes(const Shader::Info& info) {
    Serialization::Archive ar;
    info.Serialize(ar);
    auto bytes = ar.TakeOff();
    bytes.resize(sizeof(Shader::InfoPersistent));
    return bytes;
}

/// Whether a translation from the player's own code found the shader as recorded: the same
/// resources at the same places, the same stage and flags, byte for byte. Lists come from other
/// players: the recorded Info's resources are what the pipeline binds at every draw (their
/// indices read the user data), so only a translation that gives the very same is kept, and the
/// game's own Info is what goes into the cache. (Before 0.2.1 only the counts were compared; the
/// resources' padding then differed between translations. Info::Serialize clears it now.)
bool SameInfo(const Shader::Info& a, const Shader::Info& b) {
    return a.srt_info.flattened_bufsize_dw == b.srt_info.flattened_bufsize_dw &&
           PersistentBytes(a) == PersistentBytes(b);
}

/// The shader build's checks on a list (video_core/shader_list.h) with what only the game knows.
ShaderList::Expect ListExpect() {
    ShaderList::Expect expect{};
    expect.meta_version = Serialization::ShaderMetaVersion;
    expect.binary_version = Serialization::ShaderBinaryVersion;
    expect.key_version = Serialization::PipelineKeyVersion;
    expect.build = BB_SHADER_BUILD;
    expect.has_color_format = [](u32 data_format, u32 num_format) {
        // As LiverpoolToVK::SurfaceFormat finds one (it asserts when none): the pair's own, its
        // same-size fallbacks, or the invalid format (no attachment).
        using namespace LiverpoolToVK;
        const auto data = AmdGpu::DataFormat(data_format);
        if (data == AmdGpu::DataFormat::FormatInvalid) {
            return true;
        }
        for (const auto num : {AmdGpu::NumberFormat(num_format), AmdGpu::NumberFormat::Uint,
                               AmdGpu::NumberFormat::Unorm, AmdGpu::NumberFormat::Float}) {
            if (TrySurfaceFormat(data, num) != vk::Format::eUndefined) {
                return true;
            }
        }
        return false;
    };
    expect.key_hash = [](const void* key, size_t size) -> u64 { return XXH3_64bits(key, size); };
    return expect;
}

// A metadata blob ends with its SRT info (and the walker's code, walker_func_size bytes).
constexpr size_t SrtBytes = sizeof(Shader::PersistentSrtInfo);
constexpr size_t SrtSizeAt = offsetof(Shader::PersistentSrtInfo, walker_func_size);

/// A list's metadata with the SRT info (and walker) of the player's translation: as the cache
/// holds it (before the code check's trailer).
std::vector<u8> WithSrt(const std::vector<u8>& blob, const Shader::PersistentSrtInfo& srt) {
    Serialization::Archive ar;
    srt.Serialize(ar);
    const auto tail = ar.TakeOff();
    std::vector<u8> out(blob.begin(), blob.end() - SrtBytes);
    out.insert(out.end(), tail.begin(), tail.end());
    return out;
}

/// Whether a meta in the cache is the list's (walker-free) blob with a walker and the code
/// check's trailer: the one an earlier start saved from the list.
bool SameAsListed(const std::vector<u8>& have, const std::vector<u8>& blob) {
    const size_t prefix = blob.size() - SrtBytes;
    if (have.size() < blob.size() + CacheIntegrity::TrailerSize ||
        !std::equal(blob.begin(), blob.begin() + prefix, have.begin())) {
        return false;
    }
    u64 walker_size;
    u32 flat_have, flat_listed;
    std::memcpy(&walker_size, have.data() + prefix + SrtSizeAt, sizeof(walker_size));
    constexpr size_t flat_at = offsetof(Shader::PersistentSrtInfo, flattened_bufsize_dw);
    std::memcpy(&flat_have, have.data() + prefix + flat_at, sizeof(flat_have));
    std::memcpy(&flat_listed, blob.data() + prefix + flat_at, sizeof(flat_listed));
    return flat_have == flat_listed &&
           have.size() == blob.size() + walker_size + CacheIntegrity::TrailerSize;
}

/// The code check's hash in a cache meta's trailer (0: none).
u64 TrailerHash(const std::vector<u8>& meta) {
    return meta.size() >= CacheIntegrity::TrailerSize
               ? CacheIntegrity::ParseTrailer(meta.data() + meta.size() -
                                                  CacheIntegrity::TrailerSize,
                                              CacheIntegrity::TrailerSize)
               : 0;
}

} // namespace

std::vector<u32> PipelineCache::TranslateRecorded(std::span<const u32> code,
                                                 Shader::Info& recorded,
                                                 Shader::StageSpecialization& spec,
                                                 const Shader::Gcn::RecordedSharps* sharps) {
    // Only the stages whose translation reads nothing else from the game's memory (a geometry
    // shader reads its copy shader there, its export stage the ring setup): the rest compile in
    // play as before.
    if (recorded.hw_stage != Shader::HwStage::Vertex &&
        recorded.hw_stage != Shader::HwStage::Fragment &&
        recorded.hw_stage != Shader::HwStage::Compute) {
        return {};
    }
    // A vertex shader reads its attributes' V#s from the game's memory: only as recorded.
    if (!spec.fetch_shader_data.attributes.empty() && !sharps) {
        return {};
    }
    // The user data and resource descriptors as recorded (the flattened buffer starts with the
    // user data); pointers in them are not followed (fetch shader and walk replaced).
    std::array<u32, Shader::ShaderParams::NumShaderUserData> user_data{};
    std::copy_n(recorded.flattened_ud_buf.begin(),
                std::min(recorded.flattened_ud_buf.size(), user_data.size()), user_data.begin());
    const Shader::ShaderParams params{.user_data = user_data, .code = code,
                                      .hash = recorded.pgm_hash};
    Shader::Info info{recorded.hw_stage, recorded.sw_stage, params};
    auto runtime_info = spec.runtime_info;
    auto binding = spec.start;
    const auto recorded_fetch = Shader::Gcn::AsOptional(spec.fetch_shader_data);
    Shader::Gcn::g_fetch_shader_override = &recorded_fetch;
    Shader::Info::offline_flat_buf = &recorded.flattened_ud_buf;
    Shader::Gcn::g_attrib_sharp_override = sharps;
    std::vector<u32> spv;
    const char* differs = nullptr;
    {
        const auto program = Shader::TranslateProgram(code, pools, info, runtime_info, profile);
        spv = Shader::Backend::SPIRV::EmitSPIRV(profile, runtime_info, program, binding);
    }
    if (!spv.empty() && !SameInfo(info, recorded)) {
        differs = "other resources";
    } else if (!spv.empty()) {
        // lbppc (0.2.1): the specialization as the game makes it at a draw, from this
        // translation's resources and the recorded descriptors. Another one (a list's lists or
        // bindings that its descriptors do not give) would put this code under a specialization
        // it was not made for.
        info.RefreshFlatBuf();
        const Shader::StageSpecialization local{info, spec.runtime_info, profile, spec.start};
        // (Sizes first: operator== indexes the other's lists by its own sizes.)
        if (local.buffers.size() != spec.buffers.size() ||
            local.images.size() != spec.images.size() ||
            local.samplers.size() != spec.samplers.size() ||
            local.vs_attribs.size() != spec.vs_attribs.size() || !(local == spec)) {
            differs = "another specialization";
        }
    }
    Shader::Info::offline_flat_buf = nullptr;
    Shader::Gcn::g_fetch_shader_override = nullptr;
    Shader::Gcn::g_attrib_sharp_override = nullptr;
    if (differs) {
        static const bool keep_all = [] {
            const char* env = std::getenv("BB_SHADER_LIST_DEBUG");
            return env && env[0] == '1';
        }();
        static u32 said = 0;
        if (++said <= 20 || keep_all) {
            std::printf("Shaders: %#018llx translated with %s than recorded%s\n",
                        static_cast<unsigned long long>(recorded.pgm_hash), differs,
                        keep_all ? " (kept: BB_SHADER_LIST_DEBUG)" : "");
        }
        if (!keep_all) {
            spv.clear();
        }
    }
    if (!spv.empty()) {
        // The list has no walker: the one this translation made goes with the code (WithSrt).
        recorded.srt_info = info.srt_info;
    }
    return spv;
}

/// The list a start uses: the first of BB_SHADER_LIST's that is for this build and passes its
/// checks (a newer one the launcher downloaded comes before the one shipped in the package).
struct PipelineCache::ListChoice {
    std::string path;
    u64 fingerprint = 0;
    std::optional<ShaderList::Parsed> list;
};

namespace {

/// Where the list's own state is kept: beside the cache folders (user/cache/), so clearing a
/// cache keeps it.
std::filesystem::path ListStateDir() {
    return Storage::DataBase::Instance().DriverCachePath().parent_path().parent_path();
}

std::set<u64> RefusedLists() {
    std::set<u64> out;
    std::ifstream in{ListStateDir() / "shader_list_refused.txt"};
    std::string line;
    while (std::getline(in, line) && out.size() < 4096) {
        u64 fp = 0;
        if (std::sscanf(line.c_str(), "%" SCNx64, &fp) == 1) {
            out.insert(fp);
        }
    }
    return out;
}

/// A list file's bytes, if it is no larger than any list.
std::vector<u8> ReadListFile(const std::filesystem::path& path) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec || size > ShaderList::MaxListBytes) {
        return {};
    }
    return ReadWholeFile(path);
}

/// A list's key with the tessellation helpers of a rect or quad list made here (the game's own
/// generator, from the listed fragment stage's runtime info), never the list's SPIR-V.
std::vector<u8> ListKeyForCache(const std::vector<u8>& blob,
                                const std::unordered_map<u64, ShaderList::MetaFacts>& facts,
                                u32* remade_differently) {
    Serialization::Archive ar{std::vector<u8>(blob)};
    Serialization::Reader header{ar};
    u32 version{}, is_compute{};
    header.Read(version);
    header.Read(is_compute);
    if (is_compute) {
        return blob;
    }
    GraphicsPipelineKey key{};
    key.Deserialize(ar);
    GraphicsPipeline::SerializationSupport sdata{};
    sdata.Deserialize(ar);
    if (!sdata.tcs.empty() || !sdata.tes.empty()) {
        using Shader::Backend::SPIRV::AuxShaderType;
        Shader::HwFragmentRuntimeInfo fs_info{};
        fs_info.num_samples = 1;
        const u64 fragment = key.stage_hashes[u32(Shader::SwStage::Fragment)];
        if (const auto it = facts.find(fragment); fragment && it != facts.end()) {
            fs_info = it->second.runtime.hw.fs;
        }
        const bool quad = key.prim_type == AmdGpu::PrimitiveType::QuadList;
        auto tcs = sdata.tcs.empty() ? std::vector<u32>{}
                                     : Shader::Backend::SPIRV::EmitAuxilaryTessShader(
                                           quad ? AuxShaderType::QuadListTCS
                                                : AuxShaderType::RectListTCS,
                                           fs_info);
        auto tes = sdata.tes.empty() ? std::vector<u32>{}
                                     : Shader::Backend::SPIRV::EmitAuxilaryTessShader(
                                           AuxShaderType::PassthroughTES, fs_info);
        if (remade_differently && (tcs != sdata.tcs || tes != sdata.tes)) {
            ++*remade_differently;
        }
        sdata.tcs = std::move(tcs);
        sdata.tes = std::move(tes);
    }
    Serialization::Archive out{};
    Serialization::Writer writer{out};
    writer.Write(version);
    writer.Write(is_compute);
    key.Serialize(out);
    sdata.Serialize(out);
    auto bytes = out.TakeOff();
    // (The writer leaves zero slack after the last write: Archive::Grow.) Keys are read in order
    // and never to their end, so the slack is harmless, but the list's own length is kept.
    return bytes;
}

} // namespace

void PipelineCache::ListGuardAtStart() {
    // A guard file from the last start: it ended (crashed, or was ended) while a list's entries
    // were being translated or built, or while the preload built the cache. One such start is a
    // strike; two in a row (the same phase, the same list) and the list is not used again, and
    // after a preload the cache is rebuilt (it may hold the pipeline that ends the game).
    const auto dir = ListStateDir();
    std::error_code ec;
    const auto guard = dir / "shader_list_guard.txt";
    const auto strikes_file = dir / "shader_list_strikes.txt";
    if (!std::filesystem::exists(guard, ec)) {
        std::filesystem::remove(strikes_file, ec); // a clean start: strikes are in a row only
        return;
    }
    char phase[16]{};
    u64 fp = 0;
    {
        std::ifstream in{guard};
        std::string line;
        std::getline(in, line);
        std::sscanf(line.c_str(), "%15s %" SCNx64, phase, &fp);
    }
    std::filesystem::remove(guard, ec);
    char last_phase[16]{};
    u64 last_fp = 0;
    u32 strikes = 0;
    {
        std::ifstream in{strikes_file};
        std::string line;
        std::getline(in, line);
        std::sscanf(line.c_str(), "%15s %" SCNx64 " %u", last_phase, &last_fp, &strikes);
    }
    strikes = (std::strcmp(phase, last_phase) == 0 && fp == last_fp) ? strikes + 1 : 1;
    std::printf("Shaders: the last start ended while %s (shader list %016llx): strike %u of 2\n",
                std::strcmp(phase, "preload") == 0 ? "the cache's pipelines were built"
                                                   : "the shader list's entries were prepared",
                (unsigned long long)fp, strikes);
    if (strikes < 2) {
        std::ofstream out{strikes_file, std::ios::trunc};
        out << fmt::format("{} {:016x} {}\n", phase, fp, strikes);
        return;
    }
    std::filesystem::remove(strikes_file, ec);
    if (fp) {
        std::ofstream out{dir / "shader_list_refused.txt", std::ios::app};
        out << fmt::format("{:016x}\n", fp);
        std::printf("Shaders: shader list %016llx is not used again (the game ended twice while "
                    "preparing it)\n",
                    (unsigned long long)fp);
    }
    if (std::strcmp(phase, "preload") == 0) {
        std::printf("Pipeline cache: the game ended twice while building it: rebuilt\n");
        Storage::DataBase::Instance().Clear();
    }
}

void PipelineCache::ListGuard(const char* phase, bool on) {
    if (on == list_guard_on || !Storage::DataBase::Instance().IsWriter() ||
        EmulatorSettings.IsPipelineCacheArchived()) {
        return;
    }
    list_guard_on = on;
    std::error_code ec;
    const auto guard = ListStateDir() / "shader_list_guard.txt";
    if (on) {
        std::ofstream out{guard, std::ios::trunc};
        out << fmt::format("{} {:016x}\n", phase, list_fingerprint);
    } else {
        std::filesystem::remove(guard, ec);
    }
}

void PipelineCache::InstallShaderList(ListChoice& choice) {
    const char* list_env = std::getenv("BB_SHADER_LIST");
    const char* app0 = std::getenv("BB_APP0");
    if (!list_env || !*list_env || !app0 || !*app0) {
        return;
    }
    if (!Storage::DataBase::Instance().IsWriter()) {
        return; // another game holds the cache folder: nothing here would be saved
    }
#ifdef _WIN32
    constexpr char separator = ';';
#else
    constexpr char separator = ':';
#endif
    const auto refused = RefusedLists();
    const auto expect = ListExpect();
    std::vector<u8> data;
    for (std::string_view rest{list_env}; !rest.empty() && !choice.list;) {
        const size_t cut = rest.find(separator);
        const std::string path{rest.substr(0, cut)};
        rest = cut == std::string_view::npos ? std::string_view{} : rest.substr(cut + 1);
        if (path.empty()) {
            continue;
        }
        data = ReadListFile(path);
        if (data.empty()) {
            std::printf("Shaders: no shader list at %s\n", path.c_str());
            continue;
        }
        const u64 fp = ShaderList::Fingerprint(data);
        // A list is for the shader build that recorded it: another build's recompiler may
        // describe the same shaders otherwise (as a cache from another build is rebuilt, WarmUp).
        const auto list_build = ShaderList::HeaderBuild(data);
        if (list_build != BB_SHADER_BUILD) {
            std::printf("Shaders: the shader list %s is for shader build %s, this is %s: not "
                        "used\n",
                        path.c_str(), list_build.empty() ? "(none)" : list_build.c_str(),
                        BB_SHADER_BUILD);
            continue;
        }
        if (refused.contains(fp)) {
            std::printf("Shaders: the shader list %s (%016llx) ended the game twice: not used\n",
                        path.c_str(), (unsigned long long)fp);
            continue;
        }
        std::string why;
        auto parsed = ShaderList::Parse(data, expect, why);
        if (!parsed) {
            std::printf("Shaders: the shader list %s is not used: %s\n", path.c_str(), why.c_str());
            continue;
        }
        if (parsed->left_out) {
            std::printf("Shaders: %u entries of the shader list %s left out (the first: %s)\n",
                        parsed->left_out, path.c_str(), parsed->first_left_out.c_str());
        }
        choice.path = path;
        choice.fingerprint = fp;
        choice.list = std::move(parsed);
    }
    if (!choice.list) {
        return;
    }
    list_fingerprint = choice.fingerprint;
    ListGuard("preload", true);
    auto& list = *choice.list;
    std::printf("Shaders: shader list %s (%016llx): %zu shaders, %zu pipelines\n",
                choice.path.c_str(), (unsigned long long)choice.fingerprint, list.metas.size(),
                list.keys.size());
    // Done once per list when everything in it was prepared; its fingerprint is kept beside the
    // cache's profile (a new GPU or driver clears the cache, this mark with it).
    const std::string mark = fmt::format("{:016x}", choice.fingerprint);
    std::vector<u8> installed{};
    Storage::DataBase::Instance().Load(Storage::BlobType::ShaderProfile, "shader_list", installed);
    if (std::string(installed.begin(), installed.end()) == mark) {
        return;
    }
    std::unordered_map<u64, ShaderLocation> where;
    for (auto& [hash, location] : list.locations) {
        where.emplace(hash, std::move(location));
    }
    list_sharps = std::move(list.sharps);
    // The code of programs the game makes in memory, kept the first time it used them (beside
    // the cache files, so a rebuilt cache keeps it).
    list_code_dir = Storage::DataBase::Instance().DriverCachePath().parent_path() / "code";

    // Shaders: in list order (grouped by resource), each translated from the player's files.
    const auto start = std::chrono::steady_clock::now();
    const char* app0_update = std::getenv("BB_APP0_UPDATE");
    GameFiles files{app0, app0_update ? app0_update : ""};
    u32 done = 0, translated = 0, present = 0, waiting = 0, different = 0;
    auto& metas = list.metas;
    const size_t step = std::max<size_t>(metas.size() / 50, 16);
    std::printf("Shaders: preparing %u of %zu\n", 0u, metas.size());
    std::fflush(stdout);
    for (auto& [name, blob] : metas) {
        if (++done % step == 0) {
            std::printf("Shaders: preparing %u of %zu\n", done, metas.size());
            std::fflush(stdout);
        }
        Shader::Info recorded{};
        std::optional<Shader::Gcn::FetchShaderData> fetch{};
        Shader::StageSpecialization spec{};
        spec.info = &recorded;
        size_t perm_idx{};
        u64 perm_hash{};
        std::memcpy(&perm_hash, blob.data() + 8, 8); // after the meta and binary versions
        {
            // (Checked field by field by ShaderList::Parse: the reader cannot run past it.)
            Serialization::Archive ar{std::vector<u8>(blob)};
            if (!LoadShaderMeta(ar, recorded, fetch, spec, perm_idx)) {
                continue; // motion-vector shaders, built in play
            }
        }
        const auto spv_name = Serialization::ShaderBinaryName(recorded.pgm_hash, perm_idx);
        std::vector<u8> have_meta, have_spv;
        Storage::DataBase::Instance().Load(Storage::BlobType::ShaderMeta, name, have_meta);
        Storage::DataBase::Instance().Load(Storage::BlobType::ShaderBinary, spv_name, have_spv);
        // (A meta an earlier start saved from the list is the list's blob with the translation's
        // walker and the code check's trailer.)
        const bool same_as_listed = SameAsListed(have_meta, blob) && TrailerHash(have_meta) != 0;
        if (!have_meta.empty() && !same_as_listed) {
            continue; // the cache has its own permutation by this name: not mixed with the list
        }
        // What the preload and InstallListedProgram load for it: the list's blob until it is
        // translated, then the cache's meta (with its walker).
        auto& listed = list_metas[recorded.pgm_hash].emplace_back(blob);
        // A10: "already cached" only when the code on disk is the code that meta was saved with.
        // Code alone (its meta lost at exit or pruned) or another write's code was taken for this
        // permutation's and loaded with the list's meta, which has no trailer to refuse it.
        bool cached = false;
        if (same_as_listed && !have_spv.empty() && have_spv.size() % 4 == 0) {
            std::vector<u32> words(have_spv.size() / 4);
            std::memcpy(words.data(), have_spv.data(), have_spv.size());
            cached = CacheIntegrity::Check(TrailerHash(have_meta), words) ==
                     CacheIntegrity::Verdict::Match;
        }
        if (cached) {
            listed = have_meta;
            list_ready.insert(perm_hash); // this cache already has it
            // Into the program cache now (as the preload loads cached programs): the list's
            // pipelines are set up in play from there, never from disk (ListStageReady).
            Serialization::Archive load{std::vector<u8>(have_meta)};
            LoadPipelineStage(load, 0);
            ++present;
            continue;
        }
        const auto location = where.find(recorded.pgm_hash);
        const std::vector<u8>* source =
            location != where.end() ? files.Source(location->second) : nullptr;
        auto code = source ? ShaderCode(*source, location->second.footer, recorded.pgm_hash)
                           : std::vector<u32>{};
        if (code.empty()) {
            const auto kept =
                ReadWholeFile(list_code_dir / fmt::format("{:016x}.bin", recorded.pgm_hash));
            code.resize(kept.size() / 4);
            std::memcpy(code.data(), kept.data(), code.size() * 4);
        }
        if (code.empty()) {
            ++waiting; // made by the game in memory: prepared when it first uses it
            continue;
        }
        const auto sharps = list_sharps.find(perm_hash);
        auto spv = TranslateRecorded(code, recorded, spec,
                                     sharps != list_sharps.end() ? &sharps->second : nullptr);
        if (spv.empty()) {
            ++different;
            continue;
        }
        // lbppc (#68): with this translation's walker and the code check's trailer.
        auto meta_out = WithSrt(blob, recorded.srt_info);
        CacheIntegrity::AppendTrailer(meta_out, CacheIntegrity::SpirvHash(spv));
        listed = meta_out;
        {
            // Into the program cache now, from the code just made (see above).
            Serialization::Archive load{std::vector<u8>(meta_out)};
            LoadPipelineStage(load, 0, &spv);
        }
        Storage::DataBase::Instance().SavePair(spv_name, std::move(spv), name, std::move(meta_out));
        list_ready.insert(perm_hash);
        ++translated;
    }
    std::printf("Shaders: preparing %zu of %zu\n", metas.size(), metas.size());

    // Pipelines whose every stage is ready go in the cache (the preload builds them); the rest
    // wait for their programs.
    u32 pipelines = 0, remade = 0;
    for (auto& [name, raw] : list.keys) {
        auto blob = ListKeyForCache(raw, list.facts, &remade);
        Serialization::Archive ar{std::vector<u8>(blob)};
        Serialization::Reader pldata{ar};
        u32 version{}, is_compute{};
        pldata.Read(version);
        pldata.Read(is_compute);
        bool complete = true;
        if (is_compute) {
            ComputePipelineKey key{};
            key.Deserialize(ar);
            complete = list_ready.contains(key.value);
        } else {
            GraphicsPipelineKey key{};
            key.Deserialize(ar);
            for (const auto hash : key.stage_hashes) {
                complete &= !hash || list_ready.contains(hash);
            }
        }
        if (complete) {
            Storage::DataBase::Instance().Save(Storage::BlobType::PipelineKey, name,
                                               std::move(blob));
            ++pipelines;
        } else if (!is_compute) {
            list_keys.push_back(std::move(blob));
        }
    }
    if (list_keys.empty() && waiting == 0) {
        Storage::DataBase::Instance().Save(Storage::BlobType::ShaderProfile, "shader_list",
                                           std::vector<u8>(mark.begin(), mark.end()));
    }
    Storage::DataBase::Instance().Flush();
    std::printf("Shaders: list prepared in %.1f s: %u shaders translated from the game files, %u "
                "already cached, %u waiting for the game, %u not as recorded; %u of %zu "
                "pipelines ready, %zu waiting%s\n",
                std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(),
                translated, present, waiting, different, pipelines, list.keys.size(),
                list_keys.size(),
                remade ? fmt::format(" ({} tessellation helpers made again differently)", remade)
                             .c_str()
                       : "");
    std::fflush(stdout);
}

namespace {
// lbppc (0.2.1): the in-play part of the shader list, at most this much per 33 ms (one game
// frame). 0.2.0-beta3 translated every listed permutation of a program at its first use: ~60
// programs first used in the frame that reaches the Pod made it 400-750 ms long, longer than
// without a list. Now a program's permutations are translated a few per frame (their indices
// reserved at once), and a draw that needs one not yet made compiles it as without a list.
constexpr auto ListTranslateBudget = std::chrono::milliseconds(4);
u64 list_window = ~u64{0}; // the guest frame the budget below is for
std::chrono::steady_clock::duration list_spent{};
} // namespace

void PipelineCache::InstallListedProgram(const Shader::ShaderParams& params) {
    if (!Storage::DataBase::Instance().IsWriter()) {
        return;
    }
    const auto it = list_metas.find(params.hash);
    if (it == list_metas.end()) {
        return;
    }
    ListedProgram program{params.hash, std::vector<u32>(params.code.begin(), params.code.end()),
                          std::move(it->second)};
    list_metas.erase(it);
    // Their indices are the list's from now on (ChoosePermIndex gives play's own permutations
    // others), whenever their turn to be translated comes.
    for (const auto& blob : program.blobs) {
        u64 perm_hash{};
        std::memcpy(&perm_hash, blob.data() + 8, 8);
        key_perms.insert(perm_hash);
    }
    program.first_used = std::chrono::steady_clock::now();
    list_programs.push_front(std::move(program)); // the one in use first
    TranslateListedPrograms();
}

void PipelineCache::TranslateListedPrograms() {
    using Clock = std::chrono::steady_clock;
    const auto start = Clock::now();
    if (guest_frame != list_window) {
        list_window = guest_frame;
        list_spent = {};
    }
    if (list_programs.empty() || list_spent >= ListTranslateBudget) {
        list_build_pending |= !list_programs.empty();
        return;
    }
    ListGuard("play", true); // (ListGuardAtStart: a list's entry that ends the game)
    // The selection is half made for the draw that met this program: kept as it is.
    const auto infos = sel.infos;
    const auto modules = sel.modules;
    const auto fetch_shader = sel.fetch_shader;
    bool loaded_any = false;
    while (!list_programs.empty() && list_spent + (Clock::now() - start) < ListTranslateBudget) {
        auto& program = list_programs.front();
        if (program.next < program.blobs.size()) {
            auto& blob = program.blobs[program.next++];
            u64 perm_hash{};
            std::memcpy(&perm_hash, blob.data() + 8, 8);
            std::vector<u32> made; // this translation's code, loaded without reading it back
            if (!list_ready.contains(perm_hash)) {
                Shader::Info recorded{};
                std::optional<Shader::Gcn::FetchShaderData> fetch{};
                Shader::StageSpecialization spec{};
                spec.info = &recorded;
                size_t perm_idx{};
                Serialization::Archive ar{std::vector<u8>(blob)};
                if (!LoadShaderMeta(ar, recorded, fetch, spec, perm_idx)) {
                    continue;
                }
                // Play already compiled this specialization (it waited for the budget): the
                // list's copy would be the same code at another index, refused when loaded.
                if (const auto it = program_cache.find(program.hash); it != program_cache.end()) {
                    const auto& mods = it.value()->modules;
                    const bool same_sizes = [&] {
                        for (const auto& m : mods) {
                            if (m.spec.Valid() && m.spec.buffers.size() == spec.buffers.size() &&
                                m.spec.images.size() == spec.images.size() &&
                                m.spec.samplers.size() == spec.samplers.size() && m.spec == spec) {
                                return true;
                            }
                        }
                        return false;
                    }();
                    if (same_sizes) {
                        ++program.skipped;
                        continue;
                    }
                }
                const auto sharps = list_sharps.find(perm_hash);
                auto spv = TranslateRecorded(program.code, recorded, spec,
                                             sharps != list_sharps.end() ? &sharps->second : nullptr);
                if (spv.empty()) {
                    continue;
                }
                // lbppc (#68): with this translation's walker and the code check's trailer.
                auto meta_out = WithSrt(blob, recorded.srt_info);
                CacheIntegrity::AppendTrailer(meta_out, CacheIntegrity::SpirvHash(spv));
                blob = meta_out;
                made = spv;
                // Written in the background, never waited for here: a Flush in play waits for
                // every write queued before it, the game's own too (a cold start's first level:
                // a 943 ms frame, 750 ms of it waiting).
                Storage::DataBase::Instance().SavePair(
                    Serialization::ShaderBinaryName(recorded.pgm_hash, perm_idx), std::move(spv),
                    CachePairing::MetaName(perm_hash), std::move(meta_out));
                list_ready.insert(perm_hash);
                ++program.translated;
            }
            // Into the program cache at its recorded index, as the preload puts them.
            std::unique_lock lk{programs_mutex};
            Serialization::Archive ar{std::vector<u8>(blob)};
            if (LoadPipelineStage(ar, 0, made.empty() ? nullptr : &made)) {
                ++program.loaded;
                loaded_any = true;
            }
            continue;
        }
        if (program.translated && !list_code_dir.empty()) {
            // For later starts (and a rebuilt cache): this program prepared before play.
            std::error_code ec;
            std::filesystem::create_directories(list_code_dir, ec);
            std::ofstream out{list_code_dir / fmt::format("{:016x}.bin", program.hash),
                              std::ios::binary};
            out.write(reinterpret_cast<const char*>(program.code.data()),
                      std::streamsize(program.code.size() * sizeof(u32)));
        }
        std::printf("Shaders: program %#018llx first used: %u of %zu listed permutations "
                    "translated from memory, %u in use, %u made in play first (over %.0f ms)\n",
                    static_cast<unsigned long long>(program.hash), program.translated,
                    program.blobs.size(), program.loaded, program.skipped,
                    std::chrono::duration<double, std::milli>(Clock::now() - program.first_used)
                        .count());
        list_programs.pop_front();
    }
    sel.infos = infos;
    sel.modules = modules;
    sel.fetch_shader = fetch_shader;
    list_spent += Clock::now() - start;
    list_build_pending |= loaded_any || !list_programs.empty();
    ListGuard("play", !list_programs.empty() || listed_builds > 0);
}

void PipelineCache::BuildListedPipelines() {
    using Clock = std::chrono::steady_clock;
    // The listed programs' permutations still to translate come first (their own budget).
    TranslateListedPrograms();
    const bool programs_left = !list_programs.empty();
    // A few per draw lookup, and at most Budget of setting up per 33 ms (one game frame), the
    // rest at the next ones: the first use of the game's main vertex shader completed 329 at once
    // (a 185 ms frame), and the end of the intro ~700 in 30 lookups of one frame (733 ms, each
    // ~0.8 ms here; 0.2.0-beta3).
    constexpr size_t MaxPerLookup = 24;
    constexpr auto Budget = std::chrono::milliseconds(4);
    static u64 window = ~u64{0}; // per guest frame (OnGuestFlip), not per 33 ms of wall time
    static Clock::duration spent{};
    static Clock::duration per_job = std::chrono::milliseconds(1); // measured below
    const auto start = Clock::now();
    if (guest_frame != window) {
        window = guest_frame;
        spent = {};
    }
    if (spent >= Budget) {
        list_build_pending = true; // the next frame's
        return;
    }
    list_build_pending = programs_left;
    const auto saved = sel;
    std::vector<PreloadJob> jobs;
    bool more = false;
    {
        std::unique_lock lk{programs_mutex};
        preload_jobs = &jobs;
        sel.runtime_infos = {};
        std::erase_if(list_keys, [&](const std::vector<u8>& blob) {
            if (jobs.size() >= MaxPerLookup ||
                (!jobs.empty() &&
                 Clock::now() - start + spent + per_job * (jobs.size() + 1) > Budget)) {
                more = true;
                return false;
            }
            Serialization::Archive ar{std::vector<u8>(blob)};
            Serialization::Reader pldata{ar};
            u32 version{}, is_compute{};
            pldata.Read(version);
            pldata.Read(is_compute);
            GraphicsPipelineKey key{};
            key.Deserialize(ar);
            for (const auto hash : key.stage_hashes) {
                if (hash && !list_ready.contains(hash)) {
                    return false; // still waiting for a program
                }
            }
            if (graphics_pipelines.contains(key)) {
                return true; // the game got there first
            }
            // lbppc (0.2.1): only from stages the program cache holds: a stage read from disk in
            // play waited for the drive while the game loaded a level (a cold start with a list:
            // 185 pipelines set up in 1.5 s, 1.4 s of it reading their stages; the frame reaching
            // the Pod 905 ms against 336 without a list). A stage play compiled at another index
            // never is in the cache at the list's: such a pipeline is left to play.
            for (const auto hash : key.stage_hashes) {
                if (hash && !ListStageReady(hash)) {
                    return false;
                }
            }
            Serialization::Archive load{std::vector<u8>(blob)};
            Serialization::Reader header{load};
            header.Read(version);
            header.Read(is_compute);
            const auto stages_start = Clock::now();
            LoadGraphicsPipeline(load);
            list_stage_time += Clock::now() - stages_start;
            return true;
        });
        preload_jobs = nullptr;
    }
    sel = saved;
    list_build_pending = more || programs_left;
    if (jobs.empty()) {
        spent += Clock::now() - start;
        return;
    }
    const auto jobs_start = Clock::now();
    u32 kept = 0;
    struct AddTime {
        Clock::time_point from;
        Clock::duration& to;
        ~AddTime() {
            to += Clock::now() - from;
        }
    } add_time{jobs_start, list_pipeline_time};
    for (auto& job : jobs) {
        // A pipeline already there is never replaced: the game's draws with it can still wait for
        // the recorder thread, and a replaced one took its layout with it (0.2.0-beta3: the NVIDIA
        // driver read 0x8 in vkCmdPushDescriptorSetKHR, the Introduction, every start with a
        // list).
        auto& slot = graphics_pipelines[job.graphics_key];
        if (slot) {
            if (++kept <= 8) {
                std::printf("Shaders: listed pipeline %016llx already made (origin %u, %u draws): "
                            "kept\n",
                            (unsigned long long)std::hash<GraphicsPipelineKey>{}(job.graphics_key),
                            slot->origin, slot->BoundDraws());
            }
            continue;
        }
        auto pipeline = std::make_unique<GraphicsPipeline>(
            instance, scheduler, desc_heap, profile, job.graphics_key, *pipeline_cache, job.infos,
            job.runtime_infos, job.fetch_shader, job.modules, job.graphics_sdata, true, true);
        GraphicsPipeline* raw = pipeline.get();
        slot = std::move(pipeline);
        async_builds.push_back({job.graphics_key,
                                std::hash<GraphicsPipelineKey>{}(job.graphics_key),
                                job.graphics_sdata, raw, true});
        ++listed_builds;
        ListGuard("play", true); // until FinishAsyncBuilds has seen the last of them
        SubmitBackgroundBuild(raw);
    }
    const auto end = Clock::now();
    per_job = (per_job * 3 + (end - jobs_start) / jobs.size()) / 4;
    spent += end - start;
    // One line per run of them (the frames it took), not one per lookup.
    static size_t run_jobs = 0;
    static Clock::duration run_setup{};
    static Clock::time_point run_start{};
    if (run_jobs == 0) {
        run_start = start;
    }
    run_jobs += jobs.size();
    run_setup += end - start;
    if (!more) {
        std::printf("Shaders: %zu listed pipelines building in the background (%zu still "
                    "waiting), set up in %.1f ms over %.0f ms (stages %.1f ms, pipeline objects "
                    "%.1f ms so far)\n",
                    run_jobs, list_keys.size(),
                    std::chrono::duration<double, std::milli>(run_setup).count(),
                    std::chrono::duration<double, std::milli>(end - run_start).count(),
                    std::chrono::duration<double, std::milli>(list_stage_time).count(),
                    std::chrono::duration<double, std::milli>(list_pipeline_time).count());
        run_jobs = 0;
        run_setup = {};
    }
}

void PipelineCache::WarmUp() {
    if (!EmulatorSettings.IsPipelineCacheEnabled()) {
        return;
    }

    Storage::DataBase::Instance().Open();

    // bbport: the cache holds what one build's recompiler made, and the versions above were not
    // raised with every change to it. Testers whose beta shared a cache folder with another
    // build got that build's shaders: dark pictures and hundreds of "stale pipelines" in their
    // logs, gone once the cache was cleared. The shader build, a fingerprint of the sources that
    // decide the cache (gpu/CMakeLists.txt), marks the build that wrote it; another build's
    // cache is rebuilt, never loaded.
    const std::string_view build{BB_SHADER_BUILD};
    const auto start_cache = [&] {
        Storage::DataBase::Instance().FinishPreload();
        std::vector<u8> profile_data(sizeof(profile));
        std::memcpy(profile_data.data(), &profile, sizeof(profile));
        Storage::DataBase::Instance().Save(Storage::BlobType::ShaderProfile, "profile",
                                           std::move(profile_data));
        Storage::DataBase::Instance().Save(Storage::BlobType::ShaderProfile, "build",
                                           std::vector<u8>(build.begin(), build.end()));
    };

    // Check if cache is compatible
    std::vector<u8> profile_data{};
    Storage::DataBase::Instance().Load(Storage::BlobType::ShaderProfile, "profile", profile_data);
    // lbppc: a new cache (or one rebuilt below) no longer starts empty: the shader list fills it
    // and the preload builds it, as it does a cache filled in play.
    bool fresh = false;
    if (profile_data.empty()) {
        std::printf("Pipeline cache: new, for shader build %s\n", BB_SHADER_BUILD);
        start_cache();
        fresh = true;
    }
    if (!fresh && profile_data.size() != sizeof(Shader::Profile)) {
        LOG_WARNING(Render, "Pipeline cache profile has unexpected size ({} != {})",
                    profile_data.size(), sizeof(Shader::Profile));
    }
    Shader::Profile cached_profile{};
    if (profile_data.size() == sizeof(Shader::Profile)) {
        std::memcpy(&cached_profile, profile_data.data(), sizeof(cached_profile));
    }
    if (!fresh && (profile_data.size() != sizeof(Shader::Profile) || cached_profile != profile)) {
        // bbport: upstream closed the cache for the session here, so it was never rewritten
        // and every later session compiled every shader again (stutters on each new area).
        // Start a fresh cache for this build and GPU instead.
        LOG_WARNING(Render, "Pipeline cache isn't compatible with current system: rebuilding it");
        Storage::DataBase::Instance().Clear();
        start_cache();
        fresh = true;
    }
    std::vector<u8> build_data{};
    Storage::DataBase::Instance().Load(Storage::BlobType::ShaderProfile, "build", build_data);
    const std::string cached_build(build_data.begin(), build_data.end());
    if (!Storage::DataBase::Instance().IsWriter() &&
        (fresh || cached_build != build)) {
        // lbppc (A10): another game holds this folder (or it is read-only) and this one may not
        // clear it: a cache for another build (or GPU) is not loaded, everything compiles in play.
        std::printf("Pipeline cache: not loaded (%s, and it is not for this build)\n",
                    Storage::DataBase::Instance().NotWriterReason());
        return;
    }
    if (!fresh && cached_build != build) {
        LOG_WARNING(Render,
                    "Pipeline cache was written by another build ({}): rebuilding it for this one "
                    "(shader build {})",
                    cached_build.empty() ? "one without a shader build" : cached_build.substr(0, 32),
                    build);
        Storage::DataBase::Instance().Clear();
        start_cache();
        fresh = true;
    }
    ListChoice list_choice;
    if (!EmulatorSettings.IsPipelineCacheArchived()) {
        if (Storage::DataBase::Instance().IsWriter()) {
            ListGuardAtStart();
        }
        InstallShaderList(list_choice);
        // From the list's translations (above) to the end of the preload: a start that ends in
        // here counts against the list in use and the cache (ListGuardAtStart).
        ListGuard("preload", true);
    } else if (fresh) {
        return; // an archive is written, not read, from here on
    }

    u32 num_pipelines{};
    u32 num_total_pipelines{};

    // bbport: the stages are read here, one after the other; the pipelines are then built on
    // all CPU cores (BuildPreloaded), where the driver spends nearly all of the preload's time.
    const auto preload_start = std::chrono::steady_clock::now();
    std::vector<PreloadJob> jobs;
    preload_jobs = &jobs;
    Storage::DataBase::Instance().ForEachBlob(
        Storage::BlobType::PipelineKey, [&](std::vector<u8>&& data) {
            ++num_total_pipelines;

            Serialization::Archive ar{std::move(data)};
            Serialization::Reader pldata{ar};

            u32 version{};
            pldata.Read(version);
            if (version != Serialization::PipelineKeyVersion) {
                return;
            }

            u32 is_compute{};
            pldata.Read(is_compute);

            bool result{};
            if (is_compute) {
                result = LoadComputePipeline(ar);
            } else {
                result = LoadGraphicsPipeline(ar);
            }

            if (result) {
                ++num_pipelines;
            }
        });

    preload_jobs = nullptr;
    num_pipelines -= BuildPreloaded(jobs);
    driver_cache_changes += num_pipelines;
    std::printf("Pipeline cache: preload took %.1f s\n",
                std::chrono::duration<double>(std::chrono::steady_clock::now() - preload_start)
                    .count());

    LOG_INFO(Render, "Preloaded {} pipelines", num_pipelines);
    std::printf("Pipeline cache: %u of %u pipelines preloaded (shader build %s)\n", num_pipelines,
                num_total_pipelines, BB_SHADER_BUILD);
    if (num_total_pipelines > num_pipelines) {
        LOG_WARNING(Render, "{} stale pipelines were found. Consider re-generating the cache",
                    num_total_pipelines - num_pipelines);
    }

    // lbppc: the shader list's permutations of programs the preload loaded go in at their
    // indices now (play would otherwise give those indices to its own); the other programs'
    // wait for the game's first use (InstallListedProgram).
    for (auto it = list_metas.begin(); it != list_metas.end();) {
        if (!program_cache.contains(it->first)) {
            ++it;
            continue;
        }
        for (auto& blob : it->second) {
            u64 perm_hash{};
            std::memcpy(&perm_hash, blob.data() + 8, 8);
            if (list_ready.contains(perm_hash)) {
                Serialization::Archive ar{std::vector<u8>(blob)};
                LoadPipelineStage(ar, 0);
            }
        }
        it = list_metas.erase(it);
    }
    sel.infos.fill(nullptr);
    sel.modules.fill(nullptr);
    sel.fetch_shader.reset();

    Storage::DataBase::Instance().FinishPreload();
    ListGuard("preload", false);
}

// The pipelines only use the device while they are built for the preload (no guest memory, no
// command buffers), and the driver's pipeline cache is synchronized by the driver.
u32 PipelineCache::BuildPreloaded(std::vector<PreloadJob>& jobs) {
    if (jobs.empty()) {
        return 0;
    }
    // One core is left to the rest of the start; BB_PRELOAD_THREADS=1 builds them one by one.
    u32 threads = std::clamp(std::thread::hardware_concurrency(), 2u, 17u) - 1;
    if (const char* env = std::getenv("BB_PRELOAD_THREADS"); env && *env) {
        threads = std::clamp<u32>(u32(std::strtoul(env, nullptr, 10)), 1u, 64u);
    }
    threads = std::min<u32>(threads, u32(jobs.size()));

    std::atomic<size_t> next{0};
    // lbppc: the launcher shows "Preparing shaders" from these lines (a fresh install builds
    // hundreds here, seconds to a minute); a few dozen lines at most.
    const size_t step = std::max<size_t>(jobs.size() / 50, 16);
    std::printf("Shaders: building %zu of %zu\n", size_t{0}, jobs.size());
    std::fflush(stdout);
    const auto build = [&] {
        for (size_t i; (i = next.fetch_add(1, std::memory_order_relaxed)) < jobs.size();) {
            if (i && i % step == 0) {
                std::printf("Shaders: building %zu of %zu\n", i, jobs.size());
                std::fflush(stdout);
            }
            auto& job = jobs[i];
            if (job.compute) {
                job.compute_pipeline = std::make_unique<ComputePipeline>(
                    instance, scheduler, desc_heap, profile, *pipeline_cache, job.compute_key,
                    *job.infos[0], job.modules[0], job.compute_sdata, true);
            } else {
                job.graphics = std::make_unique<GraphicsPipeline>(
                    instance, scheduler, desc_heap, profile, job.graphics_key, *pipeline_cache,
                    job.infos, job.runtime_infos, job.fetch_shader, job.modules,
                    job.graphics_sdata, true);
            }
        }
    };
    {
        std::vector<std::jthread> pool;
        for (u32 t = 1; t < threads; ++t) {
            pool.emplace_back(build);
        }
        build();
    }

    // As before: a pipeline the driver could not build is left to compile at first use.
    u32 failed = 0;
    for (auto& job : jobs) {
        if (job.compute) {
            if (job.compute_pipeline && job.compute_pipeline->IsValid()) {
                compute_pipelines[job.compute_key] = std::move(job.compute_pipeline);
            } else {
                compute_pipelines.erase(job.compute_key);
                ++failed;
            }
        } else if (job.graphics && job.graphics->IsValid()) {
            graphics_pipelines[job.graphics_key] = std::move(job.graphics);
        } else {
            graphics_pipelines.erase(job.graphics_key);
            ++failed;
        }
    }
    std::printf("Pipeline cache: %zu pipelines built on %u threads\n", jobs.size(), threads);
    std::printf("Shaders: building %zu of %zu\n", jobs.size(), jobs.size());
    std::fflush(stdout);
    return failed;
}

void PipelineCache::Sync() {
    Storage::DataBase::Instance().Close();
}

} // namespace Vulkan

namespace Shader {

void Info::Serialize(Serialization::Archive& ar) const {
    Serialization::Writer info{ar};

    // lbppc: the persistent part is written whole (Deserialize reads it so), as a copy that holds
    // its fields only: the resource lists' unused slots (static_vector storage) and all padding
    // held whatever was in that memory before, and the shader list ships these metas.
    // A new InfoPersistent made in zeroed memory (value-initialized: padding zero too), given
    // every field; a field added to InfoPersistent must be copied here (the size check below).
#ifdef _WIN32 // (the size on the Windows build; one check is enough to notice a change)
    static_assert(sizeof(InfoPersistent) == 7544,
                  "InfoPersistent changed: copy its new fields in Info::Serialize");
#endif
    alignas(InfoPersistent) std::array<u8, sizeof(InfoPersistent)> image{};
    auto* clean = new (image.data()) InfoPersistent();
    const auto copy_list = [](auto& to, const auto& from) {
        for (auto item : from) {
            Serialization::Writer::ClearPadding(&item);
            to.push_back(item);
        }
    };
    copy_list(clean->buffers, buffers);
    copy_list(clean->images, images);
    copy_list(clean->samplers, samplers);
    copy_list(clean->fmasks, fmasks);
    clean->fetch_shader_sgpr_base = fetch_shader_sgpr_base;
    clean->shared_memory_scratch_size = shared_memory_scratch_size;
    clean->pgm_hash = pgm_hash;
    clean->tess_consts_dword_offset = tess_consts_dword_offset;
    clean->tess_consts_ptr_base = tess_consts_ptr_base;
    clean->hw_stage = hw_stage;
    clean->sw_stage = sw_stage;
    clean->mrt_mask = mrt_mask;
    clean->has_fetch_shader = has_fetch_shader;
    clean->has_bitwise_xor = has_bitwise_xor;
    clean->uses_dma = uses_dma;
    info.Write(image.data(), image.size());
    info.Write(flattened_ud_buf);
    srt_info.Serialize(ar);
}

bool Info::Deserialize(Serialization::Archive& ar) {
    Serialization::Reader info{ar};

    info.Read(this, sizeof(Shader::InfoPersistent));
    info.Read(flattened_ud_buf);

    return srt_info.Deserialize(ar);
}

void Gcn::FetchShaderData::Serialize(Serialization::Archive& ar) const {
    Serialization::Writer fetch{ar};
    ar.Grow(6 + attributes.size() * sizeof(VertexAttribute));

    fetch.Write(size);
    fetch.Write(vertex_offset_sgpr);
    fetch.Write(instance_offset_sgpr);
    fetch.Write(attributes);
}

bool Gcn::FetchShaderData::Deserialize(Serialization::Archive& ar) {
    Serialization::Reader fetch{ar};

    fetch.Read(size);
    fetch.Read(vertex_offset_sgpr);
    fetch.Read(instance_offset_sgpr);
    fetch.Read(attributes);

    return true;
}

void PersistentSrtInfo::Serialize(Serialization::Archive& ar) const {
    Serialization::Writer srt{ar};

    // lbppc: without this process's walker address (Deserialize registers the code anew) and
    // without padding.
    PersistentSrtInfo header = *this;
    header.walker_func = nullptr;
    srt.Write(header);
    if (walker_func_size) {
        srt.Write(reinterpret_cast<void*>(walker_func), walker_func_size);
    }
}

bool PersistentSrtInfo::Deserialize(Serialization::Archive& ar) {
    Serialization::Reader srt{ar};

    srt.Read(this, sizeof(*this));

    if (walker_func_size) {
        walker_func = RegisterWalkerCode(ar.CurrPtr(), walker_func_size);
        ar.Advance(walker_func_size);
    }

    return true;
}

void StageSpecialization::Serialize(Serialization::Archive& ar) const {
    Serialization::Writer spec{ar};

    spec.Write(start);
    spec.Write(runtime_info);

    spec.Write(bitset.to_string());

    if (!fetch_shader_data.Empty()) { // merge G1: their StageSpecialization holds it by value
        spec.Write(sizeof(fetch_shader_data));
        fetch_shader_data.Serialize(ar);
    } else {
        spec.Write(size_t{0});
    }

    spec.Write(vs_attribs);
    spec.Write(buffers);
    spec.Write(images);
    spec.Write(fmasks);
    spec.Write(samplers);
}

bool StageSpecialization::Deserialize(Serialization::Archive& ar) {
    Serialization::Reader spec{ar};

    spec.Read(start);
    spec.Read(runtime_info);

    std::string bits{};
    spec.Read(bits);
    bitset = std::bitset<MaxStageResources>(bits);

    u64 fetch_data_size{};
    spec.Read(fetch_data_size);

    if (fetch_data_size) {
        Gcn::FetchShaderData fetch_data;
        fetch_data.Deserialize(ar);
        fetch_shader_data = fetch_data;
    }

    spec.Read(vs_attribs);
    spec.Read(buffers);
    spec.Read(images);
    spec.Read(fmasks);
    spec.Read(samplers);

    return true;
}

} // namespace Shader
