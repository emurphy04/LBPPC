// SPDX-FileCopyrightText: Copyright 2026 LBPPC
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

// lbppc: the resources in the game's own FARC archives, by SHA-1, so a resource the game server
// does not have (GET /r/<sha1> answered 404) can be answered from the game's files (http.cpp,
// AnswerLocalResource). Refresh answered 404 for 1,529 resources on 20-23 Nov 2026; 437 of them
// (1,290 of 6,008 requests) are in the game's own FARCs, mostly chunk1_001.farc.
//
// A FARC ends with its table and an 8-byte footer: entry count (u32, big endian) and "FARC".
// Each table entry is 28 bytes: the SHA-1 (20), offset (u32 BE) and size (u32 BE).

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Libraries::Http::Farc {

using Sha1 = std::array<uint8_t, 20>;

inline std::optional<Sha1> ParseSha1Hex(std::string_view hex) {
    if (hex.size() != 40) {
        return std::nullopt;
    }
    Sha1 out{};
    for (size_t i = 0; i < 20; ++i) {
        uint8_t byte = 0;
        for (size_t k = 0; k < 2; ++k) {
            const char c = hex[i * 2 + k];
            uint8_t v;
            if (c >= '0' && c <= '9') {
                v = static_cast<uint8_t>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                v = static_cast<uint8_t>(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                v = static_cast<uint8_t>(c - 'A' + 10);
            } else {
                return std::nullopt;
            }
            byte = static_cast<uint8_t>(byte << 4 | v);
        }
        out[i] = byte;
    }
    return out;
}

// The resource hash at the end of a /r/<sha1> path (a query string ignored), if it is one.
inline std::optional<Sha1> ResourceHashFromPath(std::string_view path) {
    path = path.substr(0, path.find('?'));
    const size_t at = path.rfind("/r/");
    if (at == std::string_view::npos) {
        return std::nullopt;
    }
    return ParseSha1Hex(path.substr(at + 3));
}

class Index {
public:
    struct Entry {
        uint32_t archive; // index into Archives()
        uint32_t offset;
        uint32_t size;
    };

    // Adds an archive's table. Returns the number of entries added (0 for a file that is not a
    // FARC or cannot be read). Entries already known from an earlier archive are kept.
    size_t AddArchive(const std::string& path) {
        std::FILE* f = Open(path);
        if (f == nullptr) {
            return 0;
        }
        size_t added = 0;
        uint8_t footer[8];
        long long file_size = -1;
        if (Seek(f, 0, SEEK_END) && (file_size = Tell(f)) >= 8 && Seek(f, file_size - 8, SEEK_SET) &&
            std::fread(footer, 1, 8, f) == 8 && std::memcmp(footer + 4, "FARC", 4) == 0) {
            const uint32_t count = Be32(footer);
            const long long table_size = static_cast<long long>(count) * 28;
            if (count > 0 && table_size <= file_size - 8 &&
                Seek(f, file_size - 8 - table_size, SEEK_SET)) {
                std::vector<uint8_t> table(static_cast<size_t>(table_size));
                if (std::fread(table.data(), 1, table.size(), f) == table.size()) {
                    const uint32_t archive = static_cast<uint32_t>(archives_.size());
                    archives_.push_back(path);
                    for (uint32_t i = 0; i < count; ++i) {
                        const uint8_t* e = table.data() + static_cast<size_t>(i) * 28;
                        Sha1 sha;
                        std::memcpy(sha.data(), e, 20);
                        const Entry entry{archive, Be32(e + 20), Be32(e + 24)};
                        if (static_cast<long long>(entry.offset) + entry.size > file_size) {
                            continue; // not inside the archive
                        }
                        if (entries_.emplace(sha, entry).second) {
                            ++added;
                        }
                    }
                }
            }
        }
        std::fclose(f);
        return added;
    }

    std::optional<Entry> Find(const Sha1& sha) const {
        const auto it = entries_.find(sha);
        if (it == entries_.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    // The resource's bytes, or nothing when it is not in the archives or cannot be read.
    std::optional<std::vector<uint8_t>> Read(const Sha1& sha) const {
        const auto entry = Find(sha);
        if (!entry) {
            return std::nullopt;
        }
        std::FILE* f = Open(archives_[entry->archive]);
        if (f == nullptr) {
            return std::nullopt;
        }
        std::vector<uint8_t> data(entry->size);
        const bool ok = Seek(f, entry->offset, SEEK_SET) &&
                        std::fread(data.data(), 1, data.size(), f) == data.size();
        std::fclose(f);
        if (!ok) {
            return std::nullopt;
        }
        return data;
    }

    size_t Size() const {
        return entries_.size();
    }
    const std::vector<std::string>& Archives() const {
        return archives_;
    }

private:
    // Paths are UTF-8 (a player's folder may have any letters).
    static std::FILE* Open(const std::string& utf8_path) {
#ifdef _WIN32
        const std::filesystem::path p(
            std::u8string(reinterpret_cast<const char8_t*>(utf8_path.data()), utf8_path.size()));
        return _wfopen(p.c_str(), L"rb");
#else
        return std::fopen(utf8_path.c_str(), "rb");
#endif
    }
    static uint32_t Be32(const uint8_t* p) {
        return static_cast<uint32_t>(p[0]) << 24 | static_cast<uint32_t>(p[1]) << 16 |
               static_cast<uint32_t>(p[2]) << 8 | static_cast<uint32_t>(p[3]);
    }
    static bool Seek(std::FILE* f, long long offset, int whence) {
#ifdef _WIN32
        return _fseeki64(f, offset, whence) == 0;
#else
        return fseeko(f, static_cast<off_t>(offset), whence) == 0;
#endif
    }
    static long long Tell(std::FILE* f) {
#ifdef _WIN32
        return _ftelli64(f);
#else
        return static_cast<long long>(ftello(f));
#endif
    }

    std::vector<std::string> archives_;
    std::map<Sha1, Entry> entries_;
};

} // namespace Libraries::Http::Farc
