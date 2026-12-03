// Tests for the NpManager request table and the NpLookup answer cache (#57).
// Build and run (from the repository root, MSYS2 clang64):
//   clang++ -std=c++20 -O1 -Wall -Wextra -I gpu/bbnet/vendor/shadps4 -I gpu/shadps4 \
//       tests/test_np_requests.cpp -o out/gpu-c/np-requests-test.exe && out/gpu-c/np-requests-test.exe

#include <chrono>
#include <cstdio>
#include <string>

#include "core/libraries/np/np_request_table.h"
#include "core/libraries/np/np_utility/np_lookup_cache.h"

using Libraries::Np::NpManager::NpRequestTable;
using Libraries::Np::NpUtility::IsPossibleOnlineId;
using Libraries::Np::NpUtility::LookupCache;

static int failures = 0;
#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                            \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

constexpr int32_t kNoSuchUser = static_cast<int32_t>(0x8055081B);

static void TestAsyncLifecycle() {
    NpRequestTable t;
    const int32_t id = t.Create(true);
    CHECK(id == 0x20000001);
    int32_t result = 12345;
    // Not started yet: nothing to poll.
    CHECK(t.Poll(id, &result) == ORBIS_NP_ERROR_INVALID_ID);
    int32_t err = 0;
    auto* req = t.Begin(id, &err);
    CHECK(req != nullptr);
    // An async call returns OK; the result comes from Poll, finished.
    CHECK(NpRequestTable::Complete(*req, ORBIS_NP_ERROR_SIGNED_OUT, "sceNpCheckPlus", 1) == 0);
    CHECK(t.Poll(id, &result) == NpRequestTable::kPollFinished);
    CHECK(result == ORBIS_NP_ERROR_SIGNED_OUT);
    CHECK(t.Find(id)->call != nullptr && std::string(t.Find(id)->call) == "sceNpCheckPlus");
    // A second call on the finished request is refused and does not change its result.
    CHECK(t.Begin(id, &err) == nullptr && err == ORBIS_NP_ERROR_INVALID_ARGUMENT);
    CHECK(t.Poll(id, &result) == NpRequestTable::kPollFinished && result == ORBIS_NP_ERROR_SIGNED_OUT);
    // Polling again gives the same answer (the game may poll more than once before deleting).
    CHECK(t.Poll(id, &result) == NpRequestTable::kPollFinished && result == ORBIS_NP_ERROR_SIGNED_OUT);
    CHECK(t.Delete(id) == 0);
    CHECK(t.Poll(id, &result) == ORBIS_NP_ERROR_REQUEST_NOT_FOUND);
    CHECK(t.Delete(id) == ORBIS_NP_ERROR_REQUEST_NOT_FOUND);
    CHECK(t.Active() == 0);
}

static void TestReusedSlotStartsClean() {
    NpRequestTable t;
    int32_t err = 0, result = 0;
    const int32_t first = t.Create(true);
    NpRequestTable::Complete(*t.Begin(first, &err), ORBIS_NP_ERROR_SIGNED_OUT, "a", 1);
    CHECK(t.Delete(first) == 0);
    // The game creates, calls, polls and deletes in a loop: the same id comes back each time.
    const int32_t second = t.Create(true);
    CHECK(second == first);
    CHECK(t.Find(second)->result == 0);
    CHECK(t.Find(second)->call == nullptr);
    CHECK(t.Poll(second, &result) == ORBIS_NP_ERROR_INVALID_ID); // not the old SIGNED_OUT
    NpRequestTable::Complete(*t.Begin(second, &err), 0, "b", 1);
    CHECK(t.Poll(second, &result) == NpRequestTable::kPollFinished && result == 0);
}

static void TestAbort() {
    NpRequestTable t;
    int32_t err = 0, result = 0;
    const int32_t id = t.Create(true);
    CHECK(t.Abort(id) == 0);
    CHECK(t.Poll(id, &result) == NpRequestTable::kPollFinished && result == ORBIS_NP_ERROR_ABORTED);
    CHECK(t.Begin(id, &err) == nullptr && err == ORBIS_NP_ERROR_ABORTED);
    CHECK(t.Find(id)->result == ORBIS_NP_ERROR_ABORTED);
    // Aborting a finished request changes nothing.
    const int32_t done = t.Create(true);
    NpRequestTable::Complete(*t.Begin(done, &err), 0, "c", 1);
    CHECK(t.Abort(done) == 0);
    CHECK(t.Poll(done, &result) == NpRequestTable::kPollFinished && result == 0);
    CHECK(t.Abort(0x20000099) == ORBIS_NP_ERROR_REQUEST_NOT_FOUND);
}

