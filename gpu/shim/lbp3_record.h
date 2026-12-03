// SPDX-License-Identifier: GPL-2.0-or-later
// lbp3: in-engine video recording (research R16_recording.md). The presenter converts every
// presented frame that falls on the recording's frame rate to NV12 at the recording size
// (vk_record.h, independent of the window), an encoder thread waits for the GPU and feeds
// FFmpeg (NVENC/AMF/QSV/Media Foundation by codec, AAC audio from the HLE audio ports) into an
// MP4/MKV file. F1 > Recording; F9 starts/stops. Settings: lbp3.ini record_* keys.

#pragma once

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>

namespace Lbp3Record {

enum Resolution : int { ResGame = 0, Res1080, Res1440, Res2160, ResCustom, ResCount };
enum Codec : int { CodecH264 = 0, CodecHevc, CodecAv1, CodecCount };
enum RateMode : int { RateBitrate = 0, RateQuality, RateModeCount };
enum Container : int { ContainerMp4 = 0, ContainerMkv, ContainerCount };

struct Settings {
    std::atomic<int> resolution{Res2160};
    std::atomic<int> custom_width{3840}, custom_height{2160};
    std::atomic<int> fps{60};
    std::atomic<int> codec{CodecHevc};
    std::atomic<int> rate_mode{RateBitrate};
    std::atomic<int> bitrate_mbps{80};  ///< RateBitrate: average, peak 1.5x
    std::atomic<int> quality{22};       ///< RateQuality: constant quality (lower = better)
    std::atomic<int> container{ContainerMp4};
    std::atomic<bool> audio{true};
    std::atomic<bool> inputs{true};     ///< controller input log next to the video (R16b)
    /// Marker (R16c): 0 touchpad click, 1 R1, 2 L1, 3 R3, 4 L3, 5 keyboard key only; the key (SDL
    /// name, e.g. "M", empty = none) works besides any of them (MarkerKey/SetMarkerKey).
    std::atomic<int> marker{0};
    std::atomic<bool> marker_pass{false}; ///< the game also gets the marker press
    std::atomic<bool> motion{false};      ///< gyro/accel/quaternion/raw device columns in the log
    std::atomic<float> audio_gain{1.0f};  ///< recording audio gain (0.25..8)
    std::string folder;                 ///< empty: <LBP3_DATA_DIR>/user/videos (menu thread)
};
Settings& Get();

/// lbp3.ini: one record_* key (false: not one of ours); all keys for Save().
bool SetKey(const std::string& key, const std::string& value);
void SaveKeys(FILE* file);
/// The marker key (SDL key name) - any thread.
std::string MarkerKey();
void SetMarkerKey(const std::string& key);
/// The folder videos are written to (the setting or the default).
std::string Folder();

/// Starts or stops (F9, menu). Starting takes effect on the next presented frame.
void Toggle();
/// Recording (or about to start / finishing the file).
bool Active();
/// Finishes the file before the process ends (window closed), waits up to `ms`.
void Shutdown(int ms = 4000);

struct Status {
    bool active = false, stopping = false;
    double seconds = 0.0;
    int width = 0, height = 0, fps = 0;
    uint64_t frames = 0, dropped = 0, late = 0;
    std::string encoder, file, error, last_file;
    double encode_ms = 0.0; ///< average encoder-thread time per video frame
};
Status GetStatus();

// ---- Present thread (vk_record.cpp) ----
constexpr int SlotCount = 8;
/// One NV12 frame buffer, host visible, owned by the capture pass.
struct Slot {
    void* data = nullptr;
    std::atomic<int> state{0}; ///< 0 free, 1 being filled, 2 queued, 3 at the encoder
    uint64_t semaphore = 0, tick = 0; ///< GPU done when the timeline semaphore reaches tick
    int64_t pts = 0;
};
Slot& GetSlot(int index);
/// The capture pass's GPU wait (vkWaitSemaphores on the device), set once.
void SetGpuWait(std::function<void(uint64_t semaphore, uint64_t tick)> wait);

/// A presented frame at `seconds` (steady clock): -1 when not recorded (not recording, not on the
/// output rate, no free slot). Otherwise the slot to fill, its size in `width`/`height`, and
/// `session` (a new value = new recording, buffers may need another size).
int Claim(double seconds, int source_width, int source_height, int& width, int& height, uint32_t& session);
/// The commands filling the slot are recorded; they finish at `tick` of `semaphore`.
void Submit(int slot, uint64_t semaphore, uint64_t tick);
/// No recording and every slot free: the capture pass may release its buffers.
bool Idle();

/// Seconds on the recording clock (std::chrono::steady_clock).
double Now();

} // namespace Lbp3Record

/// src/runtime_audio.c: every audio buffer the game outputs (after volume), any port.
extern "C" void lbp3_record_audio(int port, const void* data, int frames, int channels, int is_float);
