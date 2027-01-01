/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The shade behind the pages of the Pod computer (Community, a level's More page) on a screen that isn't 16:9.
 *
 * The pages stand in the Pod's 3D world. The shade behind them is drawn with four corners placed in front of the camera
 * (0x67dad0, called only by the scripts' drawing of a rectangle in two colours, 0x83d3a0) so that it just covers a 16:9
 * screen, and four fainter ones at that screen's edges: on a wider screen they stopped short of the sides with a hard
 * edge, on a narrower one of the top and bottom. Here their corners are moved apart, sideways or up and down as the
 * camera sees it, by as much as the screen's shape differs from 16:9. Only while the Pod's own things are drawn, and only
 * what reaches an edge of the 16:9 picture: nothing else the game draws comes this way. At 16:9 none of this is installed.
 * LBPPC_POD_SHADE_FIX=0 turns it off. */
#include "runtime.h"
#include <emmintrin.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    D_CAMERA = 0x13a2a60, CAM_VIEWPROJ = 0x20, CAM_TO_WORLD = 0xa0, CAM_POS = 0xd0, CAM_PROJ = 0xe0, /* floats, row vectors */
    G_SCOPE_BEGINS = 0x5d7e0, G_SCOPE = 0x563b0, G_RECTANGLE = 0x67dad0,
    POD_BEGINS = 0x42f952, POD_ENDS = 0x42f96a, SCRIPT_RECTANGLE = 0x83d3c3
};
static unsigned char *img;
static _Thread_local int pod_is_drawn;

typedef void (ABI *RectangleFn)(__m128 a, __m128 b, __m128 c, __m128 d, __m128 from, __m128 to);
#define GAME(type, at) ((type)(void *)(img + (at)))

static ABI void pod_begins(const char *name) {
    GAME(void (ABI *)(const char *), G_SCOPE_BEGINS)(name);
    pod_is_drawn = 1;
}
static ABI uint64_t pod_ends(void) {
    pod_is_drawn = 0;
    return GAME(uint64_t (ABI *)(void), G_SCOPE)();
}

static void cover(__m128 at[4]) {
    const unsigned char *cam = *(unsigned char *const *)(img + D_CAMERA);
    if (!cam) return;
    const float *seen = (const float *)(cam + CAM_VIEWPROJ), *axes = (const float *)(cam + CAM_TO_WORLD);
    const float *pos = (const float *)(cam + CAM_POS), *proj = (const float *)(cam + CAM_PROJ);
    if (!(proj[0] > 0.0f) || !(proj[5] > 0.0f)) return;
    const float wider = proj[5] / proj[0] * 9.0f / 16.0f; /* the picture's shape against 16:9 */
    if (!isfinite(wider) || fabsf(wider - 1.0f) < 0.005f) return;
    const int up = wider < 1.0f; /* the way it is made longer: up and down, or sideways */
    float p[4][4], low = 1e30f, high = -1e30f;
    for (int k = 0; k < 4; ++k) {
        _mm_storeu_ps(p[k], at[k]);
        const float x = p[k][0] * seen[up] + p[k][1] * seen[4 + up] + p[k][2] * seen[8 + up] + seen[12 + up];
        const float w = p[k][0] * seen[3] + p[k][1] * seen[7] + p[k][2] * seen[11] + seen[15];
        if (!(w > 0.0f)) return;
        low = fminf(low, x / w);
        high = fmaxf(high, x / w);
    }
    const float edge = up ? wider : 1.0f / wider; /* where the 16:9 picture ends */
    if (low > -0.98f * edge && high < 0.98f * edge) return;
    const float *axis = axes + 4 * up, by = 1.0f / edge - 1.0f;
    for (int k = 0; k < 4; ++k) {
        const float off = ((p[k][0] - pos[0]) * axis[0] + (p[k][1] - pos[1]) * axis[1] + (p[k][2] - pos[2]) * axis[2]) * by;
        for (int i = 0; i < 3; ++i) p[k][i] += off * axis[i];
        at[k] = _mm_loadu_ps(p[k]);
    }
}
static ABI void rectangle(__m128 a, __m128 b, __m128 c, __m128 d, __m128 from, __m128 to) {
    __m128 at[4] = {a, b, c, d};
    if (pod_is_drawn) cover(at);
    GAME(RectangleFn, G_RECTANGLE)(at[0], at[1], at[2], at[3], from, to);
}

static const struct { uint32_t site, op, target; const void *to; } calls[] = {
    {POD_BEGINS, 0xe8, G_SCOPE_BEGINS, (const void *)pod_begins},
    {POD_ENDS, 0xe8, G_SCOPE, (const void *)pod_ends},
    {SCRIPT_RECTANGLE, 0xe9, G_RECTANGLE, (const void *)rectangle}, /* its last jump */
};
void lbp3_page_shade_install(unsigned char *image, unsigned char *page) { /* page: memory for code near the game's (probe.c) */
    const char *off = getenv("LBPPC_POD_SHADE_FIX");
    if (off && off[0] == '0') return;
    img = image;
    enum { N = sizeof(calls) / sizeof(*calls) };
    int ok = page != NULL;
    for (int i = 0; i < N; ++i) {
        int32_t d;
        memcpy(&d, image + calls[i].site + 1, 4);
        ok = ok && image[calls[i].site] == calls[i].op && calls[i].site + 5 + (int64_t)d == calls[i].target;
    }
    if (!ok) { fprintf(stderr, "Pod computer: unexpected game code, the shade behind its pages is left as it is\n"); return; }
    for (int i = 0; i < N; ++i) {
        unsigned char *stub = page + 16 * i;
        memcpy(stub, "\xff\x25\x00\x00\x00\x00", 6); /* jmp [what follows] */
        memcpy(stub + 6, &calls[i].to, 8);
        const int32_t d = (int32_t)((intptr_t)stub - (intptr_t)(image + calls[i].site + 5));
        memcpy(image + calls[i].site + 1, &d, 4);
    }
    printf("Runtime: the shade behind the Pod computer's pages covers the whole screen\n");
}
