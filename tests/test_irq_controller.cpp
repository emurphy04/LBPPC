// SPDX-License-Identifier: GPL-2.0-or-later
// lbppc: Platform::IrqController under two threads (boot crash: read of ffffffffffffffff in the map's
// __emplace_unique at LBPPC-Game.exe+0x4c2b2). One thread signals IRQs, as the GPU thread does, while another
// registers, unregisters and adds one-time handlers on other IRQs, as game threads do. With the old map that
// both of them grew on first use, this crashed or lost handlers; with the fixed table every count must match.
// ninja -C out/gpu irq-controller-test, then run it. No GPU.

#include <atomic>
#include <cstdio>
#include <thread>
#include <vector>

#include "core/platform.h"

using Platform::InterruptId;

int main() {
    constexpr int rounds = 200;
    int failures = 0;
    for (int round = 0; round < rounds; ++round) {
        auto* irq = new Platform::IrqController();
        std::atomic<int> persistent_calls{0}, one_time_calls{0};
        std::atomic<bool> go{false};
        std::thread signaller([&] {
            while (!go.load()) {
            }
            for (int i = 0; i < 2000; ++i) {
                irq->Signal(static_cast<InterruptId>(i % 9)); // 0..8: compute rings, flip
                irq->Signal(InterruptId::GfxEop);
            }
        });
        std::vector<int> uids(64);
        std::thread registrar([&] {
            while (!go.load()) {
            }
            for (int i = 0; i < 64; ++i) {
                const auto id = static_cast<InterruptId>(0x0a + (i % 0x30)); // IRQs the signaller never uses
                irq->Register(id, [&](InterruptId) { ++persistent_calls; }, &uids[i]);
                irq->RegisterOnce(id, [&](InterruptId) { ++one_time_calls; });
            }
        });
        go = true;
        signaller.join();
        registrar.join();
        // Each registered IRQ fires once now: one persistent call per handler, one one-time call per IRQ queue.
        for (int i = 0; i < 0x30; ++i) {
            irq->Signal(static_cast<InterruptId>(0x0a + i));
        }
        const int expected_persistent = 64; // 64 handlers over 48 IRQs, each signalled once
        const int expected_one_time = 48;   // one queued one-time handler fires per signal
        if (persistent_calls != expected_persistent || one_time_calls != expected_one_time) {
            ++failures;
            if (failures < 5) {
                std::printf("round %d: persistent %d (want %d), one-time %d (want %d)\n", round,
                            persistent_calls.load(), expected_persistent, one_time_calls.load(),
                            expected_one_time);
            }
        }
        for (int i = 0; i < 64; ++i) {
            irq->Unregister(static_cast<InterruptId>(0x0a + (i % 0x30)), &uids[i]);
        }
        delete irq;
    }
    std::printf("irq-controller-test: %d rounds, %d failures\n", rounds, failures);
    return failures ? 1 : 0;
}
