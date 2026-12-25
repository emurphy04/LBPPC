// SPDX-License-Identifier: GPL-2.0-or-later
// lbppc (merge step G2, API union): the functions of LittleBigPlanet 3 PC's GPU interface (gpu/lbp3gpu.h) that
// LBPPC's shim lacks, with LBPPC's behaviour until the step that owns each feature wires it:
//   controllers: gyro on unless LBPPC_MOTION_SENSORS=0, sensitivity 1, every player "auto", the keyboard is player 1,
//     input read with the window in the background (as LBPPC's runtime_pad.c), button maps from input.ini (none here);
//   hang watchdog: flip counters of videoout/driver.cpp, the GPU state report of vk_semaphore.cpp (GpuFault::HangState);
//   60 fps flips (S2): real (videoout driver); free camera / teleport / Create mouse (X1): their modules (M-R6);
//     trophies (X2, the menu's switch since M-R6); the trophy notice picture (M-R7).
//   merge M-R8: the Players page's controller choice, keyboard player, background input and gyro sensitivity, the
//     Discord row and the save-list chooser read the menu's settings (defaults = the behaviour above).

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "../lbp3gpu.h"
#include "../../src/record_pad.h"
#include "video_core/amdgpu/liverpool.h"
#include "video_core/renderer_vulkan/vk_semaphore.h"

#include "bbport_overlay.h"
#include "bbport_settings.h"
#include "lbp3_runtime.h"

extern std::atomic<unsigned long long> g_lbp3_flips_submitted, g_lbp3_flips_done;
extern std::unique_ptr<AmdGpu::Liverpool> liverpool;
extern std::atomic<int> g_lbp3_last_flip_handle, g_lbp3_last_flip_index; // gnmdriver.cpp
extern std::atomic<unsigned long long> g_lbp3_guest_flips;                // gnmdriver.cpp (merge M-R7)
extern std::atomic<long long> g_lbp3_last_flip_arg;
namespace Libraries::VideoOut { // videoout/driver.cpp, video_out.cpp (merge S2)
extern std::atomic<bool> g_lbp3_timed_flips, g_lbp3_discard_next_flip;
extern std::atomic<double> g_lbp3_next_flip_target;
extern std::atomic<int> g_lbp3_next_flip_kind;
void Lbp3RateTake(double* out);
} // namespace Libraries::VideoOut

namespace {
std::mutex status_mutex;
std::string player_status[4]; // what each player has now (their F1 Controllers page, G2 menu)
} // namespace

