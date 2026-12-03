// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "shader_recompiler/frontend/fetch_shader.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"

namespace Vulkan {

void RegisterPipelineData(const ComputePipelineKey& key,
                          ComputePipeline::SerializationSupport& sdata);
void RegisterPipelineData(const GraphicsPipelineKey& key, u64 hash,
                          GraphicsPipeline::SerializationSupport& sdata);
void RegisterShaderMeta(const Shader::Info& info,
                        const std::optional<Shader::Gcn::FetchShaderData>& fetch_shader_data,
                        const Shader::StageSpecialization& spec, size_t perm_hash, size_t perm_idx);
/// lbppc (A10): keeps the code for the RegisterShaderMeta that follows, which saves the two as one
/// write (under the index it is given; the index here only names dumps). DiscardShaderBinary:
/// the permutation is not saved.
void RegisterShaderBinary(std::vector<u32>&& spv, u64 pgm_hash, size_t perm_idx);
void DiscardShaderBinary();
/// lbppc: a vertex shader's attribute V#s as its translation read them from the game's memory,
/// beside its metadata, so the shader list can translate it again without the game.
void RegisterAttribSharps(const Shader::Info& info,
                          const std::optional<Shader::Gcn::FetchShaderData>& fetch_shader_data,
                          size_t perm_hash);

} // namespace Vulkan
