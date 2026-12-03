// lbppc (#68/#82/#46, A10): how a shader cache came to hold metadata and code from different
// writes, and that video_core/cache_pairing.h keeps it from happening. Synthetic data only: a
// model of the cache folder (file names as the cache writes them, sizes, ages, which
// specialization and code each file holds), sessions that preload, compile in play, are cut
// short at exit and prune the folder, run with the old rules and with the new ones.
// ninja -C out/gpu cache-pairing-test, then run it. No GPU, no game files.

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "video_core/cache_integrity.h"
#include "video_core/cache_pairing.h"

using namespace CachePairing;

namespace {

constexpr u64 Program = 0x00c0ffee12345678ull;
constexpr u32 Version = 14;
u64 CodeOf(int spec) {
    return 1000 + u64(spec); // the same specialization always translates to the same code
}

struct File {
    u64 size{};
    std::int64_t time{};
    Kind kind{};
    int spec{};       // meta, key: the specialization it was written for
    u64 code{};       // spv: its code; meta: the code named by its trailer
    std::size_t idx{}; // meta: the index inside it
    u64 perm{};       // key: the permutation it names
};

struct Disk {
    std::map<std::string, File> files;
    std::int64_t clock = 0;
    int next_key = 0;
};

struct Rng {
    u64 s;
    u32 Next() {
        s = s * 6364136223846793005ull + 1442695040888963407ull;
        return u32(s >> 33);
    }
    bool Chance(u32 percent) {
        return Next() % 100 < percent;
    }
};

// One step the writer thread puts in place (a rename). The old rules: code, metadata and key are
// three requests. The new: code and metadata one request, the metadata only after the code.
struct Step {
    std::string name;
    File file;
};
struct Request {
    std::vector<Step> steps;
};

struct Policy {
    bool new_rules;
};

struct Counts {
    int pair_mismatch = 0; // metadata whose code file holds other code (A9's check refuses it)
    int key_mismatch = 0;  // a key made for one specialization whose metadata is now another's
};

void Measure(const Disk& d, Counts& c) {
    for (const auto& [name, f] : d.files) {
        if (f.kind == Kind::Meta) {
            const auto spv = d.files.find(SpvName(Program, f.idx, Version) + ".spv");
            if (spv != d.files.end() && spv->second.code != f.code) {
                ++c.pair_mismatch;
            }
        } else if (f.kind == Kind::Key) {
            const auto meta = d.files.find(MetaName(f.perm) + ".meta");
            if (meta != d.files.end() && meta->second.spec != f.spec) {
                ++c.key_mismatch;
            }
        }
    }
}

std::vector<FileEntry> Entries(const Disk& d) {
    std::vector<FileEntry> out;
    for (const auto& [name, f] : d.files) {
        out.push_back({name, f.size, f.time});
    }
    return out;
}

// The old size cap: one file at a time, oldest first, to 90% of the cap.
std::vector<std::string> OldPrune(const Disk& d, u64 limit) {
    auto files = Entries(d);
    u64 total = 0;
    for (const auto& f : files) {
        total += f.size;
    }
    std::vector<std::string> out;
    if (total <= limit) {
        return out;
    }
    std::stable_sort(files.begin(), files.end(),
                     [](const FileEntry& a, const FileEntry& b) { return a.time < b.time; });
    const u64 target = limit - limit / 10;
    for (const auto& f : files) {
        if (total <= target) {
            break;
        }
        out.push_back(f.name);
        total -= f.size;
    }
    return out;
}

void Put(Disk& d, const Step& s) {
    auto f = s.file;
    f.time = ++d.clock;
    d.files[s.name] = f;
}

Step SpvStep(std::size_t idx, int spec) {
    return {SpvName(Program, idx, Version) + ".spv", File{40, 0, Kind::Spv, spec, CodeOf(spec)}};
}
Step MetaStep(std::size_t idx, int spec) {
    return {MetaName(PermHash(Program, idx)) + ".meta",
            File{10, 0, Kind::Meta, spec, CodeOf(spec), idx}};
}
Step KeyStep(Disk& d, std::size_t idx, int spec) {
    char name[32];
    std::snprintf(name, sizeof(name), "g_%08d.key", d.next_key++);
    File f{6, 0, Kind::Key, spec};
    f.perm = PermHash(Program, idx);
    return {name, f};
}

struct Session {
    std::map<std::size_t, int> memory; // index -> specialization (this session's permutations)
    std::set<u64> key_perms;
    std::vector<Request> queue;
};

// The preload: every key whose metadata and code are on disk and agree (A9's check) puts its
// permutation at its index; a key that is not loaded (motion vectors: never) still names it.
void Preload(const Disk& d, Session& s, Rng& rng, u32 not_loaded_percent) {
    for (const auto& [name, f] : d.files) {
        if (f.kind != Kind::Key) {
            continue;
        }
        s.key_perms.insert(f.perm);
        if (rng.Chance(not_loaded_percent)) {
            continue;
        }
        const auto meta = d.files.find(MetaName(f.perm) + ".meta");
        if (meta == d.files.end()) {
            continue;
        }
        const auto spv = d.files.find(SpvName(Program, meta->second.idx, Version) + ".spv");
        if (spv == d.files.end() || spv->second.code != meta->second.code) {
            continue;
        }
        s.memory[meta->second.idx] = meta->second.spec;
    }
}

// A specialization met in play that the session does not have: an index, then the writes.
std::size_t Compile(Disk& d, Session& s, const Policy& p, int spec, bool with_key) {
    std::size_t idx;
    if (!p.new_rules) {
        idx = s.memory.empty() ? 0 : s.memory.rbegin()->first + 1; // modules.size()
    } else {
        const auto choice = ChooseIndex([&](std::size_t i) { return s.memory.contains(i); },
                                        [&](std::size_t i) {
                                            const u64 perm = PermHash(Program, i);
                                            const auto m = d.files.find(MetaName(perm) + ".meta");
                                            const bool on = m != d.files.end();
                                            return Classify(on,
                                                            on && m->second.spec == spec &&
                                                                m->second.idx == i,
                                                            s.key_perms.contains(perm));
                                        });
        assert(choice.cacheable);
        idx = choice.index;
    }
    s.memory[idx] = spec;
    if (p.new_rules) {
        s.queue.push_back({{SpvStep(idx, spec), MetaStep(idx, spec)}});
    } else {
        s.queue.push_back({{SpvStep(idx, spec)}});
        s.queue.push_back({{MetaStep(idx, spec)}});
    }
    if (with_key) {
        s.queue.push_back({{KeyStep(d, idx, spec)}});
    }
    return idx;
}

// The game ends after `steps` renames (the queue was not drained at exit).
void RunQueue(Disk& d, const Session& s, std::size_t steps) {
    for (const auto& r : s.queue) {
        for (const auto& st : r.steps) {
            if (steps == 0) {
                return;
            }
            --steps;
            Put(d, st);
        }
    }
}

std::size_t StepCount(const Session& s) {
    std::size_t n = 0;
    for (const auto& r : s.queue) {
        n += r.steps.size();
    }
    return n;
}

void Prune(Disk& d, const Policy& p, u64 limit, std::size_t max_removals) {
    const auto plan = p.new_rules ? PlanPrune(Entries(d), limit) : OldPrune(d, limit);
    for (std::size_t i = 0; i < plan.size() && i < max_removals; ++i) {
        d.files.erase(plan[i]);
    }
}

// Many sessions of a random player: specializations 1..7 met in random order, keys for most,
// a third of the keys not preloaded, every exit at a random point of the queue, the size cap
// now and then cut short as well.
Counts Fuzz(const Policy& p, u64 seed, int runs) {
    Counts total{};
    for (int run = 0; run < runs; ++run) {
        Rng rng{seed + u64(run) * 7919};
        Disk d{};
        for (int session = 0; session < 12; ++session) {
            const u64 limit = 260 + rng.Next() % 200;
            std::size_t removals = rng.Chance(30) ? rng.Next() % 6 : 1000;
            Prune(d, p, limit, removals);
            Session s{};
            Preload(d, s, rng, 33);
            const int draws = 1 + int(rng.Next() % 5);
            for (int i = 0; i < draws; ++i) {
                const int spec = 1 + int(rng.Next() % 7);
                bool have = false;
                for (const auto& [idx, sp] : s.memory) {
                    have |= sp == spec;
                }
                if (!have) {
                    Compile(d, s, p, spec, rng.Chance(80));
                }
            }
            const std::size_t steps = StepCount(s);
            RunQueue(d, s, rng.Chance(50) ? steps : rng.Next() % (steps + 1));
            Measure(d, total);
        }
    }
    return total;
}

void TestNames() {
    assert(MetaName(1) == "0x0000000000000001");
    assert(SpvName(0xabcull, 3, 14) == "0x0000000000000abc_3_v14");
    const u64 perm = PermHash(Program, 5);
    const auto m = Parse(MetaName(perm) + ".meta");
    const auto v = Parse(MetaName(perm) + "_vs.meta");
    const auto s = Parse(SpvName(Program, 5, Version) + ".spv");
    assert(m.kind == Kind::Meta && v.kind == Kind::VsMeta && s.kind == Kind::Spv);
    assert(m.unit == perm && v.unit == perm && s.unit == perm);
    assert(Parse("g_0x0000000000000001.key").kind == Kind::Key);
    assert(Parse("profile.bin").kind == Kind::Keep && Parse("build.bin").kind == Kind::Keep);
    assert(Parse("shader_list.bin").kind == Kind::Keep);
    assert(Parse("driver.vkcache").kind == Kind::Keep);
    assert(Parse("0x0000000000000001.meta.tmp").kind == Kind::Temp);
    assert(Parse("0xZZ.meta").kind == Kind::Other);
}

// Suspect (c), with (a): a program the preload did not load numbered from 0 again.
void TestRenumbering() {
    for (const bool new_rules : {false, true}) {
        const Policy p{new_rules};
        Counts worst{};
        // Every exit point of the second session's queue.
        for (std::size_t cut = 0;; ++cut) {
            Disk d{};
            Session first{};
            Compile(d, first, p, /*spec A*/ 1, true);
            RunQueue(d, first, StepCount(first));
            Session second{};
            Rng never{1};
            Preload(d, second, never, 100); // its only pipeline is not preloaded (motion vectors)
            const auto idx = Compile(d, second, p, /*spec C*/ 3, true);
            assert(new_rules ? idx == 1 : idx == 0);
            if (cut > StepCount(second)) {
                break;
            }
            RunQueue(d, second, cut);
            Counts c{};
            Measure(d, c);
            worst.pair_mismatch = std::max(worst.pair_mismatch, c.pair_mismatch);
            worst.key_mismatch = std::max(worst.key_mismatch, c.key_mismatch);
        }
        std::printf("renumbering, %s rules: worst %d mismatched pair(s), %d key(s) on another "
                    "specialization\n",
                    new_rules ? "new" : "old", worst.pair_mismatch, worst.key_mismatch);
        if (new_rules) {
            assert(worst.pair_mismatch == 0 && worst.key_mismatch == 0);
        } else {
            assert(worst.pair_mismatch > 0); // exit between the code and its metadata
            assert(worst.key_mismatch > 0);  // complete writes: A's key now loads C
        }
    }
}

// Suspect (b): the size cap took one file of a pair.
void TestPrune() {
    for (const bool new_rules : {false, true}) {
        const Policy p{new_rules};
        Disk d{};
        Session first{};
        Compile(d, first, p, 1, false); // code (older) and metadata of index 0
        Compile(d, first, p, 2, false);
        RunQueue(d, first, StepCount(first));
        // 100 bytes on disk, a cap of 99 (down to 90): the oldest file is index 0's code.
        const auto plan = new_rules ? PlanPrune(Entries(d), 99) : OldPrune(d, 99);
        const auto spv0 = SpvName(Program, 0, Version) + ".spv";
        const auto meta0 = MetaName(PermHash(Program, 0)) + ".meta";
        const bool spv_gone = std::count(plan.begin(), plan.end(), spv0) > 0;
        const bool meta_gone = std::count(plan.begin(), plan.end(), meta0) > 0;
        if (new_rules) {
            assert(spv_gone == meta_gone); // whole permutations or nothing
        } else {
            assert(spv_gone && !meta_gone); // the half the old cap left behind
        }
        for (const auto& name : plan) {
            d.files.erase(name);
        }
        // The next session meets another specialization and ends right after its code.
        Session second{};
        Rng never{1};
        Preload(d, second, never, 0);
        Compile(d, second, p, 3, false);
        RunQueue(d, second, 1);
        Counts c{};
        Measure(d, c);
        std::printf("pruned half, %s rules: %d mismatched pair(s)\n", new_rules ? "new" : "old",
                    c.pair_mismatch);
        assert(new_rules ? c.pair_mismatch == 0 : c.pair_mismatch == 1);
    }
    // The cap never takes the cache's marks or the driver's cache, and takes temporary files.
    std::vector<FileEntry> files{{"profile.bin", 50, 1},
                                 {"build.bin", 50, 1},
                                 {"driver.vkcache", 500, 2},
                                 {"x.spv.tmp", 30, 3},
                                 {MetaName(PermHash(Program, 0)) + ".meta", 10, 4},
                                 {MetaName(PermHash(Program, 0)) + "_vs.meta", 10, 4},
                                 {SpvName(Program, 0, Version) + ".spv", 40, 3},
                                 {"g_1.key", 6, 9}};
    // Counted: temp 30 + permutation 60 + key 6 (the kept 600 bytes are not).
    assert(PlanPrune(files, 100).size() == 1); // 66 after the temp file: under the cap
    const auto plan = PlanPrune(files, 50);
    assert(std::count(plan.begin(), plan.end(), "x.spv.tmp") == 1);
    assert(std::count(plan.begin(), plan.end(), "g_1.key") == 0); // 6 left: under 45
    for (const auto* keep : {"profile.bin", "build.bin", "driver.vkcache"}) {
        assert(std::count(plan.begin(), plan.end(), keep) == 0);
    }
    // The permutation goes whole, metadata first.
    const auto meta = std::find(plan.begin(), plan.end(), files[4].name);
    const auto spv = std::find(plan.begin(), plan.end(), files[6].name);
    assert(meta != plan.end() && spv != plan.end() && meta < spv);
    assert(PlanPrune(files, 0).size() == 1); // no cap: temporary files only
    // A driver's cache bigger than the cap no longer empties every permutation.
    std::vector<FileEntry> big_driver{{"driver.vkcache", 5000, 1},
                                      {MetaName(PermHash(Program, 1)) + ".meta", 10, 2},
                                      {SpvName(Program, 1, Version) + ".spv", 40, 2}};
    assert(PlanPrune(big_driver, 1000).empty());
}

// The shader list's "already cached": code alone, or another write's, was taken as this meta's.
void TestListPresent() {
    std::vector<u32> a{CacheIntegrity::SpirvMagic, 1, 2, 3, 4, 5};
    std::vector<u32> c{CacheIntegrity::SpirvMagic, 1, 2, 3, 4, 6};
    const u64 trailer_a = CacheIntegrity::SpirvHash(a);
    const auto old_rule = [](bool have_spv) { return have_spv; };
    const auto new_rule = [](u64 trailer, const std::vector<u32>& spv) {
        return CacheIntegrity::Check(trailer, spv) == CacheIntegrity::Verdict::Match;
    };
    assert(old_rule(true));             // meta of A on disk, code of C: "already cached"
    assert(!new_rule(trailer_a, c));    // now translated again
    assert(!new_rule(0, c));            // no meta (lost or pruned): translated again
    assert(new_rule(trailer_a, a));     // the real pair is still used
}

// Two games on one cache folder: the second does not write.
void TestWriterLock() {
    const auto path = std::filesystem::temp_directory_path() / "lbppc-cache-pairing-test.lock";
    {
        WriterLock first, second;
        assert(first.Acquire(path) == LockState::Writer);
        assert(second.Acquire(path) == LockState::Busy);
        assert(!second.Held());
        // Waiting: tries every step for the wait, then gives up still Busy.
        int sleeps = 0;
        assert(second.AcquireWaiting(path, 5000, 100, [&](int) { ++sleeps; }) == LockState::Busy);
        assert(sleeps == 50);
        // The first game closes while the second waits: the second becomes the writer.
        sleeps = 0;
        assert(second.AcquireWaiting(path, 5000, 100, [&](int) {
            if (++sleeps == 3) {
                first.Release();
            }
        }) == LockState::Writer);
        assert(sleeps == 3 && second.Held());
    }
    // A folder the lock file cannot be made in is not "another game".
    {
        WriterLock lock;
        const auto missing = std::filesystem::temp_directory_path() /
                             "lbppc-cache-pairing-no-such-dir" / "sub" / "x.lock";
        int sleeps = 0;
        assert(lock.AcquireWaiting(missing, 5000, 100, [&](int) { ++sleeps; }) ==
               LockState::Unwritable);
        assert(sleeps == 0 && !lock.Held());
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

} // namespace

int main() {
    TestNames();
    TestRenumbering();
    TestPrune();
    TestListPresent();
    TestWriterLock();
    const auto old_counts = Fuzz(Policy{false}, 12345, 400);
    const auto new_counts = Fuzz(Policy{true}, 12345, 400);
    std::printf("random players (400 x 12 sessions): old rules %d mismatched pair(s), %d key(s) "
                "on another specialization; new rules %d, %d\n",
                old_counts.pair_mismatch, old_counts.key_mismatch, new_counts.pair_mismatch,
                new_counts.key_mismatch);
    assert(old_counts.pair_mismatch > 0 && old_counts.key_mismatch > 0);
    assert(new_counts.pair_mismatch == 0 && new_counts.key_mismatch == 0);
    std::printf("cache-pairing-test: all checks passed\n");
    return 0;
}