extern "C" {

// merge M-R8: their save-list chooser (a list with pictures in the overlay); src/runtime_services.c opens it only with
// the menu's save chooser on (lbppc.ini save_chooser or LBPPC_SAVE_CHOOSER=1; off by default).
int lbp3gpu_choice_begin(const char* title, const char* const* items, const char* const* images, int count,
                         int initial) {
    if (!items || count <= 0) {
        return 0;
    }
    std::vector<std::string> labels, pictures;
    for (int i = 0; i < count; ++i) {
        labels.emplace_back(items[i] ? items[i] : "");
        pictures.emplace_back(images && images[i] ? images[i] : "");
    }
    return BbOverlay::BeginChoice(title ? title : "", std::move(labels), std::move(pictures), initial) ? 1 : 0;
}
int lbp3gpu_choice_poll(void) {
    return BbOverlay::PollChoice();
}
void lbp3gpu_trophy_notice(const char* icon, const char* name, int grade) {
    BbOverlay::ShowTrophy(icon ? icon : "", name ? name : "", grade); // merge M-R7: their corner notice
}

void lbp3gpu_notice(const char* title, const char* text) {
    BbOverlay::ShowNotice(title ? title : "", text ? text : "");
}

// merge M-R8: the Players page's settings (bbport_settings.h; defaults = LBPPC's behaviour before the merge).
int lbp3gpu_pad_background(void) {
    return BbSettings::Get().pad_background ? 1 : 0;
}
int lbp3gpu_local_coop(void) {
    return BbSettings::Get().local_coop ? 1 : 0;
}
int lbp3gpu_create_limit(void) {
    return BbSettings::Get().startup_create_limit;
}
int lbp3gpu_gyro_enabled(void) {
    static const bool on = [] {
        const char* env = std::getenv("LBPPC_MOTION_SENSORS");
        return !(env && env[0] == '0');
    }();
    return on ? 1 : 0;
}
float lbp3gpu_gyro_sensitivity(void) {
    return BbSettings::Get().gyro_sensitivity.load(std::memory_order_relaxed);
}
int lbp3gpu_keyboard_player(void) {
    return BbSettings::Get().keyboard_player.load(std::memory_order_relaxed);
}
int lbp3gpu_button_maps(char* pad, uint64_t pad_size, char* keys, uint64_t keys_size) {
    if (pad && pad_size) {
        pad[0] = 0;
    }
    if (keys && keys_size) {
        keys[0] = 0;
    }
    return 0;
}
int lbp3gpu_discord_enabled(void) {
    // merge M-R8: the menu's Discord row (lbppc.ini discord_in_game, off by default; LBPPC_DISCORD_IN_GAME=1 is checked
    // by src/runtime_discord.c itself).
    return BbSettings::Get().discord_in_game ? 1 : 0;
}
int lbp3gpu_trophies_enabled(void) {
    // merge X2: on (LBPPC recorded every unlock before the merge, with or without a trophy key); LBPPC_TROPHIES=0 off
    // for a session; M-R6: the menu's Trophies switch (lbppc.ini trophies).
    return BbSettings::TrophiesOn() ? 1 : 0;
}
int lbp3gpu_trophy_popups(void) {
    return BbSettings::TrophyPopups();
}
int lbp3gpu_player_pad(int player, char* out, uint64_t size) {
    // merge M-R8: the Players page's controller choice; 0 = "auto" (LBPPC's assignment).
    if (player < 0 || player >= 4 || !out || !size) {
        return 0;
    }
    auto& s = BbSettings::Get();
    std::scoped_lock lock{s.players_mutex};
    const std::string& value = s.player_pad[player];
    if (value.empty() || value == "auto") {
        return 0;
    }
    std::snprintf(out, size_t(size), "%s", value.c_str());
    return 1;
}
unsigned lbp3gpu_player_pad_version(void) {
    return BbSettings::Get().player_pad_version.load(std::memory_order_relaxed);
}
int lbp3gpu_save_chooser(void) {
    return BbSettings::Get().save_chooser ? 1 : 0;
}
void lbp3gpu_player_status(int player, const char* text) {
    if (player < 0 || player >= 4) {
        return;
    }
    std::scoped_lock lock{status_mutex};
    player_status[player] = text ? text : "";
}

uint64_t lbp3gpu_flips_done(void) {
    return g_lbp3_flips_done.load(std::memory_order_relaxed);
}
uint64_t lbp3gpu_flips_submitted(void) {
    return g_lbp3_flips_submitted.load(std::memory_order_relaxed);
}
uint64_t lbp3gpu_guest_flips(void) { // merge M-R7: gnmdriver.cpp, before the GPU thread
    return g_lbp3_guest_flips.load(std::memory_order_relaxed);
}
void lbp3gpu_hang_report(FILE* out) {
    Vulkan::GpuFault::HangState(out);
    // lbppc: what the command processor and the guest's submit calls wait for (LBPPC_CP_WATCHDOG's report).
    if (liverpool) {
        liverpool->WatchReport(out, 0.0);
    }
}

// lbppc (merge S2): their flip plumbing, as their gpu/shim/lbp3gpu.cpp. The frame-rate functions (display refresh,
// limit, VSync, report) are in lbp3_frame_rate.cpp.
int lbp3gpu_60fps_wanted(void) {
    return BbSettings::ExtraFramesWanted() ? 1 : 0;
}
void lbp3gpu_60fps_status(int status) {
    BbSettings::Get().lbp3_60fps_status = status;
}
int lbp3gpu_last_flip(int* handle, int* index, int64_t* arg) {
    *handle = g_lbp3_last_flip_handle.load();
    *index = g_lbp3_last_flip_index.load();
    *arg = g_lbp3_last_flip_arg.load();
    return *handle >= 0 && *index >= 0;
}
void lbp3gpu_discard_next_flip(int on) {
    Libraries::VideoOut::g_lbp3_discard_next_flip = on != 0;
}
void lbp3gpu_mark_next_flip(int kind) {
    Libraries::VideoOut::g_lbp3_next_flip_kind = kind;
}
void lbp3gpu_timed_flips(int on) {
    Libraries::VideoOut::g_lbp3_timed_flips = on != 0;
}
void lbp3gpu_flip_target_ms(double ms) {
    Libraries::VideoOut::g_lbp3_next_flip_target = ms;
}
void lbp3gpu_rate_take(double* out) {
    Libraries::VideoOut::Lbp3RateTake(out);
}

// Free camera, teleport and Create mouse (merge M-R6): their lbp3_freecam.cpp, lbp3_teleport.cpp, lbp3_mouse.cpp.

// Their video recording input log is real since M-R7 (lbp3_record_input.cpp); their bug report's input log
// (lbp3_bug_report.cpp) is not taken: LBPPC's report is the launcher's.
int lbp3_report_inputs_wanted(void) {
    return 0;
}

// lbppc (merge M-R7): the runtime's functions for the menu's Players / Trophies / Recording pages (lbp3_runtime.h).
static std::atomic<const Lbp3RuntimeServices*> runtime_services{nullptr};
void lbp3gpu_set_runtime(const Lbp3RuntimeServices* services) {
    runtime_services = services;
}

} // extern "C"

const Lbp3RuntimeServices* Lbp3Runtime::Services() {
    return runtime_services.load();
}
