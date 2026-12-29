/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Linux motion for the PS3 SIXAXIS / DualShock 3 (USB 054c:0268).
 *
 * SDL3 does not report sensors for this pad on Linux: its default evdev driver exposes none, and
 * the optional HIDAPI PS3 driver misreads the accelerometer of some clones. The kernel does expose
 * the accelerometer on a separate evdev node, but that node has no seat/uaccess ACL, so the game's
 * user cannot usually open it. The controller's hidraw node does have the uaccess ACL, so the
 * accelerometer is read from the same report the kernel parses: report 0x01, four 16-bit pairs at
 * bytes 41..48. X = 41/42, Z = 43/44, Y = 45/46, one more axis (the single gyro) = 47/48.
 * 113 units per G, 511 is zero.
 *
 * Byte order differs between hardware: genuine Sixaxis reports are MSB first (the kernel swaps
 * them), some clones are LSB first. The first sample picks the byte order whose three accelerometer
 * axes are closest to the 511 zero, so both are handled. Only the accelerometer feeds
 * runtime_motion.c: LBP3 follows acceleration (gravity), not orientation, and the DS3's one-axis
 * gyro is not usable. */
#include "runtime_motion_linux.h"

#include <string.h>

#ifdef _WIN32

int runtime_motion_linux_wanted(uint16_t vendor, uint16_t product) { (void)vendor; (void)product; return 0; }
int runtime_motion_linux_open(uint32_t instance, uint16_t vendor, uint16_t product, const char *serial) {
    (void)instance; (void)vendor; (void)product; (void)serial; return 0;
}
void runtime_motion_linux_close(uint32_t instance) { (void)instance; }
int runtime_motion_linux_sample(uint32_t instance, float accel_ms2[3], float gyro_rads[3]) {
    (void)instance; (void)accel_ms2; (void)gyro_rads; return 0;
}

#else

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/hidraw.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define MOTION_MAX_PADS 8
#define HIDRAW_MAX_MINOR 64
#define PS3_ACCEL_CENTER 511.0f
#define PS3_ACCEL_PER_G 113.0f
#define STANDARD_GRAVITY 9.80665f

enum { ORDER_UNKNOWN = 0, ORDER_LE, ORDER_BE };
typedef struct {
    int used;
    uint32_t instance;
    int fd;
    char path[32];
    int order;              /* byte order picked from the first plausible sample */
    int have;               /* at least one report seen */
    unsigned char last[64];
    int last_len;
    float accel[3];
} MotionPad;

static MotionPad pads[MOTION_MAX_PADS];

int runtime_motion_linux_wanted(uint16_t vendor, uint16_t product) {
    return vendor == 0x054c && product == 0x0268;
}

static void normalize_serial(const char *in, char *out, size_t size) {
    size_t n = 0;
    if (!out || !size) return;
    for (; in && *in && n + 1 < size; ++in) {
        const unsigned char c = (unsigned char)*in;
        if (c == ':' || c == '-' || c == ' ') continue;
        out[n++] = (char)tolower(c);
    }
    out[n] = 0;
}

/* A hidraw node this module already has open (do not hand the same node to two pads). */
static int path_in_use(const char *path) {
    for (int i = 0; i < MOTION_MAX_PADS; ++i)
        if (pads[i].used && pads[i].fd >= 0 && !strcmp(pads[i].path, path)) return 1;
    return 0;
}

/* Open the hidraw node for vendor/product, preferring one whose unique id (the controller's MAC)
 * is `serial`. Returns a new fd or -1. */
static int open_hidraw(uint16_t vendor, uint16_t product, const char *serial, char *path, size_t path_size) {
    char want[64];
    normalize_serial(serial, want, sizeof(want));
    int fallback = -1;
    char fallback_path[32] = {0};
    for (int minor = 0; minor < HIDRAW_MAX_MINOR; ++minor) {
        char candidate[32];
        snprintf(candidate, sizeof(candidate), "/dev/hidraw%d", minor);
        const int fd = open(candidate, O_RDONLY | O_NONBLOCK);
        if (fd < 0) continue;
        struct hidraw_devinfo info;
        memset(&info, 0, sizeof(info));
        if (ioctl(fd, HIDIOCGRAWINFO, &info) < 0 || (uint16_t)info.vendor != vendor || (uint16_t)info.product != product) {
            close(fd);
            continue;
        }
        if (path_in_use(candidate)) {
            close(fd);
            continue;
        }
        char uniq[64] = {0};
        if (ioctl(fd, HIDIOCGRAWUNIQ(sizeof(uniq) - 1), uniq) >= 0) uniq[sizeof(uniq) - 1] = 0;
        char have_serial[64];
        normalize_serial(uniq, have_serial, sizeof(have_serial));
        if (want[0] && !strcmp(want, have_serial)) {
            if (fallback >= 0) close(fallback);
            snprintf(path, path_size, "%s", candidate);
            return fd;
        }
        if (fallback < 0) {
            fallback = fd;
            snprintf(fallback_path, sizeof(fallback_path), "%s", candidate);
            continue;
        }
        close(fd);
    }
    if (fallback >= 0) snprintf(path, path_size, "%s", fallback_path);
    return fallback;
}

