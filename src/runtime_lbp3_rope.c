/* lbppc: the rope from Sackboy to the Popit cursor and the outline (ring) at its end, drawn even at any frame rate.
 *
 * The game keeps both in one set of points per cursor (0x54c4a0): 64 of the rope, then 128 of the outline. Once per world step
 * it copies the outline from the held thing's place, and a job works out how the rope swings from there. All frames until the
 * next step would show those same points. Moving the points themselves along between the steps tore the outline when the mouse
 * was fast, and what was moved went into the game's next swing: the rope jumped to a new shape 30 times a second.
 * So the game's points stay as they are. When the cursor is drawn (0x42a6: 0x6e6580) the set points to a copy made for that frame:
 *  - the outline: what is held, where this frame shows it. Things with an outline of their own: from that outline, as the game
 *    does it (0x6f4330, 0x54b5c0). Others (boxes, stickers): the points of the last two steps, moved along.
 *  - the rope: on its way from its shape after the step before the last to the one after the last, its ends at Sackboy's hand and
 *    at the outline as shown.
 *    The outline goes with the cursor only while the Popit is a cursor or holds something. With a page open it is around the page,
 *    which is drawn on a time of its own: the outline follows that one.
 *  - another player's cursor: what comes over the network is put in pop+0x200 before the step that uses it, so the frames between
 *    the steps already found the new place there. With a page open the step puts back the page's place: two places in turn. It is
 *    shown on its way from the last step's place instead, and with a page open where the last step had it.
 * Render only. LBPPC_CREATE_ROPE=0: as the game has it, 30 times a second. LBPPC_POPIT_TAIL=0: without the last two. */
#ifdef _WIN32
#include <windows.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "runtime_lbp3_rope.h"

#define ABI __attribute__((sysv_abi))
#define RD64(a) (*(volatile uint64_t *)(uintptr_t)(a))
#define RD32(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define RDF(a) (*(volatile float *)(uintptr_t)(a))

enum { MAX_POINTS = 256, MAX_OUTLINE = 256, SETS = 8, G_CURSOR_DRAW = 0x6e6580 };
/* the point set: whether its job is done, rope and outline points, the previous and current points, the hands */
enum { SET_DONE = 0x00, SET_ROPE = 0x04, SET_RING = 0x08, SET_PREV = 0x10, SET_CUR = 0x20, SET_TWO_HANDS = 0x4d, SET_HAND = 0x50 };

typedef float Vec4[4];
typedef struct {
    float p[MAX_POINTS][4], hand[2][4]; /* the points after a step, and Sackboy's hands */
    float mid[2], at[2], body[2];       /* the outline's middle; where what it is around was, and where Sackboy was */
    float z; uint64_t thing;            /* how deep the held thing's front is, and which thing */
    int mode;                           /* what the Popit was used for */
} Step;
typedef struct {
    uint64_t set, held;
    uint32_t n, rope, seen;
    int have, fresh;                    /* steps known; a step was drawn and has not been taken yet */
    int odd;                            /* steps left out because of the hand */
    Step s[2];                          /* before the last, last */
    float at[2], body[2], z; uint64_t thing; int mode;
    float cursor[2]; uint32_t cursor_at; /* pop+0x200 as the frame of a step had it, and which step */
    int exact; uint32_t corners; float corner[MAX_OUTLINE][2]; /* the game's outline is the thing's own: with these corners */
    _Alignas(16) Vec4 show[MAX_POINTS];
} View;
static View views[SETS];
static unsigned char *img;
static int on = -1, tails, extra;
static uint32_t frames, steps = 1;

static int rd_ok(uint64_t a, uint64_t n) { return lbp3_mouse_readable(a, n); }
static float cross2(const float *a, const float *b) { return a[0] * b[1] - a[1] * b[0]; }

