// lbppc (0.2.1): the shader list read as hostile bytes (video_core/shader_list.cpp). Lists now come
// from other players (the launcher's sharing, merged on the server), so the game's reader must
// take any bytes without crashing, hanging or using a value it did not check.
//
// - a valid synthetic list (fragment, vertex with fetch attributes, compute; graphics and compute
//   keys; locations; attribute V#s) is read whole;
// - every truncation of it is refused; every count, length and size field set huge is refused;
// - one entry made hostile in each way the checks know (an SRT walker, a geometry stage, resource
//   counts past their lists, a bitset std::bitset would throw on, pointers in the multisample
//   state, nine color attachments, a path in a file name, ...) is left out, the rest kept;
// - random mutations (byte flips, count fields, inserted and deleted bytes, random tails after a
//   valid header): no crash, and every entry kept passes its checks again;
// - the layout scripts/shader_list_format.py assumes (its LAYOUT table) is this build's: the
//   LAYOUT lines below; tests/test_shader_list_format.py checks that they match the Python table.
//
// ninja -C out/gpu shader-list-test, then run it. No GPU, no game files. LBPPC_FUZZ_ROUNDS sets the
// number of random rounds (default 40000).

#undef NDEBUG
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <new>
#include <optional>
#include <random>
#include <string>
#include <tuple>
#include <vector>

#include <fmt/format.h>

#include "common/serdes.h"
#include "shader_recompiler/frontend/fetch_shader.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/specialization.h"
#include "video_core/cache_pairing.h"
#include "video_core/renderer_vulkan/vk_compute_pipeline.h"
#include "video_core/renderer_vulkan/vk_graphics_pipeline.h"
#include "video_core/shader_list.h"

using namespace Shader;

