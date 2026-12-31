// SPDX-License-Identifier: GPL-2.0-or-later
// lbppc (merge M-R7): the runtime functions the in-game menu's Players / Trophies / Recording pages read
// (lbp3gpu_set_runtime, gpu/lbp3gpu.h). Each returns "nothing" until the runtime has handed them over (renderer tests,
// which link the menu without a runtime, never do).
#pragma once

#include "../lbp3gpu.h"

namespace Lbp3Runtime {
/// The services the runtime set, or nullptr.
const Lbp3RuntimeServices* Services();
inline int TrophyCount(char* title, uint64_t size) {
    const auto* s = Services();
    return s && s->trophy_count ? s->trophy_count(title, size) : 0;
}
inline bool TrophyGet(int index, RuntimeTrophy* out) {
    const auto* s = Services();
    return s && s->trophy_get && s->trophy_get(index, out) != 0;
}
/// Player `player` (0..3); returns the session's local player count (LBPPC_LOCAL_PLAYERS), 0 without a runtime.
inline int PadPlayer(int player, Lbp3PadPlayer* out) {
    const auto* s = Services();
    return s && s->pad_player ? s->pad_player(player, out) : 0;
}
/// The on-screen keyboard's read of player `player`'s controller (0..3); false without a controller or a runtime.
inline bool KeyboardPad(int player, Lbp3KeyboardPad* out) {
    const auto* s = Services();
    return s && s->keyboard_pad && s->keyboard_pad(player, out) != 0;
}
/// Before the game is ended: waits until a save being written is done, at most `max_ms`.
inline void FinishSaves(int max_ms) {
    const auto* s = Services();
    if (s && s->finish_saves) {
        s->finish_saves(max_ms);
    }
}
inline const char* UserDir() {
    const auto* s = Services();
    return s && s->user_dir ? s->user_dir() : nullptr;
}
} // namespace Lbp3Runtime
