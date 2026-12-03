// SPDX-License-Identifier: GPL-2.0-or-later
// lbppc (#68/#82/#46, A10): how the pipeline cache keeps a permutation's metadata and its code a
// pair on disk. cache_integrity.h checks a pair when it is loaded; this header keeps a mismatched
// pair from being made:
//  - names: a permutation is <perm hash>.meta (perm hash = HashCombine(program, index)) and
//    <program>_<index>_v<n>.spv. Once a name holds one specialization it never gets another
//    (ChooseIndex): a program the preload did not load used to number its permutations from 0
//    again and wrote a new specialization over files that already held another one, so a write
//    cut short (exit), a pruned half or a pipeline key written for the old one paired the two.
//  - the code is written before its metadata, as one request, and the metadata only when the
//    code was written: the metadata is the pair's commit record (cache_storage.cpp SavePair).
//  - the size cap deletes whole permutations, metadata first (PlanPrune), never half of one, and
//    never the cache's own profile/build/list marks or the driver's cache.
// Header only (std and common/hash.h), so the test builds without the renderer.

#pragma once

#include <algorithm>
#include <cinttypes>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "common/hash.h"

#ifdef _WIN32
#include <cstdlib>
#include <fcntl.h>
#include <io.h>
#include <share.h>
#include <sys/stat.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace CachePairing {

[[nodiscard]] inline u64 PermHash(u64 pgm_hash, std::size_t perm_idx) {
    return HashCombine(pgm_hash, static_cast<u64>(perm_idx));
}

/// The blob names (without extension) as the cache has always written them ("{:#018x}").
[[nodiscard]] inline std::string MetaName(u64 perm_hash) {
    char name[32];
    std::snprintf(name, sizeof(name), "0x%016" PRIx64, perm_hash);
    return name;
}

[[nodiscard]] inline std::string SpvName(u64 pgm_hash, std::size_t perm_idx, u32 version) {
    char name[64];
    std::snprintf(name, sizeof(name), "0x%016" PRIx64 "_%zu_v%u", pgm_hash, perm_idx, version);
    return name;
}

enum class Kind { Meta, VsMeta, Spv, Key, Temp, Keep, Other };

struct Parsed {
    Kind kind{Kind::Other};
    u64 unit{}; ///< Meta/VsMeta/Spv: the permutation's hash, which ties the three together
};

namespace detail {
inline bool Hex16(std::string_view s, u64& out) {
    if (s.size() != 18 || s[0] != '0' || s[1] != 'x') {
        return false;
    }
    u64 v = 0;
    for (std::size_t i = 2; i < s.size(); ++i) {
        const char c = s[i];
        const int d = c >= '0' && c <= '9'   ? c - '0'
                      : c >= 'a' && c <= 'f' ? c - 'a' + 10
                                             : -1;
        if (d < 0) {
            return false;
        }
        v = v << 4 | u64(d);
    }
    out = v;
    return true;
}
inline bool Decimal(std::string_view s, u64& out) {
    if (s.empty() || s.size() > 19) {
        return false;
    }
    u64 v = 0;
    for (const char c : s) {
        if (c < '0' || c > '9') {
            return false;
        }
        v = v * 10 + u64(c - '0');
    }
    out = v;
    return true;
}
} // namespace detail

