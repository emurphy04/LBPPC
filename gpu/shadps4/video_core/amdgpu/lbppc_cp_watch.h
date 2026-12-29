// SPDX-License-Identifier: GPL-2.0-or-later
// lbppc: the command processor's waits, for the freeze watchdog (LBPPC_CP_WATCHDOG, liverpool.cpp).
//
// Every wait of the GPU command thread that can last (a WAIT_REG_MEM found unmet, the VideoOut label wait, a
// memory semaphore, a rewind) notes what it waits for here when it starts and clears it when it passes; the
// guest side notes its own blocks (the submit gate of sceGnmSubmitDone, a command a guest thread waits on, such
// as a write fault's). Only the start and the end of a wait write here (plain stores, one writer per slot);
// a wait met at once writes nothing. The watchdog thread reads it and, when something has waited longer than
// LBPPC_CP_WATCHDOG seconds (default 10, 0 = off), prints what (thread, queue, address, function, expected and
// current value, queue depths, flips) to the log.

#pragma once

#include <atomic>
#include <chrono>

#include "common/types.h"

namespace LbppcCpWatch {

inline u64 NowNs() {
    return static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                std::chrono::steady_clock::now().time_since_epoch())
                                .count());
}

enum class Kind : u32 {
    None = 0,
    WaitRegMem = 1, ///< graphics or compute WAIT_REG_MEM, unmet when reached
    VoLabel = 2,    ///< graphics WAIT_REG_MEM on a VideoOut buffer label, the thread sleeping
    MemSemaphore = 3,
    Rewind = 4,
};

/// One per queue (0 graphics, 1 + vqid compute), written only by the command thread.
struct Slot {
    std::atomic<u64> start_ns{0}; ///< 0: not waiting
    std::atomic<u32> kind{0};
    std::atomic<u32> mem{0}; ///< 1: memory, 0: register
    std::atomic<u64> addr{0};
    std::atomic<u32> ref{0};
    std::atomic<u32> mask{0};
    std::atomic<u32> func{0};
    std::atomic<u32> waits{0}; ///< unmet waits on this queue so far (wraps)
};

inline constexpr u32 NumSlots = 64;
inline Slot slots[NumSlots];

inline void Begin(u32 queue, Kind kind, u32 mem, u64 addr, u32 ref, u32 mask, u32 func) {
    if (queue >= NumSlots) {
        return;
    }
    auto& s = slots[queue];
    s.kind.store(static_cast<u32>(kind), std::memory_order_relaxed);
    s.mem.store(mem, std::memory_order_relaxed);
    s.addr.store(addr, std::memory_order_relaxed);
    s.ref.store(ref, std::memory_order_relaxed);
    s.mask.store(mask, std::memory_order_relaxed);
    s.func.store(func, std::memory_order_relaxed);
    s.waits.store(s.waits.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    s.start_ns.store(NowNs(), std::memory_order_release);
}

inline void End(u32 queue) {
    if (queue < NumSlots) {
        slots[queue].start_ns.store(0, std::memory_order_release);
    }
}

/// Whether the queue has waited at least `ns` for one thing another thread must do (a VideoOut label comes with
/// the next flip by itself).
inline bool WaitedFor(u32 queue, u64 ns, u64 now) {
    if (queue >= NumSlots) {
        return false;
    }
    const auto& s = slots[queue];
    const u64 start = s.start_ns.load(std::memory_order_acquire);
    return start != 0 && s.kind.load(std::memory_order_relaxed) != static_cast<u32>(Kind::VoLabel) &&
           now >= start + ns;
}

/// Clears the queue's slot when the scope ends (a wait inside a coroutine: the object lives in its frame).
struct Scope {
    u32 queue;
    bool active = false;
    void Start(Kind kind, u32 mem, u64 addr, u32 ref, u32 mask, u32 func) {
        if (!active) {
            Begin(queue, kind, mem, addr, ref, mask, func);
            active = true;
        }
    }
    ~Scope() {
        if (active) {
            End(queue);
        }
    }
};

/// The command thread's progress: one per turn of its Process loop and per packet (single writer).
inline std::atomic<u64> heartbeat{0};
inline void Beat() {
    heartbeat.store(heartbeat.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}
/// The last packet opcode per queue kind (0 graphics, 1 compute), and where the thread is outside packets.
inline std::atomic<u32> last_opcode[2]{};
enum class Site : u32 {
    Packets = 0,    ///< decoding packets (or between them)
    Command = 1,    ///< running a command queued by another thread (ProcessCommands)
    SubmitEnd = 2,  ///< end of a submission: draw pipe drain, deferred labels, flush
    Idle = 3,       ///< waiting for work
};
inline std::atomic<u32> site{static_cast<u32>(Site::Idle)};
inline void SetSite(Site s) {
    site.store(static_cast<u32>(s), std::memory_order_relaxed);
}

/// Guest side: the submit gate (sceGnmSubmitDone made the next submit wait for the GPU to go idle).
enum class GateCaller : u32 { None = 0, Submit = 1, SubmitAndFlip = 2, SubmitDone = 3, DingDong = 4 };
inline std::atomic<u64> gate_wait_start_ns{0}; ///< a guest thread waits in the gate since (0: none)
inline std::atomic<u32> gate_wait_caller{0};
inline std::atomic<u64> gate_set_ns{0};        ///< the gate was last closed (SubmitDone, GPU busy)
inline std::atomic<u64> gate_timeouts{0};      ///< calls let through (stuck GPU, LBPPC_SUBMIT_GATE_TIMEOUT_MS)

/// Guest side: threads waiting for a command the command thread runs (SendCommand<true>, e.g. write faults).
inline std::atomic<u32> command_waiters{0};
inline std::atomic<u64> command_wait_start_ns{0}; ///< when the waiter count last rose from 0

struct CommandWait {
    CommandWait() {
        if (command_waiters.fetch_add(1, std::memory_order_acq_rel) == 0) {
            command_wait_start_ns.store(NowNs(), std::memory_order_relaxed);
        }
    }
    ~CommandWait() {
        command_waiters.fetch_sub(1, std::memory_order_acq_rel);
    }
};

inline const char* FunctionName(u32 func) {
    static const char* const names[8] = {"always", "<", "<=", "==", "!=", ">=", ">", "reserved"};
    return names[func & 7];
}

} // namespace LbppcCpWatch
