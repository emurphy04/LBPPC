// The pause after a server refuses a request over its rate limit (429, #111): the refused kind of request waits as
// long as the server asked, and nothing else waits with it. Two small servers on this PC, no game.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <httplib.h>

#include "core/libraries/network/http.h"

using namespace Libraries::Http;
using Clock = std::chrono::steady_clock;

static int failures = 0;
#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                            \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

static int http_ctx = 0;

static int Ask(const std::string& url, bool post) {
    const int tmpl = sceHttpCreateTemplate(http_ctx, "test", 2, 0);
    const int conn = sceHttpCreateConnectionWithURL(tmpl, url.c_str(), true);
    const std::string body = "[UpdateMyPlayerData,[]]";
    const int req = sceHttpCreateRequestWithURL(conn, post ? 1 : 0, url.c_str(), post ? body.size() : 0);
    int status = 0;
    if (sceHttpSendRequest(req, post ? body.data() : nullptr, post ? body.size() : 0) == 0) {
        sceHttpGetStatusCode(req, &status);
    }
    sceHttpDeleteRequest(req);
    return status;
}

static double Seconds(Clock::time_point since) {
    return std::chrono::duration<double>(Clock::now() - since).count();
}

int main() {
#ifdef _WIN32
    _putenv_s("BB_ONLINE", "1");
#else
    setenv("BB_ONLINE", "1", 1);
#endif
    std::atomic<int> updates{0};
    httplib::Server game, friends;
    game.Post("/LITTLEBIGPLANETPS3_XML/match", [&](const httplib::Request&, httplib::Response& res) {
        if (++updates == 1) {
            res.status = 429;
            res.set_header("Retry-After", "4");
        }
    });
    game.Get("/LITTLEBIGPLANETPS3_XML/slots", [](const httplib::Request&, httplib::Response&) {});
    friends.Get("/v1/friends", [](const httplib::Request&, httplib::Response&) {});
    const int game_port = game.bind_to_any_port("127.0.0.1");
    const int friends_port = friends.bind_to_any_port("127.0.0.2");
    std::thread a([&] { game.listen_after_bind(); }), b([&] { friends.listen_after_bind(); });

    http_ctx = sceHttpInit(1, 1, 1 << 20);
    const std::string game_url = "http://127.0.0.1:" + std::to_string(game_port) + "/LITTLEBIGPLANETPS3_XML/";
    CHECK(Ask(game_url + "match", true) == 429);
    const auto refused = Clock::now();
    CHECK(Ask("http://127.0.0.2:" + std::to_string(friends_port) + "/v1/friends", false) == 200);
    CHECK(Ask(game_url + "slots", false) == 200);
    CHECK(Seconds(refused) < 1.0); // neither waited
    CHECK(Ask(game_url + "match", true) == 200);
    CHECK(Seconds(refused) >= 3.9 && Seconds(refused) < 6.0); // the time the server asked for
    CHECK(updates == 2);
    const auto again = Clock::now();
    CHECK(Ask(game_url + "match", true) == 200);
    CHECK(Seconds(again) < 0.5); // as usual again

    game.stop();
    friends.stop();
    a.join();
    b.join();
    std::printf(failures ? "%d failure(s)\n" : "http-backoff-test: all passed\n", failures);
    std::fflush(stdout);
    std::_Exit(failures ? 1 : 0);
}
