// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cstdio>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "video_core/renderer_vulkan/vk_record_check.h"

namespace Vulkan::RecordCheck {

namespace {

u32 ThreadId() {
#ifdef _WIN32
    return u32(GetCurrentThreadId());
#else
    return u32(gettid());
#endif
}

/// "exe+0x..." for a code address in the executable (symbolize with llvm-symbolizer
/// --obj=out/lbp3-probe.exe 0x140000000+offset), the raw address otherwise.
std::string CodeAddress(const void* address) {
    char text[64];
#ifdef _WIN32
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    const auto value = reinterpret_cast<uintptr_t>(address);
    if (value >= base && value - base < 0x10000000) {
        std::snprintf(text, sizeof(text), "exe+0x%llx", (unsigned long long)(value - base));
        return text;
    }
#endif
    std::snprintf(text, sizeof(text), "%p", address);
    return text;
}

struct BufferEntry {
    VAddr cpu_addr;
    u64 size;
    std::string name;
    const void* creator;
    const void* destroyer;
    u32 destroy_thread;
};

struct Registry {
    std::mutex mutex;
    std::unordered_map<u64, BufferEntry> live;
    std::deque<std::pair<u64, BufferEntry>> destroyed; ///< the most recent, newest last
};

Registry& GetRegistry() {
    static Registry registry;
    return registry;
}

u64 Key(vk::Buffer buffer) {
    return reinterpret_cast<u64>(static_cast<VkBuffer>(buffer));
}

struct ThreadState {
    u32 tid = ThreadId();
    std::atomic<const char*> where{nullptr};
    void* stack[10]{}; ///< the outer entry's call stack (reported to a conflicting thread)
    unsigned frames = 0;
};
thread_local ThreadState tls_thread;

std::atomic<u32> producer_reports{0};
std::atomic<u32> queue_reports{0};

} // namespace

void OnBufferCreated(vk::Buffer buffer, VAddr cpu_addr, u64 size, std::string_view name,
                     const void* creator) {
    if (!buffer) {
        return;
    }
    auto& registry = GetRegistry();
    std::scoped_lock lk{registry.mutex};
    registry.live[Key(buffer)] = {cpu_addr, size, std::string{name}, creator, nullptr, 0};
}

void OnBufferDestroyed(vk::Buffer buffer, const void* destroyer) {
    if (!buffer) {
        return;
    }
    auto& registry = GetRegistry();
    std::scoped_lock lk{registry.mutex};
    const auto it = registry.live.find(Key(buffer));
    if (it == registry.live.end()) {
        return;
    }
    BufferEntry entry = std::move(it->second);
    registry.live.erase(it);
    entry.destroyer = destroyer;
    entry.destroy_thread = ThreadId();
    registry.destroyed.emplace_back(Key(buffer), std::move(entry));
    if (registry.destroyed.size() > 4096) {
        registry.destroyed.pop_front();
    }
}

void CheckBuffers(const vk::Buffer* buffers, u32 count, const char* what) {
    auto& registry = GetRegistry();
    std::scoped_lock lk{registry.mutex};
    for (u32 i = 0; i < count; ++i) {
        if (!buffers[i] || registry.live.contains(Key(buffers[i]))) {
            continue;
        }
        const u64 key = Key(buffers[i]);
        std::fprintf(stderr,
                     "RECORD CHECK: %s on thread %u replays buffer %u/%u = %#llx, which is not a "
                     "live buffer\n",
                     what, ThreadId(), i, count, (unsigned long long)key);
        for (auto it = registry.destroyed.rbegin(); it != registry.destroyed.rend(); ++it) {
            if (it->first != key) {
                continue;
            }
            const auto& e = it->second;
            std::fprintf(stderr,
                         "RECORD CHECK:   it was '%s' (guest %#llx, %llu bytes), created at %s, "
                         "destroyed at %s on thread %u\n",
                         e.name.c_str(), (unsigned long long)e.cpu_addr,
                         (unsigned long long)e.size, CodeAddress(e.creator).c_str(),
                         CodeAddress(e.destroyer).c_str(), e.destroy_thread);
            break;
        }
        std::fflush(stderr);
        std::abort();
    }
}

void ProducerScope::Enter() noexcept {
    ThreadState* const self = &tls_thread;
    const void* expected = nullptr;
    if (owner.compare_exchange_strong(expected, self, std::memory_order_acq_rel)) {
        outer = true;
        self->where.store(where, std::memory_order_relaxed);
#ifdef _WIN32
        self->frames = RtlCaptureStackBackTrace(1, 10, self->stack, nullptr);
#endif
        return;
    }
    if (expected == self || producer_reports.fetch_add(1, std::memory_order_relaxed) >= 8) {
        return;
    }
    const auto* other = static_cast<const ThreadState*>(expected);
    const char* other_where = other->where.load(std::memory_order_relaxed);
    std::fprintf(stderr,
                 "RECORD CHECK: CONCURRENT recording: thread %u entering %s while thread %u is "
                 "in %s (caller %s)\n",
                 self->tid, where, other->tid, other_where ? other_where : "?",
                 CodeAddress(__builtin_return_address(0)).c_str());
    for (unsigned i = 0; i < other->frames && i < 10; ++i) {
        std::fprintf(stderr, "RECORD CHECK:   other thread #%u %s\n", i,
                     CodeAddress(other->stack[i]).c_str());
    }
#ifdef _WIN32
    void* mine[10]{};
    const unsigned n = RtlCaptureStackBackTrace(0, 10, mine, nullptr);
    for (unsigned i = 0; i < n; ++i) {
        std::fprintf(stderr, "RECORD CHECK:   this thread #%u %s\n", i, CodeAddress(mine[i]).c_str());
    }
#endif
    std::fflush(stderr);
}

void ProducerScope::Leave() noexcept {
    if (outer) {
        tls_thread.where.store(nullptr, std::memory_order_relaxed);
        owner.store(nullptr, std::memory_order_release);
    }
}

void OnQueueOperation(const char* what, bool recorder_idle) {
    if (recorder_idle || queue_reports.fetch_add(1, std::memory_order_relaxed) >= 8) {
        return;
    }
    std::fprintf(stderr,
                 "RECORD CHECK: %s on thread %u while the recording thread still replays "
                 "commands (host synchronization of their resources)\n",
                 what, ThreadId());
    std::fflush(stderr);
}

} // namespace Vulkan::RecordCheck
