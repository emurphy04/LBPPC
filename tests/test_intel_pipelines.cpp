// SPDX-License-Identifier: GPL-2.0-or-later
// lbppc (#114): BbIntelPipelines with a made-up driver: no GPU. The driver spends 300 ms in a pipeline whose
// tessellation stages read inputs, then faults in it (as igc64.dll in the report: about 25 s, then the fault).
// One build thread takes the newest pipeline first and an empty pipeline is made again once, as in
// vk_pipeline_cache.cpp. First without the wrappers (0.2.0: two visits, the others wait), then with them.
// ninja -C out/gpu intel-pipelines-test && out/gpu/intel-pipelines-test.exe
#include <windows.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <map>
#include <mutex>
#include <thread>
#include <vector>
#include "bbport_intel_pipelines.h"
#include "bbport_toggles.h"
#include "bbport_write_log.h"
extern "C" {
#include "compat_win.h"
}

extern "C" __thread sigjmp_buf* runtime_driver_fault_recover = nullptr;

namespace {
int failures = 0;
void Check(bool ok, const char* what) {
    std::printf("%s: %s\n", ok ? "ok" : "FAIL", what);
    failures += !ok;
}

// The loader's rule (probe.c), without the module test.
LONG WINAPI Handler(EXCEPTION_POINTERS* info) {
    if (info->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && runtime_driver_fault_recover) {
        unsigned long long* buffer = *runtime_driver_fault_recover;
        runtime_driver_fault_recover = nullptr;
        compat_resume_at(info->ContextRecord, buffer);
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

// A module: header (version), OpEntryPoint <model>, one more word: 1 reads inputs, 0 does not.
std::vector<std::uint32_t> Code(std::uint32_t version, std::uint32_t model, std::uint32_t inputs) {
    return {0x07230203, version, 0, 8, 0, (3u << 16) | 15, model, inputs};
}

// The made-up driver.
std::mutex driver_mutex;
std::map<VkShaderModule, std::vector<std::uint32_t>> driver_modules;
std::atomic<int> entered_bad{0}, entered{0};
std::atomic<int> last_tcs_inputs{-1};
std::atomic<bool> bad_vertex_faults{false};

VKAPI_ATTR VkResult VKAPI_CALL DriverModule(VkDevice, const VkShaderModuleCreateInfo* info, const VkAllocationCallbacks*,
                                            VkShaderModule* out) {
    static std::uint64_t next = 100;
    std::scoped_lock lock{driver_mutex};
    *out = (VkShaderModule)(next++);
    driver_modules[*out] = {info->pCode, info->pCode + info->codeSize / 4};
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL DriverPipelines(VkDevice, VkPipelineCache, std::uint32_t, const VkGraphicsPipelineCreateInfo* info,
                                               const VkAllocationCallbacks*, VkPipeline* out) {
    ++entered;
    bool bad = false, fragment = false;
    {
        std::scoped_lock lock{driver_mutex};
        for (std::uint32_t i = 0; i < info->stageCount; ++i) {
            const auto& code = driver_modules.at(info->pStages[i].module);
            fragment |= info->pStages[i].stage == VK_SHADER_STAGE_FRAGMENT_BIT;
            if (info->pStages[i].stage == VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT) {
                last_tcs_inputs = int(code[7]);
                bad |= code[7] == 1;
            }
            if (info->pStages[i].stage == VK_SHADER_STAGE_VERTEX_BIT && bad_vertex_faults) {
                bad |= code[7] == 99;
            }
        }
    }
    if (bad && !fragment) {
        ++entered_bad;
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        volatile int* address = reinterpret_cast<volatile int*>(std::uintptr_t{0x14});
        return VkResult(*address);
    }
    *out = (VkPipeline)(std::uint64_t{1});
    return VK_SUCCESS;
}

PFN_vkCreateShaderModule create_module = DriverModule;
PFN_vkCreateGraphicsPipelines create_pipelines = DriverPipelines;

VkShaderModule Make(const std::vector<std::uint32_t>& code) {
    const VkShaderModuleCreateInfo info{.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                        .codeSize = code.size() * 4, .pCode = code.data()};
    VkShaderModule module{};
    create_module({}, &info, nullptr, &module);
    return module;
}

struct Pipeline {
    std::vector<VkPipelineShaderStageCreateInfo> stages;
    std::uint32_t points = 3;
    VkPipeline made{};
    VkResult result = VK_NOT_READY;
    bool fault = false;

    void Add(VkShaderStageFlagBits stage, VkShaderModule module) {
        stages.push_back({.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = stage,
                          .module = module, .pName = "main"});
    }
    void Build() {
        const VkPipelineTessellationStateCreateInfo tess{.sType = VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO,
                                                         .patchControlPoints = points};
        const VkGraphicsPipelineCreateInfo info{.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                                .stageCount = std::uint32_t(stages.size()), .pStages = stages.data(),
                                                .pTessellationState = &tess};
        auto build = [&] { result = create_pipelines({}, {}, 1, &info, nullptr, &made); };
        fault = BbCompileLog::GuardedCompile([](void* f) { (*static_cast<decltype(build)*>(f))(); }, &build);
    }
};

constexpr std::uint32_t kVs = 0, kTcs = 1, kTes = 2, kFs = 4, kOurs = 0x00010500, kGame = 0x00010600;

VkShaderModule vertex, bad_vertex, pixel;

Pipeline RectList(std::uint32_t inputs, bool with_pixel = false) {
    Pipeline p;
    p.Add(VK_SHADER_STAGE_VERTEX_BIT, vertex);
    p.Add(VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, Make(Code(kOurs, kTcs, inputs))); // new modules for every build
    p.Add(VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, Make(Code(kOurs, kTes, inputs)));
    if (with_pixel) {
        p.Add(VK_SHADER_STAGE_FRAGMENT_BIT, pixel);
    }
    return p;
}

// One worker, newest first; `bad` is built, and made again once when that gave nothing. Returns the milliseconds until
// 20 good pipelines submitted before the second visit are built.
double RunQueue(Pipeline (*make_bad)()) {
    std::deque<Pipeline*> queue;
    std::mutex mutex;
    std::condition_variable cv;
    bool stop = false;
    int good_done = 0, bad_done = 0;
    std::vector<Pipeline> good(20);
    for (auto& p : good) {
        p.Add(VK_SHADER_STAGE_VERTEX_BIT, vertex);
        p.Add(VK_SHADER_STAGE_FRAGMENT_BIT, pixel);
    }
    Pipeline bad[2] = {make_bad(), make_bad()};
    std::thread worker([&] {
        std::unique_lock lock{mutex};
        while (true) {
            cv.wait(lock, [&] { return stop || !queue.empty(); });
            if (stop) {
                return;
            }
            Pipeline* p = queue.front();
            queue.pop_front();
            lock.unlock();
            p->Build();
            lock.lock();
            ++(p == &bad[0] || p == &bad[1] ? bad_done : good_done);
            cv.notify_all();
        }
    });
    double ms = 0;
    {
        std::unique_lock lock{mutex};
        queue.push_front(&bad[0]);
        cv.notify_all();
        cv.wait(lock, [&] { return bad_done == 1; });
        const auto start = std::chrono::steady_clock::now();
        for (auto& p : good) {
            queue.push_front(&p);
        }
        if (!bad[0].made) {
            queue.push_front(&bad[1]); // "unusable (empty), made again"
        }
        cv.notify_all();
        cv.wait(lock, [&] { return good_done == 20; });
        ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        stop = true;
        cv.notify_all();
    }
    worker.join();
    bool all = true;
    for (const auto& p : good) {
        all &= p.made != VK_NULL_HANDLE;
    }
    Check(all, "every other pipeline is built by the same thread after the fault");
    return ms;
}

std::vector<std::uint32_t> Emit(BbIntelPipelines::Aux kind) {
    return Code(kOurs, kind == BbIntelPipelines::Aux::Tes ? kTes : kTcs, 0);
}
} // namespace

int main() {
    _putenv_s("LBPPC_INTEL_PIPELINES", "");
    AddVectoredExceptionHandler(1, Handler);

    Check(!BbIntelPipelines::Install(false, Emit, create_module, create_pipelines) && create_module == DriverModule &&
              create_pipelines == DriverPipelines,
          "another driver keeps its own entry points");

    // 0.2.0.
    vertex = Make(Code(kGame, kVs, 0));
    pixel = Make(Code(kGame, kFs, 0));
    const double before = RunQueue([] { return RectList(1); });
    std::printf("without the wrappers: the driver entered %d times with the faulting pipeline, the others waited %.0f ms\n",
                entered_bad.load(), before);
    Check(entered_bad == 2 && before >= 290.0, "0.2.0: the driver is entered again and the others wait for it");

    Check(BbIntelPipelines::Install(true, Emit, create_module, create_pipelines) && create_module != DriverModule,
          "Intel's Windows driver gets the wrappers");
    Check(!BbIntelPipelines::Install(true, Emit, create_module, create_pipelines), "they are installed once");
    vertex = Make(Code(kGame, kVs, 0));
    bad_vertex = Make(Code(kGame, kVs, 99));
    pixel = Make(Code(kGame, kFs, 0));

    // The reported pipeline: our stages without a pixel shader read nothing, and it builds.
    entered_bad = 0;
    auto rect = RectList(1);
    rect.Build();
    Check(rect.made && !rect.fault && entered_bad == 0 && last_tcs_inputs == 0 && BbIntelPipelines::Replaced() == 1,
          "a rect list without a pixel shader is built with stages that read no inputs");
    const double replaced = RunQueue([] { return RectList(1); });
    std::printf("with them: entered %d times, the others waited %.0f ms\n", entered_bad.load(), replaced);
    Check(entered_bad == 0 && replaced < 200.0, "no fault and no wait");

    // Left alone: with a pixel shader, and the game's own tessellation (SPIR-V 1.6).
    const unsigned changed = BbIntelPipelines::Replaced();
    auto with_pixel = RectList(1, true);
    with_pixel.Build();
    Check(with_pixel.made && last_tcs_inputs == 1, "with a pixel shader the stages stay");
    Pipeline game;
    game.Add(VK_SHADER_STAGE_VERTEX_BIT, vertex);
    game.Add(VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, Make(Code(kGame, kTcs, 2)));
    game.Add(VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, Make(Code(kGame, kTes, 2)));
    game.Build();
    Check(game.made && last_tcs_inputs == 2 && BbIntelPipelines::Replaced() == changed, "the game's own stages stay");

    // A fault for any other reason: the driver is not entered with that pipeline again, and the rest goes on.
    bad_vertex_faults = true;
    entered_bad = 0;
    const double other = RunQueue([] {
        Pipeline p;
        p.Add(VK_SHADER_STAGE_VERTEX_BIT, bad_vertex);
        return p;
    });
    std::printf("another faulting pipeline: entered %d times, the others waited %.0f ms\n", entered_bad.load(), other);
    Check(entered_bad == 1 && other < 200.0 && BbIntelPipelines::Refused() == 1,
          "a pipeline the compiler faulted in is refused the second time");

    std::printf("%s\n", failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}