static void TestBlockingAndLimits() {
    NpRequestTable t;
    int32_t err = 0, result = 0;
    const int32_t id = t.Create(false);
    // A blocking call returns its result; Poll is for async requests only.
    CHECK(NpRequestTable::Complete(*t.Begin(id, &err), ORBIS_NP_ERROR_SIGNED_OUT, "d", 1) ==
          ORBIS_NP_ERROR_SIGNED_OUT);
    CHECK(t.Poll(id, &result) == ORBIS_NP_ERROR_INVALID_ID);
    CHECK(t.Begin(0, &err) == nullptr && err == ORBIS_NP_ERROR_INVALID_ARGUMENT);
    CHECK(t.Begin(0x1fffffff, &err) == nullptr && err == ORBIS_NP_ERROR_REQUEST_NOT_FOUND);
    for (int i = 1; i < NpRequestTable::kLimit; ++i) {
        CHECK(t.Create(true) > 0);
    }
    CHECK(t.Active() == NpRequestTable::kLimit);
    CHECK(t.Create(true) == ORBIS_NP_ERROR_REQUEST_MAX);
    CHECK(t.Delete(id) == 0);
    CHECK(t.Create(true) == id);
}

static void TestOnlineIds() {
    CHECK(IsPossibleOnlineId("abc"));
    CHECK(IsPossibleOnlineId("Some_Player-12"));
    CHECK(IsPossibleOnlineId("abcdefghijklmnop")); // 16
    CHECK(!IsPossibleOnlineId("abcdefghijklmnopq")); // 17
    CHECK(!IsPossibleOnlineId("ab"));
    CHECK(!IsPossibleOnlineId(""));
    CHECK(!IsPossibleOnlineId("!Imported_name")); // Refresh's imported players
    CHECK(!IsPossibleOnlineId("has space"));
    CHECK(!IsPossibleOnlineId("dot.name"));
}

static void TestLookupCache() {
    LookupCache cache;
    const auto t0 = LookupCache::Clock::now();
    CHECK(!cache.Find("Player", t0));
    cache.Store("Player", true, "Player", 0, t0);
    cache.Store("nobody", false, "", kNoSuchUser, t0);
    // Without case, as shadNet's names.
    auto a = cache.Find("pLAYER", t0 + std::chrono::seconds(10));
    CHECK(a && a->result == 0 && a->canonical == "Player");
    auto b = cache.Find("NOBODY", t0 + std::chrono::seconds(10));
    CHECK(b && b->result == kNoSuchUser && b->canonical.empty());
    // Not found is asked again after 5 minutes; found is kept for an hour.
    CHECK(!cache.Find("nobody", t0 + LookupCache::kNotFoundFor));
    CHECK(cache.Find("Player", t0 + LookupCache::kNotFoundFor));
    CHECK(!cache.Find("Player", t0 + LookupCache::kFoundFor));
    CHECK(cache.Hits() == 3);
    // Bounded: the oldest answer goes first.
    LookupCache full;
    for (std::size_t i = 0; i < LookupCache::kMaxEntries + 10; ++i) {
        full.Store("name" + std::to_string(i), false, "", kNoSuchUser,
                   t0 + std::chrono::milliseconds(static_cast<long long>(i)));
    }
    CHECK(full.Size() == LookupCache::kMaxEntries);
    CHECK(!full.Find("name0", t0 + std::chrono::seconds(1)));
    CHECK(full.Find("name2057", t0 + std::chrono::seconds(1)));
}

int main() {
    TestAsyncLifecycle();
    TestReusedSlotStartsClean();
    TestAbort();
    TestBlockingAndLimits();
    TestOnlineIds();
    TestLookupCache();
    if (failures == 0) {
        std::printf("np-requests-test: all passed\n");
        return 0;
    }
    std::printf("np-requests-test: %d failed\n", failures);
    return 1;
}
