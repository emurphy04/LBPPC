// SPDX-License-Identifier: GPL-2.0-or-later
// lbp3: controller input log next to a video recording (R16b/R16c, research R16_recording.md).
// <video>.inputs.csv: one row per video frame (game state + a column group per active player: buttons,
// sticks, triggers, Sackboy world/screen position); <video>.markers.csv: marker presses;
// <video>.meta.json: small metadata (fps, size, codec, players -> devices); <video>.polls.csv: every
// pad read (full rate). Times are seconds of the video's timeline (frame = pts / fps, the A/V clock).

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace Lbp3RecordInput {

struct Meta {
    std::string video, encoder, codec, container;
    int width = 0, height = 0, fps = 60;
    bool motion = false; ///< gyro/accel/quaternion and raw device columns
};

/// Worker thread, before the encoder opens: opens the files (`base` = video path without extension).
void Begin(const std::string& base, const Meta& meta);
/// Worker thread: the encoder that opened / none did (the files are removed).
void SetEncoder(const std::string& name);
void Abort();
/// Present (GPU) thread, around PrepareFrame: the game-state snapshot id of the flip being presented.
void SetFlipState(int id);
/// Present thread: video frame `index` (0, 1, 2 ... in the file) with timeline slot `pts` was
/// captured at `seconds` on the recording clock (0 = first frame).
void Frame(int64_t index, int64_t pts, double seconds);
/// Worker thread: writes the full-rate poll rows collected so far.
void Flush();
/// Worker thread: the per-frame CSV, markers and metadata; `frames` = video frames written.
void End(uint64_t frames);
/// Pad thread gate: logging is wanted (Begin ran, End did not).
bool Wanted();
/// Recording clock zero (steady seconds), -1 = not started.
void SetClock(double t0);

struct Marker {
    int number, player;
    int64_t frame, pts;
    double time;
};
/// Worker thread, before the muxer's trailer: the markers so far (chapters).
std::vector<Marker> Markers();

} // namespace Lbp3RecordInput
