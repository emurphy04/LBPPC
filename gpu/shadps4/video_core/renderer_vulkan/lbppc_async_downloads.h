// SPDX-FileCopyrightText: Copyright 2026 LBPPC
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

// lbppc (0.2.0, gas-cloud / frame-pacing cost): LBPPC_ASYNC_DOWNLOADS=1 takes the per-frame
// CPU-read image downloads (TextureCache::ProcessDownloadImages: two 32 KiB storage images and the
// 128 KiB #43 wind volume, every frame) off the GPU thread. The copies are recorded as before; instead
// of the GPU thread waiting for the GPU (Scheduler::Finish) and writing the bytes, the submission is
// flushed and the scheduler's guest-write thread waits for it, writes the bytes, and only then lets
// the labels issued after the copies be written (Scheduler::QueueGuestWrite / RunOrQueueGuestWrite):
// the guest sees the same bytes before the same fence. Off (default): the GPU thread waits, as before.
//
// LBPPC_ASYNC_DOWNLOADS_CHECK=1 (either mode, proof only): every download batch ("job") gets a number in
// GPU-thread order; each label written through Scheduler::SignalAfterHostCopies (and the end-of-shader
// label) carries the number of the last job issued before it. When the label is written: "late" if that
// job's bytes are not yet in guest memory (must stay 0), and the guest memory of that job is hashed and
// compared with the bytes downloaded ("mismatched" must stay 0; "superseded" = a later job already
// rewrote it, not comparable). Printed every 5 s with LBPPC_PROFILE=1 or the check on.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <vector>
#include <xxhash.h>

extern "C" void runtime_memory_read_backing(uintptr_t address, void* data, uint64_t size);

namespace LbppcAsyncDownloads {

inline bool Enabled() {
    static const bool on = [] {
        const char* env = std::getenv("LBPPC_ASYNC_DOWNLOADS");
        const bool v = env && env[0] == '1';
        std::printf("GPU: per-frame image downloads %s (LBPPC_ASYNC_DOWNLOADS)\n",
                    v ? "written by the guest-write thread after the GPU" : "waited for on the GPU thread");
        return v;
    }();
    return on;
}

inline bool Check() {
    static const bool on = [] {
        const char* env = std::getenv("LBPPC_ASYNC_DOWNLOADS_CHECK");
        return env && env[0] == '1';
    }();
    return on;
}

inline bool Profile() {
    static const bool on = [] {
        const char* env = std::getenv("LBPPC_PROFILE");
        return env && env[0] == '1';
    }();
    return on;
}

struct Range {
    uint64_t address;
    uint64_t size;
    uint64_t hash;
};

struct State {
    std::atomic<uint64_t> jobs_issued{0}; ///< GPU thread: download batches recorded
    std::atomic<uint64_t> jobs_done{0};   ///< bytes of jobs <= this are in guest memory
    // 5 s counters
    std::atomic<uint64_t> jobs{0}, job_wait_ns{0}, labels_queued{0}, direct_waits{0}, direct_wait_ns{0},
        overlap_waits{0};
    std::atomic<uint64_t> labels{0}, late{0}, verified{0}, mismatched{0}, superseded{0};
    std::mutex mutex;
    struct Job {
        uint64_t seq = 0;
        bool checked = false;
        std::vector<Range> ranges;
    };
    Job ring[64];
    struct Site {
        const char* file = nullptr;
        uint32_t line = 0;
        uint64_t count = 0, ns = 0;
    };
    Site sites[8]; ///< direct waits by caller (guarded by mutex)
};

inline State& Get() {
    static State state;
    return state;
}

/// The GPU thread waited for deferred signals while download jobs were queued (Scheduler::WaitDeferredSignals).
inline void NoteDirectWait(const char* file, uint32_t line, uint64_t ns) {
    State& s = Get();
    s.direct_waits.fetch_add(1, std::memory_order_relaxed);
    s.direct_wait_ns.fetch_add(ns, std::memory_order_relaxed);
    std::scoped_lock lk{s.mutex};
    for (auto& site : s.sites) {
        if (site.file == file && site.line == line) {
            ++site.count;
            site.ns += ns;
            return;
        }
        if (!site.file) {
            site = {file, line, 1, ns};
            return;
        }
    }
}

inline uint64_t Hash(const void* data, uint64_t size) {
    return XXH3_64bits(data, size);
}

/// A job's bytes as written to guest memory (check mode).
inline void NoteJob(uint64_t seq, std::vector<Range>&& ranges) {
    State& s = Get();
    std::scoped_lock lk{s.mutex};
    auto& job = s.ring[seq % 64];
    job.seq = seq;
    job.checked = false;
    job.ranges = std::move(ranges);
}

/// A label is being written; `seq` = the last job issued before it on the GPU thread.
inline void LabelWritten(uint64_t seq) {
    State& s = Get();
    s.labels.fetch_add(1, std::memory_order_relaxed);
    if (seq == 0) {
        return;
    }
    const uint64_t done = s.jobs_done.load(std::memory_order_acquire);
    if (done < seq) {
        s.late.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (!Check()) {
        return;
    }
    std::scoped_lock lk{s.mutex};
    auto& job = s.ring[seq % 64];
    if (job.seq != seq || job.checked) {
        return;
    }
    job.checked = true;
    if (done > seq) {
        s.superseded.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    std::vector<uint8_t> bytes;
    for (const Range& r : job.ranges) {
        bytes.resize(r.size);
        runtime_memory_read_backing(r.address, bytes.data(), r.size);
        if (Hash(bytes.data(), r.size) == r.hash) {
            s.verified.fetch_add(1, std::memory_order_relaxed);
        } else {
            s.mismatched.fetch_add(1, std::memory_order_relaxed);
        }
    }
}

/// Every 5 s (GPU thread), with LBPPC_PROFILE=1 or the check on.
inline void Report() {
    if (!Profile() && !Check()) {
        return;
    }
    static auto window = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    if (now - window < std::chrono::seconds(5)) {
        return;
    }
    window = now;
    State& s = Get();
    const auto take = [](std::atomic<uint64_t>& v) { return (unsigned long long)v.exchange(0); };
    const unsigned long long jobs = take(s.jobs), wait_ns = take(s.job_wait_ns), queued = take(s.labels_queued),
                             dwaits = take(s.direct_waits), dwait_ns = take(s.direct_wait_ns),
                             overlap = take(s.overlap_waits), labels = take(s.labels), late = take(s.late),
                             verified = take(s.verified), mismatched = take(s.mismatched),
                             superseded = take(s.superseded);
    std::printf("Async downloads: %s, %llu jobs in 5 s, writer waited %.1f ms for the GPU, %llu labels queued behind "
                "jobs, %llu direct waits (%.1f ms), %llu overlap waits; labels %llu: late %llu, bytes verified %llu, "
                "mismatched %llu, superseded %llu\n",
                Enabled() ? "on" : "off", jobs, wait_ns / 1e6, queued, dwaits, dwait_ns / 1e6, overlap, labels, late,
                verified, mismatched, superseded);
    {
        std::scoped_lock lk{s.mutex};
        for (auto& site : s.sites) {
            if (site.file && site.count) {
                const char* base = site.file;
                for (const char* p = site.file; *p; ++p) {
                    if (*p == '/' || *p == '\\') {
                        base = p + 1;
                    }
                }
                std::printf("Async downloads:   direct waits at %s:%u: %llu (%.1f ms)\n", base, site.line,
                            (unsigned long long)site.count, site.ns / 1e6);
            }
            site.count = site.ns = 0;
        }
    }
    std::fflush(stdout);
}

} // namespace LbppcAsyncDownloads
