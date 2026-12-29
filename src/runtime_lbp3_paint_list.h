/* SPDX-License-Identifier: GPL-2.0-or-later */
/* lbppc-linux: burning paint (lava, coal) in the extra frames (on by default; LBPPC_LAVA_FIX=0 off).
 * Included once, by runtime_lbp3_60fps.c (it uses that file's guest access macros and B5-CULL's state).
 *
 * The fault. The scene draw does not draw everything on the main thread: 0x474960 queues scene jobs (counter
 * 0x13a1570) and the game's worker threads (0x47a0b0) run them. The code that draws from the visible list {pointer
 * 0x130a8b8, count 0x130a8c0} gets it from one small function, 0x194870. The burning paint (lava, coal) is one of its
 * callers, at 0x932679, and it runs in a job's body (0x47a640 at 0x47bd95 and 0x47c8a7), so on a worker thread at
 * whatever time that worker gets to it. B5-CULL SCENELIST (b5_call) shows the list in an extra frame only while the
 * main thread is inside six calls, and sets the count back to 0 when they return: jobs they queued can still be waiting
 * then. The paint's job then found an empty list and drew nothing, and the lava was missing from that frame (measured in
 * Fire Pit: 57 % of the extra frames).
 * The fix. In an extra frame the paint's job gets a copy of the list as that frame's culling left it, whatever the count
 * says by then (Fire Pit: 0 of 3535). Only the paint: the other readers still find what B5-CULL means them to find.
 * (Shown the list, something the scene draw steps from the worker reader at 0x4079b5, the prize bubble's icon, ran at
 * 2x.) */
#ifndef _WIN32
#include <sys/syscall.h>
#endif
enum { PAINT_LIST = 0x130a8b8, PAINT_LIST_FN = 0x194870, PAINT_SITE = 0x932679, PAINT_STUB = 0xed00 /* in blk */,
       PAINT_LIST_MAX = 8192 };
static int paint_fix;           /* hooked and on */
static int paint_live;          /* an extra frame's list is valid: from its culling to its scene wait */
static uint64_t paint_main_tid; /* the thread that runs the extra frames */
static struct { uint64_t ptr; uint32_t count, capacity; } paint_view; /* laid out as the game's list */
static uint64_t paint_items[PAINT_LIST_MAX];

static uint64_t paint_tid(void) {
#ifdef _WIN32
    return GetCurrentThreadId();
#else
    return (uint64_t)syscall(SYS_gettid);
#endif
}
/* In place of 0x194870 (lea rax, [0x130a8b8]; ret) at the paint's site, on the thread that draws. */
static ABI uint64_t paint_list(void) {
    if (__atomic_load_n(&paint_live, __ATOMIC_ACQUIRE) &&
        paint_tid() != __atomic_load_n(&paint_main_tid, __ATOMIC_RELAXED))
        return (uint64_t)(uintptr_t)&paint_view;
    return GADDR(PAINT_LIST);
}
/* At the start of an extra frame. */
static void paint_begin(void) {
    if (paint_fix) __atomic_store_n(&paint_main_tid, paint_tid(), __ATOMIC_RELAXED);
}
/* After extra-pass call i (b5_gate): 7 the culling, 18 the wait for the scene threads. */
static void paint_after_call(int i, uint32_t list_count) {
    if (!paint_fix) return;
    if (i == 7) {
        paint_view.count = paint_view.capacity = list_count;
        paint_view.ptr = RD64(GADDR(PAINT_LIST));
        if (list_count && list_count <= PAINT_LIST_MAX) {
            memcpy(paint_items, (const void *)(uintptr_t)paint_view.ptr, (size_t)list_count * 8);
            paint_view.ptr = (uint64_t)(uintptr_t)paint_items;
        }
        __atomic_store_n(&paint_live, 1, __ATOMIC_RELEASE);
    } else if (i == 18) __atomic_store_n(&paint_live, 0, __ATOMIC_RELEASE);
}
static void paint_install(unsigned char *blk) {
    const char *v = getenv("LBPPC_LAVA_FIX");
    if (v && *v == '0') { printf("LBP3 60fps: burning paint in extra frames: fix off (LBPPC_LAVA_FIX=0)%c", 10); return; }
    static const unsigned char want[8] = {0x48, 0x8d, 0x05, 0x41, 0x60, 0x17, 0x01, 0xc3}; /* lea rax, [0x130a8b8]; ret */
    uint64_t t = 0;
    int ok = b5_scene && !memcmp(g + PAINT_LIST_FN, want, sizeof(want)) && rel32_target(PAINT_SITE, &t) && t == PAINT_LIST_FN;
    if (ok) {
        unsigned char *c = blk + PAINT_STUB;
        const int32_t rel = 0; const uint64_t fn = (uint64_t)(uintptr_t)paint_list;
        c[0] = 0xff; c[1] = 0x25; memcpy(c + 2, &rel, 4); memcpy(c + 6, &fn, 8); /* jmp [rip+0] */
        ok = retarget_call(PAINT_SITE, c);
    }
    paint_fix = ok;
    printf("LBP3 60fps: burning paint in extra frames: %s (LBPPC_LAVA_FIX=0 off)%c",
           ok ? "its job gets a copy of the visible list" : "not hooked (B5-CULL SCENELIST off, or code not as expected)", 10);
}
