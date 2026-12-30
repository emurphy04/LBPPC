/* SPDX-License-Identifier: GPL-2.0-or-later */
/* LBP3 native mouse in Create mode (research\R18_mouse.md, goal M).
 *
 * Runs on the main game thread before every simulation step (the FREECAM sim-step hook at 0xb2aa, installed with
 * and without the 60 fps mode). Player 1's poppet: player thing 0x2471f0(world, 0) -> its part (as GetPoppetMode
 * 0x7c6ec0 selects it) -> +0x40; mode 0x7c6ec0(0): 0 no Popit, 1 holding something to place, 2 empty Popit cursor,
 * 3 Popit menu open. Cursor point = poppet+0x200 (x, y, z = the layer plane); +0x9e0 is the drawn matrix (row
 * +0xa10, read by GetPositionOfPoppet 0x824960 -> 0x74a820 via the map 0x1418a88).
 * The Create camera follows the cursor, so the mouse moves the cursor by its motion: the cursor's screen point + the
 * motion is unprojected through the render camera (*0x13a2a60: +0x20 view*proj, +0x120 its inverse; row vectors)
 * onto the cursor's plane (1:1 with the pointer, which is hidden and captured meanwhile).
 *  - mode 2: the cursor point and its copies (+0x150, +0x200, +0x460, +0xad0, +0x2720, +0x27a0, +0xa10) are moved
 *    directly before the step (exact, immediate);
 *  - mode 1 (holding an object / material brush): the point follows the held thing (0x6efd9f / 0x6ec010: held-thing
 *    controller poppet vtbl+0x78 -> vtbl+0xf0), which the game moves from the left stick with its own speed, snapping
 *    and camera edge pan; the mouse target is reached by steering player 1's left stick (runtime_pad.c, only while the
 *    real stick rests). Round 1 used the touchpad, which also scales / rotates the held thing ("weird placing").
 *  - 60 fps (R18b): the extra frame draws every copy of the point at the half step (restored after the extra pass).
 *  - the mouse target is kept within the screen; the camera follows the cursor (edge pan).
 * Buttons go to player 1's pad while a poppet is open (modes 1-3): left = Cross, right = Square, middle = Triangle,
 * back = Circle, wheel = d-pad up / down (one press per notch).
 * LBP3_MOUSE=0 turns it off; LBP3_MOUSEDBG=1/2 logs (2: every finger move), 3 also scans the poppet. */
#include "runtime.h"
#include "gpu/lbp3gpu.h"
#include <math.h>
#include <xmmintrin.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif
/* lbppc (merge step X1): Windows only, as the 60 fps file that calls it (runtime_lbp3_60fps.c); empty elsewhere. */
#ifdef _WIN32

#define RD64(a) (*(volatile uint64_t *)(uintptr_t)(a))
#define RD32(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define RDF(a) (*(volatile float *)(uintptr_t)(a))
enum {
    D_POPPET_MAP = 0x1418a88, /* std::map<player thing, poppet> (header at +8) */
    D_RENDER_CAMERA = 0x13a2a60,
    D_WORLD = 0x12ecc80,
    G_POPPET_MODE = 0x7c6ec0,    /* GetPoppetMode(player number) -> poppet state +0x20 */
    G_POPPET_SUBMODE = 0x7c6f40, /* GetPoppetSubMode(player number) -> poppet state +0x24 */
    G_PLAYER_THING = 0x2471f0,   /* (world, player number) -> player thing */
    D_ONLINE_ID = 0x130d8b0,     /* this PC's online id (16 bytes; "OfflinePlayer" offline) */
    PLAYERS = 0x3c0, PLAYER_COUNT = 0x3c8, PLAYER_SIZE = 0x13f0, /* the world's player list: everybody in the session */
    PLAYER_ONLINE_ID = 0xa0, PLAYER_NUMBER = 0x108, /* the number the functions above take */
    POPPET_POS = 0x200, /* cursor position (x, y, z); +0xa10 is the drawn matrix row, rebuilt from it */
};
enum { PS_CROSS = 0x4000, PS_SQUARE = 0x8000, PS_CIRCLE = 0x2000, PS_TRIANGLE = 0x1000, PS_UP = 0x10, PS_DOWN = 0x40 };

volatile uint32_t runtime_mouse_pad_buttons; /* read by runtime_pad.c for player 1 */

typedef int (ABI *ModeFn)(int player);
typedef uint64_t (ABI *ThingFn)(uint64_t world, int player);

static unsigned char *img;
/* R18d: while holding, the mouse sets the cursor velocity the game integrates (see lbp3_mouse_vel_hook) */
static struct { int valid, sent, active; float want[2], v[2], scale[2], last[2]; unsigned calls, overrides; } vo = {.scale = {61.0f, 61.0f}};
static int dbg = -1, off = -1, any_mode, hold_direct, hold_stick, brush60;
static struct {
    unsigned steps, moved, writes, lost;
    int last_mode, last_sub, cursor, wheel_left, wheel_dir, wheel_phase;
    float sdx, sdy, est[2], dsx, dsy;
    int drawing, lock, lock_sw, wpos;
    float win[5][2], lgx, lgy, dpx, dpy;
    int track, scans, have_target, idle, finger, lift, gain_ok, adapted, idle_finger, edge, stall;
    float best;
    unsigned extra_mods;
    float tx, ty;           /* world target of the cursor (mouse motion accumulated) */
    float fx, fy;           /* finger on the virtual touchpad (0..1919, 0..942) */
    float gx, gy;           /* world units per touch unit (signed), learned while dragging */
    float sum_t[2], sum_p[2], last_p[2];
    double log_ms;
} ms = {.gx = 1.0f, .gy = -1.0f};

static double ms_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
/* Guest heap: the guest VMA table (cheap); anything else (guest image, host memory): VirtualQuery. */
static int rd_ok(uint64_t a, uint64_t n) {
    if (a < 0x10000) return 0;
    if (runtime_memory_is_readable((uintptr_t)a, n)) return 1;
#ifdef _WIN32
    MEMORY_BASIC_INFORMATION mbi;
    if (!VirtualQuery((const void *)(uintptr_t)a, &mbi, sizeof(mbi))) return 0;
    if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) || !mbi.Protect) return 0;
    return a + n <= (uint64_t)(uintptr_t)mbi.BaseAddress + mbi.RegionSize;
#else
    return 0;
#endif
}
static int finite4(const float *v) { for (int i = 0; i < 4; ++i) if (!isfinite(v[i]) || fabsf(v[i]) > 1e7f) return 0; return 1; }

/* The poppet of player 1: the map node whose key is `key`, else the first node with a sane matrix. */
static int sane_poppet(uint64_t v) {
    if (!rd_ok(v + 0x9e0, 0x40)) return 0;
    const float *m = (const float *)(uintptr_t)(v + 0x9e0);
    return finite4(m) && finite4(m + 4) && finite4(m + 8) && finite4(m + 12) && m[15] == 1.0f;
}
static uint64_t first_sane(uint64_t n, int depth) {
    if (depth > 16 || !rd_ok(n, 0x30) || (RD32(n + 0x18) >> 8 & 0xff)) return 0;
    uint64_t r = first_sane(RD64(n), depth + 1);
    if (r) return r;
    if (sane_poppet(RD64(n + 0x28))) return RD64(n + 0x28);
    return first_sane(RD64(n + 0x10), depth + 1);
}
/* lbppc: player 1 of this PC. Online the numbers count through everybody: 0 is the host, so a guest's mouse followed the
 * host's Popit and never their own (Create: nothing a guest held moved). Ours is the lowest number with our online id.
 * With somebody on another PC in the world (shared), a held thing is moved by the left stick only: every PC moves it from
 * everybody's sticks, so a speed set here alone put it in one place here and in another there, and the game's own check did
 * not notice. The empty cursor is different: its owner sends where it is. */
static int own_player, players_here, shared, session_online;
static void find_own_player(uint64_t world) {
    own_player = 0; players_here = 1; shared = 0;
    if (!rd_ok(world + PLAYERS, 12)) return;
    const uint64_t list = RD64(world + PLAYERS);
    const uint32_t count = RD32(world + PLAYER_COUNT);
    if (!count || count > 16 || !rd_ok(list, (uint64_t)count * PLAYER_SIZE)) return;
    players_here = (int)count;
    uint32_t lowest = UINT32_MAX;
    int others = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint64_t player = list + (uint64_t)i * PLAYER_SIZE;
        const uint32_t number = RD32(player + PLAYER_NUMBER);
        if (memcmp((const void *)(uintptr_t)(player + PLAYER_ONLINE_ID), img + D_ONLINE_ID, 16)) others = 1;
        else if (number < lowest) lowest = number;
    }
    shared = session_online && others;
    if (lowest != UINT32_MAX) own_player = (int)lowest;
}
static uint64_t poppet_for(uint64_t key, uint64_t *found_key) {
    const uint64_t head = RD64(img + D_POPPET_MAP + 8);
    if (!rd_ok(head, 0x30)) return 0;
    uint64_t n = RD64(head + 8);
    for (int depth = 0; depth < 32 && rd_ok(n, 0x30) && !(RD32(n + 0x18) >> 8 & 0xff); ++depth) {
        const uint64_t k = RD64(n + 0x20);
        if (k == key) { *found_key = 1; return sane_poppet(RD64(n + 0x28)) ? RD64(n + 0x28) : 0; }
        n = k < key ? RD64(n + 0x10) : RD64(n);
    }
    *found_key = 0;
    return players_here > 1 ? 0 : first_sane(RD64(head + 8), 0); /* with others in the world it could be theirs */
}

/* The poppet the mode getter uses (0x7c6ec0): the player thing's part selected as the guest code does (bit 6 of
 * thing+0x18 = has the part; bit 3 of thing+0x28 picks the inline slot thing+0x58+((thing+0x20 >> 3) & 0x18) or the
 * out-of-line table thing+0x50 -> +0x30), then part+0x40. */
static uint64_t poppet_of_thing(uint64_t t) {
    if (!rd_ok(t, 0x60) || !(RD64(t + 0x18) >> 6 & 1)) return 0;
    uint64_t sel;
    if (!(RD32(t + 0x28) >> 3 & 1)) {
        const uint64_t table = RD64(t + 0x50);
        if (!rd_ok(table + 0x30, 8)) return 0;
        sel = table + 0x30;
    } else {
        sel = t + ((RD64(t + 0x20) >> 3) & 0x18) + 0x58;
    }
    const uint64_t part = RD64(sel);
    if (!rd_ok(part + 0x40, 8)) return 0;
    return RD64(part + 0x40);
}

/* The poppet's held-thing controller (poppet vtable +0x78, 0 when nothing is held); its vtable +0xf0 returns the point
 * the cursor follows while holding (0x6ec010). */
typedef __m128 (ABI *CtlPosFn)(uint64_t ctl);
static uint64_t cursor_controller(uint64_t pop) {
    if (!rd_ok(pop, 8)) return 0;
    const uint64_t vt = RD64(pop);
    if (!rd_ok(vt + 0x78, 8)) return 0;
    const uint64_t ctl = ((uint64_t (ABI *)(uint64_t))(uintptr_t)RD64(vt + 0x78))(pop);
    if (!ctl || !rd_ok(ctl, 8) || !rd_ok(RD64(ctl) + 0xf0, 8)) return 0;
    return ctl;
}

/* The material brush outline (poppet+0xd40 -> vec4 vertices, count at +0xd48): the square is 4 axis-aligned corners. */
static int square_brush(uint64_t pop) {
    if (!rd_ok(pop + 0xd40, 16)) return 0;
    const uint32_t n = RD32(pop + 0xd48);
    const uint64_t v = RD64(pop + 0xd40);
    if (n != 4 || !rd_ok(v, 64)) return 0;
    const float *f = (const float *)(uintptr_t)v;
    for (int i = 0; i < 4; ++i) {
        const float *a = f + 4 * i, *b = f + 4 * ((i + 1) % 4);
        if (fabsf(a[0] - b[0]) > 0.01f * (fabsf(a[0]) + 1.0f) && fabsf(a[1] - b[1]) > 0.01f * (fabsf(a[1]) + 1.0f)) return 0;
    }
    return 1;
}

