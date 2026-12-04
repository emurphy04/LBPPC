/* lbppc: the game in an AppContainer (Windows; on unless LBPPC_APPCONTAINER=0; docs/appcontainer-broker.md).
 *
 * runtime_sandbox.c keeps the game from starting programs and from writing outside its folders, but it can still read
 * everything the user can. An AppContainer reads only what it is given. This process (started by run.py as always)
 * gives the container "LBPPC.Game" the folders the game needs, starts the same command line inside it and waits,
 * then exits with the game's exit code (the in-game "Apply and restart", 75, still reaches run.py). It never runs game
 * code. Called first thing from runtime_memory_reserve, before the PS4 range is reserved.
 *
 * Controllers (HID) and the overlay's GPU usage (performance counters) can't be read inside: this process reads them
 * and hands them in (runtime_broker.c).
 *
 * On by default; LBPPC_APPCONTAINER=0 (the launcher's Debug page, "Game isolation") turns it off. When something is
 * missing (a server on this PC, which an AppContainer can't reach; a profile or a permission that can't be made) the
 * game does not start: it would otherwise run able to read all of the user's files, and only the log would say so.
 * It ends with CONTAINER_EXIT_CODE and a "STOP: Game isolation" line saying why; the launcher shows that line and
 * how to play without isolation (run.py passes the code on). */
/* Linux: realpath, readlink, lstat, strdup, syscall, O_CLOEXEC under the build's -std=c11 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "runtime.h"

/* The environment the game gets inside: what it, SDL, the Vulkan loader, the GPU drivers, overlays and the C library
   read; not the rest of the user's (tokens and keys other programs keep there), and not the two LBPPC values that
   only run.py and the launcher use: the player's trophy key and the friends' names the log leaves out. */
#ifdef _WIN32
#define NAME_COMPARE _strnicmp /* Windows' names: any case */
#else
#define NAME_COMPARE strncmp
#endif
static int env_allowed(const char *name, size_t length) {
    static const char *const denied[] = {"LBPPC_TROPHY_KEY", "LBP3_TROPHY_KEY", "LBPPC_LOG_NAMES"};
    for (size_t i = 0; i < sizeof(denied) / sizeof(*denied); ++i)
        if (strlen(denied[i]) == length && !NAME_COMPARE(name, denied[i], length)) return 0;
    static const char *const prefixes[] = {
        "LBPPC_", "BB_", "LBP3_", "SHADPS4_", "SDL_", "VK_", "DISABLE_VK", "ENABLE_VK", "VKD3D_", "DXVK_", "MESA_",
        "RADV_", "AMD_", "ANV_", "INTEL_", "NVIDIA_", "__GL_", "__NV_", "__VK_", "MANGOHUD", "VKBASALT", "ENABLE_VKBASALT",
        "OBS_", "STEAM", "Steam", "GAMESCOPE", "PROTON_", "WINE", "LC_", "XDG_", "PULSE_", "PIPEWIRE_", "LD_",
        "PROCESSOR_", "ProgramFiles", "CommonProgramFiles", "="};
    for (size_t i = 0; i < sizeof(prefixes) / sizeof(*prefixes); ++i) {
        const size_t n = strlen(prefixes[i]);
        if (length >= n && !NAME_COMPARE(name, prefixes[i], n)) return 1;
    }
    static const char *const names[] = {
        "PATH", "HOME", "USER", "LOGNAME", "LANG", "LANGUAGE", "TZ", "TERM", "TMPDIR", "TEMP", "TMP", "APPDIR",
        "DISPLAY", "WAYLAND_DISPLAY", "XAUTHORITY", "DBUS_SESSION_BUS_ADDRESS", "SNAP", "PYTHONUNBUFFERED",
        "SystemRoot", "SYSTEMROOT", "windir", "WINDIR", "SystemDrive", "SYSTEMDRIVE", "PATHEXT", "ComSpec", "COMSPEC",
        "OS", "NUMBER_OF_PROCESSORS", "COMPUTERNAME", "USERNAME", "USERDOMAIN", "USERPROFILE", "LOCALAPPDATA",
        "APPDATA", "ProgramData", "PROGRAMDATA", "ProgramW6432", "ALLUSERSPROFILE", "PUBLIC", "HOMEDRIVE", "HOMEPATH",
        "DriverData", "Path"};
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); ++i)
        if (strlen(names[i]) == length && !NAME_COMPARE(name, names[i], length)) return 1;
    return 0;
}

#ifndef _WIN32
/* lbppc: Linux (docs/linux-sandbox.md): the same command line again inside bubblewrap, which shows the game only the
 * system (read only), the program, its own places (runtime_sandbox_prepare's list), its devices and the Wayland,
 * sound and Discord sockets. Not the rest of the home folder, the D-Bus session bus or other programs' sockets. This
 * process waits and exits with the game's code, as on Windows; when bubblewrap is missing or can't set it up, the
 * game does not start (CONTAINER_EXIT_CODE). Only with LBPPC_APPCONTAINER=1: the launcher's Game isolation switch,
 * off by default on Linux until the game has been played in it there. */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define CONTAINER_EXIT_CODE 22 /* run.py CONTAINER_EXIT_CODE, the launcher's finished() */

static char **args;
static int arg_count, arg_capacity;

static void add(const char *value) {
    if (arg_count + 2 > arg_capacity) {
        const int capacity = arg_capacity ? arg_capacity * 2 : 256;
        char **more = realloc(args, (size_t)capacity * sizeof(*more));
        if (!more) { perror("Container"); exit(CONTAINER_EXIT_CODE); }
        args = more;
        arg_capacity = capacity;
    }
    args[arg_count++] = strdup(value);
    args[arg_count] = NULL;
}
static void add3(const char *option, const char *from, const char *to) {
    add(option);
    add(from);
    add(to);
}

static void give_up(const char *why) {
    fprintf(stderr, "STOP: Game isolation could not start: %s. The game does not start without it; the launcher's "
                    "Debug page, Game isolation off (LBPPC_APPCONTAINER=0), plays without it.\n", why);
    fflush(stdout);
    fflush(stderr);
    _exit(CONTAINER_EXIT_CODE);
}

static int is_dir(const char *path) {
    struct stat st;
    return !stat(path, &st) && S_ISDIR(st.st_mode);
}
static int exists(const char *path) { return !access(path, F_OK); }

/* A place shown at the same path inside, if it is there: option is --ro-bind, --bind or --dev-bind. Relative paths
   and links resolved, so that a bind of the target is also what the game opens through the link. */
static void bind_same(const char *option, const char *path) {
    char real[PATH_MAX];
    if (!path || !*path || !realpath(path, real)) return;
    add3(option, real, real);
    /* The path as the game names it, when it is a link elsewhere (a data folder through a link): there too. */
    struct stat st;
    if (path[0] == '/' && strcmp(path, real) && !lstat(path, &st) && S_ISLNK(st.st_mode)) add3("--symlink", real, path);
}

/* Folders shown entry by entry (bind_folder_contents), never again whole by a later read-only bind of the same place
   (a library loaded from it, LD_LIBRARY_PATH). */
static char contents_bound[8][PATH_MAX];
static int contents_bound_count;

static int is_contents_bound(const char *real) {
    for (int i = 0; i < contents_bound_count; ++i)
        if (!strcmp(contents_bound[i], real)) return 1;
    return 0;
}

/* A folder to read: whole, unless it is one shown entry by entry. */
static void bind_read(const char *path) {
    char real[PATH_MAX];
    if (!path || !*path || !realpath(path, real) || is_contents_bound(real)) return;
    bind_same("--ro-bind", path);
}

/* The program's folder or the prepared game's (out/ in a checkout), to read: what it holds one by one, not the folder
   whole, because the launcher keeps there what the game must not read: the bug reports (with its settings, beta.env,
   lbppc.ini) and the earlier runs' logs. Links in it are not followed. (Landlock lets the game read all it sees: only
   what is bound limits it.) */
