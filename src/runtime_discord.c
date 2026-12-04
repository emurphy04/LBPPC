/* Discord Rich Presence: "Playing LittleBigPlanet 3" plus where the player is (Pod, a level, Create,
 * paused...), through the Discord desktop app's local IPC (no SDK, nothing leaves the PC directly):
 * a named pipe \\.\pipe\discord-ipc-N on Windows, a Unix socket elsewhere; frames are
 * {u32 opcode, u32 length} + JSON. Opcode 0 = handshake {"v":1,"client_id":...}, 1 = a command
 * (SET_ACTIVITY), 2 = close. A background thread connects (retrying every 15 s while Discord is not
 * running), sends the place when it changes (at most every 4 s: Discord allows 5 updates per 20 s)
 * and reads each reply.
 * The application ID (whose name Discord shows after "Playing") is DISCORD_APP_ID below or
 * LBP3_DISCORD_APP_ID; F1 > Overlay > "Discord status" (lbp3.ini discord) or LBP3_DISCORD=0 turns it
 * off. The place comes from runtime_lbp3_place (runtime_lbp3_60fps.c).
 *
 * From LittleBigPlanet 3 PC (src/runtime_discord.c). lbppc (merge step X2): LBPPC's Discord application ("Playing
 * LBPPC", art asset "lbppc", the launcher's DISCORD_APP_ID; LBPPC_DISCORD_APP_ID overrides). Off unless
 * LBPPC_DISCORD_IN_GAME=1: the launcher's own status (scripts/discord_presence.py, fixed text) stays the default until
 * this one is confirmed against what the screen shows (PLAN row 36); the launcher does not start its own while this one
 * is on. The "Place:" log line (one per change of place) runs either way.
 *
 * lbppc (Windows, the game in an AppContainer): the container can't open Discord's pipe. The game still works out and
 * logs the place, and hands it to the broker outside (runtime_broker_discord_publish) instead of connecting; the broker
 * runs this same client (runtime_discord_serve) with the game's process ID. */
#define _GNU_SOURCE
#include "runtime.h"
#include "gpu/lbp3gpu.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
#include <errno.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

/* The port's Discord application (its name is what Discord shows after "Playing"). */
#define DISCORD_APP_ID "1569417825045712926" /* lbppc: LBPPC's (launcher/lbppc_launcher.py DISCORD_APP_ID) */

typedef struct {
#ifdef _WIN32
    HANDLE pipe;
#else
    int fd;
#endif
    int open;
} Ipc;

static int ipc_connect(Ipc *ipc) {
    for (int n = 0; n < 10; ++n) {
#ifdef _WIN32
        char name[64];
        snprintf(name, sizeof(name), "\\\\.\\pipe\\discord-ipc-%d", n);
        HANDLE pipe = CreateFileA(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        if (pipe != INVALID_HANDLE_VALUE) { ipc->pipe = pipe; ipc->open = 1; return 1; }
#else
        const char *dirs[] = {getenv("XDG_RUNTIME_DIR"), getenv("TMPDIR"), getenv("TMP"), getenv("TEMP"), "/tmp"};
        for (size_t d = 0; d < sizeof(dirs) / sizeof(*dirs); ++d) {
            if (!dirs[d] || !*dirs[d]) continue;
            struct sockaddr_un addr = {.sun_family = AF_UNIX};
            snprintf(addr.sun_path, sizeof(addr.sun_path), "%s/discord-ipc-%d", dirs[d], n);
            const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
            if (fd < 0) continue;
            if (!connect(fd, (struct sockaddr *)&addr, sizeof(addr))) { ipc->fd = fd; ipc->open = 1; return 1; }
            close(fd);
        }
#endif
    }
    return 0;
}

/* Whether Discord still holds the other end (it may have quit or restarted since the last update). */
static int ipc_alive(Ipc *ipc) {
#ifdef _WIN32
    DWORD available = 0;
    return PeekNamedPipe(ipc->pipe, NULL, 0, NULL, &available, NULL) != 0;
#else
    char byte;
    const ssize_t n = recv(ipc->fd, &byte, 1, MSG_PEEK | MSG_DONTWAIT);
    return n > 0 || (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK));
#endif
}

static void ipc_close(Ipc *ipc) {
    if (!ipc->open) return;
#ifdef _WIN32
    CloseHandle(ipc->pipe);
#else
    close(ipc->fd);
#endif
    ipc->open = 0;
}

