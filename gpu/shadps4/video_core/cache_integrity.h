// SPDX-License-Identifier: GPL-2.0-or-later
// lbppc (#68/#82/#46): pairing check between a cached shader's metadata and its SPIR-V.
//
// The pipeline cache keeps a permutation's metadata (<perm hash>.meta) and its code
// (<program>_<index>_v<n>.spv) in two files written one after the other by a queue the game does
// not drain at exit, and pruned one file at a time by age. Nothing tied the two together: a meta
// from one write and code from another loaded as one permutation. The meta written by this build
// ends with a trailer naming the code it was written with (FNV-1a 64 of the SPIR-V words); a load
// whose code does not match is refused and the permutation compiles from the game's code in play.
// Header only (no other dependencies), so the test builds without the renderer.

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace CacheIntegrity {

/// Stored little-endian: the bytes "BLPSPVH1".
inline constexpr std::uint64_t TrailerMagic = 0x3148565053504C42ull;
inline constexpr std::size_t TrailerSize = 16;
inline constexpr std::uint32_t SpirvMagic = 0x07230203u;

inline std::uint64_t SpirvHash(std::span<const std::uint32_t> words) {
    std::uint64_t h = 0xcbf29ce484222325ull;
    for (const std::uint32_t w : words) {
        for (int i = 0; i < 4; ++i) {
            h = (h ^ ((w >> (8 * i)) & 0xffu)) * 0x100000001b3ull;
        }
    }
    // 0 means "no trailer" to the readers below.
    return h ? h : 1;
}

/// A module the driver could be given: SPIR-V magic and at least the five header words.
inline bool SpirvLooksValid(std::span<const std::uint32_t> words) {
    return words.size() >= 5 && words[0] == SpirvMagic;
}

/// True when the blob ends with a trailer (16 bytes starting with the magic).
inline bool EndsWithTrailer(const std::uint8_t* data, std::size_t size) {
    if (!data || size < TrailerSize) {
        return false;
    }
    std::uint64_t magic = 0;
    std::memcpy(&magic, data + size - TrailerSize, 8);
    return magic == TrailerMagic;
}

/// Removes a trailer the blob ends with (a meta collected from a cache into the shader list, or
/// one about to get a new trailer); true when one was removed.
inline bool StripTrailer(std::vector<std::uint8_t>& meta) {
    if (!EndsWithTrailer(meta.data(), meta.size())) {
        return false;
    }
    meta.resize(meta.size() - TrailerSize);
    return true;
}

/// Ends the meta with a trailer for spv_hash; a trailer it already ends with is replaced, not
/// stacked (two trailers would read as "no trailer" and the meta's fields would look damaged).
inline void AppendTrailer(std::vector<std::uint8_t>& meta, std::uint64_t spv_hash) {
    StripTrailer(meta);
    const std::size_t at = meta.size();
    meta.resize(at + TrailerSize);
    std::memcpy(meta.data() + at, &TrailerMagic, 8);
    std::memcpy(meta.data() + at + 8, &spv_hash, 8);
}

/// The bytes left after the meta's fields: exactly a trailer gives its hash; anything else (an
/// older meta, or the shader list's) gives 0, "not checked".
inline std::uint64_t ParseTrailer(const std::uint8_t* rest, std::size_t size) {
    if (size != TrailerSize || !rest) {
        return 0;
    }
    std::uint64_t magic = 0, hash = 0;
    std::memcpy(&magic, rest, 8);
    std::memcpy(&hash, rest + 8, 8);
    return magic == TrailerMagic ? hash : 0;
}

enum class Verdict { Unchecked, Match, Mismatch, NotSpirv };

/// expected: ParseTrailer's result for the meta; words: the code loaded under the meta's name.
inline Verdict Check(std::uint64_t expected, std::span<const std::uint32_t> words) {
    if (!SpirvLooksValid(words)) {
        return Verdict::NotSpirv;
    }
    if (expected == 0) {
        return Verdict::Unchecked;
    }
    return SpirvHash(words) == expected ? Verdict::Match : Verdict::Mismatch;
}

} // namespace CacheIntegrity