namespace {

int failures = 0;
#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                            \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

constexpr u32 MetaVersion = 11, BinaryVersion = 22, KeyVersion = 9;
constexpr std::string_view Build = "0123456789abcdef";

u64 TestHash(const void* p, size_t n) {
    u64 h = 0x9e3779b97f4a7c15ULL;
    for (size_t i = 0; i < n; ++i) {
        h = (h ^ static_cast<const u8*>(p)[i]) * 0x100000001b3ULL;
    }
    return h;
}
bool TestColorFormat(u32 data_format, u32) {
    return data_format < 40;
}
ShaderList::Expect TestExpect() {
    ShaderList::Expect e{};
    e.meta_version = MetaVersion;
    e.binary_version = BinaryVersion;
    e.key_version = KeyVersion;
    e.build = Build;
    e.has_color_format = TestColorFormat;
    e.key_hash = TestHash;
    return e;
}

struct Bytes {
    std::vector<u8> v;
    template <typename T>
    size_t Put(const T& value) {
        const size_t at = v.size();
        v.resize(at + sizeof(T));
        std::memcpy(v.data() + at, &value, sizeof(T));
        return at;
    }
    size_t PutRaw(const void* p, size_t n) {
        const size_t at = v.size();
        v.insert(v.end(), static_cast<const u8*>(p), static_cast<const u8*>(p) + n);
        return at;
    }
};

/// A T made in zeroed memory (padding and unused slots zero, as the cache writer leaves them).
template <typename T>
struct Clean {
    alignas(T) u8 bytes[sizeof(T)]{};
    T* p;
    template <typename... A>
    explicit Clean(A&&... a) : p{new (bytes) T{std::forward<A>(a)...}} {}
    T* operator->() {
        return p;
    }
};

struct Meta {
    std::vector<u8> blob;
    u64 perm{};
    size_t runtime_at{}, bits_at{}, info_at{}, flat_at{}, srt_at{}, fetch_count_at{};
};

Meta MakeMeta(SwStage sw, HwStage hw, u64 pgm, u64 idx, u32 attributes = 0) {
    Meta m;
    Bytes b;
    m.perm = CachePairing::PermHash(pgm, idx);
    b.Put(MetaVersion);
    b.Put(BinaryVersion);
    b.Put(m.perm);
    b.Put(u64(idx));
    b.Put(Backend::Bindings{});
    Clean<RuntimeInfo> ri;
    ri->Initialize(hw, sw);
    if (hw == HwStage::Compute) {
        ri->hw.cs.workgroup_size = {64, 1, 1};
    }
    m.runtime_at = b.PutRaw(ri.bytes, sizeof(RuntimeInfo));
    b.Put(u64(128));
    m.bits_at = b.v.size();
    for (int i = 0; i < 128; ++i) {
        b.Put(u8(i % 3 ? '0' : '1'));
    }
    if (attributes) {
        b.Put(u64(sizeof(Gcn::FetchShaderData)));
        b.Put(u32(64));
        b.Put(s8(-1));
        b.Put(s8(-1));
        m.fetch_count_at = b.Put(u64(attributes));
        for (u32 i = 0; i < attributes; ++i) {
            Gcn::VertexAttribute a{};
            a.dest_vgpr = u8(4 * i);
            a.num_elements = 4;
            a.sgpr_base = 2;
            a.dword_offset = u8(4 * i);
            b.Put(a);
        }
    } else {
        b.Put(u64(0));
    }
    b.Put(u64(attributes));
    for (u32 i = 0; i < attributes; ++i) {
        Clean<VsAttribSpecialization> a;
        b.PutRaw(a.bytes, sizeof(VsAttribSpecialization));
    }
    for (int i = 0; i < 4; ++i) {
        b.Put(u64(0)); // buffers, images, fmasks, samplers
    }
    Clean<InfoPersistent> info{hw, sw, pgm};
    m.info_at = b.PutRaw(info.bytes, sizeof(InfoPersistent));
    m.flat_at = b.Put(u64(16));
    for (int i = 0; i < 16; ++i) {
        b.Put(u32(i));
    }
    m.srt_at = b.Put(u64(0));
    b.Put(u64(0));
    b.Put(u32(16));
    b.Put(u32(0));
    m.blob = std::move(b.v);
    return m;
}

struct Key {
    std::string name;
    std::vector<u8> blob;
};

Key MakeGraphicsKey(u64 fragment, u64 vertex) {
    using namespace Vulkan;
    Clean<GraphicsPipelineKey> k;
    k->stage_hashes[u32(SwStage::Fragment)] = fragment;
    k->stage_hashes[u32(SwStage::Vertex)] = vertex;
    k->num_color_attachments = 1;
    k->color_buffers[0].data_format = AmdGpu::DataFormat(10);
    k->color_buffers[0].num_format = AmdGpu::NumberFormat(0);
    k->write_masks[0] = vk::ColorComponentFlags(0xf);
    k->logic_op = AmdGpu::ColorControl::LogicOp::Copy;
    k->num_samples = 1;
    k->depth_samples = 1;
    k->prim_type = AmdGpu::PrimitiveType::TriangleList;
    k->polygon_mode = AmdGpu::PolygonMode::Fill;
    k->z_format = AmdGpu::DepthBuffer::ZFormat::Z32Float;
    Bytes b;
    b.Put(KeyVersion);
    b.Put(u32(0));
    b.PutRaw(k.bytes, sizeof(GraphicsPipelineKey));
    Clean<GraphicsPipeline::SerializationSupport> sd;
    sd->multisampling = vk::PipelineMultisampleStateCreateInfo{
        .rasterizationSamples = vk::SampleCountFlagBits::e1};
    sd->vertex_bindings.push_back({.binding = 0, .stride = 16});
    sd->vertex_attributes.push_back({.location = 0, .binding = 0, .format = vk::Format::eR32G32B32A32Sfloat});
    b.PutRaw(&sd->vertex_attributes, sizeof(sd->vertex_attributes));
    b.PutRaw(&sd->vertex_bindings, sizeof(sd->vertex_bindings));
    b.PutRaw(&sd->divisors, sizeof(sd->divisors));
    b.PutRaw(&sd->multisampling, sizeof(sd->multisampling));
    b.Put(u64(0));
    b.Put(u64(0));
    return {fmt::format("g_{:#018x}", TestHash(k.bytes, sizeof(GraphicsPipelineKey))), std::move(b.v)};
}

Key MakeComputeKey(u64 perm) {
    Bytes b;
    b.Put(KeyVersion);
    b.Put(u32(1));
    b.Put(perm);
    return {fmt::format("c_{:#018x}", perm), std::move(b.v)};
}

struct ListParts {
    std::vector<std::tuple<u64, std::string, std::array<u8, 20>, u32>> locations;
    std::vector<std::pair<std::string, std::vector<u8>>> metas, keys;
    std::vector<std::pair<u64, std::vector<u8>>> sharps;
    u32 versions[3] = {MetaVersion, BinaryVersion, KeyVersion};
    std::string build{Build};
};

std::vector<u8> Write(const ListParts& parts) {
    Bytes b;
    b.PutRaw(ShaderList::Magic.data(), ShaderList::Magic.size());
    for (const u32 v : parts.versions) {
        b.Put(v);
    }
    b.PutRaw(parts.build.data(), 16);
    const auto str = [&](const std::string& s) {
        b.Put(u16(s.size()));
        b.PutRaw(s.data(), s.size());
    };
    const auto blob = [&](const std::vector<u8>& v) {
        b.Put(u32(v.size()));
        b.PutRaw(v.data(), v.size());
    };
    b.Put(u32(parts.locations.size()));
    for (const auto& [h, f, sha1, footer] : parts.locations) {
        b.Put(h);
        str(f);
        b.PutRaw(sha1.data(), 20);
        b.Put(footer);
    }
    for (const auto* section : {&parts.metas, &parts.keys}) {
        b.Put(u32(section->size()));
        for (const auto& [name, bytes] : *section) {
            str(name);
            blob(bytes);
        }
    }
    b.Put(u32(parts.sharps.size()));
    for (const auto& [perm, bytes] : parts.sharps) {
        b.Put(perm);
        blob(bytes);
    }
    return std::move(b.v);
}

constexpr u64 FragmentProgram = 0x1111222233334444ULL, VertexProgram = 0x5555666677778888ULL,
              ComputeProgram = 0x9999aaaabbbbccccULL;

struct Fixture {
    Meta fragment = MakeMeta(SwStage::Fragment, HwStage::Fragment, FragmentProgram, 0);
    Meta vertex = MakeMeta(SwStage::Vertex, HwStage::Vertex, VertexProgram, 1, 2);
    Meta compute = MakeMeta(SwStage::Compute, HwStage::Compute, ComputeProgram, 0);
    Key graphics = MakeGraphicsKey(fragment.perm, vertex.perm);
    Key compute_key = MakeComputeKey(compute.perm);