static int ipc_io(Ipc *ipc, void *data, uint32_t size, int write) {
    for (uint32_t done = 0; done < size;) {
#ifdef _WIN32
        DWORD n = 0;
        const BOOL ok = write ? WriteFile(ipc->pipe, (char *)data + done, size - done, &n, NULL)
                              : ReadFile(ipc->pipe, (char *)data + done, size - done, &n, NULL);
        if (!ok || !n) return 0;
#else
        const ssize_t n = write ? send(ipc->fd, (char *)data + done, size - done, MSG_NOSIGNAL)
                                : recv(ipc->fd, (char *)data + done, size - done, 0);
        if (n <= 0) return 0;
#endif
        done += (uint32_t)n;
    }
    return 1;
}

static int ipc_send(Ipc *ipc, uint32_t op, const char *json) {
    const uint32_t header[2] = {op, (uint32_t)strlen(json)};
    return ipc_io(ipc, (void *)header, sizeof(header), 1) && ipc_io(ipc, (void *)json, header[1], 1);
}

/* One reply frame; its JSON in `json` (cut to `size`). 0 when the connection is gone or Discord
 * closed it (opcode 2, e.g. an unknown application ID). */
static int ipc_receive(Ipc *ipc, char *json, size_t size) {
    uint32_t header[2];
    if (!ipc_io(ipc, header, sizeof(header), 0) || header[1] > (1u << 20)) return 0;
    char *body = malloc(header[1] + 1u);
    if (!body || !ipc_io(ipc, body, header[1], 0)) { free(body); return 0; }
    body[header[1]] = 0;
    snprintf(json, size, "%s", body);
    free(body);
    return header[0] != 2;
}

/* `text` as a JSON string body (quotes, backslashes and control characters escaped). */
static void json_escape(char *out, size_t size, const char *text) {
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)text; *p && n + 7 < size; ++p) {
        if (*p == '"' || *p == '\\') { out[n++] = '\\'; out[n++] = (char)*p; }
        else if (*p < 0x20) n += (size_t)snprintf(out + n, size - n, "\\u%04x", *p);
        else out[n++] = (char)*p;
    }
    out[n] = 0;
}

static int discord_enabled(void) {
    const char *env = getenv("LBP3_DISCORD");
    if (env && !strcmp(env, "0")) return 0;
    /* lbppc: off by default (header). merge M-R8: on for a session with LBPPC_DISCORD_IN_GAME=1, or by the in-game
     * menu's Discord row (lbppc.ini discord_in_game, lbp3gpu_discord_enabled; live). */
    const char *in_game = getenv("LBPPC_DISCORD_IN_GAME");
    if (in_game && !strcmp(in_game, "1")) return 1;
    return lbp3gpu_discord_enabled();
}

/* Where the client gets the place and whether the status is on: 0 when there is nothing to show yet. */
typedef int (*DiscordRead)(int *enabled, char *details, size_t details_size, char *state, size_t state_size);
typedef struct {
    DiscordRead read;
    long (*pid)(void); /* the process Discord shows the status for */
    int log_place; /* the game's own thread: the "Place:" line */
} DiscordJob;
static char app_id[32];

/* The game: where the player is, from the game's memory. In the AppContainer it goes to the broker, and this
   process does not connect (enabled 0 here). */
static int game_place(int *enabled, char *details, size_t details_size, char *state, size_t state_size) {
    runtime_lbp3_place(details, details_size, state, state_size);
    *enabled = discord_enabled();
    if (runtime_broker_discord_publish(*enabled, details, state)) *enabled = 0;
    return 1;
}

static long own_pid(void) {
#ifdef _WIN32
    return (long)GetCurrentProcessId();
#else
    return (long)getpid();
#endif
}

