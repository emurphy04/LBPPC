// SPDX-License-Identifier: GPL-2.0-or-later
// lbppc (#66/#53): BbCompileLog::GuardedCompile, the recovery point around a driver pipeline build.
// A fault inside the guarded call (here a read of address 0x14, as in the igc64.dll crash of #66)
// resumes after the call with true, through the same bb_longjmp redirect the loader's handler
// uses (compat_resume_at); later builds on the same and other threads run normally. Also: no Wine
// here, and compat_sleep_ns keeps sub-millisecond sleeps on Windows (#63).
// ninja -C out/gpu-d driver-fault-guard-test && out/gpu-d/driver-fault-guard-test.exe
#include <windows.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include "bbport_toggles.h"
#include "bbport_write_log.h"
extern "C" {
#include "compat_win.h"
}

extern "C" __thread sigjmp_buf* runtime_driver_fault_recover = nullptr;

namespace {
int failures = 0;
std::atomic<int> handled{0};

void Check(bool ok, const char* what) {
    std::printf("%s: %s\n", ok ? "ok" : "FAIL", what);
    if (!ok) {
        ++failures;
    }
}

// The loader's rule (probe.c), without the module test: a fault with a recovery point set resumes there.
LONG WINAPI Handler(EXCEPTION_POINTERS* info) {
    if (info->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && runtime_driver_fault_recover) {
        unsigned long long* buffer = *runtime_driver_fault_recover;
        runtime_driver_fault_recover = nullptr;
        handled.fetch_add(1);
        compat_resume_at(info->ContextRecord, buffer);
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

struct Work {
    volatile int ran = 0; // stored before the faulting read
    bool fault = false;
};

__attribute__((noinline)) void Build(void* p) {
    auto* w = static_cast<Work*>(p);
    w->ran = w->ran + 1;
    if (w->fault) {
        volatile int* bad = reinterpret_cast<volatile int*>(std::uintptr_t{0x14});
        const int value = *bad; // faults: the rest is never reached
        w->ran = w->ran + value + 100;
    }
}
} // namespace

int main() {
    AddVectoredExceptionHandler(1, Handler);

    Work good;
    Check(!BbCompileLog::GuardedCompile(Build, &good) && good.ran == 1, "a build that does not fault returns false");
    Check(runtime_driver_fault_recover == nullptr, "no recovery point is left set after a build");

    Work bad;
    bad.fault = true;
    const bool faulted = BbCompileLog::GuardedCompile(Build, &bad);
    Check(faulted && bad.ran == 1 && handled.load() == 1, "a fault inside the build returns true, the rest of it skipped");
    Check(runtime_driver_fault_recover == nullptr, "no recovery point is left set after a fault");
    Check(BbCompileLog::CompilerFaults() == 1, "the fault is counted");

    Work again;
    Check(!BbCompileLog::GuardedCompile(Build, &again) && again.ran == 1, "the next build on the thread runs normally");

    bool thread_ok = false;
    std::thread other([&] {
        Work w1;
        w1.fault = true;
        Work w2;
        thread_ok = BbCompileLog::GuardedCompile(Build, &w1) && !BbCompileLog::GuardedCompile(Build, &w2) &&
                    w2.ran == 1;
    });
    other.join();
    Check(thread_ok && handled.load() == 2 && BbCompileLog::CompilerFaults() == 2, "another thread recovers the same way");

    Check(compat_wine_version() == nullptr, "not under Wine (compat_wine_version is NULL)");
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 10; ++i) {
        compat_sleep_ns(300000);
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("10 sleeps of 0.3 ms took %.2f ms\n", ms);
    Check(ms >= 2.9 && ms < 30.0, "compat_sleep_ns sleeps about as long as asked on Windows");

    std::printf("%s\n", failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}