static void bind_folder_contents(const char *folder) {
    char real[PATH_MAX];
    if (!folder || !*folder || !realpath(folder, real) || is_contents_bound(real)) return;
    if (contents_bound_count < (int)(sizeof(contents_bound) / sizeof(*contents_bound)))
        snprintf(contents_bound[contents_bound_count++], PATH_MAX, "%s", real);
    DIR *d = opendir(real);
    if (!d) return;
    struct dirent *e;
    char path[PATH_MAX + 256];
    while ((e = readdir(d))) {
        const char *name = e->d_name;
        if (!strcmp(name, ".") || !strcmp(name, "..") || !strcmp(name, "reports") || !strcmp(name, "logs")) continue;
        snprintf(path, sizeof(path), "%s/%s", real, name);
        struct stat st;
        if (lstat(path, &st) || S_ISLNK(st.st_mode)) continue;
        add3("--ro-bind", path, path);
    }
    closedir(d);
}

/* /bin, /lib and the like: links into /usr on merged systems, folders elsewhere. */
static void system_folder(const char *path) {
    char target[PATH_MAX];
    const ssize_t n = readlink(path, target, sizeof(target) - 1);
    if (n > 0) {
        target[n] = 0;
        add3("--symlink", target, path);
    } else if (is_dir(path)) {
        add3("--ro-bind", path, path);
    }
}

/* runtime_sandbox_prepare's places: to read, or to read and write. */
static void bind_prepared(const char *path, int dir, int writable) {
    (void)dir;
    bind_same(writable ? "--bind" : "--ro-bind", path);
}

/* A folder's entries whose names start with prefix, as devices (the GPU's, controllers'). */
static void bind_devices(const char *folder, const char *prefix) {
    DIR *d = opendir(folder);
    if (!d) return;
    struct dirent *e;
    char path[PATH_MAX];
    while ((e = readdir(d))) {
        if (strncmp(e->d_name, prefix, strlen(prefix))) continue;
        snprintf(path, sizeof(path), "%s/%s", folder, e->d_name);
        add3("--dev-bind", path, path);
    }
    closedir(d);
}

/* A file of /sys, whole (up to size bytes); its length, or -1. */
static ssize_t read_sys(const char *path, unsigned char *buffer, size_t size) {
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    size_t got = 0;
    ssize_t n;
    while (got < size && (n = read(fd, buffer + got, size - got)) > 0) got += (size_t)n;
    close(fd);
    return (ssize_t)got;
}

/* Whether an input device's keys (/sys/class/input/<node>/device/capabilities/key: hex words, the highest first)
   include a gamepad's or a joystick's buttons (BTN_GAMEPAD 0x130, BTN_JOYSTICK 0x120). */
static int input_is_gamepad(const char *node) {
    char path[PATH_MAX];
    unsigned char text[1024];
    snprintf(path, sizeof(path), "/sys/class/input/%s/device/capabilities/key", node);
    const ssize_t n = read_sys(path, text, sizeof(text) - 1);
    if (n <= 0) return 0;
    text[n] = 0;
    unsigned long words[32];
    int count = 0;
    for (char *word = strtok((char *)text, " \n"); word && count < 32; word = strtok(NULL, " \n"))
        words[count++] = strtoul(word, NULL, 16);
    const unsigned bits = 8 * sizeof(unsigned long);
    static const unsigned buttons[] = {0x130, 0x120};
    for (int i = 0; i < 2; ++i) {
        const unsigned word = buttons[i] / bits;
        if ((int)word < count && (words[count - 1 - word] >> (buttons[i] % bits) & 1)) return 1;
    }
    return 0;
}

/* Whether a HID device's report descriptor (/sys/class/hidraw/<node>/device/report_descriptor) opens an application
   collection for a joystick, gamepad or multi-axis controller (Generic Desktop usages 4, 5, 8): a controller, not a
   keyboard, mouse, security key or headset. */
static int hidraw_is_gamepad(const char *node) {
    char path[PATH_MAX];
    unsigned char d[4096];
    snprintf(path, sizeof(path), "/sys/class/hidraw/%s/device/report_descriptor", node);
    const ssize_t n = read_sys(path, d, sizeof(d));
    unsigned page = 0, usage = 0;
    for (ssize_t i = 0; i < n;) {
        const unsigned char prefix = d[i];
        if (prefix == 0xfe) { /* a long item: its data size, then tag, then data */
            if (i + 1 >= n) break;
            i += 3 + d[i + 1];
            continue;
        }
        const int size = (prefix & 3) == 3 ? 4 : (prefix & 3);
        if (i + 1 + size > n) break;
        unsigned value = 0;
        for (int b = 0; b < size; ++b) value |= (unsigned)d[i + 1 + b] << (8 * b);
        /* Usage Page; Usage (its own page in it when 4 bytes long); Collection (1: application); and the other main
           items, which end the local usage. */
        switch (prefix & 0xfc) {
            case 0x04: page = value; break;
            case 0x08: usage = size == 4 ? value : (page << 16) | value; break;
            case 0xa0:
                if (value == 1 && (usage == 0x10004 || usage == 0x10005 || usage == 0x10008)) return 1;
                break;
            case 0x80: case 0x90: case 0xb0: case 0xc0: usage = 0; break;
        }
        i += 1 + size;
    }
    return 0;
}

/* Controllers only, not every input device: the game never sees the keyboard (it would read every key typed in
   other programs, passwords too), the mouse, a security key or a headset's buttons. Joysticks (js*), event devices
   with gamepad or joystick buttons, and HID devices that describe themselves as one (SDL's DualSense, DualShock 4,
   Switch drivers read those). One plugged in after the start is not seen until the next one. */
static void bind_controllers(void) {
    DIR *d = opendir("/dev/input");
    struct dirent *e;
    char path[PATH_MAX];
    while (d && (e = readdir(d))) {
        if (strncmp(e->d_name, "js", 2) && !(strncmp(e->d_name, "event", 5) == 0 && input_is_gamepad(e->d_name)))
            continue;
        snprintf(path, sizeof(path), "/dev/input/%s", e->d_name);
        add3("--dev-bind", path, path);
    }
    if (d) closedir(d);
    d = opendir("/dev");
    while (d && (e = readdir(d))) {
        if (strncmp(e->d_name, "hidraw", 6) || !hidraw_is_gamepad(e->d_name)) continue;
        snprintf(path, sizeof(path), "/dev/%s", e->d_name);
        add3("--dev-bind", path, path);
    }
    if (d) closedir(d);
}

/* The program's folder (entry by entry: bind_folder_contents) and the folders of every library it has loaded that
   is not the system's (the AppImage's lib/, a development build's dependencies), read only. */
static void bind_program(void) {
    char exe[PATH_MAX];
    const ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n > 0) {
        exe[n] = 0;
        char *slash = strrchr(exe, '/');
        if (slash) { *slash = 0; bind_folder_contents(exe); }
    }
    const char *appdir = getenv("APPDIR"); /* the AppImage's mount */
    if (appdir && *appdir) bind_read(appdir);
    FILE *maps = fopen("/proc/self/maps", "r");
    if (!maps) return;
    char line[PATH_MAX + 128], last[PATH_MAX] = "";
    while (fgets(line, sizeof(line), maps)) {
        char *file = strchr(line, '/');
        if (!file) continue;
        file[strcspn(file, "\n")] = 0;
        char *slash = strrchr(file, '/');
        if (!slash || slash == file) continue;
        *slash = 0;
        if (!strcmp(file, last)) continue;
        snprintf(last, sizeof(last), "%s", file);
        static const char *const system[] = {"/usr/", "/lib", "/etc/", "/bin", "/sbin", "/memfd:", "/dev/", "/proc/"};
        int skip = 0;
        for (size_t i = 0; i < sizeof(system) / sizeof(*system); ++i)
            skip |= !strncmp(file, system[i], strlen(system[i]));
        if (!skip) bind_read(file);
    }
    fclose(maps);
}

