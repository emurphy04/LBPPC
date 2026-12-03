// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <string_view>

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan {

/// lbp3: LBP3_RECORD_CHECK=1 — checks of what the threaded command recording relies on
/// (commands recorded on the GPU thread, replayed later on the recording thread):
/// * every vk::Buffer a replayed vertex/index bind uses is still alive (a registry of the
///   live VideoCore buffers, with the creator and, once destroyed, who destroyed it);
/// * one thread at a time records into a scheduler (Record/RecordData/CommandBuffer/kicks);
/// * queue operations on resources (sparse binds) run while the recording thread is idle.
/// A failed check prints what it found and stops. Off: one predictable branch per check.
namespace RecordCheck {

[[nodiscard]] inline bool Enabled() noexcept {
    static const bool enabled = [] {
        const char* env = std::getenv("LBP3_RECORD_CHECK");
        return env && env[0] == '1';
    }();
    return enabled;
}

/// A VideoCore buffer was created (`creator`: the caller's return address).
void OnBufferCreated(vk::Buffer buffer, VAddr cpu_addr, u64 size, std::string_view name,
                     const void* creator);
/// A VideoCore buffer is being destroyed (`destroyer`: the caller's return address).
void OnBufferDestroyed(vk::Buffer buffer, const void* destroyer);
/// At replay: each non-null handle must be a live buffer. `what` names the command.
void CheckBuffers(const vk::Buffer* buffers, u32 count, const char* what);

/// One recording thread per scheduler: entering while another thread is inside is reported.
class ProducerScope {
public:
    ProducerScope(std::atomic<const void*>& owner_, const char* where_) noexcept
        : owner{owner_}, where{where_} {
        if (Enabled()) {
            Enter();
        }
    }
    ~ProducerScope() noexcept {
        if (Enabled()) {
            Leave();
        }
    }
    ProducerScope(const ProducerScope&) = delete;
    ProducerScope& operator=(const ProducerScope&) = delete;

private:
    void Enter() noexcept;
    void Leave() noexcept;
    std::atomic<const void*>& owner;
    const char* where;
    bool outer = false;
};

/// A queue operation on resources the recorded commands use (`what`); `recorder_idle`:
/// whether the scheduler's recording thread has nothing queued and is not executing.
void OnQueueOperation(const char* what, bool recorder_idle);

} // namespace RecordCheck
} // namespace Vulkan