int runtime_motion_linux_open(uint32_t instance, uint16_t vendor, uint16_t product, const char *serial) {
    if (!runtime_motion_linux_wanted(vendor, product)) return 0;
    MotionPad *pad = NULL;
    for (int i = 0; i < MOTION_MAX_PADS; ++i) {
        if (pads[i].used && pads[i].instance == instance) { pad = &pads[i]; break; }
    }
    if (pad && pad->fd >= 0) return 1;
    if (!pad) {
        for (int i = 0; i < MOTION_MAX_PADS; ++i) {
            if (!pads[i].used) { pad = &pads[i]; break; }
        }
    }
    if (!pad) return 0;
    char path[32] = {0};
    const int fd = open_hidraw(vendor, product, serial, path, sizeof(path));
    if (fd < 0) return 0;
    memset(pad, 0, sizeof(*pad));
    pad->used = 1;
    pad->instance = instance;
    pad->fd = fd;
    snprintf(pad->path, sizeof(pad->path), "%s", path);
    pad->order = ORDER_UNKNOWN;
    printf("Runtime: PS3 controller motion: accelerometer on %s\n", pad->path);
    return 1;
}

void runtime_motion_linux_close(uint32_t instance) {
    for (int i = 0; i < MOTION_MAX_PADS; ++i) {
        if (!pads[i].used || pads[i].instance != instance) continue;
        if (pads[i].fd >= 0) close(pads[i].fd);
        memset(&pads[i], 0, sizeof(pads[i]));
        pads[i].fd = -1;
    }
}

/* One accelerometer axis of a report, for the chosen byte order. */
static float axis(const unsigned char *d, int offset, int order) {
    const int a = d[offset], b = d[offset + 1];
    const int raw = order == ORDER_BE ? (a << 8) | b : (b << 8) | a;
    return ((float)raw - PS3_ACCEL_CENTER) / PS3_ACCEL_PER_G * STANDARD_GRAVITY;
}

/* Pick MSB- or LSB-first: the three accelerometer axes of a real sample cluster near 511 (0 G). */
static int pick_order(const unsigned char *d) {
    static const int offsets[3] = {41, 43, 45};
    long le = 0, be = 0;
    for (int i = 0; i < 3; ++i) {
        const int a = d[offsets[i]], b = d[offsets[i] + 1];
        le += labs(((b << 8) | a) - 511);
        be += labs(((a << 8) | b) - 511);
    }
    return le <= be ? ORDER_LE : ORDER_BE;
}

int runtime_motion_linux_sample(uint32_t instance, float accel_ms2[3], float gyro_rads[3]) {
    if (accel_ms2) accel_ms2[0] = accel_ms2[1] = accel_ms2[2] = 0.0f;
    if (gyro_rads) gyro_rads[0] = gyro_rads[1] = gyro_rads[2] = 0.0f;
    MotionPad *pad = NULL;
    for (int i = 0; i < MOTION_MAX_PADS; ++i) {
        if (pads[i].used && pads[i].instance == instance) { pad = &pads[i]; break; }
    }
    if (!pad || pad->fd < 0) return 0;
    unsigned char buf[64];
    for (int n = 0; n < 64; ++n) {
        const ssize_t got = read(pad->fd, buf, sizeof(buf));
        if (got < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (got == 0) break;
        if (got >= 49 && buf[0] == 0x01) {
            const size_t len = (size_t)got < sizeof(pad->last) ? (size_t)got : sizeof(pad->last);
            memcpy(pad->last, buf, len);
            pad->last_len = (int)len;
            pad->have = 1;
        }
    }
    if (!pad->have || pad->last_len < 49) return 0; /* no report yet: do not prime the filter with zeros */
    const unsigned char *d = pad->last;
    if (pad->order == ORDER_UNKNOWN) pad->order = pick_order(d);
    /* SDL's PS3 axes: +X right, +Y up out of the pad's face, +Z toward the player; Y and Z inverted
     * here as in SDL's HIDAPI PS3 driver. Held level and still this reads (0, +1, 0). */
    pad->accel[0] = axis(d, 41, pad->order);
    pad->accel[1] = -axis(d, 45, pad->order);
    pad->accel[2] = -axis(d, 43, pad->order);
    if (accel_ms2) memcpy(accel_ms2, pad->accel, sizeof(pad->accel));
    return 1;
}

#endif /* _WIN32 */