/* p (row vector, w = 1) x M -> clip */
static void xform(const float *m, const float *p, float *o) {
    for (int c = 0; c < 4; ++c) o[c] = p[0] * m[c] + p[1] * m[4 + c] + p[2] * m[8 + c] + p[3] * m[12 + c];
}
static int unproject(const float *inv, float nx, float ny, float nz, float *w) {
    const float p[4] = {nx, ny, nz, 1.0f};
    float o[4];
    xform(inv, p, o);
    if (fabsf(o[3]) < 1e-12f) return 0;
    for (int i = 0; i < 3; ++i) w[i] = o[i] / o[3];
    return 1;
}

static uint32_t buttons_from(const Lbp3MouseInput *in) {
    uint32_t b = 0;
    if (in->buttons & 1) b |= PS_CROSS;
    if (in->buttons & 4) b |= PS_SQUARE;
    if (in->buttons & 2) b |= PS_TRIANGLE;
    if (in->buttons & 8) b |= PS_CIRCLE;
    return b;
}

/* Holding something (mode 1): the cursor follows the held thing, which the game moves from the left stick (with its
 * own speed, snapping and camera edge pan). The mouse target is reached by steering the left stick: deflection
 * proportional to the remaining error on screen (full at 12 % of the screen), lifted to past the game's dead zone,
 * zero inside a few pixels. (Round 1 used the touchpad, but while holding the touchpad also scales / rotates.) */
extern volatile int runtime_mouse_stick_active, runtime_mouse_stick_x, runtime_mouse_stick_y; /* runtime_pad.c, player 1 */

/* R18c: while steering, the poppet speed settings (*0x13b2250: +0x50 MinSpeedFraction, +0x54 AccelTime, +0x58 CursorSpeed,
 * +0x5c PaintSpeed, +0x60 VertexSpeed, +0x64 TranslateSpeed; reflected at 0xc44a20, read by the stick-velocity code
 * 0x4baa00) are set so that a full stick deflection covers the remaining distance in one pass: no acceleration ramp,
 * speed = distance / (world units per speed unit, learned from what the last pass did). Put back when steering ends. */
enum { D_POPPET_SETTINGS = 0x13b2250 };
enum { LAT = 3 }; /* passes from the stick sample to the motion (measured: pad thread -> input copy -> poppet step) */
static struct { uint64_t st; int saved; float orig[6]; float k, last_p[2]; float pend[LAT][2]; float pspeed[LAT]; float pu[LAT][2]; } sp;

static float *settings_fields(void) {
    const uint64_t st = RD64(img + D_POPPET_SETTINGS);
    if (!rd_ok(st + 0x48, 0x24)) return NULL;
    float *f = (float *)(uintptr_t)(st + 0x48);
    /* sanity: Deadzone, Bias, MinSpeedFraction in [0, 1]-ish, speeds positive */
    for (int i = 0; i < 8; ++i) if (!isfinite(f[i]) || f[i] < 0.0f || f[i] > 1e5f) return NULL;
    if (f[0] > 1.0f || f[2] > 1.0f) return NULL;
    sp.st = st;
    return f;
}
static void settings_restore(void) {
    if (!sp.saved) return;
    float *f = sp.st && rd_ok(sp.st + 0x48, 0x24) ? (float *)(uintptr_t)(sp.st + 0x48) : NULL;
    if (f) for (int i = 0; i < 6; ++i) f[2 + i] = sp.orig[i];
    sp.saved = 0;
}

static void touch_release(void) { /* name kept: ends the steering */
    vo.active = vo.valid = 0;
    runtime_mouse_stick_active = 0;
    ms.have_target = 0;
    ms.finger = 0;
    settings_restore();
    memset(sp.pend, 0, sizeof(sp.pend)); memset(sp.pspeed, 0, sizeof(sp.pspeed));
}

static void stick_drive(const float *pos, const float *wpn) {
    const float ex = ms.tx - pos[0], ey = ms.ty - pos[1];
    const float nx = ex / wpn[0], ny = ey / wpn[1]; /* error in NDC units */
    const float an = fabsf(nx) > fabsf(ny) ? fabsf(nx) : fabsf(ny);
    float *f = shared ? NULL : settings_fields(); /* the speeds are this PC's: the other one would move it at the game's own */
    if (f && !sp.saved) { for (int i = 0; i < 6; ++i) sp.orig[i] = f[2 + i]; sp.saved = 1; }
    /* what arrived this pass belongs to the command LAT passes ago: learn world units per speed unit from it */
    const float mvx = pos[0] - sp.last_p[0], mvy = pos[1] - sp.last_p[1];
    sp.last_p[0] = pos[0]; sp.last_p[1] = pos[1];
    if (sp.pspeed[LAT - 1] > 0.0f) {
        const float moved = mvx * sp.pu[LAT - 1][0] + mvy * sp.pu[LAT - 1][1];
        if (moved > 0.5f) { const float k = moved / sp.pspeed[LAT - 1]; sp.k = sp.k > 0.0f ? 0.7f * sp.k + 0.3f * k : k; }
    }
    for (int i = LAT - 1; i > 0; --i) { /* age the commands in flight */
        sp.pend[i][0] = sp.pend[i - 1][0]; sp.pend[i][1] = sp.pend[i - 1][1];
        sp.pspeed[i] = sp.pspeed[i - 1]; sp.pu[i][0] = sp.pu[i - 1][0]; sp.pu[i][1] = sp.pu[i - 1][1];
    }
    sp.pend[0][0] = sp.pend[0][1] = sp.pspeed[0] = 0.0f;
    float fx = 0.0f, fy = 0.0f; /* still on its way (commanded, not arrived) */
    for (int i = 1; i < LAT; ++i) { fx += sp.pend[i][0]; fy += sp.pend[i][1]; }
    const float rx = ex - fx, ry = ey - fy;
    const float rnx = rx / wpn[0], rny = ry / wpn[1];
    const float ran = fabsf(rnx) > fabsf(rny) ? fabsf(rnx) : fabsf(rny);
    if (an < 0.004f && ran < 0.004f) { /* there (about 5 px) */
        runtime_mouse_stick_active = 0;
        if (ms.idle > 3 + LAT) touch_release();
        return;
    }
    if (an < ms.best - 0.001f) { ms.best = an; ms.stall = 0; } else if (++ms.stall > 30) { touch_release(); return; }
    if (ran < 0.004f) { runtime_mouse_stick_active = 0; return; } /* the rest is on its way */
    const float dist = sqrtf(rx * rx + ry * ry);
    float sx = rnx, sy = rny;
    const float m = sqrtf(sx * sx + sy * sy);
    sx /= m; sy /= m;
    if (f) {
        const float base = sp.orig[2] > 0.0f ? sp.orig[2] : 1.0f; /* the game's CursorSpeed */
        if (sp.k <= 0.0f) sp.k = 55.0f; /* measured: ~55 u per pass per speed unit at the default Create camera */
        float speed = dist / sp.k;
        if (speed > base * 40.0f) speed = base * 40.0f;
        f[2] = 1.0f;     /* MinSpeedFraction: no ramp from a slower start */
        f[3] = 0.001f;   /* AccelTime */
        f[4] = f[5] = f[6] = f[7] = speed;
        sp.pspeed[0] = speed; sp.pu[0][0] = rx / dist; sp.pu[0][1] = ry / dist;
        const float go = speed * sp.k < dist ? speed * sp.k : dist;
        sp.pend[0][0] = sp.pu[0][0] * go; sp.pend[0][1] = sp.pu[0][1] * go;
    } else { /* no settings: proportional stick as in round 2 */
        const float g = ran * 8.0f > 1.0f ? 1.0f : ran * 8.0f;
        sx *= 0.3f + 0.7f * g; sy *= 0.3f + 0.7f * g;
    }
    int lx = 128 + (int)lrintf(sx * 127.0f), ly = 128 - (int)lrintf(sy * 127.0f);
    runtime_mouse_stick_x = lx < 0 ? 0 : lx > 255 ? 255 : lx;
    runtime_mouse_stick_y = ly < 0 ? 0 : ly > 255 ? 255 : ly;
    runtime_mouse_stick_active = 1;
    if (dbg >= 2) printf("MOUSEDBG stick %d %d err %.1f %.1f rest %.1f %.1f speed %.2f k %.3f\n", runtime_mouse_stick_x,
                         runtime_mouse_stick_y, ex, ey, rx, ry, sp.pspeed[0], sp.k);
}

/* 60 fps (R18b): the extra frame shows the world at the half step but the cursor point is the game's new one (drawn
 * from the poppet matrix row +0xa10), so the cursor moved only into real frames. The extra frame now draws it at the
 * midpoint between where the last real frame showed it and the new point; restored right after the extra pass. */
static struct { int valid, mod, smooth; uint64_t pop, brush; float pre[2], d[2], b1[2], b2[2], s1[2]; uint32_t moved, bmoved; float saved[7][2], bsaved[4][2]; } xf;
volatile uint64_t lbp3_mouse_cursor_set; /* captured at 0x6f5276 (runtime_lbp3_60fps.c stub) */
static float xf_pts[1024][4], xf_prev[1024][4]; static uint32_t xf_npts, xf_nprev; static uint64_t xf_pts_at, xf_prev_at;
static const uint32_t xf_brush_rows[4] = {0x50, 0x90, 0xd0, 0x110}; /* the brush thing's PPos matrix rows (R18g) */
static const uint32_t xf_copies[7] = {0x150, 0x200, 0x460, 0xad0, 0x2720, 0x27a0, 0xa10};

/* Move every copy of the cursor point by d for one render pass (copies = those within reach of +0x200). */
static void xf_shift(const float *d) {
    const float *q = (const float *)(uintptr_t)(xf.pop + 0x200);
    xf.moved = 0;
    const float qx = q[0], qy = q[1];
    for (int i = 0; i < 7; ++i) {
        float *c = (float *)(uintptr_t)(xf.pop + xf_copies[i]);
        if (fabsf(c[0] - qx) < 50.0f && fabsf(c[1] - qy) < 120.0f) {
            xf.saved[i][0] = c[0]; xf.saved[i][1] = c[1];
            c[0] += d[0]; c[1] += d[1];
            xf.moved |= 1u << i;
        }
    }
    xf.bmoved = 0;
    if (xf.brush && rd_ok(xf.brush + 0x110, 16)) { /* while drawing: the brush (outline) is a thing placed at the point */
        for (int i = 0; i < 4; ++i) {
            float *c = (float *)(uintptr_t)(xf.brush + xf_brush_rows[i]);
            if (c[3] == 1.0f && fabsf(c[0] - qx) < 50.0f && fabsf(c[1] - qy) < 120.0f) {
                xf.bsaved[i][0] = c[0]; xf.bsaved[i][1] = c[1];
                c[0] += d[0]; c[1] += d[1];
                xf.bmoved |= 1u << i;
            }
        }
    }
    xf.mod = 1;
}
static void xf_restore(void) {
    if (!xf.mod) return;
    for (int i = 0; i < 7; ++i) {
        if (!(xf.moved >> i & 1)) continue;
        float *c = (float *)(uintptr_t)(xf.pop + xf_copies[i]);
        c[0] = xf.saved[i][0]; c[1] = xf.saved[i][1]; /* the game's state after the step, whatever the render did */
    }
    for (int i = 0; i < 4; ++i) {
        if (!(xf.bmoved >> i & 1)) continue;
        float *c = (float *)(uintptr_t)(xf.brush + xf_brush_rows[i]);
        c[0] = xf.bsaved[i][0]; c[1] = xf.bsaved[i][1];
    }
    xf.bmoved = 0;
    xf.mod = 0;
}
static int xf_ready(void) {
    if (!xf.valid || !xf.pop || !rd_ok(xf.pop + 0xa10, 8) || !rd_ok(xf.pop + 0x27a0, 8)) return 0;
    const float *q = (const float *)(uintptr_t)(xf.pop + 0x200);
    return isfinite(q[0]) && isfinite(q[1]) && fabsf(q[0] - xf.pre[0]) < 2000.0f && fabsf(q[1] - xf.pre[1]) < 2000.0f;
}
/* Smoothed brush path (R18g, blended brushes while drawing: the game moves them only every other pass, 15 Hz):
 * S(n) = (B(n) + B(n-1)) / 2 of the brush point B after each pass; real frame n draws S(n), extra frame n the midpoint of
 * S(n-1) and S(n): even 60 fps steps, half a pass later. Otherwise: the extra frame draws the midpoint of B(n-1), B(n). */