/* Every file or folder named on the command line (the prepared game in out/, the game, its update), read only: a
   folder whole; for a file, what its folder holds (bind_folder_contents), or the file alone when it is named without
   a folder (its folder is then the working folder, which holds user/). --user is runtime_sandbox_prepare's. */
static const char *bind_arguments(void) {
    static char user[PATH_MAX] = "user";
    FILE *f = fopen("/proc/self/cmdline", "rb");
    if (!f) return user;
    static char buffer[64 * 1024];
    const size_t size = fread(buffer, 1, sizeof(buffer) - 1, f);
    fclose(f);
    buffer[size] = 0;
    int first = 1;
    for (char *a = buffer; a < buffer + size; a += strlen(a) + 1) {
        if (first) { first = 0; continue; }
        if (!strcmp(a, "--user") && a + strlen(a) + 1 < buffer + size) {
            a += strlen(a) + 1;
            snprintf(user, sizeof(user), "%s", a);
            continue;
        }
        if (!exists(a)) continue;
        if (is_dir(a)) {
            bind_read(a);
        } else {
            char folder[PATH_MAX];
            snprintf(folder, sizeof(folder), "%s", a);
            char *slash = strrchr(folder, '/');
            if (slash && slash != folder) { *slash = 0; bind_folder_contents(folder); }
            else if (!slash) bind_same("--ro-bind", a);
        }
    }
    return user;
}

/* The libraries of the Vulkan layers listed in folder (implicit_layer.d, explicit_layer.d): read only, when they are
   outside the system (Steam's overlay in Steam's folder, a layer in the home folder). Only the "library_path" line is
   read; a relative one is beside its list, which is bound already. */
static void bind_layer_libraries(const char *folder) {
    static const char *const kinds[] = {"implicit_layer.d", "explicit_layer.d"};
    for (size_t k = 0; k < sizeof(kinds) / sizeof(*kinds); ++k) {
        char dir_path[PATH_MAX];
        snprintf(dir_path, sizeof(dir_path), "%s/%s", folder, kinds[k]);
        DIR *d = opendir(dir_path);
        if (!d) continue;
        struct dirent *e;
        while ((e = readdir(d))) {
            const size_t n = strlen(e->d_name);
            if (n < 6 || strcmp(e->d_name + n - 5, ".json")) continue;
            char json[PATH_MAX + 300];
            snprintf(json, sizeof(json), "%s/%s", dir_path, e->d_name);
            FILE *f = fopen(json, "r");
            if (!f) continue;
            char line[PATH_MAX + 64];
            while (fgets(line, sizeof(line), f)) {
                const char *key = strstr(line, "\"library_path\"");
                const char *colon = key ? strchr(key + 14, ':') : NULL;
                const char *start = colon ? strchr(colon, '"') : NULL;
                const char *end = start ? strchr(start + 1, '"') : NULL;
                if (!end || start[1] != '/') continue;
                char library[PATH_MAX];
                snprintf(library, sizeof(library), "%.*s", (int)(end - start - 1), start + 1);
                char *slash = strrchr(library, '/');
                if (slash && slash != library && strncmp(library, "/usr/", 5)) {
                    *slash = 0;
                    bind_read(library);
                }
            }
            fclose(f);
        }
        closedir(d);
    }
}

/* $XDG_RUNTIME_DIR inside: new and empty but for the Wayland, sound and Discord sockets. 1 when Wayland is there. */
static int bind_sockets(void) {
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    if (!runtime || !*runtime) return 0;
    add("--perms"); add("0700"); add("--tmpfs"); add(runtime);
    char from[PATH_MAX], to[PATH_MAX];
    int wayland = 0;
    const char *display = getenv("WAYLAND_DISPLAY");
    if (display && *display) {
        if (display[0] == '/') snprintf(from, sizeof(from), "%s", display);
        else snprintf(from, sizeof(from), "%s/%s", runtime, display);
        if (exists(from)) { add3("--bind", from, from); wayland = 1; }
    }
    const char *pulse = getenv("PULSE_SERVER"); /* a socket elsewhere (WSLg's) */
    if (pulse && !strncmp(pulse, "unix:", 5)) bind_same("--bind", pulse + 5);
    static const char *const sound[] = {"pipewire-0", "pulse/native"};
    for (size_t i = 0; i < sizeof(sound) / sizeof(*sound); ++i) {
        snprintf(from, sizeof(from), "%s/%s", runtime, sound[i]);
        if (exists(from)) add3("--bind", from, from);
    }
    /* Discord: the plain one, or its Flatpak or Snap, under the name runtime_discord.c looks for. */
    static const char *const discord[] = {"", "app/com.discordapp.Discord/", "snap.discord/"};
    int found = 0;
    for (int n = 0; n < 10 && !found; ++n)
        for (size_t i = 0; i < sizeof(discord) / sizeof(*discord) && !found; ++i) {
            snprintf(from, sizeof(from), "%s/%sdiscord-ipc-%d", runtime, discord[i], n);
            snprintf(to, sizeof(to), "%s/discord-ipc-0", runtime);
            if (exists(from)) { add3("--bind", from, to); found = 1; }
        }
    return wayland;
}