/// A file name in the cache folder (with its extension).
[[nodiscard]] inline Parsed Parse(std::string_view file) {
    const auto ends = [&](std::string_view e) {
        return file.size() >= e.size() && file.substr(file.size() - e.size()) == e;
    };
    Parsed p{};
    if (ends(".tmp")) {
        p.kind = Kind::Temp;
    } else if (ends(".bin") || ends(".vkcache") || ends(".lock")) {
        p.kind = Kind::Keep; // profile, build, shader_list marks; the driver's cache
    } else if (ends(".key")) {
        p.kind = Kind::Key;
    } else if (ends(".meta")) {
        auto stem = file.substr(0, file.size() - 5);
        bool vs = false;
        if (stem.size() > 3 && stem.substr(stem.size() - 3) == "_vs") {
            stem = stem.substr(0, stem.size() - 3);
            vs = true;
        }
        if (detail::Hex16(stem, p.unit)) {
            p.kind = vs ? Kind::VsMeta : Kind::Meta;
        }
    } else if (ends(".spv")) {
        const auto stem = file.substr(0, file.size() - 4);
        const auto a = stem.find('_');
        const auto b = a == std::string_view::npos ? a : stem.find("_v", a + 1);
        u64 pgm = 0, idx = 0, ver = 0;
        if (b != std::string_view::npos && detail::Hex16(stem.substr(0, a), pgm) &&
            detail::Decimal(stem.substr(a + 1, b - a - 1), idx) &&
            detail::Decimal(stem.substr(b + 2), ver)) {
            p.kind = Kind::Spv;
            p.unit = PermHash(pgm, std::size_t(idx));
        }
    }
    return p;
}

struct FileEntry {
    std::string name; ///< file name in the cache folder
    u64 size{};
    std::int64_t time{}; ///< last write, any monotonic unit
};

/// The files the size cap removes, in the order to remove them: leftover temporary files (the
/// caller holds the writer lock, so none is being written), then whole permutations (metadata,
/// its attribute record, its code) and pipeline keys, oldest first (a permutation's age is its
/// newest file's), until those files are 10% under the cap. The profile/build/list marks and the
/// driver's cache are never removed and not counted. limit 0: no cap.
[[nodiscard]] inline std::vector<std::string> PlanPrune(const std::vector<FileEntry>& files,
                                                        u64 limit) {
    std::vector<std::string> out;
    u64 total = 0;
    for (const auto& f : files) {
        // The kept files (the driver's cache can be most of the folder) are never removed, so
        // they do not count: counted, a cap under their size emptied every permutation.
        if (Parse(f.name).kind != Kind::Keep) {
            total += f.size;
        }
    }
    for (const auto& f : files) {
        if (Parse(f.name).kind == Kind::Temp) {
            out.push_back(f.name);
            total -= std::min(total, f.size);
        }
    }
    if (limit == 0 || total <= limit) {
        return out;
    }
    struct Unit {
        std::int64_t time{};
        u64 size{};
        std::string first; ///< for a stable order
        std::vector<std::pair<int, std::string>> members; ///< (order, name)
    };
    std::vector<Unit> units;
    std::map<u64, std::size_t> by_perm;
    for (const auto& f : files) {
        const auto p = Parse(f.name);
        if (p.kind == Kind::Temp || p.kind == Kind::Keep) {
            continue;
        }
        const bool paired = p.kind == Kind::Meta || p.kind == Kind::VsMeta || p.kind == Kind::Spv;
        std::size_t at;
        if (paired) {
            const auto [it, added] = by_perm.try_emplace(p.unit, units.size());
            if (added) {
                units.emplace_back();
            }
            at = it->second;
        } else {
            at = units.size();
            units.emplace_back();
        }
        auto& u = units[at];
        const int order = p.kind == Kind::Meta ? 0 : p.kind == Kind::VsMeta ? 1 : 2;
        if (u.members.empty() || f.time > u.time) {
            u.time = f.time;
        }
        if (u.first.empty() || f.name < u.first) {
            u.first = f.name;
        }
        u.size += f.size;
        u.members.emplace_back(order, f.name);
    }
    std::sort(units.begin(), units.end(), [](const Unit& a, const Unit& b) {
        return a.time != b.time ? a.time < b.time : a.first < b.first;
    });
    const u64 target = limit - limit / 10;
    for (auto& u : units) {
        if (total <= target) {
            break;
        }
        std::sort(u.members.begin(), u.members.end());
        for (const auto& m : u.members) {
            out.push_back(m.second);
        }
        total -= std::min(total, u.size);
    }
    return out;
}

/// What a permutation index holds on disk for a specialization about to be saved.
enum class Slot {
    Free,     ///< no metadata and no pipeline key names it (a lone code file is overwritten)
    SameSpec, ///< metadata of this very specialization: written again with the same name
    Taken,    ///< another specialization's metadata, or a pipeline key made for one: never reused
};

