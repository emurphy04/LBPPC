// SPDX-License-Identifier: GPL-2.0-or-later
#include "bbport_write_log.h"

#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#ifdef _WIN32
#include <windows.h>
#undef near
#else
#include <ucontext.h>
#include <unistd.h>
#endif
#include <x86intrin.h>
#include "bbport_toggles.h"
#ifdef _WIN32
extern "C" __thread sigjmp_buf* runtime_driver_fault_recover; // src/runtime_memory.c, probe.c's handler
#endif

namespace BbWriteLog {
namespace {
struct Entry {
    std::uint64_t address, size, first, tsc;
    std::uint32_t source, tid;
};
constexpr std::size_t Size = 1 << 20;
std::array<Entry, Size> ring;
std::atomic<std::uint64_t> head{0};
// Writes that contained the suspicious qword (see Note), with the exact address.
std::array<Entry, 256> hits;
std::atomic<std::uint64_t> hits_head{0};
constexpr std::uint64_t Pattern = 0x0000005300000000ull;

void Push(std::array<Entry, Size>& r, std::atomic<std::uint64_t>& h, const Entry& e) {
    r[h.fetch_add(1, std::memory_order_relaxed) % r.size()] = e;
}
} // namespace

void Record(std::uint64_t address, const void* data, std::uint64_t size, Source source);

int Mode() {
    static const int mode = [] {
        const char* env = std::getenv("BB_WRITE_LOG");
        return env ? std::atoi(env) : 0;
    }();
    return mode;
}

bool Enabled() {
    return Mode() == 1;
}

void NoteIntent(std::uint64_t address, const void* data, std::uint64_t size, Source source) {
    if (Mode() == 2) {
        Record(address, data, size, source);
    }
}

void Note(std::uint64_t address, const void* data, std::uint64_t size, Source source) {
    // lbppc test: LBPPC_IO_WATCH=address: GPU-side writes (fences, labels, backing writes) covering it.
    static std::uint64_t watch = 0, watch_end = 0;
    static const bool watch_read = [] {
        if (const char* env = std::getenv("LBPPC_IO_WATCH")) {
            char* end;
            watch = std::strtoull(env, &end, 0);
            watch_end = *end == ':' ? std::strtoull(end + 1, nullptr, 0) : watch + 1;
        }
        return true;
    }();
    (void)watch_read;
    if (watch && address < watch_end && watch < address + size) {
        std::uint64_t first = 0;
        std::memcpy(&first, data, size < 8 ? size : 8);
        timespec now{};
        clock_gettime(CLOCK_MONOTONIC, &now);
        std::printf("lbppc: [t=%lld.%06ld] GPU-side write (source %d) of %llu bytes at %#llx covers the watched "
                    "address, first bytes %016llx\n",
                    (long long)now.tv_sec, now.tv_nsec / 1000, int(source), (unsigned long long)size,
                    (unsigned long long)address, (unsigned long long)first);
        std::fflush(stdout);
    }
    if (Enabled()) {
        Record(address, data, size, source);
    }
}

void Record(std::uint64_t address, const void* data, std::uint64_t size, Source source) {
    static thread_local const std::uint32_t tid = static_cast<std::uint32_t>(gettid());
    Entry e{address, size, 0, __rdtsc(), source, tid};
    std::memcpy(&e.first, data, size < 8 ? size : 8);
    Push(ring, head, e);
    // Only small writes are scanned: scanning downloads of megabytes delays them enough to hide
    // the race this log is for.
    if (size > 64) {
        return;
    }
    const auto* bytes = static_cast<const unsigned char*>(data);
    for (std::uint64_t at = (8 - (address & 7)) & 7; at + 8 <= size; at += 8) {
        std::uint64_t v;
        std::memcpy(&v, bytes + at, 8);
        if (v == Pattern) {
            Entry hit = e;
            hit.address = address + at;
            hit.first = v;
            hits[hits_head.fetch_add(1, std::memory_order_relaxed) % hits.size()] = hit;
        }
    }
}
} // namespace BbWriteLog