/* its job writes the points (some 20 us); what is read before is half old, half new */
static int job_done(uint64_t set) {
    if (RD32(set + SET_DONE)) return 1;
    LARGE_INTEGER f, t0, t; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0);
    do { SwitchToThread(); if (RD32(set + SET_DONE)) return 1; QueryPerformanceCounter(&t); } while (t.QuadPart - t0.QuadPart < f.QuadPart / 250);
    return 0;
}
static int set_ok(uint64_t set, uint32_t *n, uint32_t *rope) {
    if (!set || !rd_ok(set, 0xa0)) return 0;
    *n = RD32(set + SET_CUR + 8); *rope = RD32(set + SET_ROPE);
    return *n >= 8 && *n <= MAX_POINTS && *rope >= 2 && *rope + 3 <= *n && RD32(set + SET_PREV + 8) == *n && rd_ok(RD64(set + SET_CUR), *n * 16ull) && rd_ok(RD64(set + SET_PREV), *n * 16ull);
}
static void middle(const float (*p)[4], uint32_t n, float *c) {
    float lo[2] = {1e30f, 1e30f}, hi[2] = {-1e30f, -1e30f};
    for (uint32_t i = 0; i < n; ++i) for (int a = 0; a < 2; ++a) { lo[a] = fminf(lo[a], p[i][a]); hi[a] = fmaxf(hi[a], p[i][a]); }
    for (int a = 0; a < 2; ++a) c[a] = 0.5f * (lo[a] + hi[a]);
}
/* the held thing's own outline (its first contour), corners in its own space; 0 = it has none */
static uint32_t own_corners(uint64_t thing, float (*c)[2]) {
    const uint64_t part = thing && rd_ok(thing + 0x40, 16) ? RD64(thing + 0x48) : 0;
    if (!part || !rd_ok(part + 0x98, 0x1c) || !rd_ok(RD64(part + 0xa8), 4)) return 0;
    const uint64_t v = RD64(part + 0x98);
    const uint32_t n = RD32(RD64(part + 0xa8));
    if (!RD32(part + 0xb0) || n < 3 || n > MAX_OUTLINE || n > RD32(part + 0xa0) || !rd_ok(v, n * 16ull)) return 0;
    for (uint32_t i = 0; i < n; ++i) for (int a = 0; a < 2; ++a) { c[i][a] = RDF(v + 16 * i + 4 * a); if (!isfinite(c[i][a])) return 0; }
    return n;
}
/* An outline as n points evenly along it, as the game does it (0x54b5c0); m: the rows of the place it is at. */
static void along(const float (*corner)[2], uint32_t k, const float *m, float (*out)[4], uint32_t n) {
    float w[MAX_OUTLINE][2], len[MAX_OUTLINE], sum = 0.0f, acc = 0.0f;
    for (uint32_t i = 0; i < k; ++i) for (int a = 0; a < 2; ++a) w[i][a] = corner[i][0] * m[a] + corner[i][1] * m[4 + a] + m[12 + a];
    for (uint32_t i = 0; i < k; ++i) { const float *p = w[i], *q = w[(i + 1) % k]; len[i] = hypotf(q[0] - p[0], q[1] - p[1]); sum += len[i]; }
    const float per = n > k && sum > 0.0f ? (float)(n - k) / sum : 0.0f;
    uint32_t o = 0;
    for (uint32_t i = 0; i < k; ++i) {
        const float *p = w[i], *q = w[(i + 1) % k];
        acc += per * len[i] + 1.0f;
        uint32_t c = i + 1 < k ? (acc > 0.0f ? (uint32_t)acc : 0) : n - o;
        if (c > n - o) c = n - o;
        for (uint32_t j = 0; j < c; ++j, ++o) for (int a = 0; a < 2; ++a) out[o][a] = p[a] + (q[a] - p[a]) * (float)j / (float)c;
        acc -= (float)c;
    }
}
/* The place of the held thing or the cursor, as the world has it (shown 0) or as this frame draws it (1): rows, the point in [12].
 * The cursor (pop+0x200) is moved for every frame already, and its icon is drawn there; pop+0xa10 only follows it, slowly. */
