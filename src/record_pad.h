/* Controller input log next to a video recording (gpu/shim/lbp3_record_input.cpp, R16b/R16c).
 * runtime_pad.c reports every pad read of a player while a recording wants inputs: what the GAME
 * received (PS4 units) plus the raw host device state and which device drives the player.
 * runtime_lbp3_60fps.c reports the game state each present drew (player positions, screen spots,
 * loading/frontend), handed to the presented frame with its flip (lbp3gpu_mark_next_flip). */
#ifndef RECORD_PAD_H
#define RECORD_PAD_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int player;          /* 1..4 */
    int logged_in;       /* the user is logged in (player 1 always) */
    int connected;       /* the game's PadData.connected */
    /* What the game received (OrbisPadData). */
    uint32_t buttons;    /* PS4 bits (see lbp3_record_input.cpp ButtonNames) */
    uint8_t lx, ly, rx, ry, l2, r2; /* 0..255, sticks centred at 128 */
    uint8_t touch_count;
    uint16_t touch_x[2], touch_y[2]; /* 0..1919, 0..942 */
    uint8_t touch_id[2];
    float accel[3];      /* g */
    float gyro[3];       /* rad/s */
    float orientation[4];/* quaternion x y z w */
    /* Raw host state. */
    int has_pad;         /* an SDL gamepad drives this player */
    float raw_axes[6];   /* SDL: lx ly rx ry -1..1, l2 r2 0..1 (pad only) */
    uint32_t raw_buttons;/* SDL_GamepadButton bits (pad only) */
    int keyboard;        /* this player has the keyboard */
    int keyboard_held;   /* one of the play keys is held */
    int scripted;        /* LBP3_PAD_FILE / replay input added (player 1) */
    int freecam;         /* runtime_freecam_capture: 1 keyboard, 2 pad held by the free camera */
    int menu;            /* the F1 menu or a text dialog holds input (neutral to the game) */
    char device[128];    /* "DualSense Wireless Controller (guid)", "keyboard", "none" ... */
} Lbp3PadRecord;

/* Nonzero while a recording wants controller inputs (cheap, any thread). */
int lbp3_record_inputs_wanted(void);
/* lbp3: PT4-REPORT: pad reads are wanted for the bug report's last 30 s of input (gpu/shim/lbp3_bug_report.cpp). */
int lbp3_report_inputs_wanted(void);
/* One pad read of a player (pad thread). */
void lbp3_record_pad(const Lbp3PadRecord *record);

/* Marker input (F1 > Recording > Marker): 0 touchpad click, 1 R1, 2 L1, 3 R3, 4 L3, 5 keyboard key only.
 * The keyboard key (an SDL scancode, 0 = none) works with every choice. swallow: the game never sees it. */
int lbp3_record_marker_button(void);
int lbp3_record_marker_scancode(void);
int lbp3_record_marker_swallow(void);
/* A marker press of player 1..4 (pad thread, while a recording wants inputs). */
void lbp3_record_marker(int player);

/* What one present drew (runtime_lbp3_60fps.c, just before its flip). */
typedef struct {
    struct {
        int valid;           /* the player's creature was found */
        float x, y, z;       /* world position of its root as drawn (after the 60 fps interpolation) */
        float layer;         /* LBP3 layer depth of the thing (NaN when not on a layer) */
        float u, v;          /* screen position 0..1 (left/top = 0) with the present's view*proj */
        int onscreen;        /* in front of the camera and inside the frame */
        uint32_t ui;         /* player+0xb08 UI state: 0x1 playing, 0x80 Popit, 0x400 Popit closing, 0x4000 pause menu */
    } p[4];
    uint32_t sim_frame;      /* PWorld Game.SimFrame */
    int frontend;            /* the frontend (Pod, planets, menus) world stepped this pass */
    int loading;             /* a loading screen / movie / dialog flip (not the main loop's) */
    int popit;               /* a player's Popit is open (player+0xb08 & 0x480), -1 unknown */
    int paused;              /* a player's pause menu is open (player+0xb08 & 0x4000), -1 unknown */
    char kind;               /* 'E' extra, 'R' real, 'S' single, 'O' other */
} Lbp3GameState;
/* Stores a snapshot; returns its id (1..0x7fff) for lbp3gpu_mark_next_flip(kind | id << 8). */
int lbp3_record_game_state(const Lbp3GameState *state);

#ifdef __cplusplus
}
#endif
#endif