extern "C" void bbgpu_dump_guest_writes(void* ucontext) {
    using namespace BbWriteLog;
    if (Mode() == 0) {
        return;
    }
#ifdef _WIN32
    // The loader passes EXCEPTION_POINTERS (see signal_context.cpp).
    const CONTEXT* c = static_cast<const EXCEPTION_POINTERS*>(ucontext)->ContextRecord;
    const std::uint64_t regs[] = {c->Rax, c->Rbx, c->Rcx, c->Rdx, c->Rsi, c->Rdi, c->R14, c->R15};
#else
    const auto* uc = static_cast<const ucontext_t*>(ucontext);
    const auto* g = uc->uc_mcontext.gregs;
    const std::uint64_t regs[] = {std::uint64_t(g[REG_RAX]), std::uint64_t(g[REG_RBX]),
                                  std::uint64_t(g[REG_RCX]), std::uint64_t(g[REG_RDX]),
                                  std::uint64_t(g[REG_RSI]), std::uint64_t(g[REG_RDI]),
                                  std::uint64_t(g[REG_R14]), std::uint64_t(g[REG_R15])};
#endif
    const char* names[] = {"rax", "rbx", "rcx", "rdx", "rsi", "rdi", "r14", "r15"};
    for (int i = 0; i < 8; ++i) {
        std::fprintf(stderr, "Write log: %s=%#llx\n", names[i], (unsigned long long)regs[i]);
    }
    const char* sources[] = {"backing",      "WriteData",           "fence",
                             "EOP (decoded)", "WriteData (decoded)", "EOS (decoded)"};
    const std::uint64_t now = __rdtsc();
    const auto print = [&](const Entry& e, const char* what) {
        std::fprintf(stderr,
                     "Write log: %s %s %#llx +%llu first %#llx tid %u, %.3f s before the fault\n",
                     what, e.source < 6 ? sources[e.source] : "?", (unsigned long long)e.address,
                     (unsigned long long)e.size, (unsigned long long)e.first, e.tid,
                     double(now - e.tsc) / 3.0e9);
    };
    const std::uint64_t nh = hits_head.load();
    for (std::uint64_t i = nh > hits.size() ? nh - hits.size() : 0; i < nh; ++i) {
        print(hits[i % hits.size()], "pattern");
    }
    // The block the guest read (rax) and all logged writes into it or its neighbours.
    const std::uint64_t block = regs[0];
    for (std::uint64_t at = block - 0x30; at < block + 0x60; at += 8) {
        std::uint64_t value = 0;
        std::memcpy(&value, reinterpret_cast<const void*>(at), 8);
        std::fprintf(stderr, "Write log: [%#llx] = %#llx\n", (unsigned long long)at,
                     (unsigned long long)value);
    }
    {
        const std::uint64_t n = head.load();
        int shown = 0;
        for (std::uint64_t i = n; i-- > (n > Size ? n - Size : 0) && shown < 200;) {
            const Entry& e = ring[i % Size];
            if (e.address + e.size > block - 0x30 && e.address < block + 0x60) {
                print(e, "in block");
                ++shown;
            }
        }
        shown = 0;
        for (std::uint64_t i = n; i-- > (n > Size ? n - Size : 0) && shown < 40;) {
            const Entry& e = ring[i % Size];
            if ((e.first & 0xffffffffull) == 0x53 || (e.first >> 32) == 0x53) {
                print(e, "value 0x53");
                ++shown;
            }
        }
    }
    // Writes that cover the chunk header the guest read (rax..rax+0x40) or the registers.
    const std::uint64_t n = head.load();
    int shown = 0;
    for (std::uint64_t i = n; i-- > (n > Size ? n - Size : 0) && shown < 64;) {
        const Entry& e = ring[i % Size];
        bool near = false;
        for (const auto r : regs) {
            near |= r + 0x1000 > e.address && r < e.address + e.size + 0x1000;
        }
        if (near) {
            print(e, "near");
            ++shown;
        }
    }
    std::fprintf(stderr, "Write log: %llu writes logged\n", (unsigned long long)n);
}

namespace BbCompileLog {
namespace {
struct Slot {
    std::atomic<bool> taken{false};
    std::atomic<bool> filled{false};
    std::uint32_t tid;
    std::uint64_t tsc;
    char text[192];
};
std::array<Slot, 16> slots;
std::atomic<std::uint64_t> started{0};
} // namespace

int Begin(const char* kind, const char* what) {
    started.fetch_add(1, std::memory_order_relaxed);
    for (int i = 0; i < int(slots.size()); ++i) {
        bool expected = false;
        if (slots[i].taken.compare_exchange_strong(expected, true, std::memory_order_acquire)) {
            Slot& s = slots[i];
#ifdef _WIN32
            s.tid = static_cast<std::uint32_t>(GetCurrentThreadId());
#else
            s.tid = static_cast<std::uint32_t>(gettid());
#endif
            s.tsc = __rdtsc();
            std::snprintf(s.text, sizeof(s.text), "%s %s", kind, what ? what : "?");
            s.filled.store(true, std::memory_order_release);
            return i;
        }
    }
    return -1;
}

void End(int slot) {
    if (slot < 0 || slot >= int(slots.size())) {
        return;
    }
    slots[slot].filled.store(false, std::memory_order_relaxed);
    slots[slot].taken.store(false, std::memory_order_release);
}

namespace {
std::atomic<unsigned> compiler_faults{0};
std::atomic<void (*)()> fault_hook{nullptr};
}

void SetFaultHook(void (*hook)()) {
    fault_hook.store(hook);
}

bool GuardedCompile(void (*fn)(void*), void* ctx) {
#ifdef _WIN32
    static const bool on = [] {
        const char* guard = std::getenv("LBPPC_DRIVER_FAULT_GUARD");
        return !(guard && guard[0] == '0');
    }();
    if (on) {
        // No unwinding: the driver's frames are dropped where they are (bb_longjmp).
        sigjmp_buf recover;
        if (bb_setjmp(recover)) {
            runtime_driver_fault_recover = nullptr;
            compiler_faults.fetch_add(1, std::memory_order_relaxed);
            if (auto* hook = fault_hook.load()) {
                hook();
            }
            return true;
        }
        runtime_driver_fault_recover = &recover;
        fn(ctx);
        runtime_driver_fault_recover = nullptr;
        return false;
    }
#endif
    fn(ctx);
    return false;
}

unsigned CompilerFaults() {
    return compiler_faults.load(std::memory_order_relaxed);
}
} // namespace BbCompileLog

extern "C" void bbgpu_report_compiles(void) {
    using namespace BbCompileLog;
    const std::uint64_t now = __rdtsc();
    int shown = 0;
    for (const Slot& s : slots) {
        if (s.filled.load(std::memory_order_acquire)) {
            std::fprintf(stderr, "Compiling at the fault: %s (thread %u, for %.2f s)\n", s.text, s.tid,
                         double(now - s.tsc) / 3.0e9);
            ++shown;
        }
    }
    std::fprintf(stderr, "Compiling at the fault: %d pipeline(s) in the driver (%llu started this run)\n",
                 shown, (unsigned long long)started.load(std::memory_order_relaxed));
}