    ListParts Parts() const {
        ListParts p;
        std::array<u8, 20> sha1{};
        sha1.fill(0xab);
        p.locations.emplace_back(FragmentProgram, "base_001.farc", sha1, 1234);
        p.locations.emplace_back(VertexProgram, "eboot.bin", std::array<u8, 20>{}, 99);
        for (const Meta* m : {&fragment, &vertex, &compute}) {
            p.metas.emplace_back(fmt::format("{:#018x}", m->perm), m->blob);
        }
        p.keys.emplace_back(graphics.name, graphics.blob);
        p.keys.emplace_back(compute_key.name, compute_key.blob);
        Bytes sharps;
        sharps.Put(u32(2));
        for (u32 i = 0; i < 2; ++i) {
            sharps.Put(u32(2 << 8 | 4 * i));
            sharps.Put(std::array<u32, 4>{i, 0, 16, 0x7f});
        }
        p.sharps.emplace_back(vertex.perm, sharps.v);
        return p;
    }
};

std::optional<ShaderList::Parsed> ParseBytes(const std::vector<u8>& data, std::string* why_out = nullptr) {
    std::string why;
    auto parsed = ShaderList::Parse(data, TestExpect(), why);
    if (why_out) {
        *why_out = why;
    }
    return parsed;
}

/// Every entry a parse kept passes its checks again (and stays as it is).
void Recheck(const ShaderList::Parsed& list) {
    const auto expect = TestExpect();
    for (const auto& [name, blob] : list.metas) {
        auto copy = blob;
        ShaderList::MetaFacts facts{};
        std::string why;
        CHECK(ShaderList::CheckMeta(copy, list.meta_version, list.binary_version, facts, why));
        CHECK(copy == blob);
    }
    for (const auto& [name, blob] : list.keys) {
        std::string why;
        CHECK(ShaderList::CheckKey(name, blob, list.facts, expect, why));
    }
}

void TestValid(const Fixture& f) {
    std::string why;
    const auto list = ParseBytes(Write(f.Parts()), &why);
    CHECK(list.has_value());
    if (!list) {
        std::printf("  valid list refused: %s\n", why.c_str());
        return;
    }
    CHECK(list->left_out == 0);
    if (list->left_out) {
        std::printf("  left out: %s\n", list->first_left_out.c_str());
    }
    CHECK(list->metas.size() == 3 && list->keys.size() == 2 && list->locations.size() == 2 &&
          list->sharps.size() == 1);
    Recheck(*list);
    std::printf("valid list: %zu bytes, read whole\n", Write(f.Parts()).size());
}

void TestWholeListRefusals(const Fixture& f) {
    const auto data = Write(f.Parts());
    // Every truncation.
    u32 refused = 0;
    for (size_t n = 0; n < data.size(); ++n) {
        const std::vector<u8> cut(data.begin(), data.begin() + n);
        refused += ParseBytes(cut) ? 0 : 1;
    }
    CHECK(refused == data.size());
    std::printf("truncations: %u of %zu refused\n", refused, data.size());
    // Bytes after the end, another build, other versions, another format.
    auto longer = data;
    longer.push_back(0);
    CHECK(!ParseBytes(longer));
    auto parts = f.Parts();
    parts.build = "fedcba9876543210";
    CHECK(!ParseBytes(Write(parts)));
    parts = f.Parts();
    parts.versions[2] = KeyVersion + 1;
    CHECK(!ParseBytes(Write(parts)));
    auto other = data;
    other[7] = '4';
    CHECK(!ParseBytes(other));
    // Larger than any list.
    std::vector<u8> huge(ShaderList::MaxListBytes + 1);
    std::memcpy(huge.data(), data.data(), 36);
    CHECK(!ParseBytes(huge));
    // Every count, length and size field set huge: find them by writing the list with markers.
    size_t at = 36;
    std::vector<size_t> fields{at}; // locations count
    const auto u32_at = [&](size_t pos) {
        u32 v;
        std::memcpy(&v, &data[pos], 4);
        return v;
    };
    const auto u16_at = [&](size_t pos) {
        u16 v;
        std::memcpy(&v, &data[pos], 2);
        return v;
    };
    const u32 locations = u32_at(at);
    at += 4;
    std::vector<size_t> strings, blobs;
    for (u32 i = 0; i < locations; ++i) {
        at += 8;
        strings.push_back(at);
        at += 2 + u16_at(at) + 20 + 4;
    }
    for (int section = 0; section < 2; ++section) {
        fields.push_back(at);
        const u32 n = u32_at(at);
        at += 4;
        for (u32 i = 0; i < n; ++i) {
            strings.push_back(at);
            at += 2 + u16_at(at);
            blobs.push_back(at);
            at += 4 + u32_at(at);
        }
    }
    fields.push_back(at);
    const u32 sharps = u32_at(at);
    at += 4;
    for (u32 i = 0; i < sharps; ++i) {
        at += 8;
        blobs.push_back(at);
        at += 4 + u32_at(at);
    }
    CHECK(at == data.size());
    u32 tried = 0, refused_fields = 0;
    for (const size_t pos : fields) {
        for (const u32 value : {0xffffffffu, 0x7fffffffu, ShaderList::MaxMetas + 1, 100000u}) {
            auto bad = data;
            std::memcpy(&bad[pos], &value, 4);
            ++tried;
            refused_fields += ParseBytes(bad) ? 0 : 1;
        }
    }
    for (const size_t pos : blobs) {
        for (const u32 value : {0xffffffffu, 0x7fffffffu, u32(ShaderList::MaxMetaBytes + 1)}) {
            auto bad = data;
            std::memcpy(&bad[pos], &value, 4);
            ++tried;
            refused_fields += ParseBytes(bad) ? 0 : 1;
        }
    }
    for (const size_t pos : strings) {
        auto bad = data;
        const u16 value = 0xffff;
        std::memcpy(&bad[pos], &value, 2);
        ++tried;
        refused_fields += ParseBytes(bad) ? 0 : 1;
    }
    CHECK(refused_fields == tried);
    std::printf("huge counts, lengths and sizes: %u of %u refused\n", refused_fields, tried);
}

/// One entry made hostile: the list is still read, that entry (and what depends on it) left out.
void TestEntryRefusals(const Fixture& f) {
    struct Case {
        const char* what;
        std::function<void(ListParts&)> spoil;
        size_t metas, keys, locations, sharps;
    };
    const auto meta_of = [](ListParts& p, int i) -> std::vector<u8>& { return p.metas[i].second; };
    const auto put64 = [](std::vector<u8>& v, size_t at, u64 x) { std::memcpy(&v[at], &x, 8); };
    const auto put32 = [](std::vector<u8>& v, size_t at, u32 x) { std::memcpy(&v[at], &x, 4); };
    const size_t fs_bits = f.fragment.runtime_at + offsetof(RuntimeInfo, hw) +
                           offsetof(HwFragmentRuntimeInfo, color_buffers) +
                           sizeof(HwFragmentRuntimeInfo::color_buffers);
    using K = Vulkan::GraphicsPipelineKey;
    using SS = Vulkan::GraphicsPipeline::SerializationSupport;
    const size_t key_at = 8, sdata_at = 8 + sizeof(K);
    const size_t ms_at = sdata_at + sizeof(SS::vertex_attributes) + sizeof(SS::vertex_bindings) +
                         sizeof(SS::divisors);
    // (A key whose bytes change no longer has its name as its hash: the cases that spoil a key
    // field are left out by that check too, which is also what keeps them out of the cache.)
    std::vector<Case> cases = {
        {"walker size", [&](ListParts& p) { put64(meta_of(p, 0), f.fragment.srt_at + 8, 64); }, 2, 1, 1, 1},
        {"walker pointer", [&](ListParts& p) { put64(meta_of(p, 0), f.fragment.srt_at, 0x401000); }, 2, 1, 1, 1},
        {"permutation index", [&](ListParts& p) { put64(meta_of(p, 2), 16, u64(1) << 40); }, 2, 1, 2, 1},
        {"geometry stage", [&](ListParts& p) {
             put32(meta_of(p, 0), f.fragment.runtime_at + 0, u32(SwStage::Geometry));
             put32(meta_of(p, 0), f.fragment.runtime_at + 4, u32(HwStage::Geometry)); }, 2, 1, 1, 1},
        {"info and runtime stages differ", [&](ListParts& p) {
             put32(meta_of(p, 0), f.fragment.info_at + offsetof(InfoPersistent, hw_stage), u32(HwStage::Vertex)); },
         2, 1, 1, 1},
        {"buffer count past its list", [&](ListParts& p) {
             std::vector<u8>& m = meta_of(p, 0);
             const Clean<InfoPersistent> probe;
             const size_t size_at = f.fragment.info_at +
                 (reinterpret_cast<const u8*>(&probe.p->images) - probe.bytes) - 8;
             put64(m, size_at, 0xffffffff); }, 2, 1, 1, 1},
        {"data in an unused resource slot", [&](ListParts& p) { meta_of(p, 0)[f.fragment.info_at + 100] = 7; }, 2, 1, 1, 1},
        {"bitset letter", [&](ListParts& p) { meta_of(p, 0)[f.fragment.bits_at + 5] = 'x'; }, 2, 1, 1, 1},
        {"bitset length", [&](ListParts& p) { put64(meta_of(p, 0), f.fragment.bits_at - 8, u64(1) << 40); }, 2, 1, 1, 1},
        {"flattened size", [&](ListParts& p) { put64(meta_of(p, 0), f.fragment.flat_at, 0xffffffffffffull); }, 2, 1, 1, 1},
        {"flattened size not the SRT's", [&](ListParts& p) { put32(meta_of(p, 0), f.fragment.srt_at + 16, 17); }, 2, 1, 1, 1},
        {"fetch attributes count", [&](ListParts& p) { put64(meta_of(p, 1), f.vertex.fetch_count_at, 1000); }, 2, 1, 1, 0},
        {"fetch attribute sgpr", [&](ListParts& p) { meta_of(p, 1)[f.vertex.fetch_count_at + 8 + 2] = 200; }, 2, 1, 1, 0},
        {"vertex motion vectors", [&](ListParts& p) {
             meta_of(p, 1)[f.vertex.runtime_at + offsetof(RuntimeInfo, hw) + offsetof(HwVertexRuntimeInfo, motion_vectors)] = 1; },
         2, 1, 1, 0},
        {"vertex outputs", [&](ListParts& p) {
             put32(meta_of(p, 1), f.vertex.runtime_at + offsetof(RuntimeInfo, hw), 9); }, 2, 1, 1, 0},
        {"fragment samples", [&](ListParts& p) { meta_of(p, 0)[fs_bits] = 0x30; }, 2, 1, 1, 1},
        {"compute workgroup", [&](ListParts& p) {
             put32(meta_of(p, 2), f.compute.runtime_at + offsetof(RuntimeInfo, hw) + offsetof(HwComputeRuntimeInfo, workgroup_size), 4096); },
         2, 1, 2, 1},
        {"meta name", [&](ListParts& p) { p.metas[0].first = "0x0000000000000001"; }, 2, 1, 1, 1},
        {"permutation hash not program+index", [&](ListParts& p) { put64(meta_of(p, 2), 16, 1); }, 2, 1, 2, 1},
        {"bytes after a meta", [&](ListParts& p) { meta_of(p, 0).push_back(0); }, 2, 1, 1, 1},
        {"key name", [&](ListParts& p) { p.keys[0].first[5] ^= 1; }, 3, 1, 2, 1},
        {"key: nine attachments", [&](ListParts& p) { put32(p.keys[0].second, key_at + offsetof(K, num_color_attachments), 9); }, 3, 1, 2, 1},
        {"key: multisample pNext", [&](ListParts& p) { put64(p.keys[0].second, ms_at + 8, 0xdeadbeef); }, 3, 1, 2, 1},
        {"key: stage not listed", [&](ListParts& p) { put64(p.keys[0].second, key_at, 0x42); }, 3, 1, 2, 1},
        {"key: bytes after", [&](ListParts& p) { p.keys[0].second.push_back(1); }, 3, 1, 2, 1},
        {"key: tessellation helper", [&](ListParts& p) {
             auto& k = p.keys[0].second;
             k.resize(k.size() - 16);
             const u64 n = 1;
             const u32 word = 0x07230203;
             k.insert(k.end(), reinterpret_cast<const u8*>(&n), reinterpret_cast<const u8*>(&n) + 8);
             k.insert(k.end(), reinterpret_cast<const u8*>(&word), reinterpret_cast<const u8*>(&word) + 4);
             const u64 zero = 0;
             k.insert(k.end(), reinterpret_cast<const u8*>(&zero), reinterpret_cast<const u8*>(&zero) + 8); },
         3, 1, 2, 1},
        {"compute key of a fragment shader", [&](ListParts& p) {
             p.keys[1] = {fmt::format("c_{:#018x}", f.fragment.perm), MakeComputeKey(f.fragment.perm).blob}; },
         3, 1, 2, 1},
        {"location: a path", [&](ListParts& p) { std::get<1>(p.locations[0]) = "../../x.farc"; }, 3, 2, 1, 1},
        {"location: a drive", [&](ListParts& p) { std::get<1>(p.locations[0]) = "C:\\x.farc"; }, 3, 2, 1, 1},
        {"location: eboot in an archive", [&](ListParts& p) { std::get<2>(p.locations[1]).fill(1); }, 3, 2, 1, 1},
        {"location of no listed program", [&](ListParts& p) { std::get<0>(p.locations[0]) = 7; }, 3, 2, 1, 1},
        {"sharps count", [&](ListParts& p) { put32(p.sharps[0].second, 0, 3); }, 3, 2, 2, 0},
        {"sharps of a fragment shader", [&](ListParts& p) { p.sharps[0].first = f.fragment.perm; }, 3, 2, 2, 0},
    };
    u32 passed = 0;
    for (auto& c : cases) {
        auto parts = f.Parts();
        c.spoil(parts);
        std::string why;
        const auto list = ParseBytes(Write(parts), &why);
        const bool ok = list && list->metas.size() == c.metas && list->keys.size() == c.keys &&
                        list->locations.size() == c.locations && list->sharps.size() == c.sharps &&
                        list->left_out > 0;
        if (!ok) {
            std::printf("FAIL entry case \"%s\": %s", c.what,
                        list ? fmt::format("{} metas, {} keys, {} locations, {} sharps, {} left out\n",
                                           list->metas.size(), list->keys.size(),
                                           list->locations.size(), list->sharps.size(),
                                           list->left_out)
                                   .c_str()
                             : fmt::format("list refused: {}\n", why).c_str());
            ++failures;
        } else {
            Recheck(*list);
            ++passed;
        }
    }
    std::printf("hostile entries: %u of %zu left out as expected\n", passed, cases.size());
}

void TestFuzz(const Fixture& f) {
    const auto data = Write(f.Parts());
    const char* env = std::getenv("LBPPC_FUZZ_ROUNDS");
    const u32 rounds = env ? u32(std::strtoul(env, nullptr, 10)) : 40000;
    std::mt19937_64 rng{0x5eed1234};
    const auto below = [&](size_t n) { return size_t(rng() % std::max<size_t>(n, 1)); };
    u32 read_whole = 0, read_part = 0, refused = 0;
    for (u32 round = 0; round < rounds; ++round) {
        auto bad = data;
        switch (round % 5) {
        case 0: // a few bytes anywhere
            for (size_t n = 1 + below(8); n--;) {
                bad[below(bad.size())] = u8(rng());
            }
            break;
        case 1: // a 32- or 64-bit field set to an edge value
        {
            const u64 values[] = {0, 1, 0xff, 0xffff, 0xffffffffull, 0x80000000ull, ~0ull,
                                  u64(1) << 40, 16, 128, 0xffffffffffffull};
            const size_t at = below(bad.size() - 8);
            const u64 v = values[below(std::size(values))];
            std::memcpy(&bad[at], &v, (rng() & 1) ? 8 : 4);
            break;
        }
        case 2: // bytes inserted or deleted
        {
            const size_t at = below(bad.size());
            if (rng() & 1) {
                bad.insert(bad.begin() + at, 1 + below(64), u8(rng()));
            } else {
                bad.erase(bad.begin() + at, bad.begin() + std::min(bad.size(), at + 1 + below(64)));
            }
            break;
        }
        case 3: // a valid header, then random bytes
        {
            bad.resize(36 + below(4096));
            for (size_t i = 36; i < bad.size(); ++i) {
                bad[i] = u8(rng());
            }
            break;
        }
        case 4: // inside one blob only: a valid list structure with a damaged entry
        {
            const size_t at = 36 + below(bad.size() - 36);
            for (size_t n = 1 + below(4); n--;) {
                bad[std::min(bad.size() - 1, at + below(32))] ^= u8(1 + below(255));
            }
            break;
        }
        }
        const auto list = ParseBytes(bad);
        if (!list) {
            ++refused;
            continue;
        }
        (list->left_out ? read_part : read_whole) += 1;
        Recheck(*list);
    }
    std::printf("random mutations: %u rounds, %u refused, %u read with entries left out, %u read "
                "whole (mutations that change nothing checked)\n",
                rounds, refused, read_part, read_whole);
}

/// The layout scripts/shader_list_format.py assumes (LAYOUT). Each line: name, the number the
/// Python table has, this build's value. tests/test_shader_list_format.py reads these lines.
void TestLayout() {
    using K = Vulkan::GraphicsPipelineKey;
    using SS = Vulkan::GraphicsPipeline::SerializationSupport;
    const Clean<InfoPersistent> info;
    const auto size_at = [&](const auto& list) {
        // static_vector: its storage, then its size (the cache writes it whole).
        return size_t(reinterpret_cast<const u8*>(&list) - info.bytes) + sizeof(list) - 8;
    };
    struct Line {
        const char* name;
        size_t python, actual;
    };
#define LAYOUT(name, python, actual) Line{name, python, size_t(actual)}
    const Line lines[] = {
        LAYOUT("Bindings", 8, sizeof(Backend::Bindings)),
        LAYOUT("RuntimeInfo", 184, sizeof(RuntimeInfo)),
        LAYOUT("RuntimeInfo.sw", 12, offsetof(RuntimeInfo, sw)),
        LAYOUT("RuntimeInfo.hw", 40, offsetof(RuntimeInfo, hw)),
        LAYOUT("FetchShaderData", 104, sizeof(Gcn::FetchShaderData)),
        LAYOUT("VertexAttribute", 8, sizeof(Gcn::VertexAttribute)),
        LAYOUT("VsAttribSpecialization", 12, sizeof(VsAttribSpecialization)),
        LAYOUT("BufferSpecialization", 12, sizeof(BufferSpecialization)),
        LAYOUT("ImageSpecialization", 24, sizeof(ImageSpecialization)),
        LAYOUT("FMaskSpecialization", 8, sizeof(FMaskSpecialization)),
        LAYOUT("SamplerSpecialization", 1, sizeof(SamplerSpecialization)),
        LAYOUT("InfoPersistent", 7544, sizeof(InfoPersistent)),
        LAYOUT("InfoPersistent.images", 2472, offsetof(InfoPersistent, images)),
        LAYOUT("InfoPersistent.samplers", 6832, offsetof(InfoPersistent, samplers)),
        LAYOUT("InfoPersistent.fmasks", 7480, offsetof(InfoPersistent, fmasks)),
        LAYOUT("InfoPersistent.pgm_hash", 7512, offsetof(InfoPersistent, pgm_hash)),
        LAYOUT("InfoPersistent.hw_stage", 7528, offsetof(InfoPersistent, hw_stage)),
        LAYOUT("InfoPersistent.sw_stage", 7532, offsetof(InfoPersistent, sw_stage)),
        LAYOUT("buffers.size_at", 2464, size_at(info.p->buffers)),
        LAYOUT("images.size_at", 6824, size_at(info.p->images)),
        LAYOUT("samplers.size_at", 7472, size_at(info.p->samplers)),
        LAYOUT("fmasks.size_at", 7496, size_at(info.p->fmasks)),
        LAYOUT("BufferResource", 44, sizeof(BufferResource)),
        LAYOUT("ImageResource", 68, sizeof(ImageResource)),
        LAYOUT("SamplerResource", 40, sizeof(SamplerResource)),
        LAYOUT("FMaskResource", 2, sizeof(FMaskResource)),
        LAYOUT("NUM_BUFFERS", 56, NUM_BUFFERS),
        LAYOUT("NUM_IMAGES", 64, NUM_IMAGES),
        LAYOUT("NUM_SAMPLERS", 16, NUM_SAMPLERS),
        LAYOUT("NUM_FMASKS", 8, NUM_FMASKS),
        LAYOUT("PersistentSrtInfo", 24, sizeof(PersistentSrtInfo)),
        LAYOUT("GraphicsPipelineKey", 352, sizeof(K)),
        LAYOUT("GPK.vertex_buffer_formats", 48, offsetof(K, vertex_buffer_formats)),
        LAYOUT("GPK.patch_control_points", 176, offsetof(K, patch_control_points)),
        LAYOUT("GPK.num_color_attachments", 180, offsetof(K, num_color_attachments)),
        LAYOUT("GPK.color_buffers", 184, offsetof(K, color_buffers)),
        LAYOUT("GPK.blend_controls", 248, offsetof(K, blend_controls)),
        LAYOUT("GPK.write_masks", 280, offsetof(K, write_masks)),
        LAYOUT("GPK.logic_op", 316, offsetof(K, logic_op)),
        LAYOUT("GPK.num_samples", 320, offsetof(K, num_samples)),
        LAYOUT("GPK.depth_samples", 321, offsetof(K, depth_samples)),
        LAYOUT("GPK.color_samples", 322, offsetof(K, color_samples)),
        LAYOUT("GPK.motion_vectors", 336, offsetof(K, motion_vectors)),
        LAYOUT("GPK.depth_bits", 340, offsetof(K, motion_vectors) + 4),
        LAYOUT("GPK.prim_bits", 344, offsetof(K, motion_vectors) + 8),
        LAYOUT("SS.vertex_attributes", 520, sizeof(SS::vertex_attributes)),
        LAYOUT("SS.vertex_bindings", 392, sizeof(SS::vertex_bindings)),
        LAYOUT("SS.divisors", 264, sizeof(SS::divisors)),
        LAYOUT("SS.multisampling", 48, sizeof(SS::multisampling)),
        LAYOUT("MaxShaderStages", 6, Vulkan::MaxShaderStages),
        LAYOUT("NumScalarRegs", 104, IR::NumScalarRegs),
        LAYOUT("NumShaderUserData", 16, ShaderParams::NumShaderUserData),
    };
#undef LAYOUT
    u32 same = 0;
    for (const auto& line : lines) {
        if (line.python != line.actual) {
            std::printf("FAIL layout %s: the Python table says %zu, this build %zu\n", line.name,
                        line.python, line.actual);
            ++failures;
        } else {
            ++same;
        }
    }
    // The bitfields the Python checks read by bit position.
    {
        Clean<K> k;
        k.p->prim_type = AmdGpu::PrimitiveType(31);
        CHECK(k.bytes[344] == 0x1f);
        Clean<K> d;
        d.p->z_format = AmdGpu::DepthBuffer::ZFormat(3);
        d.p->stencil_format = AmdGpu::DepthBuffer::StencilFormat(1);
        CHECK(d.bytes[340] == 0x07);
        Clean<HwFragmentRuntimeInfo> fs;
        fs.p->num_samples = 255;
        CHECK(fs.bytes[140] == 0xf0 && fs.bytes[141] == 0x0f);
    }
    std::printf("layout: %u of %zu lines as scripts/shader_list_format.py has them\n", same,
                std::size(lines));
}

} // namespace

int main() {
    const Fixture f;
    TestLayout();
    TestValid(f);
    TestWholeListRefusals(f);
    TestEntryRefusals(f);
    TestFuzz(f);
    if (failures) {
        std::printf("%d FAILED\n", failures);
        return 1;
    }
    std::printf("all passed\n");
    return 0;
}
