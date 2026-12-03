// Tests for the FARC resource index used to answer /r/<sha1> 404s from the game's files.
// Build and run (from the repository root, MSYS2 clang64):
//   clang++ -std=c++20 -O1 -Wall -Wextra -I gpu/bbnet/vendor/shadps4 tests/test_farc_index.cpp \
//       -o out/gpu-c/farc-index-test.exe && out/gpu-c/farc-index-test.exe

#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include "core/libraries/network/farc_index.h"

using namespace Libraries::Http::Farc;

static int failures = 0;
#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                            \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

static void Be32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(uint8_t(v >> 24));
    out.push_back(uint8_t(v >> 16));
    out.push_back(uint8_t(v >> 8));
    out.push_back(uint8_t(v));
}

struct Item {
    Sha1 sha;
    std::string data;
};

// A FARC: the files back to back, then the table, the count and "FARC".
static std::string WriteFarc(const std::filesystem::path& dir, const char* name,
                             const std::vector<Item>& items, bool bad_offset = false) {
    std::vector<uint8_t> out;
    std::vector<uint32_t> offsets;
    for (const auto& it : items) {
        offsets.push_back(uint32_t(out.size()));
        out.insert(out.end(), it.data.begin(), it.data.end());
    }
    for (size_t i = 0; i < items.size(); ++i) {
        out.insert(out.end(), items[i].sha.begin(), items[i].sha.end());
        Be32(out, bad_offset && i == 0 ? 0x7fffffffu : offsets[i]);
        Be32(out, uint32_t(items[i].data.size()));
    }
    Be32(out, uint32_t(items.size()));
    out.insert(out.end(), {'F', 'A', 'R', 'C'});
    const auto path = dir / name;
    std::FILE* f = std::fopen(path.string().c_str(), "wb");
    std::fwrite(out.data(), 1, out.size(), f);
    std::fclose(f);
    return path.string();
}

static Sha1 Hash(uint8_t seed) {
    Sha1 s{};
    for (size_t i = 0; i < s.size(); ++i) {
        s[i] = uint8_t(seed + i);
    }
    return s;
}

int main() {
    // Paths.
    const auto a = ResourceHashFromPath("/LITTLEBIGPLANETPS3_XML/r/032cf872311c1fd78b55c04bfee67d7f2e2df3ea");
    CHECK(a && (*a)[0] == 0x03 && (*a)[1] == 0x2c && (*a)[19] == 0xea);
    CHECK(ResourceHashFromPath("/lbp/r/032CF872311C1FD78B55C04BFEE67D7F2E2DF3EA?x=1"));
    CHECK(!ResourceHashFromPath("/lbp/r/032cf872"));
    CHECK(!ResourceHashFromPath("/lbp/r/zz2cf872311c1fd78b55c04bfee67d7f2e2df3ea"));
    CHECK(!ResourceHashFromPath("/lbp/user/somebody"));
    CHECK(!ResourceHashFromPath("/lbp/r/032cf872311c1fd78b55c04bfee67d7f2e2df3ea/x"));

    const auto dir = std::filesystem::temp_directory_path() / "lbppc-farc-index-test";
    std::filesystem::create_directories(dir);
    const std::string patch =
        WriteFarc(dir, "patch_001.farc", {{Hash(1), "newer one"}, {Hash(9), "only in patch"}});
    const std::string base = WriteFarc(dir, "base_001.farc",
                                       {{Hash(1), "older one"}, {Hash(2), "second"}, {Hash(3), ""}});
    const std::string broken = WriteFarc(dir, "broken.farc", {{Hash(4), "x"}, {Hash(5), "y"}}, true);
    {
        std::FILE* f = std::fopen((dir / "not.farc").string().c_str(), "wb");
        std::fputs("just some bytes, no table", f);
        std::fclose(f);
    }

    Index index;
    CHECK(index.AddArchive(patch) == 2);
    CHECK(index.AddArchive(base) == 2); // Hash(1) kept from the patch
    CHECK(index.AddArchive(broken) == 1); // the entry pointing outside the file is left out
    CHECK(index.AddArchive((dir / "not.farc").string()) == 0);
    CHECK(index.AddArchive((dir / "missing.farc").string()) == 0);
    CHECK(index.Size() == 5);
    CHECK(index.Archives().size() == 3);

    auto r = index.Read(Hash(1));
    CHECK(r && std::string(r->begin(), r->end()) == "newer one");
    r = index.Read(Hash(2));
    CHECK(r && std::string(r->begin(), r->end()) == "second");
    r = index.Read(Hash(9));
    CHECK(r && std::string(r->begin(), r->end()) == "only in patch");
    r = index.Read(Hash(3));
    CHECK(r && r->empty());
    r = index.Read(Hash(5));
    CHECK(r && std::string(r->begin(), r->end()) == "y");
    CHECK(!index.Read(Hash(4)));
    CHECK(!index.Read(Hash(7)));

    std::filesystem::remove_all(dir);
    if (failures == 0) {
        std::printf("farc-index-test: all passed\n");
        return 0;
    }
    std::printf("farc-index-test: %d failed\n", failures);
    return 1;
}
