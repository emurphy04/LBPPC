/* lbppc: the rope to the Popit cursor and the outline at its end, as drawn (runtime_lbp3_rope.c). */
#pragma once
#include <stdint.h>
#ifdef _WIN32
typedef struct {
    uint64_t pop;   /* the player's Popit cursor */
    uint64_t thing; /* what it holds, 0 = nothing: the outline is around the cursor */
    uint64_t body;  /* Sackboy */
    int around;     /* the outline moves with that place */
    int own, mode;  /* this player's own; what it is used for: 0 closed, 1 holds something, 2 cursor, 3 menu, 4 tweaks something */
} Lbp3RopeCursor;
/* runtime_lbp3_mouse.c */
int lbp3_mouse_readable(uint64_t a, uint64_t n);
extern volatile uint64_t lbp3_mouse_brush_ppos; /* the place of the material brush in the hand, 0 = none */
int lbp3_mouse_rope_cursor(uint64_t pop, Lbp3RopeCursor *c); /* 0 = leave it to the game */
float lbp3_60fps_extra_t(void); /* runtime_lbp3_60fps.c: how far the extra frame is on the way to the next step */
uint32_t lbp3_mouse_popit_mode(uint64_t pop, int tool);
/* runtime_lbp3_rope.c */
void lbp3_rope_frame(int is_extra);
void lbp3_rope_forget(void); /* the world goes: the point sets seen so far are of Popits that go with it */
void lbp3_rope_init(unsigned char *image);
int lbp3_rope_tails(void); /* every player's rope by the same rules (LBPPC_POPIT_TAIL=0: as before) */
void lbp3_rope_draw(uint64_t pop, float panel_t); /* instead of the call that draws the cursor; panel_t: how far this frame shows the Popit's panel from its place after the step before to the one after the newest */
#endif
