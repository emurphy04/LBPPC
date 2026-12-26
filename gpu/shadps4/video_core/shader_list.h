// SPDX-FileCopyrightText: Copyright 2026 LBPPC
// SPDX-License-Identifier: GPL-2.0-or-later

// lbppc: the shader list read as hostile bytes. Lists now come from other players (the launcher's
// opt-in sharing, merged on the server), so nothing in one is trusted: every count, length and
// offset is checked against what is left and against a cap, every metadata and pipeline key blob
// is walked field by field with this build's types before the cache code (serdes Reader, which
// asserts, and copies whole structs) ever sees it, and every value the game uses as an index, a
// count, a pointer, a Vulkan enum or a switch case is checked against what the game accepts.
// A list that fails as a whole is not used ("ignore the list"); an entry that fails is left out.
//
// The same format and much the same checks are in scripts/shader_list_format.py (the tool, the
// launcher and the server use it): its LAYOUT table is checked against these types by
// tests/test_shader_list.cpp.
//
// Pure functions of their inputs (no device, no files): tests/test_shader_list.cpp feeds them
// truncated, oversized and randomly mutated lists.

#pragma once

#include <array>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "common/types.h"
#include "shader_recompiler/runtime_info.h"

namespace ShaderList {

inline constexpr std::string_view Magic = "LBPSLST3";
inline constexpr size_t MaxListBytes = size_t{128} << 20;
inline constexpr u32 MaxLocations = 16384;
inline constexpr u32 MaxMetas = 32768;
inline constexpr u32 MaxKeys = 65536;
inline constexpr u32 MaxSharps = 32768;
inline constexpr size_t MaxMetaBytes = size_t{512} << 10;
inline constexpr size_t MaxSpirvWords = 16384;
inline constexpr u64 MaxPermIndex = 4096;

struct Location {
    std::string file;
    std::array<u8, 20> sha1{};
    u32 footer{};
};

/// What a checked metadata blob holds that the list's other checks and the game need.
struct MetaFacts {
    u64 perm_hash{};
    u64 perm_idx{};
    u64 pgm_hash{};
    Shader::SwStage sw{};
    Shader::HwStage hw{};
    u32 attributes{}; ///< vertex fetch attributes
    Shader::RuntimeInfo runtime{}; ///< canonical (the blob holds these bytes after CheckMeta)
};

using Sharps = std::vector<std::pair<u32, std::array<u32, 4>>>;

struct Parsed {
    u32 meta_version{}, binary_version{}, key_version{};
    std::string build;
    std::vector<std::pair<u64, Location>> locations;
    std::vector<std::pair<std::string, std::vector<u8>>> metas; ///< checked, canonical
    std::unordered_map<u64, MetaFacts> facts;                    ///< by permutation hash
    std::vector<std::pair<std::string, std::vector<u8>>> keys;  ///< checked
    std::unordered_map<u64, Sharps> sharps;
    u32 left_out{}; ///< entries that failed their checks
    std::string first_left_out; ///< why the first of them failed
};

/// What the list must be for: this build's versions and shader build, and two things the pure
/// checks cannot know themselves (the game passes its own; tests pass stand-ins).
struct Expect {
    u32 meta_version{}, binary_version{}, key_version{};
    std::string_view build;
    /// Whether LiverpoolToVK::SurfaceFormat has a Vulkan format for a color buffer's data and
    /// number formats (it asserts when not).
    bool (*has_color_format)(u32 data_format, u32 num_format) = nullptr;
    /// std::hash<GraphicsPipelineKey> of a key's bytes: a key's name must be its hash (else it
    /// would be saved over another pipeline's cache file).
    u64 (*key_hash)(const void* key, size_t size) = nullptr;
};

/// A whole list. nullopt (and `why`) when the list is unusable: not this format, another build or
/// versions, damaged, over a cap.
std::optional<Parsed> Parse(std::span<const u8> data, const Expect& expect, std::string& why);

/// The shader build a list's header names, "" if the bytes are not a list of this format.
std::string HeaderBuild(std::span<const u8> data);

/// One metadata blob as a list holds it (no SRT walker, nothing after the SRT info). On success
/// the blob's runtime info is replaced by its canonical form (the stage's own fields only).
bool CheckMeta(std::vector<u8>& blob, u32 meta_version, u32 binary_version, MetaFacts& facts,
               std::string& why);

/// One pipeline key blob, against the list's checked metadata (by permutation hash).
bool CheckKey(std::string_view name, const std::vector<u8>& blob,
              const std::unordered_map<u64, MetaFacts>& metas, const Expect& expect,
              std::string& why);

/// FNV-1a of a list's bytes: the mark of a list installed, refused or struck.
u64 Fingerprint(std::span<const u8> data);

} // namespace ShaderList
