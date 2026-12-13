// SPDX-FileCopyrightText: Copyright 2026 LBPPC
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <bitset>
#include <cmath>
#include <cstring>
#include <new>
#include <unordered_set>

#include <fmt/format.h>

#include "common/serdes.h"
#include "shader_recompiler/frontend/fetch_shader.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/specialization.h"
#include "video_core/cache_pairing.h"
#include "video_core/renderer_vulkan/vk_compute_pipeline.h"
#include "video_core/renderer_vulkan/vk_graphics_pipeline.h"
#include "video_core/shader_list.h"

namespace ShaderList {

namespace {

/// Reads forward through bytes it never leaves; any read past the end fails and stays failed.
struct Cursor {
    const u8* p;
    const u8* end;
    bool ok = true;

    size_t Left() const {
        return ok ? size_t(end - p) : 0;
    }
    const u8* Take(size_t n) {
        if (!ok || n > size_t(end - p)) {
            ok = false;
            return nullptr;
        }
        const u8* at = p;
        p += n;
        return at;
    }
    template <typename T>
    T Get() {
        T value{};
        if (const u8* at = Take(sizeof(T))) {
            std::memcpy(&value, at, sizeof(T));
        }
        return value;
    }
};

/// A T read from bytes (memcpy into fresh storage: never a reference into the blob, and never
/// destroyed, so a hostile size field in it is never iterated by a destructor).
template <typename T>
struct Raw {
    alignas(T) u8 bytes[sizeof(T)];
    explicit Raw(const u8* from) {
        std::memcpy(bytes, from, sizeof(T));
    }
    const T& operator*() const {
        return *std::launder(reinterpret_cast<const T*>(bytes));
    }
    const T* operator->() const {
        return &**this;
    }
};

bool Zeros(const u8* p, size_t n) {
    return std::all_of(p, p + n, [](u8 b) { return b == 0; });
}

bool IsBool(const void* p) {
    return *static_cast<const u8*>(p) <= 1;
}

bool Fail(std::string& why, std::string_view text) {
    why = text;
    return false;
}

constexpr bool IsSamples(u32 n) {
    return n == 1 || n == 2 || n == 4 || n == 8 || n == 16;
}

/// The writer's own clean copy of a struct: its fields only, padding zero.
template <typename T>
T Clean(const T& value) {
    alignas(T) u8 copy[sizeof(T)];
    std::memcpy(copy, &value, sizeof(T));
    Serialization::Writer::ClearPadding(reinterpret_cast<T*>(copy));
    T out;
    std::memcpy(&out, copy, sizeof(T));
    return out;
}

/// The runtime info: the stage pair, its own fields where the game indexes, switches or reads
/// a pointer, and its canonical form (Initialize's zeros and the stage's own members only: a
/// union member of another stage, such as a geometry stage's copy-shader pointer, is never kept).
bool CheckRuntimeInfo(const u8* raw, Shader::RuntimeInfo& canonical, std::string& why) {
    using namespace Shader;
    const Raw<RuntimeInfo> in{raw};
    u32 sw, hw;
    std::memcpy(&sw, raw + offsetof(RuntimeInfo, sw_stage), 4);
    std::memcpy(&hw, raw + offsetof(RuntimeInfo, hw_stage), 4);
    const bool vertex = sw == u32(SwStage::Vertex) && hw == u32(HwStage::Vertex);
    const bool fragment = sw == u32(SwStage::Fragment) && hw == u32(HwStage::Fragment);
    const bool compute = sw == u32(SwStage::Compute) && hw == u32(HwStage::Compute);
    if (!vertex && !fragment && !compute) {
        return Fail(why, "a stage a list may not hold");
    }
    if (in->props.num_user_data > ShaderParams::NumShaderUserData) {
        return Fail(why, "user data count");
    }
    canonical.Initialize(HwStage(hw), SwStage(sw));
    canonical.props = Clean(in->props);
    if (vertex) {
        const auto& s = in->sw.vs;
        const auto& h = in->hw.vs;
        if (s.vertex_sgpr_offset > IR::NumScalarRegs || s.instance_sgpr_offset > IR::NumScalarRegs ||
            !IsBool(&s.tess_emulated_primitive) || h.num_outputs > h.outputs.size() ||
            !IsBool(&h.emulate_depth_negative_one_to_one) || !IsBool(&h.clip_disable) ||
            h.user_clip_plane_mask > 0xff) {
            return Fail(why, "vertex runtime info out of range");
        }
        for (const auto& map : h.outputs) {
            for (const auto out : map) {
                if (u32(out) > u32(Output::ClipDist7)) {
                    return Fail(why, "vertex output out of range");
                }
            }
        }
        if (*reinterpret_cast<const u8*>(&h.motion_vectors) != 0) {
            return Fail(why, "motion vectors (made in play only)");
        }
        canonical.sw.vs = Clean(s);
        canonical.hw.vs = Clean(h);
    } else if (fragment) {
        const auto& f = in->hw.fs;
        if (f.num_inputs > f.inputs.size() || !IsSamples(f.num_samples) ||
            u32(f.z_export_format) > u32(AmdGpu::ShaderExportFormat::ABGR_32)) {
            return Fail(why, "fragment runtime info out of range");
        }
        for (const auto& cb : f.color_buffers) {
            if (u32(cb.export_format) > u32(AmdGpu::ShaderExportFormat::ABGR_32) ||
                u32(cb.swizzle.r) > 7 || u32(cb.swizzle.g) > 7 || u32(cb.swizzle.b) > 7 ||
                u32(cb.swizzle.a) > 7) {
                return Fail(why, "fragment color buffer out of range");
            }
        }
        canonical.hw.fs = Clean(f);
    } else {
        const auto& c = in->hw.cs;
        const auto [x, y, z] = c.workgroup_size;
        if (x < 1 || x > 1024 || y < 1 || y > 1024 || z < 1 || z > 64 || u64(x) * y * z > 1024 ||
            c.shared_memory_size > 65536 || !IsBool(&c.tgid_enable[0]) ||
            !IsBool(&c.tgid_enable[1]) || !IsBool(&c.tgid_enable[2])) {
            return Fail(why, "compute workgroup out of range");
        }
        canonical.hw.cs = Clean(c);
    }
    return true;
}

/// A serialized vector (serdes: u64 count, then the elements): its count, within cap.
const u8* Vector(Cursor& c, size_t elem, u64 cap, u64& n) {
    n = c.Get<u64>();
    if (!c.ok || n > cap || n * elem > c.Left()) {
        c.ok = false;
        return nullptr;
    }
    return c.Take(size_t(n) * elem);
}

template <typename List>
u64 StaticSize(const List& list) {
    return u64(list.size());
}

bool ValidFormat(u32 format) {
    // The core formats (VK_FORMAT_UNDEFINED .. VK_FORMAT_ASTC_12x12_SRGB_BLOCK).
    return format <= 184;
}

} // namespace

u64 Fingerprint(std::span<const u8> data) {
    u64 h = 0xcbf29ce484222325ULL;
    for (const u8 b : data) {
        h = (h ^ b) * 0x100000001b3ULL;
    }
    return h;
}

std::string HeaderBuild(std::span<const u8> data) {
    if (data.size() < 36 || std::memcmp(data.data(), Magic.data(), Magic.size()) != 0) {
        return {};
    }
    std::string build(reinterpret_cast<const char*>(data.data()) + 20, 16);
    const bool hex = std::all_of(build.begin(), build.end(), [](char ch) {
        return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
    });
    return hex ? build : std::string{};
}

bool CheckMeta(std::vector<u8>& blob, u32 meta_version, u32 binary_version, MetaFacts& facts,
               std::string& why) {
    using namespace Shader;
    if (blob.size() > MaxMetaBytes) {
        return Fail(why, "too large");
    }
    Cursor c{blob.data(), blob.data() + blob.size()};
    if (c.Get<u32>() != meta_version || c.Get<u32>() != binary_version) {
        return Fail(why, "versions");
    }
    facts.perm_hash = c.Get<u64>();
    facts.perm_idx = c.Get<u64>();
    if (!c.ok || facts.perm_idx >= MaxPermIndex) {
        return Fail(why, "permutation index");
    }
    // StageSpecialization::Serialize: start, runtime_info, bitset, fetch data, the five lists.
    const auto start = c.Get<Backend::Bindings>();
    if (!c.ok || start.unified > 256 || start.buffer > 256) {
        return Fail(why, "binding start out of range");
    }
    const size_t runtime_at = size_t(c.p - blob.data());
    const u8* runtime = c.Take(sizeof(RuntimeInfo));
    if (!runtime || !CheckRuntimeInfo(runtime, facts.runtime, why)) {
        return c.ok ? false : Fail(why, "short");
    }
    facts.sw = facts.runtime.sw_stage;
    facts.hw = facts.runtime.hw_stage;
    // bitset.to_string(): exactly 128 binary digits (std::bitset's constructor throws on others).
    if (c.Get<u64>() != StageSpecialization::MaxStageResources) {
        return Fail(why, "resource bitset");
    }
    const u8* bits = c.Take(StageSpecialization::MaxStageResources);
    if (!bits || !std::all_of(bits, bits + StageSpecialization::MaxStageResources,
                              [](u8 b) { return b == '0' || b == '1'; })) {
        return Fail(why, "resource bitset");
    }
    facts.attributes = 0;
    if (const u64 fetch = c.Get<u64>(); fetch) {
        if (fetch != sizeof(Gcn::FetchShaderData) || facts.sw != SwStage::Vertex) {
            return Fail(why, "fetch shader data where none can be");
        }
        const u32 size = c.Get<u32>();
        const s8 vertex_sgpr = c.Get<s8>();
        const s8 instance_sgpr = c.Get<s8>();
        u64 n = 0;
        // At most what the draw's vertex inputs hold (VertexInputs, MaxVertexBufferCount).
        const u8* attrs = Vector(c, sizeof(Gcn::VertexAttribute), Vulkan::MaxVertexBufferCount, n);
        if (!attrs || !size || vertex_sgpr < -1 || vertex_sgpr >= s8(IR::NumScalarRegs) ||
            instance_sgpr < -1 || instance_sgpr >= s8(IR::NumScalarRegs)) {
            return Fail(why, "fetch shader data out of range");
        }
        for (u64 i = 0; i < n; ++i) {
            const Raw<Gcn::VertexAttribute> a{attrs + i * sizeof(Gcn::VertexAttribute)};
            // sgpr_base indexes the stage's user data (Info::ReadUdReg) when the draw reads its V#.
            if (a->num_elements < 1 || a->num_elements > 4 || a->dest_vgpr + a->num_elements > 256 ||
                a->sgpr_base >= ShaderParams::NumShaderUserData || a->instance_data > 3) {
                return Fail(why, "fetch attribute out of range");
            }
        }
        facts.attributes = u32(n);
    }
    u64 vs_attribs = 0, counts[4]{};
    const u8* vs = Vector(c, sizeof(VsAttribSpecialization), Vulkan::MaxVertexBufferCount, vs_attribs);
    if (!vs || (vs_attribs != 0 && vs_attribs != facts.attributes)) {
        return Fail(why, "vertex attribute specializations");
    }
    for (u64 i = 0; i < vs_attribs; ++i) {
        const Raw<VsAttribSpecialization> a{vs + i * sizeof(VsAttribSpecialization)};
        if (u32(a->num_class) > u32(AmdGpu::NumberClass::Uint)) {
            return Fail(why, "vertex attribute specialization out of range");
        }
    }
    const bool lists = Vector(c, sizeof(BufferSpecialization), NUM_BUFFERS, counts[0]) &&
                       Vector(c, sizeof(ImageSpecialization), NUM_IMAGES, counts[1]) &&
                       Vector(c, sizeof(FMaskSpecialization), NUM_FMASKS, counts[2]) &&
                       Vector(c, sizeof(SamplerSpecialization), NUM_SAMPLERS, counts[3]);
    if (!lists) {
        return Fail(why, "specialization lists");
    }
    // Info::Serialize: the persistent part whole, then the flattened user data and the SRT info.
    const u8* persistent = c.Take(sizeof(InfoPersistent));
    if (!persistent) {
        return Fail(why, "short");
    }
    {
        const Raw<InfoPersistent> info{persistent};
        const u64 sizes[4] = {StaticSize(info->buffers), StaticSize(info->images),
                              StaticSize(info->fmasks), StaticSize(info->samplers)};
        const u64 caps[4] = {NUM_BUFFERS, NUM_IMAGES, NUM_FMASKS, NUM_SAMPLERS};
        for (int i = 0; i < 4; ++i) {
            // operator== of two specializations indexes the other's lists by this one's sizes.
            if (sizes[i] > caps[i] || sizes[i] != counts[i]) {
                return Fail(why, "resource counts");
            }
        }
        // Unused slots: zero, as Info::Serialize writes them.
        const auto unused = [&](const auto& list, size_t elem) {
            const u8* first = reinterpret_cast<const u8*>(list.data()) + list.size() * elem;
            const u8* last = reinterpret_cast<const u8*>(list.data()) + list.capacity() * elem;
            return Zeros(first, size_t(last - first));
        };
        if (!unused(info->buffers, sizeof(BufferResource)) ||
            !unused(info->images, sizeof(ImageResource)) ||
            !unused(info->samplers, sizeof(SamplerResource)) ||
            !unused(info->fmasks, sizeof(FMaskResource))) {
            return Fail(why, "data in unused resource slots");
        }
        if (info->hw_stage != facts.hw || info->sw_stage != facts.sw) {
            return Fail(why, "stages of the info and the runtime info differ");
        }
        facts.pgm_hash = info->pgm_hash;
        if (CachePairing::PermHash(facts.pgm_hash, size_t(facts.perm_idx)) != facts.perm_hash) {
            return Fail(why, "permutation hash is not its program and index");
        }
    }
    u64 flat_dw = 0;
    if (!Vector(c, 4, 0xffff, flat_dw)) {
        return Fail(why, "flattened user data");
    }
    const u8* srt = c.Take(sizeof(PersistentSrtInfo));
    if (!srt) {
        return Fail(why, "short");
    }
    u64 walker, walker_size;
    u32 flat, pad;
    std::memcpy(&walker, srt + offsetof(PersistentSrtInfo, walker_func), 8);
    std::memcpy(&walker_size, srt + offsetof(PersistentSrtInfo, walker_func_size), 8);
    std::memcpy(&flat, srt + offsetof(PersistentSrtInfo, flattened_bufsize_dw), 4);
    std::memcpy(&pad, srt + offsetof(PersistentSrtInfo, flattened_bufsize_dw) + 4, 4);
    // The walker is x86 code: a list never has one (PersistentSrtInfo::Deserialize would make
    // it executable). The player's game makes it from its own copy of the shader.
    if (walker || walker_size || pad) {
        return Fail(why, "holds an SRT walker (code)");
    }
    if (flat < 16 || flat >= (1u << 16) || flat != flat_dw) {
        return Fail(why, "flattened user data size");
    }
    if (c.Left() != 0) {
        return Fail(why, "bytes after its end");
    }
    // The canonical runtime info in place of the one read.
    alignas(RuntimeInfo) u8 clean[sizeof(RuntimeInfo)]{};
    std::memcpy(clean, &facts.runtime, sizeof(RuntimeInfo));
    std::memcpy(blob.data() + runtime_at, clean, sizeof(RuntimeInfo));
    return true;
}

bool CheckKey(std::string_view name, const std::vector<u8>& blob,
              const std::unordered_map<u64, MetaFacts>& metas, const Expect& expect,
              std::string& why) {
    using namespace Vulkan;
    Cursor c{blob.data(), blob.data() + blob.size()};
    const u32 version = c.Get<u32>();
    const u32 is_compute = c.Get<u32>();
    if (!c.ok || version != expect.key_version || is_compute > 1) {
        return Fail(why, "version or kind");
    }
    if (is_compute) {
        const u64 value = c.Get<u64>();
        const auto it = metas.find(value);
        if (!c.ok || c.Left() != 0 || it == metas.end() || it->second.sw != Shader::SwStage::Compute ||
            name != fmt::format("c_{:#018x}", value)) {
            return Fail(why, "compute key does not name a listed compute shader");
        }
        return true;
    }
    const u8* key_bytes = c.Take(sizeof(GraphicsPipelineKey));
    if (!key_bytes) {
        return Fail(why, "short");
    }
    const Raw<GraphicsPipelineKey> key{key_bytes};
    if (!expect.key_hash ||
        name != fmt::format("g_{:#018x}", expect.key_hash(key_bytes, sizeof(GraphicsPipelineKey)))) {
        return Fail(why, "its name is not its hash");
    }
    bool any = false;
    for (u32 stage = 0; stage < MaxShaderStages; ++stage) {
        const u64 hash = key->stage_hashes[stage];
        if (!hash) {
            continue;
        }
        const auto it = metas.find(hash);
        if ((stage != u32(Shader::SwStage::Fragment) && stage != u32(Shader::SwStage::Vertex)) ||
            it == metas.end() || u32(it->second.sw) != stage) {
            return Fail(why, "a stage that is not a listed shader of that stage");
        }
        any = true;
    }
    if (!any) {
        return Fail(why, "no stages");
    }
    const auto& k = *key;
    if (k.patch_control_points != 0 || k.num_color_attachments > AmdGpu::NUM_COLOR_BUFFERS ||
        k.motion_vectors != 0) {
        return Fail(why, "tessellation, attachments or motion vectors");
    }
    for (const auto format : k.vertex_buffer_formats) {
        if (!ValidFormat(u32(format))) {
            return Fail(why, "vertex buffer format");
        }
    }
    using BF = AmdGpu::BlendControl::BlendFactor;
    const auto factor_ok = [](BF f) {
        const u32 v = u32(f);
        return v <= u32(BF::SrcAlphaSaturate) || (v >= u32(BF::ConstantColor) && v <= u32(BF::OneMinusConstantAlpha));
    };
    const auto func_ok = [](AmdGpu::BlendControl::BlendFunc f) {
        return u32(f) <= u32(AmdGpu::BlendControl::BlendFunc::ReverseSubtract);
    };
    for (u32 i = 0; i < k.num_color_attachments; ++i) {
        const auto& cb = k.color_buffers[i];
        const auto& blend = k.blend_controls[i];
        if (!expect.has_color_format || !expect.has_color_format(u32(cb.data_format), u32(cb.num_format))) {
            return Fail(why, "color buffer format the game has no Vulkan format for");
        }
        if (!factor_ok(blend.color_src_factor) || !factor_ok(blend.color_dst_factor) ||
            !func_ok(blend.color_func) ||
            (blend.separate_alpha_blend && (!factor_ok(blend.alpha_src_factor) ||
                                            !factor_ok(blend.alpha_dst_factor) ||
                                            !func_ok(blend.alpha_func))) ||
            u32(k.write_masks[i]) > 0xf) {
            return Fail(why, "blend state out of range");
        }
    }
    switch (u32(k.logic_op)) {
    case 0x00: case 0x11: case 0x22: case 0x33: case 0x44: case 0x55: case 0x5a: case 0x66:
    case 0x77: case 0x88: case 0x99: case 0xaa: case 0xbb: case 0xcc: case 0xdd: case 0xee:
    case 0xff:
        break;
    default:
        return Fail(why, "logic op");
    }
    if (!IsSamples(k.num_samples) || !IsSamples(k.depth_samples) ||
        !std::all_of(k.color_samples.begin(), k.color_samples.end(),
                     [](u8 n) { return n == 0 || IsSamples(n); })) {
        return Fail(why, "sample counts");
    }
    const u32 z = u32(k.z_format), stencil = u32(k.stencil_format);
    if (z == 2 || stencil > 1) {
        return Fail(why, "depth format");
    }
    switch (k.prim_type) {
    case AmdGpu::PrimitiveType::PointList: case AmdGpu::PrimitiveType::LineList:
    case AmdGpu::PrimitiveType::LineStrip: case AmdGpu::PrimitiveType::TriangleList:
    case AmdGpu::PrimitiveType::TriangleFan: case AmdGpu::PrimitiveType::TriangleStrip:
    case AmdGpu::PrimitiveType::PatchPrimitive: case AmdGpu::PrimitiveType::AdjLineList:
    case AmdGpu::PrimitiveType::AdjLineStrip: case AmdGpu::PrimitiveType::AdjTriangleList:
    case AmdGpu::PrimitiveType::AdjTriangleStrip: case AmdGpu::PrimitiveType::RectList:
    case AmdGpu::PrimitiveType::LineLoop: case AmdGpu::PrimitiveType::QuadList:
    case AmdGpu::PrimitiveType::QuadStrip: case AmdGpu::PrimitiveType::Polygon:
        break;
    default:
        return Fail(why, "primitive type");
    }
    if (u32(k.polygon_mode) > u32(AmdGpu::PolygonMode::Fill)) {
        return Fail(why, "polygon mode");
    }
    // The key's trailing padding (after the primitive's bitfields): zero in a list (the cache
    // writes old memory there; tools/shader_list.py zeroes it, and the key's hash is of zeros).
    {
        constexpr size_t prim_word = offsetof(GraphicsPipelineKey, motion_vectors) + 8;
        if (!Zeros(key_bytes + prim_word + 4, sizeof(GraphicsPipelineKey) - prim_word - 4)) {
            return Fail(why, "data in the key's padding");
        }
    }
    // SerializationSupport: three vertex input lists (whole static_vectors), the multisample
    // state (a Vulkan struct with two pointers), the tessellation helpers' SPIR-V.
    using SS = GraphicsPipeline::SerializationSupport;
    const u8* attrs = c.Take(sizeof(SS::vertex_attributes));
    const u8* bindings = c.Take(sizeof(SS::vertex_bindings));
    const u8* divisors = c.Take(sizeof(SS::divisors));
    const u8* ms = c.Take(sizeof(SS::multisampling));
    if (!ms) {
        return Fail(why, "short");
    }
    {
        const Raw<decltype(SS::vertex_attributes)> a{attrs};
        const Raw<decltype(SS::vertex_bindings)> b{bindings};
        const Raw<decltype(SS::divisors)> d{divisors};
        if (StaticSize(*a) > MaxVertexBufferCount || StaticSize(*b) > MaxVertexBufferCount ||
            StaticSize(*d) > MaxVertexBufferCount) {
            return Fail(why, "vertex input counts");
        }
        for (const auto& attr : *a) {
            if (attr.location >= 32 || attr.binding >= MaxVertexBufferCount ||
                !ValidFormat(u32(attr.format))) {
                return Fail(why, "vertex attribute description");
            }
        }
        for (const auto& bind : *b) {
            if (bind.binding >= MaxVertexBufferCount || u32(bind.inputRate) > 1 ||
                bind.stride > 4096) {
                return Fail(why, "vertex binding description");
            }
        }
        for (const auto& div : *d) {
            if (div.binding >= MaxVertexBufferCount) {
                return Fail(why, "vertex divisor description");
            }
        }
        const auto unused = [](const auto& list, size_t elem) {
            const u8* first = reinterpret_cast<const u8*>(list.data()) + list.size() * elem;
            const u8* last = reinterpret_cast<const u8*>(list.data()) + list.capacity() * elem;
            return Zeros(first, size_t(last - first));
        };
        if (!unused(*a, sizeof(vk::VertexInputAttributeDescription)) ||
            !unused(*b, sizeof(vk::VertexInputBindingDescription)) ||
            !unused(*d, sizeof(vk::VertexInputBindingDivisorDescriptionEXT))) {
            return Fail(why, "data in unused vertex input slots");
        }
    }
    {
        const Raw<vk::PipelineMultisampleStateCreateInfo> m{ms};
        if (m->sType != vk::StructureType::ePipelineMultisampleStateCreateInfo || m->pNext ||
            m->pSampleMask || u32(m->flags) != 0 || !IsSamples(u32(m->rasterizationSamples)) ||
            u32(m->sampleShadingEnable) > 1 || u32(m->alphaToCoverageEnable) > 1 ||
            u32(m->alphaToOneEnable) > 1 || !(m->minSampleShading >= 0.0f && m->minSampleShading <= 1.0f)) {
            return Fail(why, "multisample state (pointers, or out of range)");
        }
    }
    const bool rect_quad = k.prim_type == AmdGpu::PrimitiveType::RectList ||
                           k.prim_type == AmdGpu::PrimitiveType::QuadList;
    for (int i = 0; i < 2; ++i) {
        u64 n = 0;
        const u8* code = Vector(c, 4, MaxSpirvWords, n);
        if (!code) {
            return Fail(why, "tessellation helper");
        }
        // Generated by the game itself (EmitAuxilaryTessShader) for rect and quad lists only; the
        // game makes them again rather than handing a list's SPIR-V to the driver.
        if (n && (!rect_quad || code[0] != 0x03 || code[1] != 0x02 || code[2] != 0x23 || code[3] != 0x07)) {
            return Fail(why, "tessellation helper code where none can be");
        }
    }
    if (c.Left() != 0) {
        return Fail(why, "bytes after its end");
    }
    return true;
}

std::optional<Parsed> Parse(std::span<const u8> data, const Expect& expect, std::string& why) {
    if (data.size() > MaxListBytes) {
        why = "larger than any list";
        return std::nullopt;
    }
    if (HeaderBuild(data).empty()) {
        why = "not a shader list of this format";
        return std::nullopt;
    }
    Cursor c{data.data() + Magic.size(), data.data() + data.size()};
    Parsed out;
    out.meta_version = c.Get<u32>();
    out.binary_version = c.Get<u32>();
    out.key_version = c.Get<u32>();
    out.build.assign(reinterpret_cast<const char*>(c.Take(16)), 16);
    if (out.build != expect.build) {
        why = fmt::format("for shader build {}, this is {}", out.build, expect.build);
        return std::nullopt;
    }
    if (out.meta_version != expect.meta_version || out.binary_version != expect.binary_version ||
        out.key_version != expect.key_version) {
        why = fmt::format("for other cache versions ({} {} {})", out.meta_version,
                          out.binary_version, out.key_version);
        return std::nullopt;
    }
    // A section's count: within its cap and within what the bytes left could hold.
    const auto count = [&](u32 cap, size_t smallest) -> std::optional<u32> {
        const u32 n = c.Get<u32>();
        if (!c.ok || n > cap || u64(n) * smallest > c.Left()) {
            c.ok = false;
            return std::nullopt;
        }
        return n;
    };
    const auto str = [&](size_t cap) -> std::optional<std::string> {
        const u16 n = c.Get<u16>();
        const u8* at = c.ok ? c.Take(n) : nullptr;
        if (!at || n > cap) {
            c.ok = false;
            return std::nullopt;
        }
        return std::string(reinterpret_cast<const char*>(at), n);
    };
    const auto blob = [&](size_t cap) -> std::optional<std::vector<u8>> {
        const u32 n = c.Get<u32>();
        const u8* at = c.ok && n <= cap ? c.Take(n) : nullptr;
        if (!at) {
            c.ok = false;
            return std::nullopt;
        }
        return std::vector<u8>(at, at + n);
    };
    const auto drop = [&](std::string_view what, const std::string& reason) {
        if (out.left_out++ == 0) {
            out.first_left_out = fmt::format("{}: {}", what, reason);
        }
    };
    const auto file_ok = [](const std::string& f, bool raw) {
        if (f == "eboot.bin") {
            return raw;
        }
        if (raw || f.size() < 6 || f.size() > 53 || !f.ends_with(".farc")) {
            return false;
        }
        return std::all_of(f.begin(), f.end() - 5, [](char ch) {
            return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
                   ch == '_';
        });
    };
    const auto name_ok = [](const std::string& s, std::string_view prefix) {
        if (s.size() != prefix.size() + 18 || !s.starts_with(prefix) ||
            s.compare(prefix.size(), 2, "0x") != 0) {
            return false;
        }
        return std::all_of(s.begin() + prefix.size() + 2, s.end(), [](char ch) {
            return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
        });
    };

    std::vector<std::pair<u64, Location>> locations;
    if (const auto n = count(MaxLocations, 8 + 2 + 20 + 4)) {
        for (u32 i = 0; c.ok && i < *n; ++i) {
            const u64 hash = c.Get<u64>();
            Location where{};
            if (auto f = str(64)) {
                where.file = std::move(*f);
            }
            if (const u8* sha1 = c.Take(20)) {
                std::memcpy(where.sha1.data(), sha1, 20);
            }
            where.footer = c.Get<u32>();
            locations.emplace_back(hash, std::move(where));
        }
    }
    std::vector<std::pair<std::string, std::vector<u8>>> metas, keys;
    for (auto* section : {&metas, &keys}) {
        const auto n = count(section == &metas ? MaxMetas : MaxKeys, 2 + 4);
        for (u32 i = 0; n && c.ok && i < *n; ++i) {
            auto name = str(64);
            auto bytes = blob(section == &metas ? MaxMetaBytes : (size_t{1} << 20));
            if (name && bytes) {
                section->emplace_back(std::move(*name), std::move(*bytes));
            }
        }
    }
    std::vector<std::pair<u64, std::vector<u8>>> sharps;
    if (const auto n = count(MaxSharps, 8 + 4)) {
        for (u32 i = 0; c.ok && i < *n; ++i) {
            const u64 perm = c.Get<u64>();
            if (auto bytes = blob(4 + 20 * size_t(Vulkan::MaxVertexBufferCount))) {
                sharps.emplace_back(perm, std::move(*bytes));
            }
        }
    }
    if (!c.ok) {
        why = "damaged (a count, length or size does not fit)";
        return std::nullopt;
    }
    if (c.Left() != 0) {
        why = "bytes after the last section";
        return std::nullopt;
    }

    // Entries: each through its checks; one that fails is left out.
    std::unordered_set<std::string> names;
    for (auto& [name, bytes] : metas) {
        MetaFacts facts{};
        std::string reason;
        if (!name_ok(name, "") || !names.insert(name).second) {
            drop("meta", "name");
        } else if (!CheckMeta(bytes, out.meta_version, out.binary_version, facts, reason)) {
            drop("meta", reason);
        } else if (name != fmt::format("{:#018x}", facts.perm_hash)) {
            drop("meta", "its name is not its permutation hash");
        } else {
            out.facts.emplace(facts.perm_hash, facts);
            out.metas.emplace_back(std::move(name), std::move(bytes));
        }
    }
    std::unordered_set<u64> programs;
    for (const auto& [perm, facts] : out.facts) {
        programs.insert(facts.pgm_hash);
    }
    std::unordered_set<u64> located;
    for (auto& [hash, where] : locations) {
        const bool raw = std::all_of(where.sha1.begin(), where.sha1.end(), [](u8 b) { return !b; });
        if (!file_ok(where.file, raw) || !programs.contains(hash) || !located.insert(hash).second) {
            drop("location", "file name, program or twice");
            continue;
        }
        out.locations.emplace_back(hash, std::move(where));
    }
    names.clear();
    for (auto& [name, bytes] : keys) {
        std::string reason;
        if ((!name_ok(name, "g_") && !name_ok(name, "c_")) || !names.insert(name).second) {
            drop("key", "name");
        } else if (!CheckKey(name, bytes, out.facts, expect, reason)) {
            drop("key", reason);
        } else {
            out.keys.emplace_back(std::move(name), std::move(bytes));
        }
    }
    for (auto& [perm, bytes] : sharps) {
        const auto it = out.facts.find(perm);
        u32 n = 0;
        if (bytes.size() >= 4) {
            std::memcpy(&n, bytes.data(), 4);
        }
        if (it == out.facts.end() || it->second.sw != Shader::SwStage::Vertex ||
            n > Vulkan::MaxVertexBufferCount || bytes.size() != 4 + size_t(n) * 20 ||
            out.sharps.contains(perm)) {
            drop("sharps", "not count + 20-byte entries of a listed vertex shader");
            continue;
        }
        auto& set = out.sharps[perm];
        for (u32 i = 0; i < n; ++i) {
            std::pair<u32, std::array<u32, 4>> entry;
            std::memcpy(&entry.first, &bytes[4 + size_t(i) * 20], 4);
            std::memcpy(entry.second.data(), &bytes[8 + size_t(i) * 20], 16);
            set.push_back(entry);
        }
    }
    return out;
}

} // namespace ShaderList
