/* lbppc: the rope to the Popit cursor and the outline at its end, as drawn (runtime_lbp3_rope.c). */
#pragma once
#include <stdint.h>
#ifdef _WIN32
typedef struct {
    uint64_t pop;   /* the player's Popit cursor */
    uint64_t thing; /* what it holds, 0 = nothing: the outline is around the cursor */
    uint64_t body;  /* Sackboy */
    int around;     /* the outline moves with that place */
} Lbp3RopeCursor;
/* runtime_lbp3_mouse.c */
int lbp3_mouse_readable(uint64_t a, uint64_t n);
extern volatile uint64_t lbp3_mouse_brush_ppos; /* the place of the material brush in the hand, 0 = none */
int lbp3_mouse_rope_cursor(uint64_t pop, Lbp3RopeCursor *c); /* 0 = leave it to the game */
float lbp3_60fps_extra_t(void); /* runtime_lbp3_60fps.c: how far the extra frame is on the way to the next step */
/* runtime_lbp3_rope.c */
void lbp3_rope_frame(int is_extra);
void lbp3_rope_forget(void); /* the world goes: the point sets seen so far are of Popits that go with it */
void lbp3_rope_init(unsigned char *image);
void lbp3_rope_draw(uint64_t pop); /* instead of the call that draws the cursor */
#endif
