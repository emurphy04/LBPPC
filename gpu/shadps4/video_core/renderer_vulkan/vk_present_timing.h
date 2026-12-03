// SPDX-License-Identifier: GPL-2.0-or-later
// lbppc (#71/#38): when the presented images reach the display (VK_KHR_present_wait). Off by default.
//
// LBPPC_PRESENT_WAIT=1: every image presented gets a present id, and a thread waits for each with
// vkWaitForPresentKHR and prints "DrawShown:" with the time the present call was made and the time the wait
// returned (the display took the image), on the clock of the DrawFlip/DrawPresent lines (LBPPC_DRAWPOS). With
// Mailbox an image replaced before a refresh is never shown: its wait returns with the next one (+0 ms apart).
// The wait is the driver's notion of "presented"; in a composited window that is when the compositor took it.
#pragma once

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan::PresentTiming {

/// LBPPC_PRESENT_WAIT=1: VK_KHR_present_id and VK_KHR_present_wait are enabled where supported.
bool Wanted();

/// The id to present with (present wait enabled): `id` (a latency marker id) when it is above the last id
/// given, else the next free one; ids only grow.
u64 NextId(u64 id);

/// After vkQueuePresentKHR with `id` on `swapchain`: the waiter thread waits for it and prints its DrawShown line.
void Queued(vk::Device device, vk::SwapchainKHR swapchain, u64 id);

/// Before a game frame's present: another thread waits for its GPU work (`semaphore` at `value`) and prints
/// "DrawGpuDone:" with the time it finished.
void WatchGpu(vk::Device device, vk::Semaphore semaphore, u64 value);

/// Before `swapchain` is destroyed: its queued waits are dropped; returns once the waiter is not waiting on it.
void Forget(vk::SwapchainKHR swapchain);

} // namespace Vulkan::PresentTiming
