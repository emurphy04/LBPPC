// lbppc (#68/#82/#46): the pipeline cache's meta/code pairing check (video_core/cache_integrity.h)
// on synthetic data. ninja -C out/gpu cache-integrity-test, then run it. No GPU, no game files.

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "video_core/cache_integrity.h"

using namespace CacheIntegrity;

namespace {

// A made-up module: SPIR-V header words, then filler that differs by seed.
std::vector<std::uint32_t> Module(std::uint32_t seed, std::size_t words = 64) {
    std::vector<std::uint32_t> spv{SpirvMagic, 0x00010600u, 0u, 100u + seed, 0u};
    for (std::size_t i = spv.size(); i < words; ++i) {
        spv.push_back(seed * 2654435761u + std::uint32_t(i));
    }
    return spv;
}

// A made-up meta body (the fields before the trailer).
std::vector<std::uint8_t> MetaBody(std::uint8_t fill, std::size_t size = 200) {
    return std::vector<std::uint8_t>(size, fill);
}

std::uint64_t TrailerOf(const std::vector<std::uint8_t>& meta, std::size_t body) {
    return ParseTrailer(meta.data() + body, meta.size() - body);
}

} // namespace

int main() {
    const auto a = Module(1), b = Module(2);

    // The hash is stable, never 0, and tells two modules apart (one word changed too).
    assert(SpirvHash(a) == SpirvHash(Module(1)));
    assert(SpirvHash(a) != SpirvHash(b));
    auto a2 = a;
    a2.back() ^= 1;
    assert(SpirvHash(a) != SpirvHash(a2));
    assert(SpirvHash(std::vector<std::uint32_t>{}) != 0);

    // A meta written with module a: its trailer reads back, and a passes.
    auto meta = MetaBody(0x11);
    AppendTrailer(meta, SpirvHash(a));
    assert(meta.size() == 200 + TrailerSize);
    assert(TrailerOf(meta, 200) == SpirvHash(a));
    assert(Check(TrailerOf(meta, 200), a) == Verdict::Match);

    // The write queue cut short at exit: the code file holds b (written), the meta is still a's.
    assert(Check(TrailerOf(meta, 200), b) == Verdict::Mismatch);
    // Damaged code (one word) is caught the same way.
    assert(Check(TrailerOf(meta, 200), a2) == Verdict::Mismatch);

    // An older meta (no trailer) or the shader list's: not checked, loaded as before.
    const auto old_meta = MetaBody(0x22);
    assert(TrailerOf(old_meta, 200) == 0);
    assert(Check(0, a) == Verdict::Unchecked);
    // Bytes after the fields that are not exactly a trailer are not taken for one.
    auto odd = MetaBody(0x33);
    odd.resize(odd.size() + 15, 0xaa);
    assert(TrailerOf(odd, 200) == 0);
    auto wrong_magic = MetaBody(0x44);
    AppendTrailer(wrong_magic, SpirvHash(a));
    wrong_magic[200] ^= 0xff;
    assert(TrailerOf(wrong_magic, 200) == 0);
    assert(ParseTrailer(nullptr, TrailerSize) == 0);

    // Code that is not SPIR-V (zeroed, truncated, or another file) is refused with or without a
    // trailer.
    auto zeroed = a;
    zeroed[0] = 0;
    assert(Check(SpirvHash(zeroed), zeroed) == Verdict::NotSpirv);
    assert(Check(0, std::vector<std::uint32_t>{SpirvMagic, 1u, 2u}) == Verdict::NotSpirv);
    assert(Check(0, std::vector<std::uint32_t>{}) == Verdict::NotSpirv);

    // The shader list's comparison: a meta written in play equals the list's blob plus a trailer.
    const auto list_blob = MetaBody(0x55);
    auto played = list_blob;
    AppendTrailer(played, SpirvHash(b));
    assert(played.size() == list_blob.size() + TrailerSize);
    assert(std::equal(list_blob.begin(), list_blob.end(), played.begin()));
    assert(ParseTrailer(played.data() + list_blob.size(), TrailerSize) == SpirvHash(b));

    // A second AppendTrailer replaces the first (the list's meta re-saved, a meta healed).
    auto twice = list_blob;
    AppendTrailer(twice, SpirvHash(a));
    AppendTrailer(twice, SpirvHash(b));
    assert(twice == played);
    assert(TrailerOf(twice, list_blob.size()) == SpirvHash(b));

    // A list built from a cache this build wrote carries the collector's trailer: stripped, the
    // list's meta is the bare fields (not checked against the collector's code), and a meta saved
    // from it carries only the player's own code's trailer.
    auto collected = list_blob;
    AppendTrailer(collected, SpirvHash(a)); // the collector's SPIR-V
    assert(EndsWithTrailer(collected.data(), collected.size()));
    assert(StripTrailer(collected));
    assert(collected == list_blob);
    assert(!StripTrailer(collected)); // nothing more to strip
    assert(!EndsWithTrailer(nullptr, 0));
    auto bare = MetaBody(0x66, 10);
    assert(!StripTrailer(bare) && bare.size() == 10); // shorter than a trailer: kept
    auto player = collected;
    AppendTrailer(player, SpirvHash(b));
    assert(player.size() == list_blob.size() + TrailerSize);
    assert(Check(TrailerOf(player, list_blob.size()), b) == Verdict::Match);

    std::printf("cache-integrity-test: all checks passed\n");
    return 0;
}