void runtime_container_start(void) {
    /* Off unless asked for: the launcher's switch (off by default on Linux) passes 1, a run without it plays as before. */
    const char *setting = getenv("LBPPC_APPCONTAINER");
    if (!setting || setting[0] != '1') return;
    if (runtime_sandbox_in_container()) {
        runtime_sandbox_install(); /* seccomp and Landlock, before any thread; stops with exit 22 if they fail */
        /* Set up: from here a 22 is the game's, not isolation's (the outer process's exit, below). Before any game
           code, so a game taken over can't take it back. */
        const char *ready = getenv("LBPPC_READY_FD");
        if (ready && *ready) {
            const int fd = atoi(ready);
            if (fd > 2) {
                if (write(fd, "R", 1) != 1) perror("Container: ready");
                close(fd);
            }
            unsetenv("LBPPC_READY_FD");
        }
        return;
    }
    const char *inside = getenv("LBPPC_CONTAINER");
    if (inside && inside[0] == '1') { /* started for it, but not in one: never run outside it unnoticed */
        give_up("this process was started for the sandbox but is not in it");
        return;
    }
    if (exists("/.flatpak-info") || getenv("SNAP"))
        give_up("LBPPC runs inside Flatpak or Snap (Steam's Flatpak, for one), where bubblewrap can't make a sandbox");
    static const char *const bwraps[] = {"/usr/bin/bwrap", "/bin/bwrap", "/usr/local/bin/bwrap"};
    const char *bwrap = NULL;
    for (size_t i = 0; i < sizeof(bwraps) / sizeof(*bwraps) && !bwrap; ++i)
        if (!access(bwraps[i], X_OK)) bwrap = bwraps[i];
    if (!bwrap) give_up("bubblewrap (bwrap) is not installed: install the bubblewrap package");

    add(bwrap);
    add("--die-with-parent");
    add("--new-session");     /* no TIOCSTI into the terminal it was started from */
    add("--unshare-user");
    add("--unshare-pid");
    add("--unshare-ipc");
    add("--unshare-uts");
    add("--unshare-cgroup-try");
    /* The system, read only. */
    add3("--ro-bind", "/usr", "/usr");
    static const char *const folders[] = {"/bin", "/sbin", "/lib", "/lib32", "/lib64", "/libx32"};
    for (size_t i = 0; i < sizeof(folders) / sizeof(*folders); ++i) system_folder(folders[i]);
    add3("--ro-bind", "/etc", "/etc");
    add3("--ro-bind-try", "/run/systemd/resolve", "/run/systemd/resolve"); /* /etc/resolv.conf's target */
    add3("--ro-bind-try", "/var/cache/fontconfig", "/var/cache/fontconfig");
    add3("--ro-bind", "/sys", "/sys");
    add3("--ro-bind-try", "/run/udev", "/run/udev");
    add("--proc"); add("/proc");
    add("--dev"); add("/dev");
    add("--tmpfs"); add("/tmp");
    /* Devices: the GPU (Mesa, NVIDIA, WSL's), controllers, sound without a sound server. */
    add3("--dev-bind-try", "/dev/dri", "/dev/dri");
    add3("--dev-bind-try", "/dev/dxg", "/dev/dxg");
    bind_devices("/dev", "nvidia");
    bind_controllers();
    add3("--dev-bind-try", "/dev/snd", "/dev/snd");
    /* WSL's graphics libraries and its own sockets folder (WSLg). */
    add3("--ro-bind-try", "/usr/lib/wsl", "/usr/lib/wsl");
    /* The program, then what the command line names, then the game's own places. */
    bind_program();
    const char *library_path = getenv("LD_LIBRARY_PATH");
    if (library_path && *library_path) {
        char copy[PATH_MAX * 4];
        snprintf(copy, sizeof(copy), "%s", library_path);
        for (char *part = strtok(copy, ":"); part; part = strtok(NULL, ":"))
            if (is_dir(part) && strncmp(part, "/usr/", 5)) bind_read(part);
    }
    const char *user = bind_arguments();
    add("--setenv"); add("LBPPC_SANDBOX_USER"); add(user); /* Landlock's list inside (runtime_sandbox.c) */
    if (!runtime_sandbox_prepare(user, bind_prepared)) give_up("the game's folders could not be made");
    /* Vulkan layers the player installed (MangoHud, OBS's capture, Steam's overlay), read only, with their libraries;
       the system's (/usr/share/vulkan, /etc/vulkan) are there already. */
    const char *home = getenv("HOME");
    char path[PATH_MAX + 32];
    const char *data_home = getenv("XDG_DATA_HOME");
    if (data_home && *data_home) snprintf(path, sizeof(path), "%s/vulkan", data_home);
    else if (home && *home) snprintf(path, sizeof(path), "%s/.local/share/vulkan", home);
    else path[0] = 0;
    if (*path && is_dir(path)) {
        bind_same("--ro-bind", path);
        bind_layer_libraries(path);
    }
    bind_layer_libraries("/usr/share/vulkan");
    bind_layer_libraries("/etc/vulkan");
    /* The GPU drivers' own shader caches go in the game's cache folder (the home's .cache is not there). */
    char cache[PATH_MAX];
    snprintf(path, sizeof(path), "%s/cache/host", user);
    mkdir(path, 0755);
    if (realpath(path, cache)) { add("--setenv"); add("XDG_CACHE_HOME"); add(cache); }
    const int wayland = bind_sockets();
    /* X11 asked for (gamescope, the Steam Deck's Game Mode, sets SDL_VIDEODRIVER=x11): kept. */
    const char *asked = getenv("SDL_VIDEO_DRIVER");
    if (!asked || !*asked) asked = getenv("SDL_VIDEODRIVER");
    const int x11_asked = asked && !strncmp(asked, "x11", 3);
    if (wayland && !x11_asked) { /* no X11 at all: DISPLAY gone, /tmp/.X11-unix not there */
        add("--unsetenv"); add("DISPLAY");
        add("--setenv"); add("SDL_VIDEO_DRIVER"); add("wayland");
    } else if (getenv("DISPLAY")) {
        add3("--ro-bind-try", "/tmp/.X11-unix", "/tmp/.X11-unix");
        const char *xauthority = getenv("XAUTHORITY");
        static char default_xauthority[PATH_MAX];
        if ((!xauthority || !*xauthority) && home && *home) {
            snprintf(default_xauthority, sizeof(default_xauthority), "%s/.Xauthority", home);
            if (exists(default_xauthority)) {
                xauthority = default_xauthority;
                add("--setenv"); add("XAUTHORITY"); add(default_xauthority);
            }
        }
        bind_same("--ro-bind", xauthority);
        fprintf(stderr, "Container: the game gets the X11 display (%s): isolation is weaker there (an X11 program can "
                        "see and send the other windows' key presses)\n", x11_asked ? "asked for" : "no Wayland");
    }
    add("--unsetenv"); add("DBUS_SESSION_BUS_ADDRESS");
    add("--setenv"); add("LBPPC_CONTAINER"); add("1");
    char cwd[PATH_MAX];
    if (getcwd(cwd, sizeof(cwd))) { add("--chdir"); add(cwd); }
    int status_pipe[2], error_pipe[2], ready_pipe[2];
    if (pipe(status_pipe) || pipe(error_pipe) || pipe(ready_pipe)) give_up("no pipe for bubblewrap");
    for (int i = 0; i < 2; ++i) { /* only bwrap's copies stay open in it (below) */
        fcntl(status_pipe[i], F_SETFD, FD_CLOEXEC);
        fcntl(error_pipe[i], F_SETFD, FD_CLOEXEC);
        fcntl(ready_pipe[i], F_SETFD, FD_CLOEXEC);
    }
    char fd[16];
    snprintf(fd, sizeof(fd), "%d", status_pipe[1]);
    add("--json-status-fd"); add(fd);
    /* The game says on this one when its own limits are set (above), before any game code. */
    static char ready_fd[16];
    snprintf(ready_fd, sizeof(ready_fd), "%d", ready_pipe[1]);
    add("--setenv"); add("LBPPC_READY_FD"); add(ready_fd);
    add("--");
    /* The same command line. */
    FILE *f = fopen("/proc/self/cmdline", "rb");
    static char line[64 * 1024];
    const size_t size = f ? fread(line, 1, sizeof(line) - 1, f) : 0;
    if (f) fclose(f);
    char exe[PATH_MAX];
    const ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n <= 0 || !size) give_up("its own command line could not be read");
    exe[n] = 0;
    add(exe);
    for (char *a = line + strlen(line) + 1; a < line + size; a += strlen(a) + 1) add(a);

    fflush(stdout);
    fflush(stderr);
    const pid_t child = fork();
    if (child < 0) give_up("bubblewrap could not be started");
    if (child == 0) {
        fcntl(status_pipe[1], F_SETFD, 0); /* bwrap writes to it */
        fcntl(ready_pipe[1], F_SETFD, 0);  /* passed through bwrap to the game */
        dup2(error_pipe[1], STDERR_FILENO);
        /* bwrap passes its environment on, with the --setenv/--unsetenv above: only the allowed part. */
        extern char **environ;
        size_t count = 0;
        while (environ[count]) ++count;
        char **kept = calloc(count + 1, sizeof(*kept));
        if (!kept) _exit(127);
        size_t used = 0;
        for (size_t i = 0; i < count; ++i) {
            const char *equals = strchr(environ[i], '=');
            if (equals && env_allowed(environ[i], (size_t)(equals - environ[i]))) kept[used++] = environ[i];
        }
        execve(bwrap, args, kept);
        fprintf(stderr, "bwrap: %s\n", strerror(errno));
        _exit(127);
    }
    close(status_pipe[1]);
    close(error_pipe[1]);
    close(ready_pipe[1]);
    /* bubblewrap's (and then the game's) error output passes through here: its last line before the game starts is
       the reason when it can't set the sandbox up. */
    int started = 0;
    char status[512] = "", last[512] = "", pending[4096];
    size_t pending_size = 0, status_size = 0;
    struct pollfd fds[2] = {{status_pipe[0], POLLIN, 0}, {error_pipe[0], POLLIN, 0}};
    int open_fds = 2;
    while (open_fds) {
        if (poll(fds, 2, -1) < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (fds[0].revents) {
            const ssize_t got = read(status_pipe[0], status + status_size, sizeof(status) - 1 - status_size);
            if (got <= 0) { fds[0].fd = -1; --open_fds; }
            else {
                status_size += (size_t)got;
                status[status_size] = 0;
                if (!started && strstr(status, "child-pid")) {
                    started = 1;
                    puts("Container: the game runs in a bubblewrap sandbox (only its own files, the Wayland, sound "
                         "and Discord sockets)");
                    fflush(stdout);
                }
                if (status_size > sizeof(status) / 2) status_size = 0; /* only the first lines matter */
            }
        }
        if (fds[1].revents) {
            const ssize_t got = read(error_pipe[0], pending + pending_size, sizeof(pending) - pending_size);
            if (got <= 0) { fds[1].fd = -1; --open_fds; }
            else {
                pending_size += (size_t)got;
                char *end;
                while ((end = memchr(pending, '\n', pending_size)) || pending_size == sizeof(pending)) {
                    const size_t length = end ? (size_t)(end - pending) + 1 : pending_size;
                    if (fwrite(pending, 1, length, stderr) != length) break;
                    if (!started) {
                        const size_t keep = length - (end ? 1 : 0) < sizeof(last) - 1 ? length - (end ? 1 : 0)
                                                                                       : sizeof(last) - 1;
                        memcpy(last, pending, keep);
                        last[keep] = 0;
                    }
                    memmove(pending, pending + length, pending_size - length);
                    pending_size -= length;
                }
                fflush(stderr);
            }
        }
    }
    if (pending_size) fwrite(pending, 1, pending_size, stderr);
    int code = 0;
    while (waitpid(child, &code, 0) < 0 && errno == EINTR) {}
    if (!started) {
        char why[700];
        /* An option it doesn't know (--perms, --json-status-fd, --dev-bind-try): a bubblewrap older than 0.5 (Debian 11,
           Ubuntu 20.04). */
        snprintf(why, sizeof(why), "bubblewrap could not set up the sandbox (%s)%s", *last ? last : "no message",
                 strstr(last, "Unknown option") || strstr(last, "unrecognized option")
                     ? "; it needs bubblewrap 0.5 or newer"
                     : "");
        give_up(why);
    }
    /* Exit 22 says "isolation could not start", and the launcher then offers to turn it off. Only this process and
       the game's own set-up (before it said ready) may say so: a game taken over that prints the same line and exits
       22 must not talk the player out of the sandbox. */
    char ready = 0;
    fcntl(ready_pipe[0], F_SETFL, O_NONBLOCK);
    const int was_ready = read(ready_pipe[0], &ready, 1) == 1 && ready == 'R';
    close(ready_pipe[0]);
    int exit_code = WIFEXITED(code) ? WEXITSTATUS(code) : 128 + (WIFSIGNALED(code) ? WTERMSIG(code) : 0);
    if (exit_code == CONTAINER_EXIT_CODE && was_ready) {
        fputs("Container: the game ended with code 22 after its sandbox was set up: not an isolation failure\n", stderr);
        exit_code = 1;
    }
    fflush(stdout);
    fflush(stderr);
    _exit(exit_code);
}
#else
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#include <userenv.h>
#include <psapi.h>
#include <shellapi.h>
#include <wchar.h>

