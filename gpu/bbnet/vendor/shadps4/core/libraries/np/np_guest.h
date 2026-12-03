// SPDX-License-Identifier: GPL-2.0-or-later
// lbppc (0.2.0-beta1, Ethan: "the game won't connect to online if you have two controllers connected for local co-op"):
// the local players 2-4 (LBPPC_LOCAL_PLAYERS, core/user_manager.h User::guest_of) have no shadNet account of their
// own. LBP3 asks NP for every logged-in local user's online id when it goes online, got SIGNED_OUT (0x80550006) for
// user 2 and stopped at its "signed out" dialog. They now play as guests of player 1, as a PS4 guest rides on the
// signed-in player: signed in while player 1 is, with their own ids made from player 1's (so the game and the other
// players never see two players with one id). Nothing about them goes to the server: a guest has no account, so a
// request made for the guest itself (its scores, TUS, friends, trophies) is answered as before (signed out); the
// game's online session (matching, the LBP server) is player 1's.
#pragma once

#include <cstring>
#include <string>
#include <string_view>

#include "core/libraries/np/np_types.h"

namespace Libraries::Np::Guest {

/// The guest's online id: player 1's, cut to fit, then "(n)" like a PS3 guest ("name(2)"). The brackets are not
/// allowed in real online ids, so a guest's id is never someone's account.
inline OrbisNpId NpId(const OrbisNpId& host, s32 user_id) {
    const std::string_view name(host.handle.data, strnlen(host.handle.data, ORBIS_NP_ONLINEID_MAX_LENGTH));
    const std::string suffix = "(" + std::to_string(user_id) + ")";
    const size_t keep = std::min(name.size(), ORBIS_NP_ONLINEID_MAX_LENGTH - suffix.size());
    OrbisNpId id = host;
    SetNpOnlineId(id.handle, std::string(name.substr(0, keep)) + suffix);
    return id;
}

/// The guest's account id: made from player 1's and the user id (never 0, never player 1's).
inline OrbisNpAccountId AccountId(OrbisNpAccountId host, s32 user_id) {
    if (host == 0) {
        return 0;
    }
    u64 hash = 0xcbf29ce484222325ull; // FNV-1a over the host id's bytes and the user id
    for (int i = 0; i < 8; ++i) {
        hash = (hash ^ ((host >> (8 * i)) & 0xff)) * 0x100000001b3ull;
    }
    hash = (hash ^ static_cast<u8>(user_id)) * 0x100000001b3ull;
    hash |= 1;
    return hash == host ? hash ^ 2 : hash;
}

/// Whether `online_id` is the guest id of `user_id` made from `host`.
inline bool IsNpId(const OrbisNpId& host, s32 user_id, const OrbisNpOnlineId& online_id) {
    return strncmp(NpId(host, user_id).handle.data, online_id.data, ORBIS_NP_ONLINEID_MAX_LENGTH) == 0;
}

} // namespace Libraries::Np::Guest