/* RING60 diagnostics/fix state (F62d): the cursor point set (teal brush ring + tether) and the brush thing's PPos */
static struct { uint64_t bp; float bR[3]; int bR_ok; unsigned pass; float last_ax; int moving; } rg;
volatile uint64_t lbp3_mouse_brush_ppos; /* F62f: read by runtime_lbp3_60fps.c (ALTPRED sync path for the material brush) */
/* RING60 (F62d/F62e, LBP3_60FPS_RING60=0 off / 1 default / 2 real frames only / 3 extra frames only): while the Popit holds a material brush / object (mode 1), the cursor
 * point set [set+0x20] (192 vec4: 0..63 the tether from Sackboy, 64..191 the brush ring / outline) is built around the brush
 * thing's sync state A and copied in by a spu.prx job during the real frame's scene draw only; the extra frame redraws it.
 * The brush itself (PPos B) is drawn on PLAYERFIX/ALTPRED's even path, so the ring stepped at 15 Hz (blended brushes) in
 * real frames only. Now every frame moves the ring by (B shown - A at build) and the tether by the same times i/63 (its
 * Sackboy end stays): real frame at the job's memcpy (runtime.c watch), extra frame in its RenderPrep. Not restored (the draw
 * may read the points after the frame's hooks; restoring made the ring vanish in some presents): the next real frame's job
 * copy replaces them, and the extra frame applies the difference to what is there. */
extern void (*volatile lbp3_memcpy_watch)(void *dst, const void *src, size_t size);
extern volatile uintptr_t lbp3_memcpy_watch_dst;
enum { RING_N = 192, RING_TETHER = 64 };
static int ring60 = 1; /* F62e: default on (with the previous-points shift in the extra frame) */
/* lbp3: F99 RINGPREV (LBP3_60FPS_RINGPREV=0 off): the rope draw (0x54c990) draws the outline / tether between the previous points
 * [set+0x10] and the current ones [set+0x20]. RING60 moves the current points onto the brush / held thing as shown, but the previous
 * points are the last pass's build (real frame: not moved at all; extra frames: moved by this frame's offset, one build behind), so
 * the drawn outline sat between the two and trailed the thing by part of a pass, more the faster it moved. Now, while RING60 moves
 * the points, the previous points are the moved current ones for the draw (saved first, put back before the next sim step). */
static int ring_prev = 1;
static struct { uint64_t pts, bp, prev; float a[3], ra[3], d[3], off[3], prev_saved[RING_N][4]; int armed, rmod, emod, have, prev_mod;
                unsigned n_real, n_extra, n_skip; } r6;
static int ring_shift(float *f, const float *d) {
    if (!(fabsf(d[0]) < 2000.0f && fabsf(d[1]) < 2000.0f)) return 0; /* x, y only: the ring keeps its depth */
    if (d[0] == 0.0f && d[1] == 0.0f) return 0;
    for (int i = 0; i < RING_N; ++i) {
        const float w = i >= RING_TETHER ? 1.0f : (float)i / (float)(RING_TETHER - 1);
        f[4 * i] += w * d[0]; f[4 * i + 1] += w * d[1];
    }
    return 1;
}
static void ring_memcpy(void *dst, const void *src, size_t size) { /* spu.prx worker thread */
    memcpy(dst, src, size);
    if (size != RING_N * 16 || !r6.armed || r6.rmod) return;
    memcpy(r6.a, r6.ra, sizeof(r6.a)); /* the job's points were built around this A */
    memcpy(r6.off, r6.d, sizeof(r6.off));
    r6.rmod = 1;
    if (ring_shift((float *)dst, r6.d)) ++r6.n_real;
    if (ring_prev) { /* lbp3: F99 RINGPREV: the draw's previous points = the current ones (moved) */
        const uint64_t set = lbp3_mouse_cursor_set, pv = set ? RD64(set + 0x10) : 0;
        if (pv && RD32(set + 0x18) == RING_N && rd_ok(pv, RING_N * 16) && pv != (uint64_t)(uintptr_t)dst) {
            if (!r6.prev_mod) { memcpy(r6.prev_saved, (const void *)(uintptr_t)pv, sizeof(r6.prev_saved)); r6.prev = pv; r6.prev_mod = 1; }
            if (pv == r6.prev) memcpy((void *)(uintptr_t)pv, dst, RING_N * 16);
        }
    }
}
static int ring_ready(uint64_t *pts_out) {
    const uint64_t set = lbp3_mouse_cursor_set;
    if (!ring60 || !rg.bp || !set || !rd_ok(set + 0x20, 0x10)) return 0;
    const uint64_t pts = RD64(set + 0x20);
    if (RD32(set + 0x28) != RING_N || !rd_ok(pts, RING_N * 16) || !rd_ok(rg.bp + 0x60, 0xc0)) return 0;
    *pts_out = pts;
    return 1;
}
static void ring_real(int begin) {
    if (begin && r6.prev_mod) { /* lbp3: F99: only while the cursor set still owns those points (F59: never write into a freed block) */
        const uint64_t set = lbp3_mouse_cursor_set;
        if (set && rd_ok(set + 0x10, 8) && RD64(set + 0x10) == r6.prev && rd_ok(r6.prev, RING_N * 16)) memcpy((void *)(uintptr_t)r6.prev, r6.prev_saved, sizeof(r6.prev_saved));
        r6.prev_mod = 0;
    }
    if (begin) {
        uint64_t pts;
        r6.armed = r6.rmod = 0;
        if (!ring_ready(&pts)) return;
        for (int k = 0; k < 3; ++k) { r6.ra[k] = RDF(rg.bp + 0x90 + 4 * k); r6.d[k] = RDF(rg.bp + 0x110 + 4 * k) - r6.ra[k]; }
        if (r6.bp != rg.bp || r6.pts != pts) r6.have = 0;
        if (r6.have && ring60 != 3) { /* in case the job does not copy this frame: the kept points follow B too */
            float d[3], want[3];
            for (int k = 0; k < 3; ++k) { want[k] = RDF(rg.bp + 0x110 + 4 * k) - r6.a[k]; d[k] = want[k] - r6.off[k]; }
            if (ring_shift((float *)(uintptr_t)pts, d)) memcpy(r6.off, want, sizeof(r6.off));
        }
        r6.pts = pts; r6.bp = rg.bp;
        if (ring60 == 3) r6.d[0] = r6.d[1] = r6.d[2] = 0.0f; /* 3 = extra frames only (diagnostics) */
        r6.armed = 1;
        lbp3_memcpy_watch = ring_memcpy;
        lbp3_memcpy_watch_dst = (uintptr_t)pts;
    } else {
        lbp3_memcpy_watch_dst = 0;
        if (r6.armed && !r6.rmod) ++r6.n_skip; /* no job copy this real frame */
        if (r6.rmod) r6.have = 1; /* the points now hold the job's build + r6.off (kept: the draw may read them later) */
        r6.rmod = 0;
        if (!r6.armed) r6.bp = 0, r6.have = 0;
        r6.armed = 0;
    }
}
static void ring_extra_shown(void) {
    uint64_t pts;
    r6.emod = 0;
    if (ring60 == 2 || !r6.have || !r6.bp || r6.bp != rg.bp || !ring_ready(&pts) || pts != r6.pts) return; /* 2 = real frames only (diagnostics) */
    float d[3], want[3];
    for (int k = 0; k < 3; ++k) { want[k] = RDF(r6.bp + 0x110 + 4 * k) - r6.a[k]; d[k] = want[k] - r6.off[k]; } /* B shown now - A built from */
    if (ring_shift((float *)(uintptr_t)pts, d)) { memcpy(r6.off, want, sizeof(r6.off)); r6.emod = 1; ++r6.n_extra; }
    { /* the rope draw (0x54c990 -> 0x680ba0) also reads the previous points [set+0x10]: move them the same way (restored at the
       * next real frame's start, before #9's rope step uses them) */
        const uint64_t set = lbp3_mouse_cursor_set, pv = RD64(set + 0x10);
        /* lbp3: F96: each extra shifts them from the saved state: only the first extra did, so E2+ lagged at N > 2 (F62d's "behind" fault) */
        if (r6.prev_mod && pv == r6.prev) { memcpy((void *)(uintptr_t)pv, r6.prev_saved, sizeof(r6.prev_saved)); r6.prev_mod = 0; }
        if (!r6.prev_mod && pv && RD32(set + 0x18) == RING_N && rd_ok(pv, RING_N * 16)) {
            memcpy(r6.prev_saved, (const void *)(uintptr_t)pv, sizeof(r6.prev_saved));
            if (ring_prev) { memcpy((void *)(uintptr_t)pv, (const void *)(uintptr_t)pts, RING_N * 16); r6.prev = pv; r6.prev_mod = 1; } /* lbp3: F99 RINGPREV */
            else if (ring_shift((float *)(uintptr_t)pv, want)) { r6.prev = pv; r6.prev_mod = 1; }
        }
    }
}
static void ring_extra_end(void) { r6.emod = 0; }
float lbp3_60fps_real_t(void); float lbp3_60fps_delay_t(void); /* runtime_lbp3_60fps.c (B1-CREATE) */
/* lbp3: B1-CREATE TETHER (LBP3_B1CREATE_TETHER=0 off, default on). Beta report: "the Popit cursor line trail moves at a lower fps,
 * easy to see in Create". The cursor point set [set+0x20] (vec4 x count +0x28: 0..63 the line (tether) from Sackboy to the Popit
 * cursor, the rest the cursor / brush outline) is built once per pass by #9's rope step and copied in by a spu.prx job during the
 * real frame's scene draw; every extra frame redraws it unchanged, while the cursor itself (gooey +0x9e0, UI60) is drawn on the
 * delay segment (real at fe_real_t, extras at delay_t). RING60 (F62e) moves the set only while a material brush / held thing is
 * placed (mode 1 with a brush thing); with the empty cursor (mode 2) or the menu open (mode 3) nothing did, so the line and its
 * trail stepped once per pass and the cursor end ran ahead of the cursor in real frames. Now, when RING60 is not armed, the same
 * delay scheme: the real frame draws lerp(P(n-1), P(n), fe_real_t) (written inside the job's memcpy, runtime.c watch), the next
 * pass's extra frames lerp(P(n-1), P(n), delay_t) (P(n) itself at 60 fixed). The draw (0x54c990 -> 0x680ba0) also reads the
 * previous points [set+0x10]: they are moved by the same per-point offset, so the game's prev -> cur trail keeps its shape. Both
 * arrays are put back to the game's values before the next sim step (#9 reads both), only where our values are still there and
 * the set still owns the same arrays (F59). A pass whose points moved more than TT_CUT (teleport / new set) is shown as is. */
enum { TT_MAX = 512 };
#define TT_CUT 1500.0f
static int tt_on = 1, tt_dbg;
static struct { uint64_t set, pts, pv; uint32_t n, pass_b, pass_arm, rf; float t; int have_a, have_b, armed, rmod, cur_mod, pv_mod;
                float a[TT_MAX][4], b[TT_MAX][4], w[TT_MAX][4], gpv[TT_MAX][4], wpv[TT_MAX][4];
                unsigned n_real, n_extra, n_cut, n_kept, n_restored; } tt;