static int place(const Lbp3RopeCursor *c, int shown, float *m) {
    static const float unit[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    if (c->thing) {
        const uint64_t bp = rd_ok(c->thing + 0x40, 8) ? RD64(c->thing + 0x40) : 0;
        if (!bp || !rd_ok(bp + 0x60, 0xc0)) return 0;
        memcpy(m, (const void *)(uintptr_t)(bp + (shown ? 0xe0 : 0x60)), 64);
    } else { memcpy(m, unit, 64); memcpy(m + 12, (const void *)(uintptr_t)(c->pop + 0x200), 12); }
    for (int i = 0; i < 16; ++i) if (!isfinite(m[i])) return 0;
    return 1;
}
/* How deep the held thing's front is where place() has it: the outline is drawn there. (The thing may be made thinner on its way.) */
static float front(const Lbp3RopeCursor *c, int shown, const float *m) {
    const uint64_t mesh = c->thing ? RD64(c->thing + 0x48) : 0, box = mesh && rd_ok(mesh + 0x108, 8) ? RD64(mesh + 0x108) : 0;
    const float top = box && rd_ok(box, 0x20) ? RDF(box + 0x18) : NAN; /* the largest z of its bounds in the world */
    if (!isfinite(top)) return m[14];
    return top + (shown ? m[14] - RDF(RD64(c->thing + 0x40) + 0x98) : 0.0f);
}
static void body_at(const Lbp3RopeCursor *c, int shown, float *b) {
    b[0] = b[1] = 0.0f;
    const uint64_t bp = c->body && rd_ok(c->body + 0x40, 8) ? RD64(c->body + 0x40) : 0;
    if (bp && rd_ok(bp + 0x60, 0xc0)) for (int a = 0; a < 2; ++a) b[a] = RDF(bp + (shown ? 0x110 : 0x90) + 4 * a);
}
/* the game's points after its last step (before the next one works on them) */
static void take(View *v) {
    if (!v->fresh) return;
    v->fresh = 0;
    uint32_t n, rope;
    if (!set_ok(v->set, &n, &rope) || !job_done(v->set)) { v->have = 0; return; }
    if (n != v->n || rope != v->rope) { v->have = 0; v->n = n; v->rope = rope; }
    /* While the Popit is closed its points stay where they were and Sackboy goes on: the first new ones have nothing to come from. */
    const int still = tails && v->have && !v->s[1].mode && !memcmp(v->s[0].hand, v->s[1].hand, 32);
    if (v->have) v->s[0] = v->s[1];
    Step *s = &v->s[1];
    memcpy(s->p, (const void *)(uintptr_t)RD64(v->set + SET_CUR), n * 16ull);
    memcpy(s->hand, (const void *)(uintptr_t)(v->set + SET_HAND), 32);
    memcpy(s->at, v->at, 8); memcpy(s->body, v->body, 8); s->z = v->z; s->thing = v->thing; s->mode = v->mode;
    for (uint32_t i = 0; i < n; ++i) if (!isfinite(s->p[i][0]) || !isfinite(s->p[i][1]) || !isfinite(s->p[i][2])) { v->have = 0; return; }
    middle(s->p + rope, n - rope, s->mid);
    /* When the hand comes back to the rope, the game has it thousands of units off for one step: without that step. */
    if (tails && v->have && (v->body[0] != 0.0f || v->body[1] != 0.0f) && hypotf(s->hand[0][0] - s->body[0], s->hand[0][1] - s->body[1]) > 800.0f && v->odd < 2) { ++v->odd; *s = v->s[0]; return; }
    v->odd = 0;
    if (v->have) for (uint32_t i = 0; i < n; ++i) if (fabsf(s->p[i][0] - v->s[0].p[i][0]) > 1500.0f || fabsf(s->p[i][1] - v->s[0].p[i][1]) > 1500.0f) { v->have = 0; break; } /* somewhere else at once */
    if (still && memcmp(s->hand, v->s[0].hand, 32)) v->have = 0;
    if (!v->have) { v->s[0] = *s; v->have = 1; }
}
/* Is the outline the game draws the thing's own? Told once it is seen; then for as long as the thing has the same corners. */
static int is_own(View *v, const Lbp3RopeCursor *c) {
    float k[MAX_OUTLINE][2], m[16];
    const uint32_t n = own_corners(c->thing, k);
    if (!n || !place(c, 0, m)) { v->exact = 0; return 0; }
    if (v->exact) {
        int same = n == v->corners;
        for (uint32_t i = 0; same && i < n; ++i) same = fabsf(k[i][0] - v->corner[i][0]) < 0.01f && fabsf(k[i][1] - v->corner[i][1]) < 0.01f;
        if (same) return 1;
    }
    float r[MAX_POINTS][4], mid[2];
    const uint32_t ring = v->n - v->rope;
    along((const float (*)[2])k, n, m, r, ring);
    middle((const float (*)[4])r, ring, mid);
    v->exact = 1;
    for (uint32_t i = 0; v->exact && i < ring; ++i)
        for (int a = 0; a < 2; ++a) if (fabsf(r[i][a] - mid[a] - v->s[1].p[v->rope + i][a] + v->s[1].mid[a]) > 1.0f) v->exact = 0;
    if (v->exact) { v->corners = n; memcpy(v->corner, k, n * sizeof(k[0])); }
    return v->exact;
}
/* where the line from the outline's middle to the hand leaves it (0x2d0e60) */
static void leaves(const float (*p)[4], uint32_t n, const float *mid, const float *hand, float *at) {
    const float d[2] = {hand[0] - mid[0], hand[1] - mid[1]};
    float best = -1.0f;
    for (uint32_t i = 0; i < n; ++i) {
        const float *a = p[i], *b = p[(i + 1) % n], e[2] = {b[0] - a[0], b[1] - a[1]}, f[2] = {a[0] - mid[0], a[1] - mid[1]};
        const float det = cross2(d, e);
        if (fabsf(det) < 1e-6f) continue;
        const float t = cross2(f, e) / det, u = cross2(f, d) / det;
        if (t > best && u >= 0.0f && u <= 1.0f) best = t;
    }
    if (best > 0.0f) { at[0] = mid[0] + best * d[0]; at[1] = mid[1] + best * d[1]; }
}
/* what the cursor itself is used for: then the outline goes with it */
static int is_cursor(int mode) { return mode == 1 || mode == 2; }
/* page_t: the outline is around the Popit's page, and this is how far the page is; < 0: it is not */
static int make(View *v, const Lbp3RopeCursor *c, float t, float page_t, float (*hand)[4]) {
    const Step *s0 = &v->s[0], *s1 = &v->s[1];
    const uint32_t n = v->n, rope = v->rope, ring = n - rope;
    float m[16], body[2];
    if (!place(c, 1, m)) return 0;
    body_at(c, 1, body);
    for (uint32_t i = 0; i < n; ++i) for (int k = 0; k < 4; ++k) v->show[i][k] = s0->p[i][k] + (s1->p[i][k] - s0->p[i][k]) * t;
    if (!v->held) v->exact = 0; /* just taken: the game lets its outline grow into the thing's */
    float own[MAX_POINTS][4], at[2];
    int is = c->thing && is_own(v, c);
    if (is) {
        along((const float (*)[2])v->corner, v->corners, m, own, ring);
        middle((const float (*)[4])own, ring, at);
        for (int a = 0; a < 2; ++a) if (fabsf(at[a] - m[12 + a] + s1->at[a] - s1->mid[a]) > 700.0f) is = 0; /* it is around the open Popit now */
    }
    if (is) {
        for (uint32_t i = 0; i < ring; ++i) { v->show[rope + i][0] = own[i][0]; v->show[rope + i][1] = own[i][1]; }
    } else {
        float d[2];
        int around = c->around && (c->thing || (fabsf(s1->mid[0] - s1->at[0]) < 300.0f && fabsf(s1->mid[1] - s1->at[1]) < 300.0f)); /* else around the open Popit */
        if (tails && c->around && !(is_cursor(c->mode) && is_cursor(s1->mode) && s1->thing == c->thing)) around = 0; /* the last step's points are not around this one yet */
        const float from = tails && !(is_cursor(s0->mode) && s0->thing == s1->thing) ? 1.0f : t; /* it was something else's place before */
        for (int a = 0; a < 2; ++a) d[a] = around ? m[12 + a] - (s0->at[a] + (s1->at[a] - s0->at[a]) * from) : 0.0f;
        for (uint32_t i = rope; i < n; ++i) { v->show[i][0] += d[0]; v->show[i][1] += d[1]; }
    }
    if (page_t >= 0.0f) { /* the page of the step's own frame is on its way to the newest place already */
        const float (*p0)[4] = (const float (*)[4])(extra ? s0->p : s1->p);
        const float (*p1)[4] = extra ? (const float (*)[4])s1->p : (const float (*)[4])(uintptr_t)RD64(v->set + SET_CUR);
        int jump = 0;
        for (uint32_t i = rope; i < n; ++i) for (int k = 0; k < 2; ++k) jump |= !(fabsf(p1[i][k] - p0[i][k]) < 1500.0f);
        if (!jump) for (uint32_t i = rope; i < n; ++i) for (int k = 0; k < 4; ++k) v->show[i][k] = p0[i][k] + (p1[i][k] - p0[i][k]) * page_t;
    }
    /* A held thing glides to another layer in ten frames or more; the game's outline is there at once. (A brush: as it was.) */
    const float dz = c->thing && s0->thing == c->thing && s1->thing == c->thing && RD64(c->thing + 0x40) != lbp3_mouse_brush_ppos ? front(c, 1, m) - (s0->z + (s1->z - s0->z) * t) : 0.0f;
    if (fabsf(dz) > 0.01f) for (uint32_t i = rope; i < n; ++i) v->show[i][2] += dz;
    float mid[2], end[2], d0[2], d1[2], de[2];
    for (int k = 0; k < 2; ++k) for (int a = 0; a < 4; ++a) hand[k][a] = s0->hand[k][a] + (s1->hand[k][a] - s0->hand[k][a]) * t;
    for (int a = 0; a < 2; ++a) {
        const float d = body[a] - (s0->body[a] + (s1->body[a] - s0->body[a]) * t);
        hand[0][a] += d; hand[1][a] += d;
    }
    middle((const float (*)[4])(v->show + rope), ring, mid);
    for (int a = 0; a < 2; ++a) end[a] = v->show[rope - 1][a] + mid[a] - (s0->mid[a] + (s1->mid[a] - s0->mid[a]) * t);
    leaves((const float (*)[4])(v->show + rope), ring, mid, hand[0], end);
    const uint32_t two = RD32(v->set + SET_TWO_HANDS) & 0xff ? 8u * (RD32(v->set + SET_TWO_HANDS) & 0xff) : 0u, h = two < rope - 1 ? two : 0u; /* the second hand holds it there */
    for (int a = 0; a < 2; ++a) { d0[a] = hand[0][a] - v->show[0][a]; d1[a] = h ? hand[1][a] - v->show[h][a] : d0[a]; de[a] = end[a] - v->show[rope - 1][a]; }
    for (uint32_t i = 0; i < rope; ++i) {
        const float w = i < h ? (float)i / (float)h : (float)(i - h) / (float)(rope - 1 - h);
        for (int a = 0; a < 2; ++a) v->show[i][a] += i < h ? d0[a] + w * (d1[a] - d0[a]) : d1[a] + w * (de[a] - d1[a]);
        if (fabsf(dz) > 0.01f && i >= h) v->show[i][2] += w * dz;
    }
    for (uint32_t i = 0; i < n; ++i) if (!isfinite(v->show[i][0]) || !isfinite(v->show[i][1]) || !isfinite(v->show[i][2])) return 0;
    return 1;
}
static View *view_of(uint64_t set) {
    View *old = &views[0];
    for (int i = 0; i < SETS; ++i) { if (views[i].set == set) return &views[i]; if (views[i].seen < old->seen) old = &views[i]; }
    memset(old, 0, sizeof(*old));
    old->set = set;
    return old;
}
void lbp3_rope_frame(int is_extra) { /* a shown frame starts; 0: the step's own, before the game works on its points again */
    extra = is_extra;
    if (!is_extra) ++steps;
    if (!is_extra) for (int i = 0; i < SETS; ++i) if (views[i].set) take(&views[i]);
}
void lbp3_rope_forget(void) { memset(views, 0, sizeof(views)); }
/* Another player's cursor as this frame shows it: put in pop+0x200 for the draw. 1 = it was */
static int cursor_shown(const Lbp3RopeCursor *c, View *v, float *was) {
    volatile float *q = (volatile float *)(uintptr_t)(c->pop + 0x200);
    was[0] = q[0]; was[1] = q[1];
    if (!extra) { v->cursor[0] = q[0]; v->cursor[1] = q[1]; v->cursor_at = isfinite(q[0]) && isfinite(q[1]) ? steps : 0; return 0; }
    if (v->cursor_at != steps) return 0;
    const float t = is_cursor(c->mode) ? lbp3_60fps_extra_t() : 0.0f;
    if (t > 0.0f && !(fabsf(was[0] - v->cursor[0]) < 1500.0f && fabsf(was[1] - v->cursor[1]) < 1500.0f)) return 0;
    for (int a = 0; a < 2; ++a) q[a] = v->cursor[a] + (was[a] - v->cursor[a]) * t;
    return 1;
}
void lbp3_rope_draw(uint64_t pop, float panel_t) {
    typedef void (ABI *DrawFn)(uint64_t);
    const DrawFn draw = (DrawFn)(uintptr_t)(img + G_CURSOR_DRAW);
    Lbp3RopeCursor c;
    if (on <= 0 || !lbp3_mouse_rope_cursor(pop, &c)) { draw(pop); return; }
    ++frames;
    struct { uint64_t set, cur, prev; float hand[2][4]; } was[2];
    int k = 0;
    float cursor[2], put[2]; int moved = 0;
    if (tails && !c.own) {
        View *v = view_of(pop + 0x480); v->seen = frames;
        moved = cursor_shown(&c, v, cursor);
        put[0] = RDF(pop + 0x200); put[1] = RDF(pop + 0x204);
    }
    for (int i = 0; i < 2; ++i) { /* the one to the cursor, and the one from what is changed to the Popit's page */
        const uint64_t set = pop + (i ? 0x300 : 0x480);
        uint32_t n, rope;
        if (!set_ok(set, &n, &rope)) continue;
        View *v = view_of(set);
        v->seen = frames;
        const int done = job_done(set);
        if (extra) take(v);
        if (n != v->n || rope != v->rope) v->have = 0;
        Lbp3RopeCursor cc = c;
        if (i) { cc.thing = 0; cc.around = 0; cc.body = 0; }
        float hand[2][4] = {{0}};
        const int page = tails && !cc.thing && (i ? c.mode == 4 : c.mode == 0 || c.mode == 3); /* while something is changed, the page is at the second one */
        if (done && v->have && make(v, &cc, extra ? lbp3_60fps_extra_t() : 1.0f, page ? panel_t : -1.0f, hand)) {
            was[k].set = set; was[k].cur = RD64(set + SET_CUR); was[k].prev = RD64(set + SET_PREV); memcpy(was[k].hand, (const void *)(uintptr_t)(set + SET_HAND), 32);
            RD64(set + SET_CUR) = RD64(set + SET_PREV) = (uint64_t)(uintptr_t)v->show;
            memcpy((void *)(uintptr_t)(set + SET_HAND), hand, 32);
            ++k;
        }
        v->held = cc.thing;
        if (!extra) { /* what the points of this step are around: known now, taken with them */
            float m[16];
            v->fresh = 1; v->at[0] = v->at[1] = v->z = 0.0f; v->thing = cc.thing; v->mode = c.mode;
            if (place(&cc, 0, m)) { v->at[0] = m[12]; v->at[1] = m[13]; v->z = front(&cc, 0, m); }
            body_at(&cc, 0, v->body);
        }
    }
    draw(pop);
    if (moved && RDF(pop + 0x200) == put[0] && RDF(pop + 0x204) == put[1]) { RDF(pop + 0x200) = cursor[0]; RDF(pop + 0x204) = cursor[1]; }
    while (k--) { RD64(was[k].set + SET_CUR) = was[k].cur; RD64(was[k].set + SET_PREV) = was[k].prev; memcpy((void *)(uintptr_t)(was[k].set + SET_HAND), was[k].hand, 32); }
}
int lbp3_rope_tails(void) { return tails; }
void lbp3_rope_init(unsigned char *image) {
    img = image;
    const char *e = getenv("LBPPC_CREATE_ROPE");
    on = !(e && *e == '0');
    e = getenv("LBPPC_POPIT_TAIL");
    tails = on && !(e && *e == '0');
}
#endif
