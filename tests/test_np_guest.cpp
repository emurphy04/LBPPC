// Tests for the local players' online sign-in (0.2.0-beta1, Ethan: "the game won't connect to online if you have two
// controllers connected for local co-op"). His log: user 2 logged in with the second controller, LBP3 asked NP for
// user 2's online id, got SIGNED_OUT (0x80550006: the NP user list knew only user 1) and stopped at its "signed out"
// dialog. Now users 2-4 of LBPPC_LOCAL_PLAYERS are guests of player 1 (core/user_manager.h, np_guest.h,
// np_handler.cpp GuestHost).
// Build and run: ninja -C out/gpu np-guest-test && out/gpu/np-guest-test.exe

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "core/libraries/np/np_guest.h"
#include "core/user_manager.h"

using namespace Libraries::Np;

static int failures = 0;
#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                            \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

static void SetEnv(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value ? value : "");
#else
    if (value)
        setenv(name, value, 1);
    else
        unsetenv(name);
#endif
}

static std::string Name(const OrbisNpId& id) {
    return std::string(id.handle.data, strnlen(id.handle.data, ORBIS_NP_ONLINEID_MAX_LENGTH));
}

static OrbisNpId Id(const char* name) {
    OrbisNpId id{};
    SetNpId(id, name);
    return id;
}

// The user list the NP layer asks (sceNpGetOnlineId -> NpHandler::IsPsnSignedIn / GetNpId).
static void Users() {
    SetEnv("BB_SHADNET_NPID", "host");
    SetEnv("BB_USER_NAME", nullptr);
    SetEnv("LBPPC_USER_NAME_2", nullptr);
    SetEnv("LBPPC_LOCAL_PLAYERS", nullptr);
    {
        // Console-style joining (2026-12-01, the default): users 2-4 can join at any time, so all three guests exist
        // from the start, named and numbered as before (the game asks about a user only once it logged in).
        UserManager joining;
        CHECK(joining.GetUserByID(1) && joining.GetUserByID(1)->shadnet_enabled);
        for (int id = 2; id <= 4; ++id) {
            const User* guest = joining.GetUserByID(id);
            CHECK(guest != nullptr);
            if (guest) {
                CHECK(guest->guest_of == 1);
                CHECK(!guest->shadnet_enabled && guest->shadnet_npid.empty() && guest->shadnet_password.empty());
                CHECK(guest->user_name == "host (" + std::to_string(id) + ")");
                CHECK(guest->player_index == id);
            }
        }
        CHECK(joining.GetUserByID(5) == nullptr);
        const auto signing_in = joining.GetLoggedInUsers(); // still only user 1 signs in to shadNet itself
        CHECK(signing_in[0] && signing_in[0]->user_id == 1 && !signing_in[1] && !signing_in[2] && !signing_in[3]);
    }
    SetEnv("LBPPC_LOCAL_PLAYERS", "1"); // the tester's switch back to one player
    {
        UserManager one;
        CHECK(one.GetUserByID(1) && one.GetUserByID(1)->shadnet_enabled);
        CHECK(one.GetUserByID(2) == nullptr);
    }
    SetEnv("LBPPC_LOCAL_PLAYERS", "2"); // a fixed count of 2 (the old lbppc.ini local_players=2)
    {
        UserManager two;
        const User* guest = two.GetUserByID(2);
        CHECK(guest != nullptr); // the cause: this was nullptr, so user 2 was "signed out" for ever
        if (guest) {
            CHECK(guest->guest_of == 1);
            CHECK(guest->logged_in);
            CHECK(!guest->shadnet_enabled && guest->shadnet_npid.empty() && guest->shadnet_password.empty());
            CHECK(guest->user_name == "host (2)"); // as runtime_services.c user_name()
        }
        CHECK(two.GetUserByID(3) == nullptr);
        CHECK(two.GetUserByID(0) == nullptr && two.GetUserByID(-1) == nullptr);
        CHECK(two.GetUserByID(1)->guest_of == 0);
        const auto signing_in = two.GetLoggedInUsers(); // only user 1 signs in to shadNet itself
        CHECK(signing_in[0] && signing_in[0]->user_id == 1 && !signing_in[1] && !signing_in[2] && !signing_in[3]);
    }
    SetEnv("LBPPC_LOCAL_PLAYERS", "9"); // clamped to 4, as runtime_pad.c does
    SetEnv("LBPPC_USER_NAME_2", "Sis");
    {
        UserManager four;
        CHECK(four.GetUserByID(4) && four.GetUserByID(4)->guest_of == 1);
        CHECK(four.GetUserByID(5) == nullptr);
        CHECK(four.GetUserByID(2)->user_name == "Sis");
    }
    SetEnv("LBPPC_LOCAL_PLAYERS", "x");
    {
        UserManager bad;
        CHECK(bad.GetUserByID(2) == nullptr);
    }
    SetEnv("LBPPC_LOCAL_PLAYERS", nullptr);
    SetEnv("LBPPC_USER_NAME_2", nullptr);
    SetEnv("BB_SHADNET_NPID", nullptr);
}

// The guests' own ids, made from player 1's.
static void Ids() {
    const OrbisNpId host = Id("player");
    CHECK(Name(Guest::NpId(host, 2)) == "player(2)");
    CHECK(Name(Guest::NpId(host, 4)) == "player(4)");
    CHECK(Name(Guest::NpId(host, 2)) != Name(host));
    const OrbisNpId longest = Id("abcdefghijklmnop"); // 16, the most an online id has
    CHECK(Name(Guest::NpId(longest, 3)) == "abcdefghijklm(3)");
    CHECK(Guest::NpId(longest, 3).handle.term == 0);
    CHECK(Guest::IsNpId(host, 2, Guest::NpId(host, 2).handle));
    CHECK(!Guest::IsNpId(host, 3, Guest::NpId(host, 2).handle));
    CHECK(!Guest::IsNpId(host, 2, host.handle));

    const OrbisNpAccountId account = 0x1234567890abcdefull;
    const auto a2 = Guest::AccountId(account, 2), a3 = Guest::AccountId(account, 3);
    CHECK(a2 != 0 && a3 != 0 && a2 != account && a3 != account && a2 != a3);
    CHECK(Guest::AccountId(account, 2) == a2); // the same every time (the game may ask again)
    CHECK(Guest::AccountId(0, 2) == 0);        // no account behind player 1: none for the guest
}

int main() {
    Users();
    Ids();
    if (failures == 0) {
        std::printf("np-guest-test: all passed\n");
        return 0;
    }
    std::printf("np-guest-test: %d failed\n", failures);
    return 1;
}