#define CONTAINER_NAME L"LBPPC.Game"
#define CONTAINER_EXIT_CODE 22 /* run.py CONTAINER_EXIT_CODE, the launcher's finished() */
#define READ_ACCESS (FILE_GENERIC_READ | FILE_GENERIC_EXECUTE)
#define WRITE_ACCESS (FILE_GENERIC_READ | FILE_GENERIC_EXECUTE | FILE_GENERIC_WRITE | DELETE)
/* The user folder itself: its attributes and the names in it, not its files' contents. */
#define USER_FOLDER_ACCESS (FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES | FILE_TRAVERSE | SYNCHRONIZE | READ_CONTROL)

static PSID container;
static int grant_failures;
/* The game runs without the container this time: what earlier runs gave it is taken back instead (take_back). */
static int taking_back, taken_back;
static int revoke_w(const wchar_t *path, int any);

/* Every place given to the container this run (full paths), kept in <user>\container-grants.txt for the next one:
 * a place no longer given (another game folder, a DLL folder that came and went) is taken back from that record. */
static wchar_t **granted;
static int granted_count, granted_capacity;
static wchar_t record_path[MAX_PATH];

static void note_granted(const wchar_t *path) {
    wchar_t full[MAX_PATH];
    if (!GetFullPathNameW(path, MAX_PATH, full, NULL)) return;
    for (int i = 0; i < granted_count; ++i)
        if (!_wcsicmp(granted[i], full)) return;
    if (granted_count == granted_capacity) {
        const int capacity = granted_capacity ? granted_capacity * 2 : 64;
        wchar_t **more = realloc(granted, (size_t)capacity * sizeof(*more));
        if (!more) return;
        granted = more;
        granted_capacity = capacity;
    }
    wchar_t *copy = _wcsdup(full);
    if (copy) granted[granted_count++] = copy;
}

/* The record of an earlier run: each path, one per line (UTF-8), passed to seen. */
static void read_record(void (*seen)(const wchar_t *path)) {
    if (!*record_path) return;
    FILE *f = _wfopen(record_path, L"rb");
    if (!f) return;
    char line[MAX_PATH * 3];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = 0;
        wchar_t wide[MAX_PATH];
        if (*line && MultiByteToWideChar(CP_UTF8, 0, line, -1, wide, MAX_PATH)) seen(wide);
    }
    fclose(f);
}

/* A recorded place not given this run: taken back. */
static void revoke_stale(const wchar_t *path) {
    for (int i = 0; i < granted_count; ++i)
        if (!_wcsicmp(granted[i], path)) return;
    if (!revoke_w(path, 1)) note_granted(path); /* still given: stays in the record */
}
static void revoke_recorded(const wchar_t *path) {
    if (!revoke_w(path, 1)) note_granted(path);
}

static void write_record(void) {
    if (!*record_path) return;
    FILE *f = _wfopen(record_path, L"wb");
    if (!f) {
        fwprintf(stderr, L"Container: %ls could not be written; places given now may stay given\n", record_path);
        return;
    }
    for (int i = 0; i < granted_count; ++i) {
        char line[MAX_PATH * 3];
        if (WideCharToMultiByte(CP_UTF8, 0, granted[i], -1, line, sizeof(line), NULL, NULL)) fprintf(f, "%s\n", line);
    }
    fclose(f);
}

/* Whether the DACL already gives the container mask (inherited by what a folder holds, for a folder). */
static int has_grant(PACL dacl, DWORD mask, int dir) {
    if (!dacl) return 0;
    for (DWORD i = 0; i < dacl->AceCount; ++i) {
        ACE_HEADER *ace;
        /* Its own entry only: one inherited from a folder goes when that folder's grant is taken back. */
        if (!GetAce(dacl, i, (void **)&ace) || ace->AceType != ACCESS_ALLOWED_ACE_TYPE || (ace->AceFlags & INHERITED_ACE))
            continue;
        ACCESS_ALLOWED_ACE *allowed = (ACCESS_ALLOWED_ACE *)ace;
        const BYTE inherit = OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE;
        if (EqualSid((PSID)&allowed->SidStart, container) && (allowed->Mask & mask) == mask &&
            !(ace->AceFlags & INHERIT_ONLY_ACE) && (!dir || (ace->AceFlags & inherit) == inherit))
            return 1;
    }
    return 0;
}