static void *discord_thread(void *arg) {
    const DiscordJob *job = arg;
    const long long started = (long long)time(NULL);
    Ipc ipc = {0};
    char sent[512] = "", reply[512];
    time_t last_try = 0, last_sent = 0;
    unsigned updates = 0;
    for (;;) {
        struct timespec pause = {1, 0};
        nanosleep(&pause, NULL);
        const time_t now = time(NULL);
        /* Every second, connected or not (LBP3_DISCORD_DEBUG logs the raw values as they change). */
        char details[128] = "", state[128] = "";
        int enabled = 0;
        if (!job->read(&enabled, details, sizeof(details), state, sizeof(state))) continue;
        if (job->log_place) { /* B1-MISC: one log line per change of place (1 Hz thread; for checking the status against what was on screen) */
            static char logged[256];
            char now_place[256];
            snprintf(now_place, sizeof(now_place), "%s|%s", details, state);
            if (strcmp(now_place, logged)) {
                snprintf(logged, sizeof(logged), "%s", now_place);
                printf("Place: %s%s%s\n", details[0] ? details : "Playing", state[0] ? " / " : "", state);
                fflush(stdout);
            }
        }
        if (!enabled) {
            if (ipc.open) { ipc_close(&ipc); sent[0] = 0; printf("Discord: status off\n"); }
            continue;
        }
        if (ipc.open && !ipc_alive(&ipc)) {
            printf("Discord: closed by Discord (quit or restarted); reconnecting\n");
            ipc_close(&ipc);
            last_try = 0;
        }
        if (!ipc.open) {
            if (now - last_try < 15) continue;
            last_try = now;
            if (!ipc_connect(&ipc)) continue;
            reply[0] = 0;
            char hello[160];
            snprintf(hello, sizeof(hello), "{\"v\":1,\"client_id\":\"%s\"}", app_id);
            if (!ipc_send(&ipc, 0, hello) || !ipc_receive(&ipc, reply, sizeof(reply))) {
                printf("Discord: connection refused (%s)\n", reply[0] ? reply : "no reply");
                ipc_close(&ipc);
                /* A wrong application ID (4000) stays wrong: retry rarely. Anything else (Discord still
                 * starting) is retried in 15 s. */
                if (strstr(reply, "4000")) last_try = now + 300;
                continue;
            }
            printf("Discord: connected\n");
            sent[0] = 0;
        }
        char key[512];
        snprintf(key, sizeof(key), "%s|%s", details, state);
        if (!strcmp(key, sent) || now - last_sent < 4) continue;
        char d[256], s[256], json[1024];
        json_escape(d, sizeof(d), details);
        json_escape(s, sizeof(s), state);
        snprintf(json, sizeof(json),
                 "{\"cmd\":\"SET_ACTIVITY\",\"nonce\":\"%u\",\"args\":{\"pid\":%ld,\"activity\":{"
                 "%s%s%s%s%s%s\"timestamps\":{\"start\":%lld},\"assets\":{\"large_image\":\"lbppc\","
                 "\"large_text\":\"LittleBigPlanet 3 on LBPPC\"}}}}",
                 ++updates, job->pid(), d[0] ? "\"details\":\"" : "", d, d[0] ? "\"," : "", s[0] ? "\"state\":\"" : "", s, s[0] ? "\"," : "",
                 started);
        if (!ipc_send(&ipc, 1, json) || !ipc_receive(&ipc, reply, sizeof(reply))) {
            printf("Discord: connection lost\n");
            ipc_close(&ipc);
            continue;
        }
        if (strstr(reply, "\"evt\":\"ERROR\"")) printf("Discord: status rejected: %.200s\n", reply);
        else printf("Discord: %s%s%s\n", details, state[0] ? " / " : "", state);
        snprintf(sent, sizeof(sent), "%s", key);
        last_sent = now;
    }
    return NULL;
}

void runtime_discord_start(void) {
    const char *id = getenv("LBPPC_DISCORD_APP_ID");
    if (!id || !*id) id = getenv("LBP3_DISCORD_APP_ID");
    if (!id || !*id) id = DISCORD_APP_ID;
    if (!*id) {
        printf("Discord: no application ID (LBP3_DISCORD_APP_ID); status off\n");
        const char *debug = getenv("LBP3_DISCORD_DEBUG");
        if (!debug || *debug != '1') return;
        id = "0"; /* the place log still runs; Discord refuses this ID */
    }
    snprintf(app_id, sizeof(app_id), "%s", id);
    static DiscordJob job;
    job.read = game_place;
    job.pid = own_pid;
    job.log_place = 1;
    pthread_t thread;
    if (pthread_create(&thread, NULL, discord_thread, &job) == 0) pthread_detach(thread);
}

/* The broker (runtime_broker.c): the status of the game in the AppContainer, from what it publishes. */
void runtime_discord_serve(int (*read)(int *enabled, char *details, size_t details_size, char *state,
                                       size_t state_size),
                           long (*pid)(void)) {
    const char *id = getenv("LBPPC_DISCORD_APP_ID");
    if (!id || !*id) id = getenv("LBP3_DISCORD_APP_ID");
    if (!id || !*id) id = DISCORD_APP_ID;
    snprintf(app_id, sizeof(app_id), "%s", id);
    static DiscordJob job;
    job.read = read;
    job.pid = pid;
    job.log_place = 0;
    pthread_t thread;
    if (pthread_create(&thread, NULL, discord_thread, &job) == 0) pthread_detach(thread);
}
