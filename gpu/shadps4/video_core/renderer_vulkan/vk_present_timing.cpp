// SPDX-License-Identifier: GPL-2.0-or-later
// lbppc (#71/#38): see vk_present_timing.h.

#include "video_core/renderer_vulkan/vk_present_timing.h"

#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <thread>

#include "video_core/buffer_cache/lbppc_drawpos.h"

namespace Vulkan::PresentTiming {
namespace {

struct Item {
    VkDevice device;
    VkSwapchainKHR swapchain;
    u64 id;
    double presented_ms;
};

std::mutex mutex;
std::condition_variable queued_cv, idle_cv;
std::deque<Item> queue;
VkSwapchainKHR waiting_on = VK_NULL_HANDLE;
u64 last_id = 0;
bool started = false;

void WaitLoop() {
    double last_shown = 0.0;
    while (true) {
        Item item;
        {
            std::unique_lock lock{mutex};
            queued_cv.wait(lock, [] { return !queue.empty(); });
            item = queue.front();
            queue.pop_front();
            waiting_on = item.swapchain;
        }
        // At most 200 ms: an image that is never shown (a minimized window) does not hold the next waits back.
        const VkResult result =
            VULKAN_HPP_DEFAULT_DISPATCHER.vkWaitForPresentKHR(item.device, item.swapchain, item.id, 200'000'000);
        const double shown = LbppcDrawPos::NowMs();
        {
            std::scoped_lock lock{mutex};
            waiting_on = VK_NULL_HANDLE;
        }
        idle_cv.notify_all();
        if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR) {
            std::printf("DrawShown: id %llu, presented at %.2f ms, shown at %.2f ms (+%.2f), +%.2f ms since the last\n",
                        static_cast<unsigned long long>(item.id), item.presented_ms, shown, shown - item.presented_ms,
                        last_shown ? shown - last_shown : 0.0);
            last_shown = shown;
        } else {
            std::printf("DrawShown: id %llu not shown (%d)\n", static_cast<unsigned long long>(item.id),
                        static_cast<int>(result));
        }
    }
}

struct GpuItem {
    VkDevice device;
    VkSemaphore semaphore;
    u64 value;
    double queued_ms;
};
std::mutex gpu_mutex;
std::condition_variable gpu_cv;
std::deque<GpuItem> gpu_queue;
bool gpu_started = false;

void GpuLoop() {
    while (true) {
        GpuItem item;
        {
            std::unique_lock lock{gpu_mutex};
            gpu_cv.wait(lock, [] { return !gpu_queue.empty(); });
            item = gpu_queue.front();
            gpu_queue.pop_front();
        }
        const VkSemaphoreWaitInfo wait{
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
            .semaphoreCount = 1,
            .pSemaphores = &item.semaphore,
            .pValues = &item.value,
        };
        if (VULKAN_HPP_DEFAULT_DISPATCHER.vkWaitSemaphores(item.device, &wait, 200'000'000) == VK_SUCCESS) {
            const double done = LbppcDrawPos::NowMs();
            std::printf("DrawGpuDone: queued at %.2f ms, done at %.2f ms (+%.2f)\n", item.queued_ms, done,
                        done - item.queued_ms);
        }
    }
}

} // namespace

void WatchGpu(vk::Device device, vk::Semaphore semaphore, u64 value) {
    if (!semaphore) {
        return;
    }
    {
        std::scoped_lock lock{gpu_mutex};
        if (!gpu_started) {
            gpu_started = true;
            std::thread{GpuLoop}.detach();
        }
        if (gpu_queue.size() < 64) {
            gpu_queue.push_back({static_cast<VkDevice>(device), static_cast<VkSemaphore>(semaphore), value,
                                 LbppcDrawPos::NowMs()});
        }
    }
    gpu_cv.notify_one();
}

bool Wanted() {
    static const bool wanted = [] {
        const char* env = std::getenv("LBPPC_PRESENT_WAIT");
        return env && env[0] == '1';
    }();
    return wanted;
}

u64 NextId(u64 id) {
    std::scoped_lock lock{mutex};
    last_id = id > last_id ? id : last_id + 1;
    return last_id;
}

void Queued(vk::Device device, vk::SwapchainKHR swapchain, u64 id) {
    const double now = LbppcDrawPos::NowMs();
    {
        std::scoped_lock lock{mutex};
        if (!started) {
            started = true;
            std::thread{WaitLoop}.detach();
        }
        if (queue.size() >= 64) {
            queue.pop_front(); // the waiter is stuck: keep the newest
        }
        queue.push_back({static_cast<VkDevice>(device), static_cast<VkSwapchainKHR>(swapchain), id, now});
    }
    queued_cv.notify_one();
}

void Forget(vk::SwapchainKHR swapchain) {
    const auto handle = static_cast<VkSwapchainKHR>(swapchain);
    std::unique_lock lock{mutex};
    std::erase_if(queue, [&](const Item& item) { return item.swapchain == handle; });
    idle_cv.wait(lock, [&] { return waiting_on != handle; });
}

} // namespace Vulkan::PresentTiming