/* One allow entry for the container, inherited by a folder's contents; nothing when it is there already. */
static void grant_w(const wchar_t *path, DWORD mask, int dir) {
    if (taking_back) {
        if (!revoke_w(path, 1)) note_granted(path); /* still given: stays in the record */
        return;
    }
    PACL dacl = NULL, updated = NULL;
    PSECURITY_DESCRIPTOR sd = NULL;
    DWORD error = GetNamedSecurityInfoW(path, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, &dacl, NULL, &sd);
    /* No DACL at all: open to everyone, the container too. An ACL made from it would hold only the container. */
    if (error == ERROR_SUCCESS && dacl && !has_grant(dacl, mask, dir)) {
        EXPLICIT_ACCESS_W access = {0};
        access.grfAccessPermissions = mask;
        access.grfAccessMode = GRANT_ACCESS;
        access.grfInheritance = dir ? SUB_CONTAINERS_AND_OBJECTS_INHERIT : NO_INHERITANCE;
        access.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        access.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
        access.Trustee.ptstrName = (LPWSTR)container;
        error = SetEntriesInAclW(1, &access, dacl, &updated);
        if (error == ERROR_SUCCESS)
            error = SetNamedSecurityInfoW((LPWSTR)path, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, updated,
                                          NULL);
    }
    if (error != ERROR_SUCCESS) {
        fwprintf(stderr, L"Container: %ls could not be given to the game (error %lu)\n", path, error);
        ++grant_failures;
    } else {
        note_granted(path);
    }
    if (updated) LocalFree(updated);
    if (sd) LocalFree(sd);
}

/* runtime_sandbox_prepare's folders and files: to read, or to read and write. */
static void grant_prepared(const char *path, int dir, int writable) {
    wchar_t wide[MAX_PATH];
    if (MultiByteToWideChar(CP_ACP, 0, path, -1, wide, MAX_PATH))
        grant_w(wide, writable ? WRITE_ACCESS : READ_ACCESS, dir);
}

/* Takes back what this container was given on path itself (what it holds, through inheritance, goes with it): any
 * grant, or (any=0) only one its contents inherit (the whole folder, as earlier versions gave it). */
/* 0 when it may still be given (the place unreachable now, such as a drive not plugged in, or the change refused):
 * kept in the record for the next time. */
static int revoke_w(const wchar_t *path, int any) {
    PACL dacl = NULL, updated = NULL;
    PSECURITY_DESCRIPTOR sd = NULL;
    const DWORD error =
        GetNamedSecurityInfoW(path, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, &dacl, NULL, &sd);
    if (error != ERROR_SUCCESS) return error == ERROR_FILE_NOT_FOUND; /* gone: its grant with it */
    int ok = 1;
    int explicit_grant = 0;
    for (DWORD i = 0; dacl && i < dacl->AceCount; ++i) {
        ACE_HEADER *ace;
        if (GetAce(dacl, i, (void **)&ace) && ace->AceType == ACCESS_ALLOWED_ACE_TYPE &&
            !(ace->AceFlags & INHERITED_ACE) && (any || (ace->AceFlags & (OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE))) &&
            EqualSid((PSID) & ((ACCESS_ALLOWED_ACE *)ace)->SidStart, container))
            explicit_grant = 1;
    }
    if (explicit_grant) {
        EXPLICIT_ACCESS_W access = {0};
        access.grfAccessMode = REVOKE_ACCESS;
        access.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        access.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
        access.Trustee.ptstrName = (LPWSTR)container;
        if (SetEntriesInAclW(1, &access, dacl, &updated) == ERROR_SUCCESS &&
            SetNamedSecurityInfoW((LPWSTR)path, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, updated,
                                  NULL) == ERROR_SUCCESS)
            ++taken_back;
        else
            ok = 0;
    }
    if (updated) LocalFree(updated);
    if (sd) LocalFree(sd);
    return ok;
}

/* The program's folder or the prepared game's (out\ in a checkout), to read: what it holds one by one, not the folder
 * whole, because the launcher keeps there what the game must not read: the bug reports (with its settings, beta.env,
 * lbppc.ini) and the earlier runs' logs. The folder itself only for its name; a grant of it whole, as earlier versions
 * gave it, is taken back first. (An explicit deny for the container does not keep it out: Windows' AppContainer check
 * goes by the allow entries.) */
static void grant_folder_contents(const wchar_t *folder) {
    revoke_w(folder, 0);
    grant_w(folder, READ_ACCESS, 0);
    wchar_t pattern[MAX_PATH];
    if (_snwprintf(pattern, MAX_PATH, L"%ls\\*", folder) < 0) return;
    WIN32_FIND_DATAW entry;
    HANDLE find = FindFirstFileW(pattern, &entry);
    if (find == INVALID_HANDLE_VALUE) return;
    do {
        const wchar_t *name = entry.cFileName;
        if (!wcscmp(name, L".") || !wcscmp(name, L"..") || !_wcsicmp(name, L"reports") || !_wcsicmp(name, L"logs"))
            continue;
        /* A link (junction, symbolic link) would give what it points to: not followed. */
        if (entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        wchar_t path[MAX_PATH];
        if (_snwprintf(path, MAX_PATH, L"%ls\\%ls", folder, name) < 0) continue;
        grant_w(path, READ_ACCESS, (entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0);
    } while (FindNextFileW(find, &entry));
    FindClose(find);
}

static int same_folder(const wchar_t *a, const wchar_t *b) {
    wchar_t full_a[MAX_PATH], full_b[MAX_PATH];
    return GetFullPathNameW(a, MAX_PATH, full_a, NULL) && GetFullPathNameW(b, MAX_PATH, full_b, NULL) &&
           !_wcsicmp(full_a, full_b);
}

static wchar_t program_folder[MAX_PATH];

/* A folder named on the command line (the game, its update), given whole to read; for a file (the prepared game),
 * what its folder holds, as grant_folder_contents. */
static void grant_read(const wchar_t *path) {
    const DWORD attributes = GetFileAttributesW(path);
    if (attributes == INVALID_FILE_ATTRIBUTES) return;
    if (attributes & FILE_ATTRIBUTE_DIRECTORY) {
        grant_w(path, READ_ACCESS, 1);
        return;
    }
    wchar_t folder[MAX_PATH];
    wcsncpy(folder, path, MAX_PATH - 1);
    folder[MAX_PATH - 1] = 0;
    wchar_t *slash = wcsrchr(folder, L'\\');
    wchar_t *other = wcsrchr(folder, L'/');
    if (other > slash) slash = other;
    if (slash) {
        *slash = 0;
        if (!same_folder(folder, program_folder)) grant_folder_contents(folder); /* done already */
    }
}

static int starts_with_folder(const wchar_t *path, const wchar_t *folder) {
    const size_t n = wcslen(folder);
    return n && !_wcsnicmp(path, folder, n) && (path[n] == L'\\' || path[n] == L'/');
}

/* The program's own folder (bin\ in a release, out\ in a checkout: the DLLs and data it loads later, DLSS, FSR, the
 * shader cache) as grant_folder_contents, and the other DLLs this process has loaded (the game loads the same ones)
 * one by one, except Windows' own. One by one: a DLL another program put in (Steam's overlay, a security product's
 * hook) must not open its whole folder (Steam's holds its login tokens and other games' saves). */
static void grant_modules(void) {
    wchar_t windows[MAX_PATH] = L"";
    wchar_t *const program = program_folder;
    GetWindowsDirectoryW(windows, MAX_PATH);
    if (GetModuleFileNameW(NULL, program, MAX_PATH)) {
        wchar_t *slash = wcsrchr(program, L'\\');
        if (slash) *slash = 0;
        grant_folder_contents(program);
    }
    HMODULE modules[512];
    DWORD needed = 0;
    if (!K32EnumProcessModules(GetCurrentProcess(), modules, sizeof(modules), &needed)) return;
    for (DWORD i = 0; i < needed / sizeof(HMODULE) && i < 512; ++i) {
        wchar_t path[MAX_PATH];
        if (!GetModuleFileNameW(modules[i], path, MAX_PATH) || starts_with_folder(path, windows) ||
            (*program && starts_with_folder(path, program)))
            continue;
        grant_w(path, READ_ACCESS, 0);
    }
}

/* An address of this PC: loopback, unspecified, or one of its own (an AppContainer reaches none of them). */
static int local_address(const struct sockaddr *address, const struct addrinfo *own) {
    if (address->sa_family == AF_INET) {
        const struct in_addr a = ((const struct sockaddr_in *)address)->sin_addr;
        if (a.S_un.S_un_b.s_b1 == 127 || a.S_un.S_addr == 0) return 1;
    } else if (address->sa_family == AF_INET6) {
        const struct in6_addr *a = &((const struct sockaddr_in6 *)address)->sin6_addr;
        static const struct in6_addr any;
        if (IN6_IS_ADDR_LOOPBACK(a) || !memcmp(a, &any, sizeof(any))) return 1;
        if (IN6_IS_ADDR_V4MAPPED(a) && a->s6_addr[12] == 127) return 1;
    } else {
        return 0;
    }
    for (const struct addrinfo *o = own; o; o = o->ai_next) {
        if (o->ai_family != address->sa_family) continue;
        if (address->sa_family == AF_INET &&
            ((const struct sockaddr_in *)o->ai_addr)->sin_addr.S_un.S_addr ==
                ((const struct sockaddr_in *)address)->sin_addr.S_un.S_addr)
            return 1;
        if (address->sa_family == AF_INET6 && !memcmp(&((const struct sockaddr_in6 *)o->ai_addr)->sin6_addr,
                                                      &((const struct sockaddr_in6 *)address)->sin6_addr,
                                                      sizeof(struct in6_addr)))
            return 1;
    }
    return 0;
}

/* Whether a server setting (a URL, host:port, [v6]:port or a bare host) names this PC. */
static int local_server(const char *value) {
    if (!value || !*value) return 0;
    const char *host = strstr(value, "://");
    host = host ? host + 3 : value;
    const char *at = strpbrk(host, "@/");
    if (at && *at == '@') host = at + 1;
    char name[256];
    size_t n;
    if (*host == '[') {
        ++host;
        n = strcspn(host, "]");
    } else {
        n = strcspn(host, ":/?#");
        const char *colon = strchr(host, ':');
        if (colon && strchr(colon + 1, ':')) n = strcspn(host, "/?#"); /* a bare IPv6 address */
    }
    if (!n || n >= sizeof(name)) return 0;
    memcpy(name, host, n);
    name[n] = 0;
    const size_t length = strlen(name);
    if (!_stricmp(name, "localhost") || (length > 10 && !_stricmp(name + length - 10, ".localhost"))) return 1;

    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa)) return 0;
    int local = 0;
    char own_name[256] = "";
    struct addrinfo hints, *found = NULL, *own = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_socktype = SOCK_STREAM;
    if (!gethostname(own_name, sizeof(own_name))) {
        if (!_stricmp(name, own_name)) local = 1;
        getaddrinfo(own_name, NULL, &hints, &own); /* this PC's own addresses */
    }
    if (!local && !getaddrinfo(name, NULL, &hints, &found))
        for (const struct addrinfo *a = found; a && !local; a = a->ai_next) local = local_address(a->ai_addr, own);
    if (found) freeaddrinfo(found);
    if (own) freeaddrinfo(own);
    WSACleanup();
    return local;
}