static int tt_set_ok(uint64_t *pts, uint64_t *pv, uint32_t *n) {
    const uint64_t set = lbp3_mouse_cursor_set;
    if (!set || !rd_ok(set + 0x10, 0x20)) return 0;
    *pts = RD64(set + 0x20); *n = RD32(set + 0x28);
    if (*n < 2 || *n > TT_MAX || !rd_ok(*pts, (uint64_t)*n * 16)) return 0;
    *pv = RD64(set + 0x10);
    if (RD32(set + 0x18) != *n || *pv == *pts || !rd_ok(*pv, (uint64_t)*n * 16)) *pv = 0;
    return 1;
}
/* write lerp(a, b, t) into the points and move the previous points by the same offset (their game values kept in gpv) */
static int tt_apply(float t) {
    float *cur = (float *)(uintptr_t)tt.pts;
    const uint32_t n = tt.n;
    for (uint32_t i = 0; i < n; ++i)
        if (!(fabsf(tt.b[i][0] - tt.a[i][0]) < TT_CUT && fabsf(tt.b[i][1] - tt.a[i][1]) < TT_CUT && fabsf(tt.b[i][2] - tt.a[i][2]) < TT_CUT)) { ++tt.n_cut; return 0; }
    if (tt.pv) {
        const float *pv = (const float *)(uintptr_t)tt.pv;
        if (!tt.pv_mod || memcmp(pv, tt.wpv, (size_t)n * 16)) memcpy(tt.gpv, pv, (size_t)n * 16); /* the game's own previous points */
    }
    for (uint32_t i = 0; i < n; ++i) {
        for (int k = 0; k < 3; ++k) tt.w[i][k] = tt.a[i][k] + (tt.b[i][k] - tt.a[i][k]) * t;
        tt.w[i][3] = tt.b[i][3];
    }
    memcpy(cur, tt.w, (size_t)n * 16);
    tt.cur_mod = 1;
    if (tt.pv) {
        for (uint32_t i = 0; i < n; ++i) {
            for (int k = 0; k < 3; ++k) tt.wpv[i][k] = tt.gpv[i][k] + (tt.w[i][k] - tt.b[i][k]);
            tt.wpv[i][3] = tt.gpv[i][3];
        }
        memcpy((void *)(uintptr_t)tt.pv, tt.wpv, (size_t)n * 16);
        tt.pv_mod = 1;
    }
    return 1;
}
static void tt_memcpy(void *dst, const void *src, size_t size) { /* spu.prx worker thread, real frame */
    memcpy(dst, src, size);
    if (!tt.armed || size != (size_t)tt.n * 16 || (uintptr_t)dst != tt.pts) return;
    if (!tt.rmod) { /* the first copy of this pass: P(n-1) <- P(n) */
        tt.have_a = tt.have_b && tt.pass_b + 1 == tt.pass_arm;
        if (tt.have_a) memcpy(tt.a, tt.b, (size_t)tt.n * 16);
        tt.cur_mod = 0; /* a new build: the points hold the game's values now */
    }
    memcpy(tt.b, src, size);
    tt.have_b = 1; tt.pass_b = tt.pass_arm; tt.rmod = 1;
    if (tt.have_a && tt.t < 1.0f && tt_apply(tt.t)) ++tt.n_real;
    if (tt_dbg) printf("TETH J %.2f size %zu a%d t %.3f mod %d\n", ms_now(), size, tt.have_a, tt.t, tt.cur_mod);
}
static void tt_restore(void);
static void tt_real(int begin) {
    if (begin) {
        tt_restore(); /* also here: whichever of the sim step and this comes first */
        tt.armed = tt.rmod = 0;
        if (!tt_on || r6.armed) { tt.have_b = 0; return; } /* RING60 owns the set while a brush / held thing is placed */
        uint64_t pts, pv; uint32_t n;
        if (!tt_set_ok(&pts, &pv, &n)) { tt.have_b = 0; return; }
        if (lbp3_mouse_cursor_set != tt.set || pts != tt.pts || n != tt.n) { tt.have_b = 0; tt.cur_mod = tt.pv_mod = 0; }
        tt.set = lbp3_mouse_cursor_set; tt.pts = pts; tt.pv = pv; tt.n = n;
        tt.pass_arm = ++tt.rf; /* real frames counted here: the hooks' order relative to the sim step does not matter */
        tt.t = lbp3_60fps_real_t();
        tt.armed = 1;
        lbp3_memcpy_watch = tt_memcpy;
        lbp3_memcpy_watch_dst = (uintptr_t)pts;
    } else if (tt.armed) {
        lbp3_memcpy_watch_dst = 0;
        tt.armed = 0;
        if (!tt.rmod) tt.have_b = 0; /* no job copy this pass: no segment */
    }
}
static void tt_extra(void) { /* the extra frame, after the object interpolation */
    if (!tt_on || !tt.have_a || !tt.have_b || tt.pass_b != tt.rf) return; /* the segment the last real frame delivered */
    uint64_t pts, pv; uint32_t n;
    if (!tt_set_ok(&pts, &pv, &n) || lbp3_mouse_cursor_set != tt.set || pts != tt.pts || n != tt.n) return;
    if (pv != tt.pv) { tt.pv = pv; tt.pv_mod = 0; }
    const float *cur = (const float *)(uintptr_t)pts;
    if (memcmp(cur, tt.cur_mod ? (const void *)tt.w : (const void *)tt.b, (size_t)n * 16)) { ++tt.n_kept; return; } /* someone else wrote them: leave them */
    if (tt_apply(lbp3_60fps_delay_t())) ++tt.n_extra;
}
static void tt_restore(void) { /* before the sim step: the game's values back where ours are still there */
    if (!tt.cur_mod && !tt.pv_mod) return;
    const uint64_t set = lbp3_mouse_cursor_set;
    if (set == tt.set && set && rd_ok(set + 0x10, 0x20) && RD64(set + 0x20) == tt.pts && RD32(set + 0x28) == tt.n && rd_ok(tt.pts, (uint64_t)tt.n * 16)) {
        if (tt.cur_mod && !memcmp((const void *)(uintptr_t)tt.pts, tt.w, (size_t)tt.n * 16)) { memcpy((void *)(uintptr_t)tt.pts, tt.b, (size_t)tt.n * 16); ++tt.n_restored; }
        if (tt.pv_mod && tt.pv && RD64(set + 0x10) == tt.pv && RD32(set + 0x18) == tt.n && rd_ok(tt.pv, (uint64_t)tt.n * 16) && !memcmp((const void *)(uintptr_t)tt.pv, tt.wpv, (size_t)tt.n * 16))
            memcpy((void *)(uintptr_t)tt.pv, tt.gpv, (size_t)tt.n * 16);
    }
    tt.cur_mod = tt.pv_mod = 0;
}
static void tt_log(const char *tag) { /* LBP3_B1CREATE_TETHDBG=1: the line's ends and the cursor end's previous point, per frame */
    if (!tt_dbg) return;
    uint64_t pts, pv; uint32_t n;
    if (!tt_set_ok(&pts, &pv, &n)) return;
    const float *f = (const float *)(uintptr_t)pts, *p = pv ? (const float *)(uintptr_t)pv : NULL;
    const uint32_t e = n > 64 ? 63 : n - 1;
    printf("TETH %s %.2f pass %u n %u t %.3f p0 %.1f %.1f p%u %.1f %.1f q%u %.1f %.1f last %.1f %.1f mod %d%d a%d b%d\n", tag, ms_now(), rg.pass, n,
           tag[0] == 'R' ? tt.t : lbp3_60fps_delay_t(), f[0], f[1], e, f[4 * e], f[4 * e + 1], e, p ? p[4 * e] : 0.0f, p ? p[4 * e + 1] : 0.0f,
           f[4 * (n - 1)], f[4 * (n - 1) + 1], tt.cur_mod, tt.pv_mod, tt.have_a, tt.have_b);
}
/* F62e RINGGUARD (diagnostics, LBP3_MOUSE_RINGGUARD=<passes>): software PAGE_GUARD read/write watch (not a hardware
 * watch) on the cursor point set's pages while a brush is held and moving, separately in the extra frame (Eb..Ee) and the
 * real frame (Rb..Re). Every access inside [pts, pts + 3072) or [set, set + 0x40) is logged once per (rip, frame kind):
 * guest offset of the instruction, thread, offset, and guest return addresses on the stack. The access is single-stepped
 * (trap flag) and the guard re-armed. */