[[nodiscard]] inline Slot Classify(bool meta_on_disk, bool meta_same_spec, bool named_by_key) {
    if (meta_on_disk) {
        return meta_same_spec ? Slot::SameSpec : Slot::Taken;
    }
    return named_by_key ? Slot::Taken : Slot::Free;
}

struct Choice {
    std::size_t index{};
    bool cacheable{}; ///< false: no usable index found within the limit; do not save it
};

/// The index for a new permutation: the lowest one that this session has no permutation at
/// (in_memory) and whose files on disk are not another specialization's (on_disk -> Slot).
template <class InMemory, class OnDisk>
[[nodiscard]] Choice ChooseIndex(InMemory&& in_memory, OnDisk&& on_disk,
                                 std::size_t limit = 4096) {
    for (std::size_t i = 0; i < limit; ++i) {
        if (!in_memory(i) && on_disk(i) != Slot::Taken) {
            return {i, true};
        }
    }
    std::size_t i = limit;
    while (in_memory(i)) {
        ++i;
    }
    return {i, false};
}

/// What WriterLock::Acquire found.
enum class LockState {
    Writer,     ///< this process holds the folder (or the file system has no locks: writes anyway)
    Busy,       ///< another process holds it
    Unwritable, ///< the lock file cannot be made or opened (a read-only folder, no permission)
};

/// A file only one process holds at a time (closed with the process, also when it is killed):
/// the cache folder's writer. Another game started on the same cache reads it but writes nothing,
/// so two writers never number the same permutation differently or interleave a pair.
class WriterLock {
public:
    WriterLock() = default;
    WriterLock(const WriterLock&) = delete;
    WriterLock& operator=(const WriterLock&) = delete;
    ~WriterLock() {
        Release();
    }

    /// Tries once to hold `path` (created if missing). The handle is not inherited by child
    /// processes, so a process the game starts never keeps the folder held after the game ends.
    template <class Path>
    LockState Acquire(const Path& path) {
        Release();
#ifdef _WIN32
        fd = _wsopen(path.wstring().c_str(), _O_RDWR | _O_CREAT | _O_BINARY | _O_NOINHERIT,
                     _SH_DENYRW, _S_IREAD | _S_IWRITE);
        if (fd >= 0) {
            return LockState::Writer;
        }
        // ERROR_SHARING_VIOLATION (32) / ERROR_LOCK_VIOLATION (33): another process has it open.
        return _doserrno == 32 || _doserrno == 33 ? LockState::Busy : LockState::Unwritable;
#else
        fd = ::open(path.string().c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (fd < 0) {
            return LockState::Unwritable;
        }
        int r;
        do {
            r = ::flock(fd, LOCK_EX | LOCK_NB);
        } while (r != 0 && errno == EINTR);
        if (r != 0 && (errno == EWOULDBLOCK || errno == EAGAIN)) {
            ::close(fd);
            fd = -1;
            return LockState::Busy;
        }
        // Any other error (a file system without flock: some network shares) is not another
        // game: the folder is written as before the lock existed.
        return LockState::Writer;
#endif
    }

    /// Acquire, tried again while another process holds the folder (a game still closing), every
    /// `step` for at most `wait`. sleep(step) is the caller's (tests pass a no-op).
    template <class Path, class Sleep>
    LockState AcquireWaiting(const Path& path, int wait_ms, int step_ms, Sleep&& sleep) {
        LockState state = Acquire(path);
        for (int waited = 0; state == LockState::Busy && waited < wait_ms; waited += step_ms) {
            sleep(step_ms);
            state = Acquire(path);
        }
        return state;
    }

    void Release() {
        if (fd >= 0) {
#ifdef _WIN32
            _close(fd);
#else
            ::close(fd);
#endif
            fd = -1;
        }
    }

    [[nodiscard]] bool Held() const {
        return fd >= 0;
    }

private:
    int fd = -1;
};

} // namespace CachePairing