/* What it reads: the program and its DLLs, and every file or folder named on the command line (the prepared game in
 * out/, the game, its update). Not the whole user folder, which holds the launcher's settings: its folders and files
 * one by one, to read or to write, as runtime_sandbox_prepare lists them. With taking_back, the same walk takes it
 * all back. */
static void give_folders(void) {
    grant_modules();
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    const char *user = "user";
    static char user_narrow[MAX_PATH];
    for (int i = 1; argv && i < argc; ++i) {
        if (!wcscmp(argv[i], L"--user") && i + 1 < argc) {
            if (!taking_back) CreateDirectoryW(argv[i + 1], NULL); /* the first run: given before it is used */
            if (WideCharToMultiByte(CP_ACP, 0, argv[i + 1], -1, user_narrow, sizeof(user_narrow), NULL, NULL))
                user = user_narrow;
            revoke_w(argv[i + 1], 0); /* given whole by earlier versions */
            /* The folder itself, not what it holds: its attributes and names (shadPS4 checks it exists). */
            grant_w(argv[i + 1], USER_FOLDER_ACCESS, 0);
            ++i;
            continue;
        }
        grant_read(argv[i]);
    }
    if (argv) LocalFree(argv);
    wchar_t user_wide[MAX_PATH];
    if (MultiByteToWideChar(CP_ACP, 0, user, -1, user_wide, MAX_PATH))
        _snwprintf(record_path, MAX_PATH, L"%ls\\container-grants.txt", user_wide);
    revoke_w(L"user", 0);
    if (!taking_back) CreateDirectoryW(L"user", NULL); /* shadPS4's, made by runtime_sandbox_prepare after this */
    grant_w(L"user", USER_FOLDER_ACCESS, 0);
    if (!runtime_sandbox_prepare(user, grant_prepared)) ++grant_failures;
}

/* The game runs outside the container, sandboxed at low integrity (runtime_sandbox.c). Windows keeps a low-integrity
 * process away from anything whose permissions name a particular AppContainer (that container's data, not a low
 * process's), even what it could read before (the game, its saves, lbppc.ini): what earlier runs gave LBPPC.Game is
 * taken back. Next to nothing to do when it was taken back already; given again when isolation is back on. */
static void take_back(void) {
    if (!container && FAILED(DeriveAppContainerSidFromAppContainerName(CONTAINER_NAME, &container))) return;
    const ULONGLONG started = GetTickCount64();
    taking_back = 1;
    give_folders();
    taking_back = 0;
    read_record(revoke_recorded); /* also what earlier runs gave that this run's walk doesn't name */
    if (granted_count) { /* some could not be taken back now: tried again next time */
        fprintf(stderr, "Container: %d places could not be taken back now (kept in the record, tried next time)\n",
                granted_count);
        write_record();
    } else if (*record_path) {
        _wremove(record_path);
    }
    if (taken_back)
        printf("Container: what earlier runs gave AppContainer LBPPC.Game taken back (%d places, %llu ms)\n",
               taken_back, (unsigned long long)(GetTickCount64() - started));
}

/* The game does not start. What was given so far stays given (the next run uses it) and is recorded with what
   earlier runs gave, so that turning isolation off takes all of it back. */
static void give_up(const char *why) {
    if (granted_count) {
        read_record(note_granted);
        write_record();
    }
    fprintf(stderr, "STOP: Game isolation could not start: %s. The game does not start without it; the launcher's "
                    "Debug page, Game isolation off (LBPPC_APPCONTAINER=0), plays without it.\n", why);
    fflush(stdout);
    fflush(stderr);
    ExitProcess(CONTAINER_EXIT_CODE);
}

/* This process's environment as it is now (with LBPPC_CONTAINER and the broker's values), only its allowed part: the
   block CreateProcessW takes. */
static wchar_t *allowed_environment(void) {
    wchar_t *all = GetEnvironmentStringsW();
    if (!all) return NULL;
    size_t total = 0;
    for (const wchar_t *p = all; *p; p += wcslen(p) + 1) total += wcslen(p) + 1;
    wchar_t *block = malloc((total + 2) * sizeof(wchar_t));
    if (!block) { FreeEnvironmentStringsW(all); return NULL; }
    wchar_t *out = block;
    for (const wchar_t *p = all; *p; p += wcslen(p) + 1) {
        /* Names are ASCII; "=C:=C:\..." (each drive's folder) starts with '=' and keeps its first one. */
        const wchar_t *equals = wcschr(p + 1, L'=');
        if (!equals) continue;
        char name[128];
        size_t length = (size_t)(equals - p);
        if (length >= sizeof(name)) continue;
        for (size_t i = 0; i < length; ++i) name[i] = p[i] < 128 ? (char)p[i] : '?';
        name[length] = 0;
        if (!env_allowed(name, length)) continue;
        const size_t n = wcslen(p) + 1;
        memcpy(out, p, n * sizeof(wchar_t));
        out += n;
    }
    *out++ = 0;
    if (out == block + 1) *out++ = 0; /* an empty block is two NULs */
    FreeEnvironmentStringsW(all);
    return block;
}