static int rgd_passes = -1; static volatile int rgd_on; static char rgd_kind; static uint64_t rgd_pages[4]; static unsigned rgd_np;
static uint64_t rgd_pts, rgd_set; static _Thread_local int rgd_step = -1;
static volatile int rgd_phase; /* 0 before the extra frame's object interpolation, 1 after */
static struct { uint64_t rip, ret[6]; uint32_t off, tid; char kind, wr, in_set, ph; } rgd_log[256]; static volatile LONG rgd_n;
static uint64_t rgd_seen[512]; static volatile LONG rgd_nseen;
static void rgd_protect(unsigned i, int on) {
    MEMORY_BASIC_INFORMATION mbi; DWORD old;
    if (!VirtualQuery((void *)(uintptr_t)rgd_pages[i], &mbi, sizeof(mbi))) return;
    const DWORD prot = mbi.Protect & ~PAGE_GUARD;
    VirtualProtect((void *)(uintptr_t)rgd_pages[i], 0x1000, on ? (prot | PAGE_GUARD) : prot, &old);
}
static LONG CALLBACK rgd_veh(EXCEPTION_POINTERS *x) {
    const DWORD code = x->ExceptionRecord->ExceptionCode;
    if (code == STATUS_SINGLE_STEP && rgd_step >= 0) {
        if (rgd_on) rgd_protect((unsigned)rgd_step, 1);
        rgd_step = -1; x->ContextRecord->EFlags &= ~0x100u;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (code != STATUS_GUARD_PAGE_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    const uint64_t a = (uint64_t)x->ExceptionRecord->ExceptionInformation[1];
    int pi = -1;
    for (unsigned i = 0; i < rgd_np; ++i) if ((a & ~0xfffull) == rgd_pages[i]) pi = (int)i;
    if (pi < 0) return EXCEPTION_CONTINUE_SEARCH;
    const int in_pts = a >= rgd_pts && a < rgd_pts + RING_N * 16, in_set = a >= rgd_set && a < rgd_set + 0x40;
    if (in_pts || in_set) {
        const uint64_t rip = (uint64_t)x->ContextRecord->Rip, key = rip ^ ((uint64_t)(uint8_t)rgd_kind << 56) ^ ((uint64_t)in_set << 55) ^ ((uint64_t)rgd_phase << 54);
        int dup = 0; const LONG ns = rgd_nseen;
        for (LONG q = 0; q < ns && q < 512; ++q) dup |= rgd_seen[q] == key;
        if (!dup) {
            const LONG k = InterlockedIncrement(&rgd_nseen) - 1; if (k < 512) rgd_seen[k] = key;
            const LONG j = InterlockedIncrement(&rgd_n) - 1;
            if (j < 256) {
                rgd_log[j].rip = rip; rgd_log[j].off = (uint32_t)(in_pts ? a - rgd_pts : a - rgd_set); rgd_log[j].tid = GetCurrentThreadId();
                rgd_log[j].kind = rgd_kind; rgd_log[j].wr = (int)x->ExceptionRecord->ExceptionInformation[0] == 1; rgd_log[j].in_set = (char)in_set; rgd_log[j].ph = (char)rgd_phase;
                const uint64_t base = (uint64_t)(uintptr_t)img, *sp = (const uint64_t *)(uintptr_t)x->ContextRecord->Rsp;
                MEMORY_BASIC_INFORMATION smb; int spn = 0;
                if (VirtualQuery((void *)(uintptr_t)x->ContextRecord->Rsp, &smb, sizeof(smb))) spn = (int)(((uint64_t)(uintptr_t)smb.BaseAddress + smb.RegionSize - x->ContextRecord->Rsp) / 8);
                for (int s = 0, n = 0; s < 3000 && s < spn && n < 6; ++s) if (sp[s] >= base && sp[s] < base + 0x2000000) rgd_log[j].ret[n++] = sp[s] - base;
            }
        }
    }
    rgd_step = pi; x->ContextRecord->EFlags |= 0x100u;
    return EXCEPTION_CONTINUE_EXECUTION;
}
static void rgd_arm(char kind, int on) {
    static int veh;
    if (rgd_passes < 0) { const char *e = getenv("LBP3_MOUSE_RINGGUARD"); rgd_passes = e ? atoi(e) : 0; }
    if (on) {
        if (rgd_passes <= 0 || !rg.bp || rg.moving <= 0) return;
        const uint64_t set = lbp3_mouse_cursor_set;
        if (!set || !rd_ok(set + 0x20, 0x10) || RD32(set + 0x28) != RING_N) return;
        rgd_set = set; rgd_pts = RD64(set + 0x20);
        rgd_np = 0;
        rgd_pages[rgd_np++] = rgd_pts & ~0xfffull;
        if (((rgd_pts + RING_N * 16 - 1) & ~0xfffull) != rgd_pages[0]) rgd_pages[rgd_np++] = (rgd_pts + RING_N * 16 - 1) & ~0xfffull;
        if ((set & ~0xfffull) != rgd_pages[0] && (rgd_np < 2 || (set & ~0xfffull) != rgd_pages[1])) rgd_pages[rgd_np++] = set & ~0xfffull;
        if (!veh) { AddVectoredExceptionHandler(1, rgd_veh); veh = 1; }
        rgd_kind = kind; rgd_on = 1; rgd_phase = 0;
        for (unsigned i = 0; i < rgd_np; ++i) rgd_protect(i, 1);
    } else if (rgd_on) {
        rgd_on = 0;
        for (unsigned i = 0; i < rgd_np; ++i) rgd_protect(i, 0);
        if (kind == 'R') --rgd_passes;
        const LONG n = rgd_n < 256 ? rgd_n : 256;
        for (LONG j = 0; j < n; ++j)
            printf("RINGGUARD %c%d %c %s+%x rip g+%llx tid %u ret g+%llx g+%llx g+%llx g+%llx g+%llx g+%llx\n", rgd_log[j].kind, rgd_log[j].ph, rgd_log[j].wr ? 'W' : 'R',
                   rgd_log[j].in_set ? "set" : "pts", rgd_log[j].off, (unsigned long long)(rgd_log[j].rip - (uint64_t)(uintptr_t)img), rgd_log[j].tid,
                   (unsigned long long)rgd_log[j].ret[0], (unsigned long long)rgd_log[j].ret[1], (unsigned long long)rgd_log[j].ret[2],
                   (unsigned long long)rgd_log[j].ret[3], (unsigned long long)rgd_log[j].ret[4], (unsigned long long)rgd_log[j].ret[5]);
        printf("RINGGUARD %c pass end (%ld new accesses)\n", kind, (long)rgd_n);
        rgd_n = 0;
    }
}
static void ring_dbg(const char *tag) {
    if (dbg < 3) return;
    const uint64_t set = lbp3_mouse_cursor_set;
    if (!set || !rd_ok(set + 0x20, 0x10)) return;
    const uint64_t pts = RD64(set + 0x20);
    const uint32_t n = RD32(set + 0x28);
    if (!n || n > 1024 || !rd_ok(pts, (uint64_t)n * 16)) return;
    const float *f = (const float *)(uintptr_t)pts;
    double mx = 0, my = 0; for (uint32_t i = 0; i < n; ++i) { mx += f[4 * i]; my += f[4 * i + 1]; }
    printf("RINGDBG %s pass %u n %u pts %llx mean %.1f %.1f", tag, rg.pass, n, (unsigned long long)pts, mx / n, my / n);
    if (n == RING_N) { double rx = 0, ry = 0; for (uint32_t i = RING_TETHER; i < n; ++i) { rx += f[4 * i]; ry += f[4 * i + 1]; } /* lbp3: F99: ring/box part only */
                       printf(" ring %.1f %.1f off %.1f %.1f", rx / (n - RING_TETHER), ry / (n - RING_TETHER), r6.off[0], r6.off[1]); }
    if (rg.bp && rd_ok(rg.bp + 0x110, 16)) printf(" A %.1f %.1f B %.1f %.1f", RDF(rg.bp + 0x90), RDF(rg.bp + 0x94), RDF(rg.bp + 0x110), RDF(rg.bp + 0x114));
    { const uint64_t p2 = RD64(set + 0x10); const uint32_t n2 = RD32(set + 0x18);
      printf(" s10 %llx n %u p64 %.1f %.1f q64 %.1f %.1f p0 %.1f q0 %.1f p100 %.1f q100 %.1f", (unsigned long long)p2, n2, f[256], f[257],
             p2 && n2 == n && rd_ok(p2, (uint64_t)n * 16) ? RDF(p2 + 64 * 16) : 0.0f, p2 && n2 == n && rd_ok(p2, (uint64_t)n * 16) ? RDF(p2 + 64 * 16 + 4) : 0.0f,
             f[0], p2 && n2 == n && rd_ok(p2, 16) ? RDF(p2) : 0.0f, f[400], p2 && n2 == n && rd_ok(p2, (uint64_t)n * 16) ? RDF(p2 + 100 * 16) : 0.0f); }
    if (dbg >= 4) for (uint32_t i = 0; i < n; i += (dbg >= 5 ? 1 : 8)) printf(" %u:%.1f,%.1f,%.1f,%.2f", i, f[4 * i], f[4 * i + 1], f[4 * i + 2], f[4 * i + 3]);
    printf("\n");
}
/* called by the 60 fps code in the extra frame's RenderPrep right after the object interpolation (B = what it shows) */
void lbp3_mouse_extra_shown(void) {
    if (off) return;
    ring_extra_shown();
    tt_extra(); /* lbp3: B1-CREATE TETHER */
    tt_log("Es");
    rgd_phase = 1;
    ring_dbg("Es");
}
float lbp3_60fps_extra_t(void); /* runtime_lbp3_60fps.c, F94 */
void lbp3_mouse_extra(int begin) {
    if (off) return;
    ring_dbg(begin ? "Eb" : "Ee");
    tt_log(begin ? "Eb" : "Ee");
    if (begin) rgd_arm('E', 1); /* F62e diagnostics: armed until the real frame starts */
    if (begin) {
        xf.mod = 0;
        xf_npts = 0;
        if (xf.valid && brush60) {
        { /* the cursor point set (brush outline / box / tether, F62: [set+0x20] vec4 x count +0x28), built once per pass
               * from the step's state: the extra frame draws every point at the midpoint of its last and new position */
                const uint64_t set = lbp3_mouse_cursor_set;
                    if (set && rd_ok(set + 0x20, 0x10)) {
                    const uint64_t pts = RD64(set + 0x20);
                    const uint32_t n = RD32(set + 0x28);
                    if (n && n <= 1024 && rd_ok(pts, (uint64_t)n * 16)) {
                        float *pt = (float *)(uintptr_t)pts;
                        memcpy(xf_pts, pt, (size_t)n * 16);
                        /* at this point the set still holds what the last real frame drew (its spu job copies the points
                         * built from the brush during the real draw): move it forward by half of the brush's step */
                        const float *bq = xf.pop && rd_ok(xf.pop + 0x200, 8) ? (const float *)(uintptr_t)(xf.pop + 0x200) : NULL;
                        const float ht = lbp3_60fps_extra_t(); /* lbp3: F94 */
                        const float hx = bq ? ht * (bq[0] - xf.pre[0]) : 0.0f, hy = bq ? ht * (bq[1] - xf.pre[1]) : 0.0f;
                        if (fabsf(hx) < 1500.0f && fabsf(hy) < 1500.0f && (hx != 0.0f || hy != 0.0f))
                            for (uint32_t i = 0; i < n; ++i) { pt[4 * i] += hx; pt[4 * i + 1] += hy; }
                        memcpy(xf_prev, xf_pts, (size_t)n * 16); xf_nprev = n; xf_prev_at = pts;
                        xf_npts = n; xf_pts_at = pts;
                    }
                }
            }
        }
        if (!xf_ready()) return;
        const float *q = (const float *)(uintptr_t)(xf.pop + 0x200);
        if (dbg >= 3) { /* F62c: per pass, x of every cursor copy (pre = +0x200 before the step) */
            printf("XFLOG pre %.1f %.1f", xf.pre[0], xf.pre[1]);
            for (int i = 0; i < 7; ++i) printf(" %x:%.1f,%.1f", xf_copies[i], ((const float *)(uintptr_t)(xf.pop + xf_copies[i]))[0], ((const float *)(uintptr_t)(xf.pop + xf_copies[i]))[1]);
            const uint64_t bc = cursor_controller(xf.pop);
            const uint64_t bt = bc && rd_ok(bc + 0x170, 8) ? RD64(bc + 0x170) : 0;
            const uint64_t bp = bt && rd_ok(bt + 0x40, 8) ? RD64(bt + 0x40) : 0;
            if (bc && rd_ok(bc + 0x280, 8)) printf(" ctl280:%.1f", *(const float *)(uintptr_t)(bc + 0x280));
            if (bp && rd_ok(bp + 0x110, 16))
                for (int i = 0; i < 4; ++i) printf(" b%x:%.1f", xf_brush_rows[i], *(const float *)(uintptr_t)(bp + xf_brush_rows[i]));
            printf("\n");
        }
        float d[2];
        if (xf.smooth) {
            const float sn[2] = {0.5f * (q[0] + xf.b1[0]), 0.5f * (q[1] + xf.b1[1])};
            const float sp[2] = {0.5f * (xf.b1[0] + xf.b2[0]), 0.5f * (xf.b1[1] + xf.b2[1])};
            const float ht = lbp3_60fps_extra_t(); /* lbp3: F94 */
            d[0] = sp[0] + ht * (sn[0] - sp[0]) - q[0]; d[1] = sp[1] + ht * (sn[1] - sp[1]) - q[1];
        } else {
            const float ht = 1.0f - lbp3_60fps_extra_t(); /* lbp3: F94 */
            d[0] = ht * (xf.pre[0] - q[0]); d[1] = ht * (xf.pre[1] - q[1]);
        }
        if (d[0] == 0.0f && d[1] == 0.0f) return;
        xf_shift(d);
        ++ms.extra_mods;
    } else {
        ring_extra_end();
        xf_restore();
        if (xf_npts) {
            float *pt = (float *)(uintptr_t)xf_pts_at;
            memcpy(pt, xf_pts, (size_t)xf_npts * 16);
            xf_npts = 0;
        }
    }
}
void lbp3_mouse_real(int begin) {
    if (off) return;
    if (!begin) ring_dbg("Re"); /* the job's copy (shifted) */
    if (begin) { rgd_arm('E', 0); rgd_arm('R', 1); } else rgd_arm('R', 0); /* F62e diagnostics */
    ring_real(begin);
    tt_real(begin); /* lbp3: B1-CREATE TETHER (after RING60: it owns the set when armed) */
    tt_log(begin ? "Rb" : "Re");
    if (begin) ring_dbg("Rb");
    if (begin) {
        xf.mod = 0;
        if (!xf.smooth || !xf_ready()) return;
        const float *q = (const float *)(uintptr_t)(xf.pop + 0x200);
        const float d[2] = {0.5f * (xf.b1[0] - q[0]), 0.5f * (xf.b1[1] - q[1])}; /* S(n) - B(n) */
        if (d[0] == 0.0f && d[1] == 0.0f) return;
        xf_shift(d);
        if (dbg >= 2) printf("MOUSEXF real d %.1f %.1f moved %x brush %x\n", d[0], d[1], xf.moved, xf.bmoved);
    } else {
        xf_restore();
        xf.valid = 0; /* once per pass */
    }
}

void lbp3_mouse_before_sim(unsigned char *image, uint64_t game) {
    (void)game;
    img = image;
    if (off < 0) {
        const char *e = getenv("LBP3_MOUSE");
        off = e && *e == '0';
        { /* lbppc: the mouse writes the cursor into this PC's game only, which could put lockstep co-op out of step.
           * Online too since 0.2.0-beta1 (Ethan); LBPPC_MOUSE_ONLINE=0 or LBPPC_MOUSE_FREECAM_OFFLINE_ONLY=1 keep it
           * offline only. */
            const char *npid = getenv("BB_SHADNET_NPID"), *flag = getenv("BB_ONLINE"), *deny = getenv("LBPPC_MOUSE_ONLINE");
            const char *offline_only = getenv("LBPPC_MOUSE_FREECAM_OFFLINE_ONLY");
            session_online = (npid && *npid) || (flag && flag[0] == '1');
            if (!off && session_online && ((deny && deny[0] == '0') || (offline_only && offline_only[0] == '1'))) {
                off = 1;
                printf("LBP3: MOUSE offline only (LBPPC_MOUSE_ONLINE=0 or LBPPC_MOUSE_FREECAM_OFFLINE_ONLY=1)\n");
            } else if (!off && session_online) {
                printf("LBP3: MOUSE online too (new: co-op could go out of step; LBPPC_MOUSE_ONLINE=0 turns it off)\n");
            }
        }
        e = getenv("LBP3_MOUSEDBG");
        dbg = e ? atoi(e) : 0;
        e = getenv("LBP3_MOUSE_ANYMODE"); /* diagnostics: move the cursor in every poppet mode */
        any_mode = e && *e == '1';
        e = getenv("LBP3_60FPS_RING60");
        if (e && *e) ring60 = atoi(e);
        e = getenv("LBP3_B1CREATE_TETHER"); /* lbp3: B1-CREATE */
        tt_on = !(e && *e == '0');
        e = getenv("LBP3_B1CREATE_TETHDBG");
        tt_dbg = e && *e == '1';
        printf("LBP3: B1-CREATE TETHER %s: Popit cursor line follows the cursor every present (LBP3_B1CREATE_TETHER=0 off)\n", tt_on ? "on" : "off");
        e = getenv("LBP3_60FPS_RINGPREV"); /* lbp3: F99 */
        if (e && *e) ring_prev = *e != '0';
        e = getenv("LBP3_MOUSE_BRUSH60"); /* experiment (off): brush outline / brush thing at the half step */
        brush60 = e && *e == '1';
        e = getenv("LBP3_MOUSE_HOLDSTICK");
        hold_stick = e && *e == '1';
        e = getenv("LBP3_MOUSE_HOLDDIRECT"); /* diagnostics: write the held-thing target (the game undoes it) */
        hold_direct = e && *e == '1';
        printf("LBP3: MOUSE (R18) %s: Popit cursor follows the mouse in Create (F1 > Controllers)\n", off ? "off" : "on");
    }
    if (off) return;
    tt_restore(); /* lbp3: B1-CREATE TETHER: the game's points back before #9's rope step */
    if (tt_dbg) printf("TETH S %.2f pass %u\n", ms_now(), rg.pass + 1);
    if (ring_prev && r6.prev_mod && r6.prev && lbp3_mouse_cursor_set && rd_ok(lbp3_mouse_cursor_set + 0x10, 8) && RD64(lbp3_mouse_cursor_set + 0x10) == r6.prev && rd_ok(r6.prev, RING_N * 16)) { memcpy((void *)(uintptr_t)r6.prev, r6.prev_saved, sizeof(r6.prev_saved)); r6.prev_mod = 0; } else if (ring_prev) r6.prev_mod = 0; /* lbp3: F99 RINGPREV: the rope step (#9) reads its own previous points */
    ++ms.steps;
    vo.valid = 0; /* the velocity override is set again below for this pass only */
    Lbp3MouseInput in;
    memset(&in, 0, sizeof(in));
    lbp3gpu_mouse_poll(&in);
    const uint64_t world = RD64(image + D_WORLD);
    int mode = -1, sub = -1;
    uint64_t thing = 0, pop = 0, keyed = 0, maybe = 0;
    if (world && rd_ok(world, 8)) {
        find_own_player(world);
        thing = ((ThingFn)(uintptr_t)(image + G_PLAYER_THING))(world, own_player);
        if (thing) {
            mode = ((ModeFn)(uintptr_t)(image + G_POPPET_MODE))(own_player);
            sub = ((ModeFn)(uintptr_t)(image + G_POPPET_SUBMODE))(own_player);
            pop = poppet_of_thing(thing);
            keyed = 2;
            if (!pop || !sane_poppet(pop)) { maybe = pop; pop = poppet_for(thing, &keyed); }
        }
    }
    ++rg.pass;
    { static double last; const double t = ms_now();
      if (t - last > 5000.0) { last = t;
          if (r6.n_real || r6.n_extra || r6.n_skip) printf("LBP3: RING60 (F62d): brush ring / tether moved in %u real and %u extra frames, %u real frames without the job copy (5 s)\n", r6.n_real, r6.n_extra, r6.n_skip);
          r6.n_real = r6.n_extra = r6.n_skip = 0;
          if (tt.n_real || tt.n_extra || tt.n_cut || tt.n_kept) printf("LBP3: B1-CREATE TETHER: cursor line blended in %u real and %u extra frames, cut %u, left (written by the game) %u, restored %u (5 s)\n", tt.n_real, tt.n_extra, tt.n_cut, tt.n_kept, tt.n_restored);
          tt.n_real = tt.n_extra = tt.n_cut = tt.n_kept = tt.n_restored = 0; } }
    rg.bp = 0; /* RING60: the brush / held thing's PPos (held-thing controller +0x170 -> thing +0x40) */
    if (mode == 1 && pop) {
        const uint64_t bc = cursor_controller(pop);
        const uint64_t bt = bc && rd_ok(bc + 0x170, 8) ? RD64(bc + 0x170) : 0;
        const uint64_t bp = bt && rd_ok(bt + 0x40, 8) ? RD64(bt + 0x40) : 0;
        if (bp && rd_ok(bp + 0x110, 16)) rg.bp = bp;
    }
    { /* F62f: the material brush thing's PPos while drawing / holding a material (brush outline poppet+0xd40, count +0xd48) */
        uint64_t b = 0;
        if (rg.bp && pop && rd_ok(pop + 0xd40, 16)) { const uint32_t bn = RD32(pop + 0xd48); if (bn >= 3 && bn <= 256 && rd_ok(RD64(pop + 0xd40), 16)) b = rg.bp; }
        lbp3_mouse_brush_ppos = b;
    }
    if (rg.bp) { const float ax = RDF(rg.bp + 0x90); rg.moving = fabsf(ax - rg.last_ax) > 0.5f ? 4 : rg.moving - 1; rg.last_ax = ax; }
    else rg.moving = 0;
    const uint64_t cam = RD64(image + D_RENDER_CAMERA);
    float *pos = pop && rd_ok(pop + POPPET_POS, 16) ? (float *)(uintptr_t)(pop + POPPET_POS) : NULL;
    if (pos && !finite4(pos)) pos = NULL;
    const int active = in.enabled && !in.captured && in.focus;
    /* Popit cursor out: poppet mode 2 (empty cursor) or 1 (holding something to place); 0 = no Popit, 3 = Popit
     * menu open (measured in a Create level, see R18). */
    const int cursor = active && pos && (any_mode ? mode > 0 : mode == 1 || mode == 2);
    lbp3gpu_mouse_want_relative(cursor);
    if (dbg && ms_now() - ms.log_ms > 500) {
        ms.log_ms = ms_now();
        printf("MOUSEDBG player %d of %d%s mode %d sub %d thing %llx keyed %d (part poppet %llx) poppet %llx pos %.1f %.1f %.1f in en %d cap %d inside %d focus %d rel %d "
               "uv %.3f %.3f btn %x steps %u moved %u writes %u lost %u\n", own_player, players_here, shared ? " shared" : "", mode, sub, (unsigned long long)thing, (int)keyed, (unsigned long long)maybe, (unsigned long long)pop,
               pos ? pos[0] : 0.0f, pos ? pos[1] : 0.0f, pos ? pos[2] : 0.0f, in.enabled, in.captured, in.inside, in.focus,
               in.relative, in.u, in.v, in.buttons, ms.steps, ms.moved, ms.writes, ms.lost);
    }
    if (mode != ms.last_mode || sub != ms.last_sub) {
        if (dbg) printf("MOUSEDBG mode %d -> %d, sub %d -> %d\n", ms.last_mode, mode, ms.last_sub, sub);
        ms.last_mode = mode; ms.last_sub = sub;
    }
    /* Buttons: only while the player has an open poppet (Create / Popit), never in menus elsewhere. */
    uint32_t pad = 0;
    if (active && in.buttons_enabled && mode > 0) {
        pad = buttons_from(&in);
        if (in.wheel != 0.0f && !ms.wheel_left) {
            ms.wheel_left = (int)fminf(fabsf(in.wheel) + 0.5f, 8.0f);
            ms.wheel_dir = in.wheel > 0 ? 1 : -1;
            ms.wheel_phase = 0;
        }
        if (ms.wheel_left) { /* one d-pad press per notch: 2 steps held, 2 steps released */
            if (ms.wheel_phase < 2) pad |= ms.wheel_dir > 0 ? PS_UP : PS_DOWN;
            if (++ms.wheel_phase == 4) { ms.wheel_phase = 0; --ms.wheel_left; }
        }
    } else {
        ms.wheel_left = 0;
    }
    if (dbg && pad != runtime_mouse_pad_buttons) printf("MOUSEDBG pad %x (mouse %x, mode %d)\n", pad, in.buttons, mode);
    runtime_mouse_pad_buttons = pad;
    if (!cursor || !rd_ok(cam + 0x20, 0x140)) { if (runtime_mouse_stick_active || ms.have_target) touch_release(); xf.valid = 0; return; }
    const float *vp = (const float *)(uintptr_t)(cam + 0x20), *inv = (const float *)(uintptr_t)(cam + 0x120);
    if (rd_ok(pop + 0xa10, 8)) { /* what the real frame showed: the extra frame starts from here (R18b) */
        if (xf.pop != pop) { xf.b1[0] = xf.b1[1] = NAN; }
        xf.pop = pop; xf.pre[0] = *(const float *)(uintptr_t)(pop + 0x200); xf.pre[1] = *(const float *)(uintptr_t)(pop + 0x204);
        if (!isfinite(xf.b1[0])) { xf.b1[0] = xf.pre[0]; xf.b1[1] = xf.pre[1]; }
        xf.b2[0] = xf.b1[0]; xf.b2[1] = xf.b1[1]; xf.b1[0] = xf.pre[0]; xf.b1[1] = xf.pre[1]; /* B(n-2), B(n-1) */
        xf.smooth = 0;
        xf.brush = 0;
        if (brush60 && (in.buttons & 1)) { /* drawing material: the brush thing = held-thing controller +0x170 -> PPos (+0x40) */
            const uint64_t bc = cursor_controller(pop);
            const uint64_t bt = bc && rd_ok(bc + 0x170, 8) ? RD64(bc + 0x170) : 0;
            const uint64_t bp = bt && rd_ok(bt + 0x40, 8) ? RD64(bt + 0x40) : 0;
            if (bp && rd_ok(bp + 0x110, 16)) xf.brush = bp;
        }
        xf.valid = isfinite(xf.pre[0]) && isfinite(xf.pre[1]);
    }
    const float p[4] = {pos[0], pos[1], pos[2], 1.0f};
    float c[4];
    xform(vp, p, c);
    if (dbg >= 2 && ms.track > 0 && c[3] > 1e-6f) { /* where the cursor is on screen in the steps after a move */
        --ms.track; if (ms.track % 4) goto no_track;
        printf("MOUSEDBG track ndc %.3f %.3f pos %.1f %.1f (target %.1f %.1f)\n", c[0] / c[3], c[1] / c[3], pos[0], pos[1], ms.tx, ms.ty);
    }
    no_track:;
    { /* LBP3_MOUSEDUMP=<file>: once, 2 s into mode 1, the poppet (0x3000 bytes) and 0x200 bytes behind each of its
       * pointers, to find the brush shape by comparing runs (R18f diagnostics) */
        static const char *dump_path; static int dump_done, dump_init; static unsigned mode1_steps;
        if (!dump_init) { dump_init = 1; dump_path = getenv("LBP3_MOUSEDUMP"); }
        mode1_steps = mode == 1 ? mode1_steps + 1 : 0;
        if (dump_path && !dump_done && mode1_steps == 60) {
            FILE *df = fopen(dump_path, "wb");
            if (df) {
                dump_done = 1;
                for (uint64_t o = 0; o < 0x3000; o += 8) {
                    const uint64_t q = rd_ok(pop + o, 8) ? RD64(pop + o) : 0;
                    fwrite(&q, 8, 1, df);
                }
                for (uint64_t o = 0; o < 0x3000; o += 8) {
                    if (!rd_ok(pop + o, 8)) break;
                    const uint64_t q = RD64(pop + o);
                    if (q < 0x1000000000ull || q > 0xfc00000000ull || (q & 7) || !rd_ok(q, 0x200)) continue;
                    uint32_t hdr[2] = {(uint32_t)o, 0x200};
                    fwrite(hdr, 4, 2, df);
                    fwrite((const void *)(uintptr_t)q, 1, 0x200, df);
                }
                fclose(df);
                printf("MOUSEDUMP written %s\n", dump_path);
            }
        }
    }
    if (dbg >= 4) printf("MOUSEPOS step %u mode %d pos %.2f %.2f ndc %.4f %.4f vcalls %u\n", ms.steps, mode, pos[0], pos[1], c[0] / c[3], c[1] / c[3], vo.calls);
    if (dbg == 5 && mode == 1) { /* R18f: poppet floats near the cursor that changed since the last pass */
        static float prevp[0x3000 / 4]; static uint64_t prev_pop;
        if (prev_pop == pop && rd_ok(pop, 0x3000)) {
            int n = 0;
            for (uint32_t o = 0; o < 0x3000 && n < 40; o += 4) {
                const float v = *(const float *)(uintptr_t)(pop + o);
                if (v != prevp[o / 4] && isfinite(v) && (fabsf(v - pos[0]) < 3000.0f || fabsf(v - pos[1]) < 3000.0f) && fabsf(v) > 100.0f) {
                    printf("MOUSECHG step %u +%x %.2f -> %.2f\n", ms.steps, o, prevp[o / 4], v); ++n;
                }
            }
        }
        if (rd_ok(pop, 0x3000)) memcpy(prevp, (const void *)(uintptr_t)pop, 0x3000);
        prev_pop = pop;
    }
    if (dbg >= 3 && mode == 1 && ms.scans < 3 && ms.steps % 90 == 0) { /* where else does the poppet keep the cursor x? */
        ++ms.scans;
        const float x0 = pos[0];
        printf("MOUSESCAN poppet %llx x %.2f y %.2f\n", (unsigned long long)pop, pos[0], pos[1]);
        {
            const uint64_t ctl = cursor_controller(pop);
            if (ctl) {
                __m128 v = ((CtlPosFn)(uintptr_t)RD64(RD64(ctl) + 0xf0))(ctl);
                float f[4]; _mm_storeu_ps(f, v);
                printf("MOUSESCAN controller %llx vtbl %llx pos %.2f %.2f %.2f\n", (unsigned long long)ctl,
                       (unsigned long long)(RD64(ctl) - (uint64_t)(uintptr_t)image), f[0], f[1], f[2]);
                for (uint64_t o = 0; o < 0x1000; o += 4) {
                    if (!rd_ok(ctl + o, 4)) break;
                    const float w = *(const float *)(uintptr_t)(ctl + o);
                    if (fabsf(w - f[0]) < 64.0f) printf("MOUSESCAN ctl +%llx %.2f %.2f %.2f\n", (unsigned long long)o, w,
                                                        *(const float *)(uintptr_t)(ctl + o + 4), *(const float *)(uintptr_t)(ctl + o + 8));
                }
                /* the held thing (poppet+0x2820) and everything it and the controller point to (2 levels) */
                const uint64_t roots[2] = {RD64(pop + 0x2820), ctl};
                for (int r = 0; r < 2; ++r) {
                    const uint64_t t = roots[r];
                    if (!rd_ok(t, 0x200)) continue;
                    for (uint64_t o = 0; o < 0x200; o += 8) {
                        const uint64_t q = RD64(t + o);
                        if (q < 0x1000000000ull || q > 0xfc00000000ull || (q & 15) || !rd_ok(q, 0x400)) continue;
                        for (uint64_t k = 0; k < 0x400; k += 16) {
                            const float *w = (const float *)(uintptr_t)(q + k);
                            if (fabsf(w[0] - f[0]) < 600.0f && fabsf(w[1] - f[1]) < 600.0f && fabsf(w[2] - f[2]) < 400.0f)
                                printf("MOUSESCAN held r%d [+%llx]=%llx +%llx %.2f %.2f %.2f %.2f\n", r, (unsigned long long)o,
                                       (unsigned long long)q, (unsigned long long)k, w[0], w[1], w[2], w[3]);
                        }
                        for (uint64_t o2 = 0; o2 < 0x100; o2 += 8) {
                            const uint64_t q2 = RD64(q + o2);
                            if (q2 < 0x1000000000ull || q2 > 0xfc00000000ull || (q2 & 15) || !rd_ok(q2, 0x200)) continue;
                            for (uint64_t k = 0; k < 0x200; k += 16) {
                                const float *w = (const float *)(uintptr_t)(q2 + k);
                                if (fabsf(w[0] - f[0]) < 600.0f && fabsf(w[1] - f[1]) < 600.0f && fabsf(w[2] - f[2]) < 400.0f)
                                    printf("MOUSESCAN held r%d [+%llx]+%llx=%llx +%llx %.2f %.2f %.2f %.2f\n", r, (unsigned long long)o,
                                           (unsigned long long)o2, (unsigned long long)q2, (unsigned long long)k, w[0], w[1], w[2], w[3]);
                            }
                        }
                    }
                }
            }
        }
        for (uint64_t o = 0; o < 0x4000; o += 4) {
            if (!rd_ok(pop + o, 4)) break;
            const float v = *(const float *)(uintptr_t)(pop + o);
            if (fabsf(v - x0) < 64.0f) printf("MOUSESCAN +%llx %.2f %.2f\n", (unsigned long long)o, v, *(const float *)(uintptr_t)(pop + o + 4));
        }
        for (uint64_t o = 0; o < 0x2000; o += 8) { /* one level of pointers */
            const uint64_t q = RD64(pop + o);
            if (q < 0x1000000000ull || q > 0xfc00000000ull || (q & 7) || !rd_ok(q, 0x800)) continue;
            for (uint64_t k = 0; k < 0x800; k += 4) {
                if (!rd_ok(q + k, 4)) break;
                const float v = *(const float *)(uintptr_t)(q + k);
                if (fabsf(v - x0) < 64.0f) printf("MOUSESCAN [+%llx]=%llx +%llx %.2f %.2f\n", (unsigned long long)o, (unsigned long long)q,
                                                  (unsigned long long)k, v, *(const float *)(uintptr_t)(q + k + 4));
            }
        }
    }
    if (c[3] <= 1e-6f) { ++ms.lost; touch_release(); return; }
    /* Mouse motion -> a world target on the cursor's plane (the cursor's screen point + the motion, unprojected). */
    if (in.du != 0.0f || in.dv != 0.0f) {
        const float speed = in.speed > 0.0f ? in.speed : 1.0f;
        float nx = c[0] / c[3] + 2.0f * in.du * speed, ny = c[1] / c[3] - 2.0f * in.dv * speed;
        nx = nx > 0.95f ? 0.95f : nx < -0.95f ? -0.95f : nx; /* keep the cursor on screen (the camera follows it) */
        ny = ny > 0.92f ? 0.92f : ny < -0.92f ? -0.92f : ny;
        float a[3], b[3];
        if (!unproject(inv, nx, ny, 0.0f, a) || !unproject(inv, nx, ny, 1.0f, b) || fabsf(b[2] - a[2]) < 1e-6f) { ++ms.lost; return; }
        const float t = (pos[2] - a[2]) / (b[2] - a[2]);
        const float x = a[0] + t * (b[0] - a[0]), y = a[1] + t * (b[1] - a[1]);
        if (!isfinite(x) || !isfinite(y) || fabsf(x - pos[0]) > 1e5f || fabsf(y - pos[1]) > 1e5f) { ++ms.lost; return; }
        ++ms.moved;
        if (dbg) printf("MOUSEDBG move mode %d d %.4f %.4f -> world %+.1f %+.1f (pos %.1f %.1f z %.1f)\n", mode, in.du, in.dv,
                        x - pos[0], y - pos[1], pos[0], pos[1], pos[2]);
        if (mode == 2) {
            if (ms.have_target) touch_release();
            /* Empty cursor: the poppet's own cursor point is the state; every copy of it moves by the same step
             * (found by scanning the poppet for the cursor x: +0x150 (79 u higher), +0x200, +0x460, +0xad0,
             * +0x2720, +0x27a0 and the matrix row +0xa10). Exact and immediate. */
            static const uint32_t copies[] = {0x150, 0x200, 0x460, 0xad0, 0x2720, 0x27a0, 0xa10};
            const float ox = pos[0], oy = pos[1], dx = x - ox, dy = y - oy;
            for (size_t i = 0; i < sizeof(copies) / sizeof(copies[0]); ++i) {
                if (!rd_ok(pop + copies[i], 8)) continue;
                float *q = (float *)(uintptr_t)(pop + copies[i]);
                if (fabsf(q[0] - ox) < 50.0f && fabsf(q[1] - oy) < 120.0f) { q[0] += dx; q[1] += dy; }
            }
            ++ms.writes; ms.track = 40;
            return;
        }
        /* Holding something (mode 1): the held-thing controller's target (ctl+0x280, mirrored at
         * [[ctl+0x160]+0x20]+0x110) is what the hold logic places the thing at (minus the grab offset); move it. */
        if (hold_direct && !shared) {
            const uint64_t ctl = cursor_controller(pop);
            float *t0 = ctl && rd_ok(ctl + 0x280, 16) ? (float *)(uintptr_t)(ctl + 0x280) : NULL;
            if (t0 && finite4(t0)) {
                const float dx = x - pos[0], dy = y - pos[1];
                const uint64_t m1 = RD64(ctl + 0x160);
                const uint64_t m2 = rd_ok(m1 + 0x20, 8) ? RD64(m1 + 0x20) : 0;
                float *t1 = m2 && rd_ok(m2 + 0x110, 16) ? (float *)(uintptr_t)(m2 + 0x110) : NULL;
                if (t1 && (t1[0] != t0[0] || t1[1] != t0[1])) t1 = NULL;
                t0[0] += dx; t0[1] += dy;
                if (t1) { t1[0] += dx; t1[1] += dy; }
                /* the held thing's position (PPos at [[ctl+0x170]+0x40]: world/render matrix rows +0x50 +0x90 +0xd0 +0x110) */
                const uint64_t th = RD64(ctl + 0x170);
                const uint64_t pp = rd_ok(th + 0x40, 8) ? RD64(th + 0x40) : 0;
                unsigned rows = 0;
                if (pp && rd_ok(pp + 0x110, 16)) {
                    const float *r0 = (const float *)(uintptr_t)(pp + 0x50);
                    for (uint32_t o = 0x50; o <= 0x110; o += 0x40) {
                        float *r = (float *)(uintptr_t)(pp + o);
                        if (fabsf(r[0] - r0[0]) < 1.0f && fabsf(r[1] - r0[1]) < 1.0f && r[3] == 1.0f) { r[0] += dx; r[1] += dy; rows |= 1u << (o >> 6); }
                    }
                }
                if (dbg) printf("MOUSEDBG hold thing %llx ppos %llx rows %x\n", (unsigned long long)th, (unsigned long long)pp, rows);
                for (int i = 0; i < 7; ++i) { /* the cursor point copies, as in mode 2 */
                    if (!rd_ok(pop + xf_copies[i], 8)) continue;
                    float *c = (float *)(uintptr_t)(pop + xf_copies[i]);
                    if (fabsf(c[0] - pos[0]) < 50.0f && fabsf(c[1] - pos[1]) < 120.0f) { c[0] += dx; c[1] += dy; }
                }
                ms.track = 40;
                ++ms.writes;
                if (dbg) printf("MOUSEDBG hold target %+.1f %+.1f mirror %d\n", dx, dy, t1 != NULL);
                return;
            }
        }
        if (!ms.have_target) { ms.tx = pos[0]; ms.ty = pos[1]; ms.have_target = 1; }
        ms.best = 1e9f; ms.stall = 0;
        ms.tx += x - pos[0];
        ms.sdx += x - pos[0]; ms.sdy += y - pos[1]; /* this pass's mouse motion in world units */
        ms.ty += y - pos[1];
        ms.idle = 0;
        ms.adapted = 0;
    } else {
        ++ms.idle;
    }
    if (!ms.have_target) return;
    if (ms.idle > 150) { touch_release(); return; } /* settled (or stuck at the edge of the level): lift */
    float wpn[2] = {1.0f, 1.0f}; /* world units per NDC unit on the cursor's plane */
    {
        const float cx = c[0] / c[3], cy = c[1] / c[3];
        float a[3], b[3], q[3][2];
        const float off[3][2] = {{0.0f, 0.0f}, {0.1f, 0.0f}, {0.0f, 0.1f}};
        for (int k = 0; k < 3; ++k) {
            if (!unproject(inv, cx + off[k][0], cy + off[k][1], 0.0f, a) || !unproject(inv, cx + off[k][0], cy + off[k][1], 1.0f, b) ||
                fabsf(b[2] - a[2]) < 1e-6f) { touch_release(); return; }
            const float t = (pos[2] - a[2]) / (b[2] - a[2]);
            q[k][0] = a[0] + t * (b[0] - a[0]);
            q[k][1] = a[1] + t * (b[1] - a[1]);
        }
        wpn[0] = (q[1][0] - q[0][0]) / 0.1f;
        wpn[1] = (q[2][1] - q[0][1]) / 0.1f;
        if (!isfinite(wpn[0]) || !isfinite(wpn[1]) || fabsf(wpn[0]) < 1e-3f || fabsf(wpn[1]) < 1e-3f) { touch_release(); return; }
    }
    if (hold_stick || shared) { stick_drive(pos, wpn); return; } /* round-3 behaviour (LBP3_MOUSE_HOLDSTICK=1); online, see shared */
    float cpos[4] = {pos[0], pos[1], pos[2], 1.0f};
    {   /* while drawing, +0x200 alternates with the stroke anchor between passes: the held-thing controller's point
         * (what 0x6ec010 takes the cursor from) is the brush itself */
        const uint64_t ctl = cursor_controller(pop);
        if (ctl) {
            __m128 cv = ((CtlPosFn)(uintptr_t)RD64(RD64(ctl) + 0xf0))(ctl);
            float cf[4]; _mm_storeu_ps(cf, cv);
            if (dbg >= 4) printf("MOUSEPOS ctl %.2f %.2f (cursor %.2f %.2f)\n", cf[0], cf[1], pos[0], pos[1]);
            if (isfinite(cf[0]) && isfinite(cf[1]) && fabsf(cf[0] - pos[0]) < 5000.0f && fabsf(cf[1] - pos[1]) < 5000.0f) {
                cpos[0] = cf[0]; cpos[1] = cf[1];
            }
        }
    }
    pos = cpos;
    /* R18f drawing (Cross held). The brush kind comes from the game: the brush outline (poppet+0xd40 -> vec4 vertices,
     * count at +0xd48; square = 4 axis-aligned corners). Square: drawn along one axis by the game (the reading stops on the
     * other), so the drag follows the general mouse direction on one axis and switches axis when the other dominates.
     * Other shapes: the game moves the brush every other pass (stick too), so they get a steady stick-like velocity. */
    const int drawing = (in.buttons & 1) != 0;
    const float mdx = ms.sdx, mdy = ms.sdy; /* this pass's mouse motion (world) */
    ms.sdx = ms.sdy = 0.0f;
    if (drawing && !ms.drawing) { /* drag start */
        ms.drawing = 1; ms.lock = 0; ms.lock_sw = 0; ms.wpos = 0;
        memset(ms.win, 0, sizeof(ms.win));
        ms.lgx = pos[0]; ms.lgy = pos[1]; ms.tx = pos[0]; ms.ty = pos[1]; ms.dpx = ms.dpy = 0.0f;
    } else if (!drawing && ms.drawing) { /* drag end: continue from where the cursor really is */
        ms.drawing = 0; ms.tx = pos[0]; ms.ty = pos[1];
    }
    if (ms.drawing) {
        const int square = square_brush(pop);
        float want[2] = {0.0f, 0.0f};
        if (square) {
            /* the game draws the square along one axis only: follow the general mouse direction (last 5 passes) on one
             * axis, switching when the other axis clearly dominates for 3 passes (a controller drag that turns) */
            ms.win[ms.wpos][0] = mdx; ms.win[ms.wpos][1] = mdy; ms.wpos = (ms.wpos + 1) % 5;
            float wx = 0.0f, wy = 0.0f;
            for (int i = 0; i < 5; ++i) { wx += ms.win[i][0]; wy += ms.win[i][1]; }
            const int dom = fabsf(wx) >= fabsf(wy) ? 1 : 2;
            const float wd = dom == 1 ? fabsf(wx) : fabsf(wy), wo = dom == 1 ? fabsf(wy) : fabsf(wx);
            if (!ms.lock) {
                if (wd > 8.0f) { ms.lock = dom; ms.lgx = pos[0]; ms.lgy = pos[1]; ms.lgx += dom == 1 ? wx : 0.0f; ms.lgy += dom == 2 ? wy : 0.0f; }
            } else {
                if (dom != ms.lock && wd > 8.0f && wd > 1.5f * wo) { if (++ms.lock_sw >= 3) { ms.lock = dom; ms.lock_sw = 0; ms.lgx = pos[0]; ms.lgy = pos[1]; } }
                else ms.lock_sw = 0;
                if (ms.lock == 1) ms.lgx += mdx; else ms.lgy += mdy;
            }
            if (mdx == 0.0f && mdy == 0.0f) { ms.lgx = pos[0]; ms.lgy = pos[1]; } /* mouse stopped: stay where it is */
            else if (ms.lock == 1) want[0] = ms.lgx - pos[0];
            else if (ms.lock == 2) want[1] = ms.lgy - pos[1];
        } else {
            /* blended shapes: the game moves this brush on every other pass by 61 x v (15 Hz, the same with a stick), so a
             * steady stick-like velocity covering the last two passes of mouse motion. When the mouse has rested for two
             * passes nothing is commanded and the path restarts from the brush (no pull: the reading lags / alternates, a
             * pull made it wander) */
            const int resting = mdx == 0.0f && mdy == 0.0f && ms.dpx == 0.0f && ms.dpy == 0.0f;
            if (resting) { ms.tx = pos[0]; ms.ty = pos[1]; }
            else { want[0] = mdx + ms.dpx; want[1] = mdy + ms.dpy; ms.tx += mdx; ms.ty += mdy; }
        }
        ms.dpx = mdx; ms.dpy = mdy;
        vo.want[0] = fabsf(want[0]) < 0.5f ? 0.0f : want[0]; vo.want[1] = fabsf(want[1]) < 0.5f ? 0.0f : want[1];
        vo.valid = vo.want[0] != 0.0f || vo.want[1] != 0.0f; vo.active = 1; vo.sent = 0;
        ms.idle = 0;
        if (dbg >= 2) printf("MOUSEDBG draw %s read %.1f %.1f mouse %.1f %.1f want %.1f %.1f lock %d\n", square ? "square" : "blend", pos[0], pos[1],
                             mdx, mdy, vo.want[0], vo.want[1], ms.lock);
        return;
    }
    /* learn world units per velocity unit from what the last override did (applied within the same step) */
    if (vo.sent) {
        for (int a = 0; a < 2; ++a) if (fabsf(vo.v[a]) > 0.1f) {
            const float k = (pos[a] - vo.last[a]) / vo.v[a];
            if (k > 5.0f && k < 2000.0f) vo.scale[a] = 0.5f * vo.scale[a] + 0.5f * k;
        }
        vo.sent = 0;
    }
    vo.last[0] = pos[0]; vo.last[1] = pos[1];
    ms.sdx = ms.sdy = 0.0f;
    if (ms.idle >= 2) { ms.tx = pos[0]; ms.ty = pos[1]; } /* mouse stopped two passes ago: the held thing stays put */
    const float ex = ms.tx - pos[0], ey = ms.ty - pos[1];
    /* the held thing bobs / snaps by a few units on its own: no corrections below 4 units (no back-and-forth) */
    if (fabsf(ex) < 4.0f && fabsf(ey) < 4.0f) { vo.valid = 0; if (ms.idle > 3) { vo.active = 0; touch_release(); } return; }
    vo.want[0] = fabsf(ex) < 4.0f ? 0.0f : ex; vo.want[1] = fabsf(ey) < 4.0f ? 0.0f : ey;
    vo.valid = 1; vo.active = 1;
    if (dbg >= 2) printf("MOUSEDBG vel want %.1f %.1f scale %.1f %.1f\n", ex, ey, vo.scale[0], vo.scale[1]);
}

/* R18d: the Popit cursor velocity 0x4ba440(obj, mask, submode, &kind) -> xmm0 (stick x speed, per poppet sub-mode),
 * called from 0x4b61b0 / 0x4b61eb / 0x5725ed (retargeted in runtime_lbp3_60fps.c). */
typedef __m128 (ABI *VelFn)(uint64_t obj, uint32_t mask, int submode, int *kind);
ABI __m128 lbp3_mouse_vel_hook(uint64_t obj, uint32_t mask, int submode, int *kind) {
    __m128 r = ((VelFn)(uintptr_t)(img + 0x4ba440))(obj, mask, submode, kind);
    float f[4];
    _mm_storeu_ps(f, r);
    ++vo.calls;
    if (dbg >= 4 && vo.active && mask != 2) printf("MOUSEVEL other mask %x sub %d v %.3f %.3f\n", mask, submode, f[0], f[1]);
    if (vo.active && mask == 2) { /* the held thing's cursor motion: exactly the rest of the way to the mouse target */
        float o[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        if (vo.valid) {
            o[0] = vo.want[0] / vo.scale[0]; o[1] = vo.want[1] / vo.scale[1];
            vo.v[0] = o[0]; vo.v[1] = o[1]; vo.sent = 1; vo.valid = 0; ++vo.overrides; /* the first (sub-mode 6) call integrates it */
        }
        if (kind) *kind = 2;
        if (dbg >= 4) printf("MOUSEVEL override step %u sub %d game %.3f %.3f -> %.3f %.3f\n", ms.steps, submode, f[0], f[1], o[0], o[1]);
        return _mm_loadu_ps(o);
    }
    if (dbg >= 4 && (f[0] != 0.0f || f[1] != 0.0f || f[2] != 0.0f))
        printf("MOUSEVEL step %u obj %llx mask %x sub %d kind %d v %.4f %.4f %.4f %.4f ret %p\n", ms.steps, (unsigned long long)obj, mask,
               submode, kind ? *kind : -1, f[0], f[1], f[2], f[3], __builtin_return_address(0));
    return r;
}
void lbp3_mouse_init(unsigned char *image) { img = image; }
#endif /* _WIN32 */
