// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <cstring>
#include <optional>
#include <utility>
#include <vector>
#include "common/small_vector.h"
#include "common/types.h"
#include "shader_recompiler/info.h"

namespace Serialization {
struct Archive;
}

namespace Shader::Gcn {

struct VertexAttribute {
    enum InstanceIdType : u8 {
        None = 0,
        OverStepRate0 = 1,
        OverStepRate1 = 2,
        Plain = 3,
    };

    u8 dest_vgpr;     ///< Destination VGPR to load first component.
    u8 num_elements;  ///< Number of components to load
    u8 sgpr_base;     ///< SGPR that contains the pointer to the list of vertex V#
    u8 dword_offset;  ///< The dword offset of the V# that describes this attribute.
    u8 instance_data; ///< Indicates that the buffer will be accessed in instance rate
    u8 inst_offset;   ///< Instruction offset applied on the formatted buffer loads
    u8 data_format;   ///< Data format override when typed buffer loads are used
    u8 num_format;    ///< Number format override when typed buffer loads are used

    InstanceIdType GetStepRate() const {
        return static_cast<InstanceIdType>(instance_data);
    }

    /// lbppc: the V# as the game's memory holds it, or, while the first-start shader build
    /// translates a recorded vertex shader, as it was recorded (vk_pipeline_serialization.cpp).
    AmdGpu::Buffer RawSharp(const Shader::Info& info) const noexcept;

    AmdGpu::Buffer GetSharp(const Shader::Info& info) const noexcept;

    bool operator==(const VertexAttribute& other) const = default;
};

struct FetchShaderData {
    u32 size = 0;
    SmallVector<VertexAttribute, 8> attributes;
    s8 vertex_offset_sgpr = -1;   ///< SGPR of vertex offset from VADDR
    s8 instance_offset_sgpr = -1; ///< SGPR of instance offset from VADDR

    bool operator==(const FetchShaderData& other) const {
        return attributes == other.attributes && vertex_offset_sgpr == other.vertex_offset_sgpr &&
               instance_offset_sgpr == other.instance_offset_sgpr;
    }

    bool Empty() const {
        return size == 0;
    }

    void Serialize(Serialization::Archive& ar) const;
    bool Deserialize(Serialization::Archive& buffer);
};

// lbp3: compiler workers read captured fetch data instead of mutable guest pointers.
struct FetchShaderSnapshot {
    const Info* info{};
    std::optional<FetchShaderData> fetch;
    std::vector<AmdGpu::Buffer> buffers;
    void Capture(const Info& source);
};

class ScopedFetchShaderSnapshot {
public:
    explicit ScopedFetchShaderSnapshot(const FetchShaderSnapshot& snapshot);
    ~ScopedFetchShaderSnapshot();
private:
    const FetchShaderSnapshot* previous;
};

const u32* GetFetchShaderCode(const Info& info, u32 sgpr_base);

/// lbp3: the pipeline selection keeps the fetch shader as an optional (absent when empty).
inline std::optional<FetchShaderData> AsOptional(const FetchShaderData& data) {
    if (data.Empty()) {
        return std::nullopt;
    }
    return data;
}

bool ParseFetchShader(const Shader::Info& info, FetchShaderData& out_fetch_data);

/// lbppc: the first-start shader build (vk_pipeline_serialization.cpp) translates a recorded shader
/// without the game running, so there is no fetch shader in memory: ParseFetchShader returns the
/// recorded result instead while this is set (this thread only).
inline thread_local const std::optional<FetchShaderData>* g_fetch_shader_override = nullptr;

/// lbppc: likewise the vertex attributes' V#s as recorded (key: sgpr_base << 8 | dword_offset).
using RecordedSharps = std::vector<std::pair<u32, std::array<u32, 4>>>;
inline thread_local const RecordedSharps* g_attrib_sharp_override = nullptr;

inline AmdGpu::Buffer VertexAttribute::RawSharp(const Shader::Info& info) const noexcept {
    if (g_attrib_sharp_override) {
        AmdGpu::Buffer buffer{};
        const u32 key = u32(sgpr_base) << 8 | dword_offset;
        for (const auto& [k, raw] : *g_attrib_sharp_override) {
            if (k == key) {
                std::memcpy(&buffer, raw.data(), sizeof(buffer));
                break;
            }
        }
        return buffer;
    }
    return info.ReadUdReg<AmdGpu::Buffer>(sgpr_base, dword_offset);
}

} // namespace Shader::Gcn