void runtime_container_start(void) {
    const char *setting = getenv("LBPPC_APPCONTAINER");
    if (setting && setting[0] == '0') {
        take_back();
        /* The profile too (its folder under %LOCALAPPDATA%\Packages); made again when isolation is back on. */
        if (SUCCEEDED(DeleteAppContainerProfile(CONTAINER_NAME)))
            puts("Container: AppContainer profile LBPPC.Game removed (isolation off)");
        return;
    }
    if (runtime_sandbox_in_container()) { /* the game, already inside: its controllers come from the broker */
        runtime_broker_attach();
        return;
    }
    const char *inside = getenv("LBPPC_CONTAINER");
    if (inside && inside[0] == '1') { /* started for it, but not in one: never run outside it unnoticed */
        give_up("the game was started for its AppContainer but is not in it");
        return;
    }

    if (local_server(getenv("LBPPC_SERVER")) || local_server(getenv("BB_SHADNET_SERVER"))) {
        give_up("the server is on this PC, which an AppContainer can't reach");
        return;
    }
    HRESULT hr = CreateAppContainerProfile(CONTAINER_NAME, L"LBPPC game", L"LittleBigPlanet 3 under LBPPC", NULL, 0,
                                           &container);
    if (hr == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS))
        hr = DeriveAppContainerSidFromAppContainerName(CONTAINER_NAME, &container);
    if (FAILED(hr)) {
        char why[96];
        snprintf(why, sizeof(why), "no AppContainer profile (0x%08lx)", (unsigned long)hr);
        give_up(why);
        return;
    }

    const ULONGLONG started = GetTickCount64();
    give_folders();
    if (grant_failures) {
        give_up("the game's folders could not all be given to it");
        return;
    }
    read_record(revoke_stale); /* what earlier runs gave and this one doesn't: taken back */
    write_record();
    printf("Container: folders given to AppContainer LBPPC.Game (%llu ms%s)\n",
           (unsigned long long)(GetTickCount64() - started), taken_back ? "; places no longer used taken back" : "");

    /* Network only: internetClient, internetClientServer (peers connect to us), privateNetworkClientServer (players
       on this network). */
    static const wchar_t *const names[] = {L"S-1-15-3-1", L"S-1-15-3-2", L"S-1-15-3-3"};
    SID_AND_ATTRIBUTES capabilities[3];
    for (int i = 0; i < 3; ++i) {
        if (!ConvertStringSidToSidW(names[i], &capabilities[i].Sid)) {
            give_up("its network capabilities could not be made");
            return;
        }
        capabilities[i].Attributes = SE_GROUP_ENABLED;
    }
    SECURITY_CAPABILITIES security = {container, capabilities, 3, 0};
    /* AppContainer forces high-entropy ASLR, which put the first thread's stack inside the PS4 range every time;
       this executable is linked without it anyway. */
    static DWORD64 policy = PROCESS_CREATION_MITIGATION_POLICY_HIGH_ENTROPY_ASLR_ALWAYS_OFF |
                            PROCESS_CREATION_MITIGATION_POLICY_BOTTOM_UP_ASLR_ALWAYS_OFF;
    /* The broker's shared memory: controllers in, rumble out (runtime_broker.c). */
    HANDLE section = runtime_broker_create();
    if (!section) fprintf(stderr, "Container: no shared memory for the controller broker (error %lu)\n", GetLastError());
    /* Only the standard handles (run.py's pipe) and the shared memory go in. */
    HANDLE handles[4];
    DWORD handle_count = 0;
    const DWORD which[] = {STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE};
    for (int i = 0; i < 3; ++i) {
        HANDLE h = GetStdHandle(which[i]);
        int seen = 0;
        for (DWORD j = 0; j < handle_count; ++j) seen |= handles[j] == h;
        if (h && h != INVALID_HANDLE_VALUE && !seen && SetHandleInformation(h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT))
            handles[handle_count++] = h;
    }
    if (section) handles[handle_count++] = section;
    const DWORD attribute_count = handle_count ? 3 : 2;
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(NULL, attribute_count, 0, &size);
    STARTUPINFOEXW si;
    memset(&si, 0, sizeof(si));
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.StartupInfo.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si.StartupInfo.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    si.lpAttributeList = HeapAlloc(GetProcessHeap(), 0, size);
    if (!si.lpAttributeList || !InitializeProcThreadAttributeList(si.lpAttributeList, attribute_count, 0, &size) ||
        !UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES, &security,
                                   sizeof(security), NULL, NULL) ||
        !UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY, &policy,
                                   sizeof(policy), NULL, NULL) ||
        (handle_count && !UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles,
                                                    handle_count * sizeof(HANDLE), NULL, NULL))) {
        char why[64];
        snprintf(why, sizeof(why), "its start-up attributes failed (error %lu)", GetLastError());
        give_up(why);
        return;
    }
    SetEnvironmentVariableW(L"LBPPC_CONTAINER", L"1");
    runtime_broker_child_environment(1);
    wchar_t *environment = allowed_environment();
    wchar_t *command = _wcsdup(GetCommandLineW());
    PROCESS_INFORMATION pi;
    fflush(stdout);
    fflush(stderr);
    const BOOL created = command && environment &&
                         CreateProcessW(NULL, command, NULL, NULL, TRUE,
                                        EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT,
                                        environment, NULL, &si.StartupInfo, &pi);
    const DWORD create_error = environment ? GetLastError() : ERROR_NOT_ENOUGH_MEMORY;
    free(command);
    free(environment);
    SetEnvironmentVariableW(L"LBPPC_CONTAINER", NULL);
    runtime_broker_child_environment(0);
    DeleteProcThreadAttributeList(si.lpAttributeList);
    if (!created) {
        char why[64];
        snprintf(why, sizeof(why), "the game could not be started in it (error %lu)", create_error);
        give_up(why);
        return;
    }
    /* The game ends with this process (the launcher's Stop, run.py ending). */
    HANDLE job = CreateJobObjectW(NULL, NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits;
    memset(&limits, 0, sizeof(limits));
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job || !SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)) ||
        !AssignProcessToJobObject(job, pi.hProcess)) {
        /* Without it the game could outlive the broker and the launcher's Stop: not started. */
        char why[64];
        snprintf(why, sizeof(why), "the game's job could not be set up (error %lu)", GetLastError());
        TerminateProcess(pi.hProcess, CONTAINER_EXIT_CODE);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        give_up(why);
        return;
    }
    printf("Container: the game runs in AppContainer LBPPC.Game; controllers through the broker\n");
    fflush(stdout);
    ResumeThread(pi.hThread);
    runtime_broker_run(pi.hProcess, job); /* until the game ends */
    WaitForSingleObject(pi.hProcess, INFINITE); /* its exit code, not STILL_ACTIVE, if the broker's wait failed */
    DWORD code = 21;
    GetExitCodeProcess(pi.hProcess, &code);
    /* Exit 22 says "isolation could not start", and the launcher then offers to turn it off. Only this process may
       say so (the game inside never needs to): a game taken over that prints the same line and exits 22 must not talk
       the player out of the AppContainer. */
    if (code == CONTAINER_EXIT_CODE) {
        fputs("Container: the game ended with code 22 inside its AppContainer: not an isolation failure\n", stderr);
        fflush(stderr);
        code = 1;
    }
    ExitProcess(code);
}
#endif
