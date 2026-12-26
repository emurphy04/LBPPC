// SPDX-License-Identifier: GPL-2.0-or-later
#include "bbport_intel_pipelines.h"

#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include "bbport_write_log.h"

namespace BbIntelPipelines {
namespace {
struct Module {
    std::uint64_t hash;
    bool aux_tcs; ///< a tessellation control stage of ours (emit_spirv_quad_rect.cpp)
    bool aux_tes;
};

PFN_vkCreateShaderModule next_module{};
PFN_vkCreateGraphicsPipelines next_pipelines{};
EmitFn emit_aux{};
std::mutex mutex; // never held during a driver call: a fault in one jumps past the wrapper
std::unordered_map<VkShaderModule, Module> modules;
std::unordered_set<std::uint64_t> faulted;
std::array<VkShaderModule, 4> positions_only{}; // by Aux
std::atomic<unsigned> replaced{0};
std::atomic<unsigned> refused{0};
thread_local std::uint64_t building = 0; // the pipeline this thread is in the driver with

std::uint64_t Mix(std::uint64_t h, std::uint64_t v) {
    h ^= v;
    h *= 0x100000001B3ull;
    return h ^ (h >> 29);
}

// Ours are SPIR-V 1.5, the recompiler's are 1.6 (Profile::supported_spirv).
Module Describe(std::span<const std::uint32_t> code) {
    Module m{0xCBF29CE484222325ull, false, false};
    for (const std::uint32_t word : code) {
        m.hash = Mix(m.hash, word);
    }
    if (code.size() > 5 && code[1] == 0x00010500) {
        for (std::size_t at = 5; at < code.size();) {
            const std::uint32_t count = code[at] >> 16, opcode = code[at] & 0xffff;
            if (count == 0 || at + count > code.size()) {
                break;
            }
            if (opcode == 15 /* OpEntryPoint */ && count > 1) {
                m.aux_tcs = code[at + 1] == 1;
                m.aux_tes = code[at + 1] == 2;
                break;
            }
            at += count;
        }
    }
    return m;
}

VKAPI_ATTR VkResult VKAPI_CALL CreateModule(VkDevice device, const VkShaderModuleCreateInfo* info,
                                            const VkAllocationCallbacks* alloc, VkShaderModule* out) {
    const VkResult result = next_module(device, info, alloc, out);
    if (result == VK_SUCCESS) {
        const Module m = Describe({info->pCode, info->codeSize / 4});
        std::scoped_lock lock{mutex};
        modules.insert_or_assign(*out, m);
    }
    return result;
}

// The position-only stage, made once. Null when the driver refuses it (the stages then stay as they are).
VkShaderModule PositionsOnly(VkDevice device, Aux kind) {
    {
        std::scoped_lock lock{mutex};
        if (const auto module = positions_only[std::size_t(kind)]) {
            return module;
        }
    }
    const auto code = emit_aux(kind);
    const VkShaderModuleCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = code.size() * 4,
        .pCode = code.data(),
    };
    VkShaderModule module{};
    if (CreateModule(device, &info, nullptr, &module) != VK_SUCCESS) {
        return {};
    }
    std::scoped_lock lock{mutex};
    auto& kept = positions_only[std::size_t(kind)];
    if (!kept) {
        kept = module; // a second one made by another thread at the same time stays unused
    }
    return kept;
}

const Module* Find(VkShaderModule module) {
    const auto it = modules.find(module);
    return it != modules.end() ? &it->second : nullptr;
}

// What the compiler gets, without the handles made anew for every build of the same pipeline.
std::uint64_t Signature(const VkGraphicsPipelineCreateInfo& info,
                        std::span<const VkPipelineShaderStageCreateInfo> stages) {
    std::uint64_t h = 0xCBF29CE484222325ull;
    {
        std::scoped_lock lock{mutex};
        for (const auto& stage : stages) {
            const Module* m = Find(stage.module);
            h = Mix(Mix(h, stage.stage), m ? m->hash : std::uint64_t(stage.module));
        }
    }
    if (const auto* ia = info.pInputAssemblyState) {
        h = Mix(h, ia->topology);
    }
    if (const auto* ts = info.pTessellationState) {
        h = Mix(h, ts->patchControlPoints);
    }
    if (const auto* rs = info.pRasterizationState) {
        h = Mix(Mix(h, rs->polygonMode), rs->depthClampEnable);
    }
    if (const auto* ms = info.pMultisampleState) {
        h = Mix(Mix(h, ms->rasterizationSamples), ms->sampleShadingEnable);
    }
    if (const auto* vi = info.pVertexInputState) {
        for (std::uint32_t i = 0; i < vi->vertexAttributeDescriptionCount; ++i) {
            const auto& a = vi->pVertexAttributeDescriptions[i];
            h = Mix(Mix(Mix(h, a.location), a.format), (std::uint64_t(a.binding) << 32) | a.offset);
        }
        for (std::uint32_t i = 0; i < vi->vertexBindingDescriptionCount; ++i) {
            const auto& b = vi->pVertexBindingDescriptions[i];
            h = Mix(Mix(h, b.binding), (std::uint64_t(b.inputRate) << 32) | b.stride);
        }
    }
    if (const auto* cb = info.pColorBlendState) {
        for (std::uint32_t i = 0; i < cb->attachmentCount; ++i) {
            const auto& a = cb->pAttachments[i];
            for (const std::uint32_t v :
                 {std::uint32_t(a.blendEnable), std::uint32_t(a.srcColorBlendFactor),
                  std::uint32_t(a.dstColorBlendFactor), std::uint32_t(a.colorBlendOp),
                  std::uint32_t(a.srcAlphaBlendFactor), std::uint32_t(a.dstAlphaBlendFactor),
                  std::uint32_t(a.alphaBlendOp), std::uint32_t(a.colorWriteMask)}) {
                h = Mix(h, v);
            }
        }
    }
    for (auto* next = static_cast<const VkBaseInStructure*>(info.pNext); next; next = next->pNext) {
        if (next->sType == VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO) {
            const auto& r = *reinterpret_cast<const VkPipelineRenderingCreateInfo*>(next);
            for (std::uint32_t i = 0; i < r.colorAttachmentCount; ++i) {
                h = Mix(h, r.pColorAttachmentFormats[i]);
            }
            h = Mix(Mix(h, r.depthAttachmentFormat), r.stencilAttachmentFormat);
        }
    }
    return h ? h : 1;
}

VKAPI_ATTR VkResult VKAPI_CALL CreatePipelines(VkDevice device, VkPipelineCache cache, std::uint32_t count,
                                               const VkGraphicsPipelineCreateInfo* infos,
                                               const VkAllocationCallbacks* alloc, VkPipeline* out) {
    std::array<VkPipelineShaderStageCreateInfo, 8> stages;
    if (count != 1 || infos->stageCount == 0 || infos->stageCount > stages.size()) {
        return next_pipelines(device, cache, count, infos, alloc, out); // not the game's
    }
    VkGraphicsPipelineCreateInfo info = *infos;
    VkPipelineShaderStageCreateInfo *tcs = nullptr, *tes = nullptr;
    bool others = false; // a pixel or geometry shader
    for (std::uint32_t i = 0; i < info.stageCount; ++i) {
        stages[i] = info.pStages[i];
        switch (stages[i].stage) {
        case VK_SHADER_STAGE_VERTEX_BIT:
            break;
        case VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT:
            tcs = &stages[i];
            break;
        case VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT:
            tes = &stages[i];
            break;
        default:
            others = true;
        }
    }
    if (tcs && tes && !others && info.pTessellationState) {
        bool ours = false;
        {
            std::scoped_lock lock{mutex};
            const Module *control = Find(tcs->module), *evaluation = Find(tes->module);
            ours = control && control->aux_tcs && evaluation && evaluation->aux_tes;
        }
        const std::uint32_t points = info.pTessellationState->patchControlPoints;
        if (ours && (points == 3 || points == 4)) {
            const auto control = PositionsOnly(device, points == 3 ? Aux::RectTcs : Aux::QuadTcs);
            const auto evaluation = PositionsOnly(device, Aux::Tes);
            if (control && evaluation) {
                tcs->module = control;
                tes->module = evaluation;
                info.pStages = stages.data();
                if (replaced.fetch_add(1) == 0) {
                    std::printf("Intel: pipelines without a pixel shader get position-only tessellation stages (#114)\n");
                    std::fflush(stdout);
                }
            }
        }
    }
    const std::uint64_t signature = Signature(info, {info.pStages, info.stageCount});
    bool known = false;
    {
        std::scoped_lock lock{mutex};
        known = faulted.contains(signature);
    }
    if (known) {
        refused.fetch_add(1);
        std::printf("Intel: pipeline %016llx not given to the driver again (its compiler faulted in it)\n",
                    (unsigned long long)signature);
        std::fflush(stdout);
        out[0] = VK_NULL_HANDLE;
        return VK_ERROR_UNKNOWN;
    }
    building = signature;
    const VkResult result = next_pipelines(device, cache, 1, &info, alloc, out);
    building = 0;
    return result;
}

// On the faulted thread, after the jump out of the driver (GuardedCompile).
void Faulted() {
    if (building) {
        std::scoped_lock lock{mutex};
        faulted.insert(building);
        building = 0;
    }
}
} // namespace

bool Install(bool intel_windows, EmitFn emit, PFN_vkCreateShaderModule& create_module,
             PFN_vkCreateGraphicsPipelines& create_pipelines) {
    const char* env = std::getenv("LBPPC_INTEL_PIPELINES");
    const bool on = env && (env[0] == '0' || env[0] == '1') ? env[0] == '1' : intel_windows;
    if (!on || create_module == CreateModule) {
        return false;
    }
    next_module = create_module;
    next_pipelines = create_pipelines;
    emit_aux = emit;
    create_module = CreateModule;
    create_pipelines = CreatePipelines;
    BbCompileLog::SetFaultHook(Faulted);
    return true;
}

unsigned Replaced() {
    return replaced.load();
}

unsigned Refused() {
    return refused.load();
}
} // namespace BbIntelPipelines
