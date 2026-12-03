// bbport co-op: shadPS4's user list, reduced to the one user the runtime logs in (id 1), plus the local players.
// The shadNet account comes from the launcher through BB_SHADNET_NPID / BB_SHADNET_PASSWORD.
#pragma once
#include <array>
#include <cstdlib>
#include <string>
#include "common/types.h"

struct User {
    s32 user_id = -1;
    std::string user_name = "";
    u32 user_color = 1;
    int player_index = 0; // 1-4
    bool logged_in = false;
    std::string shadnet_npid = "";
    std::string shadnet_password = "";
    std::string shadnet_token = "";
    std::string shadnet_email = "";
    bool shadnet_enabled = false;
    std::string np_country = "us";
    std::string np_language = "en";
    u8 np_age = 30;
    std::string np_date_of_birth = "1994-01-01";
    /// lbppc (0.2.0-beta1, Ethan: "the game won't connect online with two controllers"): a local player 2-4
    /// (LBPPC_LOCAL_PLAYERS) has no shadNet account of its own; it plays as a guest of this user (1), as a PS4 guest
    /// of the signed-in player. 0 for a user with its own sign-in.
    s32 guest_of = 0;
};

using LoggedInUsers = std::array<User*, 4>;

class UserManager {
public:
    static constexpr s32 RuntimeUserId = 1; // runtime_services.c USER_ID
    static constexpr s32 MaxUsers = 4;      // runtime_services.c MAX_LOCAL_USERS

    UserManager() {
        const auto text = [](const char* name, const char* fallback) {
            const char* value = std::getenv(name);
            return std::string{value && value[0] ? value : fallback};
        };
        user.user_id = RuntimeUserId;
        // runtime_services.c's player_name(): the launcher's name, else the shadNet account's.
        user.user_name = text("BB_USER_NAME", text("BB_SHADNET_NPID", "Player").c_str());
        user.player_index = 1;
        user.logged_in = true;
        user.shadnet_npid = text("BB_SHADNET_NPID", "");
        user.shadnet_password = text("BB_SHADNET_PASSWORD", "");
        user.shadnet_token = text("BB_SHADNET_TOKEN", "");
        user.shadnet_enabled = !user.shadnet_npid.empty();
        user.np_country = text("BB_NP_COUNTRY", "us");
        user.np_language = text("BB_NP_LANGUAGE", "en");
        // The local players 2-4 (runtime_pad.c; they exist here before they join): guests of user 1, named as runtime_services.c's
        // user_name() names them (LBPPC_USER_NAME_<n>, else "<name> (n)").
        guest_count = LocalPlayers() - 1;
        for (int i = 0; i < guest_count; ++i) {
            User& g = guests[i];
            g = user;
            g.user_id = RuntimeUserId + 1 + i;
            g.player_index = g.user_id;
            g.shadnet_npid.clear();
            g.shadnet_password.clear();
            g.shadnet_token.clear();
            g.shadnet_enabled = false;
            g.guest_of = RuntimeUserId;
            const std::string own = text(("LBPPC_USER_NAME_" + std::to_string(g.user_id)).c_str(), "");
            g.user_name = own.empty() ? user.user_name + " (" + std::to_string(g.user_id) + ")" : own;
        }
    }

    /// The local players as runtime_pad.c reads LBPPC_LOCAL_PLAYERS: unset (console-style joining, users 2-4 log in
    /// when a further controller joins) 4; set, the fixed count 1 to 4 (1 when not a number).
    static int LocalPlayers() {
        const char* v = std::getenv("LBPPC_LOCAL_PLAYERS");
        const int n = v && v[0] ? std::atoi(v) : MaxUsers;
        return n < 1 ? 1 : n > MaxUsers ? MaxUsers : n;
    }

    User* GetUserByID(s32 user_id) {
        if (user_id == RuntimeUserId)
            return &user;
        const int i = user_id - RuntimeUserId - 1;
        return i >= 0 && i < guest_count ? &guests[i] : nullptr;
    }
    /// The users that sign in to shadNet themselves (the guests ride on user 1's sign-in).
    LoggedInUsers GetLoggedInUsers() const {
        return {const_cast<User*>(&user), nullptr, nullptr, nullptr};
    }

private:
    User user;
    std::array<User, MaxUsers - 1> guests{};
    int guest_count = 0;
};
