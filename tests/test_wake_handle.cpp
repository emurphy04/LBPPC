// Tests for the network wake handle (core/net/host_net.cpp). On Windows it is a loopback UDP pair, and a byte sent
// just before Drain() could land after it: the handle stayed readable with nothing behind it, and a P2P socket's
// "readable" flag cleared that way kept waking the game's epoll wait for ever (the co-op rig, 2026-12-07: both games
// froze in the Pod, two threads at 100%). Drain() now reads every byte Signal() sent.
// Build and run: ninja -C out/gpu wake-handle-test && out/gpu/wake-handle-test.exe

#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>

#include "core/net/host_net.h"

using namespace Core::Net;

static int failures = 0;
#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                            \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

static bool Readable(const Host::WakeHandle& w) {
#ifdef _WIN32
    WSAPOLLFD fd{w.PollHandle(), POLLIN, 0};
    return WSAPoll(&fd, 1, 0) > 0;
#else
    pollfd fd{w.PollHandle(), POLLIN, 0};
    return poll(&fd, 1, 0) > 0;
#endif
}

int main() {
#ifdef _WIN32
    WSADATA data;
    WSAStartup(MAKEWORD(2, 2), &data);
#endif
    Host::WakeHandle w;
    CHECK(w.Valid());

    // The readiness flag's pattern: signal, then clear right away. Never left readable afterwards.
    int stale = 0;
    for (int i = 0; i < 20000; ++i) {
        w.Signal();
        w.Drain();
        stale += Readable(w);
    }
    CHECK(stale == 0);

    // Signalled stays signalled until drained.
    w.Signal();
    w.Signal();
    for (int i = 0; i < 200 && !Readable(w); ++i) {
        std::this_thread::yield();
    }
    CHECK(Readable(w));
    w.Drain();
    CHECK(!Readable(w));

    // Another thread signalling while this one drains: once both stop, a final drain leaves nothing.
    std::atomic<bool> stop{false};
    std::thread signaller([&] {
        while (!stop.load()) {
            w.Signal();
        }
    });
    for (int i = 0; i < 2000; ++i) {
        w.Drain();
    }
    stop.store(true);
    signaller.join();
    w.Drain();
    CHECK(!Readable(w));

    // No drain keeps waiting afterwards, even if the flood above lost bytes (a full receive buffer).
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 100; ++i) {
        w.Signal();
        w.Drain();
    }
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - start)
                        .count();
    CHECK(ms < 500);
    CHECK(!Readable(w));

    std::printf(failures ? "wake handle: %d failure(s)\n" : "wake handle: all passed\n", failures);
    return failures ? 1 : 0;
}
