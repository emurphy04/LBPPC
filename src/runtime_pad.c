/* libScePad on SDL3 gamepads, with a keyboard fallback. SDL events are pumped
 * by the window thread (gpu/shim/window.cpp); here state is only sampled.
 *
 * Bindings (keyboard, controller and mouse) come from input.ini, parsed by
 * runtime_input_config.c; see specs/keyboard-and-mouse/spec-design-keyboard-mouse-input.md.
 * Without an input.ini (a fresh install), the defaults it generates reproduce the previous
 * fixed layout, except: the keyboard now works together with a connected controller (MIX-001,
 * where it used to be keyboard-only-without-a-controller), Q is R3 (lock-on) instead of
 * Triangle, and C is also R3 (kept, so existing muscle memory for lock-on does not break):
 *   WASD left stick, arrow keys right stick, Space Cross, LShift Circle,
 *   E Square, V Triangle, 1 L1, 3 R1, R L2, F R2, Z L3, Q/C R3,
 *   Enter Options, Tab left touchpad, Backspace right touchpad,
 *   IJKL d-pad (I up, K down, J left, L right), numpad 4/6/8/2 tilt the pad (runtime_motion.h).
 * Motion comes from the controller's gyro and accelerometer where it has them (PC-03); the mouse
 * can be the touchpad for touch Create Mode (mouse_to_joystick = touchpad, runtime_mouse_touch.h). */
#define _GNU_SOURCE
#include "runtime.h"
#include "gpu/bbgpu.h"
#include "gpu/lbp3gpu.h" /* Lbp3PadPlayer (the menu's Players page, merge M-R7) */
#include "record_pad.h"  /* video recording input log (merge M-R7) */
#include "runtime_input_config.h"
#include "runtime_motion.h"
#include "runtime_mouse_touch.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
#include <math.h>
#include <SDL3/SDL.h>
#include <sys/stat.h>

#define ERR_INVALID_ARG ((int32_t)0x80920001)
#define ERR_INVALID_HANDLE ((int32_t)0x80920003)
#define ERR_ALREADY_OPENED ((int32_t)0x80920004)
#define ERR_NOT_INITIALIZED ((int32_t)0x80920005)
#define PAD_HANDLE 1

enum {
    BTN_L3=0x2, BTN_R3=0x4, BTN_OPTIONS=0x8, BTN_UP=0x10, BTN_RIGHT=0x20, BTN_DOWN=0x40, BTN_LEFT=0x80,
    BTN_L2=0x100, BTN_R2=0x200, BTN_L1=0x400, BTN_R1=0x800, BTN_TRIANGLE=0x1000, BTN_CIRCLE=0x2000,
    BTN_CROSS=0x4000, BTN_SQUARE=0x8000, BTN_TOUCHPAD=0x100000,
};
typedef struct { uint16_t x, y; uint8_t id, reserve[3]; } PadTouch;
typedef struct {
    uint32_t buttons;
    uint8_t left_x, left_y, right_x, right_y;
    uint8_t l2, r2, analog_padding[2];
    float orientation[4], acceleration[3], angular_velocity[3];
    uint8_t touch_count, touch_reserve[3];
    uint32_t touch_held_time;
    PadTouch touches[2];
    uint8_t connected, pad0[3];
    uint64_t timestamp;
    uint8_t extension[16];
    uint8_t connected_count, reserve[2], unique_length, unique[12];
} PadData;
typedef struct {
    float pixel_density; uint16_t resolution_x, resolution_y;
    uint8_t dead_zone_left, dead_zone_right, connection_type, connected_count;
    uint8_t connected, pad[3];
    int32_t device_class;
    uint8_t reserve[8];
} ControllerInfo;
_Static_assert(sizeof(PadData)==120,"OrbisPadData layout");
_Static_assert(sizeof(PadTouch)==8,"OrbisPadTouch layout");
_Static_assert(__builtin_offsetof(PadData,touches)==60,"OrbisPadData touch offset");
_Static_assert(__builtin_offsetof(PadData,timestamp)==80,"OrbisPadData timestamp offset");
_Static_assert(sizeof(ControllerInfo)==28,"OrbisPadControllerInformation layout");

static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static int initialized, opened, sdl_ready;
static SDL_Gamepad *gamepad;
static MotionState motion;     /* the pad data's orientation, acceleration and angular velocity */
static int motion_sensors;     /* the current gamepad's gyro and accelerometer are on */
static uint64_t motion_last_us;
static float injected_tilt[2]; /* BB_PAD_FILE tilt=roll,pitch */
static size_t reads;
static uint8_t connected_count;
static uint64_t last_mouse_sample_us; /* CNV-003: dt since the previous mouse-to-stick sample */
static double smoothed_mouse_stick_x, smoothed_mouse_stick_y; /* mouse_to_axis's EMA state */
static uint8_t p1_light[3]; static int p1_light_set; /* scePadSetLightBar for user 1, kept across pad switches */
/* Set by the free camera (runtime_lbp3_60fps.c): 1 it has the keyboard, 2 the controller; 0 = the game has both. */
volatile int runtime_freecam_capture;

static uint64_t now_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return (uint64_t)t.tv_sec*1000000u+(uint64_t)t.tv_nsec/1000u; }
static uint8_t trigger(int16_t v) { int x=v>>7; return (uint8_t)(x<0 ? 0 : x>255 ? 255 : x); }
static uint16_t touch_axis(float v, int max) {
    return (uint16_t)(v<=0.0f ? 0 : v>=1.0f ? max : (int)(v*max+0.5f));
}
static void touch_click(PadData *d, int right) {
    d->buttons|=BTN_TOUCHPAD;
    d->touch_count=1;
    d->touches[0]=(PadTouch){.x=right ? 1440 : 480,.y=471,.id=0};
}

/* Every connected gamepad is kept open, and the game reads the one the player last used: a button pressed or a stick or
 * trigger pushed past half on another switches to it. Taking the first one only went wrong when a virtual pad (Steam
 * Input, DS4Windows, ViGEm) is listed before the real one: the game read the idle virtual pad (2026-11-12 report).
 * Called under lock. */
enum { MAX_PADS=8 };
static SDL_Gamepad *pads[MAX_PADS];
static int pad_count;
static int pad_in_use(SDL_Gamepad *g) {
    for (int b=0;b<SDL_GAMEPAD_BUTTON_COUNT;++b) if (SDL_GetGamepadButton(g,(SDL_GamepadButton)b)) return 1;
    for (int a=0;a<SDL_GAMEPAD_AXIS_COUNT;++a) {
        const int v=SDL_GetGamepadAxis(g,(SDL_GamepadAxis)a);
        if (v>16384 || v<-16384) return 1;
    }
    return 0;
}
static void use_gamepad(SDL_Gamepad *g) {
    if (!gamepad) ++connected_count; /* a connection for the game; switching pads is not one */
    gamepad=g;
    /* PC-03: the gyro and accelerometer, where the pad has them (DualShock 4, DualSense,
     * Switch Pro, ...), feed the pad data's motion fields (runtime_motion.c). */
    /* LBPPC_MOTION_SENSORS=0: the sensors are left off (the pad reads as held level and still), for
     * telling motion apart from other causes (#75: the pod's Earth). */
    const char *sensors_env=getenv("LBPPC_MOTION_SENSORS");
    motion_sensors=!(sensors_env && sensors_env[0]=='0') &&
                   SDL_GamepadHasSensor(gamepad,SDL_SENSOR_ACCEL) &&
                   SDL_GamepadHasSensor(gamepad,SDL_SENSOR_GYRO) &&
                   SDL_SetGamepadSensorEnabled(gamepad,SDL_SENSOR_ACCEL,true) &&
                   SDL_SetGamepadSensorEnabled(gamepad,SDL_SENSOR_GYRO,true);
    motion_reset(&motion);
    if (p1_light_set) SDL_SetGamepadLED(gamepad,p1_light[0],p1_light[1],p1_light[2]); /* scePadSetLightBar */
    printf("Runtime: gamepad connected: %s (motion sensors: %s)\n",SDL_GetGamepadName(gamepad),
           motion_sensors ? "yes" : "none; tilt_* bindings in input.ini tilt it instead");
    fflush(stdout);
}
/* Local players 2-4 (below). */
static int local_player_owns(SDL_Gamepad *g);
static void local_player_forget(SDL_Gamepad *g);
static void local_players_update(SDL_Gamepad *const *all, int count, SDL_Gamepad *p1);
static int coop_dynamic(void);
static int coop_off(void);
static int join_down(SDL_Gamepad *g);
/* Who player 1's controller is while others can join (below, "Player 1's controller"). */
static int coop_on(void) { return coop_dynamic() && !coop_off(); }
static void pads_track(void);
static int pad_active(SDL_Gamepad *g);
static int p1_locked(void);
static void p1_note_use(void);
static void p1_gone(SDL_Gamepad *g);
static void p1_back(SDL_Gamepad *g);

/* ---- The in-game menu's Players page (merge M-R8; LittleBigPlanet 3 PC's F66 settings, gpu/lbp3gpu.h) ----
 * Each player's controller: "auto" (LBPPC's assignment above and below, the default), "none", or "GUID|name|k": the
 * k-th connected controller with that GUID (identical pads share one). A chosen controller is that player's only:
 * nobody else follows or takes it. The keyboard and mouse belong to one player (keyboard_player, 1 by default; 0
 * nobody). Background input off: controllers give neutral input while the game's window is not focused. Called
 * under `lock`. */
static char pad_choice[4][96];
static void pad_choices_update(void) {
    static unsigned seen=~0u;
    const unsigned version=lbp3gpu_player_pad_version();
    if (version==seen) return;
    seen=version;
    for (int p=0;p<4;++p) if (!lbp3gpu_player_pad(p,pad_choice[p],sizeof(pad_choice[p]))) strcpy(pad_choice[p],"auto");
}
static int pad_choice_fixed(int player) { return strcmp(pad_choice[player],"auto")!=0; }
/* The opened controller player `player` chose (NULL: "none", or the chosen one is not connected). */
static SDL_Gamepad *pad_chosen(int player) {
    const char *choice=pad_choice[player], *bar=strchr(choice,'|');
    if (!bar) return NULL; /* "none" */
    const char *bar2=strchr(bar+1,'|');
    const int nth=bar2 ? atoi(bar2+1) : 0;
    char guid[64];
    const size_t len=(size_t)(bar-choice)<sizeof(guid)-1 ? (size_t)(bar-choice) : sizeof(guid)-1;
    memcpy(guid,choice,len); guid[len]=0;
    int seen_same=0;
    int count=0;
    SDL_JoystickID *ids=SDL_GetGamepads(&count); /* SDL's order, as the menu numbered them */
    SDL_Gamepad *found=NULL;
    for (int i=0;ids && i<count && !found;++i) {
        char other[64];
        SDL_GUIDToString(SDL_GetGamepadGUIDForID(ids[i]),other,sizeof(other));
        if (strcmp(other,guid)) continue;
        if (seen_same++!=nth) continue;
        for (int j=0;j<pad_count;++j) if (SDL_GetGamepadID(pads[j])==ids[i]) found=pads[j];
    }
    SDL_free(ids);
    return found;
}
/* `g` is chosen by a player other than `player`. */
static int pad_reserved(SDL_Gamepad *g, int player) {
    /* Local co-op off: players 2-4 do not play, so a controller chosen for one of them is player 1's to use. */
    const int players=coop_off() ? 1 : 4;
    for (int p=0;p<players;++p) if (p!=player && pad_choice_fixed(p) && g && pad_chosen(p)==g) return 1;
    return 0;
}
static int keyboard_player(void) {
    const int k=lbp3gpu_keyboard_player();
    if (k>1 && coop_off()) return 1; /* player 2-4 does not play: the keyboard is not left dead */
    return k<0 || k>4 ? 1 : k;
}
static int background_blocked(void) {
    return !lbp3gpu_pad_background() && SDL_WasInit(SDL_INIT_VIDEO) && SDL_GetKeyboardFocus()==NULL;
}
static void scale_gyro(float gyro[3]) {
    const float sensitivity=lbp3gpu_gyro_sensitivity();
    if (sensitivity!=1.0f) for (int i=0;i<3;++i) gyro[i]*=sensitivity;
}

/* LBPPC_TEST_VPADS=<file> (tests only, off by default): SDL virtual controllers for trying local co-op without
 * real ones. The file holds whitespace-separated tokens N or N:button[+button...] (N 1..4; buttons start guide cross
 * circle square triangle): virtual controller N ("LBPPC test controller N") is connected while listed, holding the
 * buttons given; one not listed is unplugged. Re-read when it changes (at most every 50 ms). Under `lock`. */
static void test_vpads(void) {
    static const char *path; static int checked; static uint64_t last_check; static struct stat seen;
    static SDL_JoystickID ids[4]; static SDL_Joystick *joy[4];
    if (!checked) { path=getenv("LBPPC_TEST_VPADS"); checked=1; }
    if (!path || !*path) return;
    const uint64_t now=now_us();
    if (now-last_check<50000) return;
    last_check=now;
    struct stat st;
    if (stat(path,&st)!=0 || (st.st_mtime==seen.st_mtime && st.st_size==seen.st_size)) return;
    seen=st;
    FILE *f=fopen(path,"r");
    if (!f) return;
    static const struct { const char *name; SDL_GamepadButton b; } names[]={
        {"start",SDL_GAMEPAD_BUTTON_START}, {"guide",SDL_GAMEPAD_BUTTON_GUIDE}, {"cross",SDL_GAMEPAD_BUTTON_SOUTH},
        {"circle",SDL_GAMEPAD_BUTTON_EAST}, {"square",SDL_GAMEPAD_BUTTON_WEST}, {"triangle",SDL_GAMEPAD_BUTTON_NORTH},
    };
    int listed[4]={0}; uint32_t held[4]={0};
    char token[96];
    while (fscanf(f,"%95s",token)==1) {
        const int n=atoi(token);
        if (n<1 || n>4) continue;
        listed[n-1]=1;
        for (const char *b=strchr(token,':');b && *b;b=strchr(b+1,'+'))
            for (size_t i=0;i<sizeof(names)/sizeof(*names);++i)
                if (!strncmp(b+1,names[i].name,strlen(names[i].name))) held[n-1]|=1u<<i;
    }
    fclose(f);
    for (int n=0;n<4;++n) {
        if (listed[n] && !ids[n]) {
            char name[48]; snprintf(name,sizeof(name),"LBPPC test controller %d",n+1);
            SDL_VirtualJoystickDesc desc;
            SDL_INIT_INTERFACE(&desc);
            desc.type=SDL_JOYSTICK_TYPE_GAMEPAD;
            desc.naxes=SDL_GAMEPAD_AXIS_COUNT; desc.nbuttons=SDL_GAMEPAD_BUTTON_COUNT;
            desc.button_mask=(1u<<SDL_GAMEPAD_BUTTON_COUNT)-1; desc.axis_mask=(1u<<SDL_GAMEPAD_AXIS_COUNT)-1;
            desc.name=name; desc.vendor_id=0x1d50; desc.product_id=0x6189;
            ids[n]=SDL_AttachVirtualJoystick(&desc);
            joy[n]=ids[n] ? SDL_OpenJoystick(ids[n]) : NULL;
        } else if (!listed[n] && ids[n]) {
            if (joy[n]) SDL_CloseJoystick(joy[n]);
            SDL_DetachVirtualJoystick(ids[n]);
            ids[n]=0; joy[n]=NULL;
        }
        if (joy[n])
            for (size_t i=0;i<sizeof(names)/sizeof(*names);++i)
                SDL_SetJoystickVirtualButton(joy[n],names[i].b,(held[n]>>i)&1);
    }
    SDL_UpdateJoysticks();
    SDL_UpdateGamepads();
    printf("Runtime: test controllers (LBPPC_TEST_VPADS):");
    for (int n=0;n<4;++n) if (ids[n]) printf(" %d%s",n+1,held[n] ? "+" : "");
    printf(" (window focused: %s)\n",SDL_WasInit(SDL_INIT_VIDEO) && SDL_GetKeyboardFocus() ? "yes" : "no");
    fflush(stdout);
}

static SDL_Gamepad *current_gamepad(void) {
    /* SDL drops controller presses while none of the game's windows has the keyboard focus (its default): then the
     * "Controllers in the background" switch (lbp3gpu_pad_background, on by default) could not work, and a second
     * player's controller could not join while player 1 is in another window. background_blocked() decides instead. */
    if (!sdl_ready) SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS,"1");
    if (!sdl_ready) sdl_ready = SDL_WasInit(SDL_INIT_GAMEPAD) ? 1 : SDL_InitSubSystem(SDL_INIT_GAMEPAD) ? 1 : -1;
    if (sdl_ready<0) return NULL;
    test_vpads();
    /* Drop the pads that went away. */
    for (int i=0;i<pad_count;) {
        if (SDL_GamepadConnected(pads[i])) { ++i; continue; }
        if (pads[i]==gamepad) { p1_gone(gamepad); gamepad=NULL; }
        local_player_forget(pads[i]);
        SDL_CloseGamepad(pads[i]);
        pads[i]=pads[--pad_count];
    }
    /* Open the ones that arrived. */
    int count=0;
    SDL_JoystickID *ids=SDL_GetGamepads(&count);
    for (int i=0;ids && i<count && pad_count<MAX_PADS;++i) {
        int open=0;
        for (int j=0;j<pad_count;++j) if (SDL_GetGamepadID(pads[j])==ids[i]) open=1;
        if (!open) {
            SDL_Gamepad *g=SDL_OpenGamepad(ids[i]);
            if (g) {
                pads[pad_count++]=g;
                if (coop_dynamic()) { /* who joins with what, for players' logs */
                    printf("Runtime: controller connected: %s (%d connected)\n",SDL_GetGamepadName(g),pad_count);
                    fflush(stdout);
                }
                p1_back(g);
            }
        }
    }
    SDL_free(ids);
    /* Follow the one in use, while the current one is idle (a pad mirrored onto a virtual one, as DS4Windows does,
     * presses both at once: switching then would flip between them every read). */
    /* Local players' controllers are theirs (LBPPC_LOCAL_PLAYERS): player 1 never follows or takes one. */
    pad_choices_update(); /* merge M-R8: the Players page's controller choice */
    pads_track();
    const int on=coop_on();
    if (pad_choice_fixed(0)) {
        SDL_Gamepad *chosen=pad_chosen(0);
        if (chosen!=gamepad) {
            if (chosen) use_gamepad(chosen);
            else gamepad=NULL;
        }
    } else {
        if (gamepad && pad_reserved(gamepad,0)) gamepad=NULL; /* another player chose it */
        /* Local co-op on: once player 1 used its controller, the others wait to join, whatever is pressed on them. One
         * that was only assigned (a silent virtual pad, a wheel, a keyboard player's) gives way to the one used. */
        if (!(on && p1_locked()) && (!gamepad || !(on ? pad_active(gamepad) : pad_in_use(gamepad))))
            for (int i=0;i<pad_count;++i)
                if (pads[i]!=gamepad && !local_player_owns(pads[i]) && !pad_reserved(pads[i],0) &&
                    (on && gamepad ? pad_active(pads[i]) : pad_in_use(pads[i]))) {
                    use_gamepad(pads[i]);
                    break;
                }
        for (int i=0;!gamepad && i<pad_count;++i)
            if (!local_player_owns(pads[i]) && !pad_reserved(pads[i],0)) use_gamepad(pads[i]);
    }
    p1_note_use();
    local_players_update(pads,pad_count,gamepad);
    return gamepad;
}
/* Button-like outputs (not the stick/axis ones): the bit each sets in d->buttons, or 0 for
 * l2/r2 (handled separately, since they also carry an analog value) and for outputs that are
 * not plain buttons (touchpad sides, half-axes, halfmode, hotkeys). */
static uint32_t button_bit(InputOutput out) {
    switch (out) {
    case OUT_CROSS: return BTN_CROSS; case OUT_CIRCLE: return BTN_CIRCLE;
    case OUT_SQUARE: return BTN_SQUARE; case OUT_TRIANGLE: return BTN_TRIANGLE;
    case OUT_L1: return BTN_L1; case OUT_R1: return BTN_R1;
    case OUT_L3: return BTN_L3; case OUT_R3: return BTN_R3; case OUT_OPTIONS: return BTN_OPTIONS;
    case OUT_PAD_UP: return BTN_UP; case OUT_PAD_DOWN: return BTN_DOWN;
    case OUT_PAD_LEFT: return BTN_LEFT; case OUT_PAD_RIGHT: return BTN_RIGHT;
    default: return 0;
    }
}

/* Host state read once per sample() so every binding is evaluated against the same instant
 * (pressing a key exactly as SDL delivers the gamepad event would otherwise see different
 * states depending on which binding happens to be checked first). */
typedef struct {
    const bool *keys;      /* SDL_GetKeyboardState result, or NULL if no video subsystem */
    SDL_Gamepad *gamepad;   /* current_gamepad() result, or NULL if none connected */
    uint32_t mouse_buttons; /* bbgpu_mouse_take's buttons: SDL_BUTTON_MASK() bits (T5) */
    uint32_t mouse_wheel;   /* bbgpu_mouse_take's wheel: bit 0 up, 1 down, 2 left, 3 right */
    int back_combo;         /* Back drives the touchpad halves (touchpad_combo) */
    int back_down;          /* ... and is held now */
    /* Combos (lshift + leftbutton) with every input held now: a binding whose inputs are all
     * part of a larger held combo does not fire (binding_consumed). */
    const InputBinding *held_combos[OUT_COUNT*INPUT_MAX_BINDINGS_PER_OUTPUT];
    int held_combo_count;
} HostState;

/* A gamepad button as the bindings see it. With the touchpad combo, Back and (while Back is
 * held) d-pad left/right belong to the combo and read as released. */
static int cbutton_held(const HostState *host, int32_t button) {
    if (!host->gamepad) return 0;
    if (host->back_combo && (button==SDL_GAMEPAD_BUTTON_BACK ||
                             (host->back_down && (button==SDL_GAMEPAD_BUTTON_DPAD_LEFT ||
                                                  button==SDL_GAMEPAD_BUTTON_DPAD_RIGHT))))
        return 0;
    return SDL_GetGamepadButton(host->gamepad,(SDL_GamepadButton)button);
}

/* Pads without a touch surface (Xbox and other XInput pads) have only Back for the touchpad,
 * and the game needs both halves (left: gestures, right: key items and the right choice of some
 * prompts). While Back is bound to nothing but touchpad_left (the default), Back + d-pad left or
 * right clicks that half as long as the d-pad is held, and Back alone clicks the left half for
 * 150 ms when it is released, so Back + right does not open the gestures first. */
static int back_combo_wanted(SDL_Gamepad *g, const InputConfig *cfg) {
    if (!g || SDL_GetNumGamepadTouchpads(g)>0) return 0;
    for (int o=0;o<OUT_COUNT;++o)
        for (int i=0;i<cfg->table.binding_count[o];++i) {
            const InputBinding *b=&cfg->table.bindings[o][i];
            if (b->kind==IN_CBUTTON && b->value==SDL_GAMEPAD_BUTTON_BACK && o!=OUT_TOUCHPAD_LEFT) return 0;
        }
    return 1;
}
/* Per player (merge step I1: each local player's controller has its own). */
typedef struct { int was_down, combo; uint64_t click_until; } ComboState;
static void touchpad_combo(const HostState *host, PadData *d, ComboState *s) {
    int side=-1;
    if (host->back_down) {
        if (!s->was_down) s->combo=0;
        const int left=SDL_GetGamepadButton(host->gamepad,SDL_GAMEPAD_BUTTON_DPAD_LEFT);
        const int right=SDL_GetGamepadButton(host->gamepad,SDL_GAMEPAD_BUTTON_DPAD_RIGHT);
        if (left || right) { side=right ? 1 : 0; s->combo=1; }
    } else if (s->was_down && !s->combo) {
        s->click_until=d->timestamp+150000;
    }
    s->was_down=host->back_down;
    if (side<0 && d->timestamp<s->click_until) side=0;
    if (side>=0 && !d->touch_count) touch_click(d,side);
}

/* Evaluates one binding against the current host state (MIX-002/003/004): for a button-like
 * binding, 1 if held, 0 otherwise; for an axis-like binding, the signed contribution in axis
 * units (-127..127, OUT_AXIS_LEFT_X etc. included, scaled from the physical stick/trigger).
 * `is_button_output` tells which of the two readings the caller wants (an axis binding on a
 * button-like output, or vice versa, each have their own threshold rule, applied by the
 * caller -- see OUT-004/OUT-005). */
/* Alt+Enter switches the window between windowed and fullscreen (gpu/shim/window.cpp, upstream issue 20). That Enter
 * isn't the game's (input.ini binds Enter to Options) until it is released, whichever key goes up first. Once a read. */
static int enter_hidden;
static void alt_enter_update(const bool *k) {
    static int was_down;
    const int down=k && (k[SDL_SCANCODE_RETURN] || k[SDL_SCANCODE_KP_ENTER]);
    if (down && !was_down) enter_hidden=k[SDL_SCANCODE_LALT] || k[SDL_SCANCODE_RALT];
    if (!down) enter_hidden=0;
    was_down=down;
}
static int input_held(const HostState *host, const InputBinding *b) {
    switch (b->kind) {
    case IN_KEY: return host->keys && host->keys[b->value] &&
                        !(enter_hidden && (b->value==SDL_SCANCODE_RETURN || b->value==SDL_SCANCODE_KP_ENTER));
    case IN_CBUTTON: return cbutton_held(host,b->value);
    case IN_AXIS: {
        /* OUT-004: a trigger (l2/r2) bound to a button-like output uses the 0..255 trigger
         * threshold. A full stick axis (axis_left_x etc.) bound to a button-like output is not
         * covered by name in the spec; treated like a half-axis (OUT-005's threshold) since it
         * is the same physical reading, just not split by sign at the binding site. */
        if (!host->gamepad) return 0;
        int16_t raw=SDL_GetGamepadAxis(host->gamepad,(SDL_GamepadAxis)b->value);
        if (b->value==SDL_GAMEPAD_AXIS_LEFT_TRIGGER || b->value==SDL_GAMEPAD_AXIS_RIGHT_TRIGGER)
            return trigger(raw)>INPUT_TRIGGER_BUTTON_THRESHOLD;
        return abs(raw>>8)>INPUT_HALF_AXIS_BUTTON_THRESHOLD;
    }
    case IN_AXIS_HALF: {
        if (!host->gamepad) return 0;
        int16_t raw=SDL_GetGamepadAxis(host->gamepad,(SDL_GamepadAxis)b->value);
        int v=raw>>8; /* -128..127 */
        return b->half_sign>0 ? v>INPUT_HALF_AXIS_BUTTON_THRESHOLD : -v>INPUT_HALF_AXIS_BUTTON_THRESHOLD;
    }
    /* MOU-006: mouse bindings only ever fire while bbgpu_mouse_take reported captured=1 --
     * enforced by sample_host() zeroing host->mouse_buttons/mouse_wheel outright when not
     * captured, so this function does not need to re-check capture itself. */
    case IN_MOUSE_BUTTON: return (host->mouse_buttons & SDL_BUTTON_MASK(b->value))!=0;
    case IN_MOUSE_WHEEL: return (host->mouse_wheel & (1u<<b->value))!=0;
    case IN_NONE: default: return 0;
    }
}

/* Combos (shadPS4's "output = a, b, c"): every input held, with priority for the larger one.
 * Holding lshift + leftbutton fires "r2 = lshift, leftbutton" and not "r1 = leftbutton" or a
 * binding on lshift alone, as in shadPS4. Only digital inputs take part (the parser rejects an
 * analog one in a combo), so an analog binding is never consumed. */
static int digital_input(InputKind kind) {
    return kind==IN_KEY || kind==IN_MOUSE_BUTTON || kind==IN_MOUSE_WHEEL || kind==IN_CBUTTON;
}
static int combo_part_held(const HostState *host, InputKind kind, int32_t value) {
    const InputBinding part={kind,value,0,0,{{0}}};
    return input_held(host,&part);
}
static int all_inputs_held(const HostState *host, const InputBinding *b) {
    if (!input_held(host,b)) return 0;
    for (int i=0;i<b->extra_count;++i)
        if (!combo_part_held(host,b->extra[i].kind,b->extra[i].value)) return 0;
    return 1;
}
static int combo_has_input(const InputBinding *combo, InputKind kind, int32_t value) {
    if (combo->kind==kind && combo->value==value) return 1;
    for (int i=0;i<combo->extra_count;++i)
        if (combo->extra[i].kind==kind && combo->extra[i].value==value) return 1;
    return 0;
}
/* True if a held combo with more inputs than `b` contains all of `b`'s inputs. */
static int binding_consumed(const HostState *host, const InputBinding *b) {
    if (!digital_input(b->kind)) return 0;
    for (int c=0;c<host->held_combo_count;++c) {
        const InputBinding *combo=host->held_combos[c];
        if (combo==b || combo->extra_count<=b->extra_count) continue;
        int inside=combo_has_input(combo,b->kind,b->value);
        for (int i=0;inside && i<b->extra_count;++i) inside=combo_has_input(combo,b->extra[i].kind,b->extra[i].value);
        if (inside) return 1;
    }
    return 0;
}
static void find_held_combos(HostState *host, const InputConfig *cfg) {
    host->held_combo_count=0;
    for (int o=0;o<OUT_COUNT;++o)
        for (int i=0;i<cfg->table.binding_count[o];++i) {
            const InputBinding *b=&cfg->table.bindings[o][i];
            if (b->extra_count && all_inputs_held(host,b)) host->held_combos[host->held_combo_count++]=b;
        }
}
static int binding_held(const HostState *host, const InputBinding *b) {
    return all_inputs_held(host,b) && !binding_consumed(host,b);
}
/* Signed axis-unit contribution (-127..127) of one binding toward the stick it is bound to;
 * 0 for anything that is not an axis-like input. A plain key/button bound to a half-axis
 * output contributes a full deflection (KBD-006), matching the previous fixed-layout behavior. */
static int binding_axis_value(const HostState *host, const InputBinding *b, int half_sign) {
    /* Keys and buttons (and combos of them): a full deflection while held. */
    if (digital_input(b->kind)) return binding_held(host,b) ? 127*half_sign : 0;
    switch (b->kind) {
    case IN_AXIS_HALF: {
        if (!host->gamepad) return 0;
        int16_t raw=SDL_GetGamepadAxis(host->gamepad,(SDL_GamepadAxis)b->value);
        int v=raw>>8;
        return b->half_sign>0 ? (v>0 ? v : 0) : (v<0 ? -v : 0);
    }
    case IN_AXIS: /* a full physical axis bound to another full axis output (axis_left_x=axis_right_x) */
        return host->gamepad ? (SDL_GetGamepadAxis(host->gamepad,(SDL_GamepadAxis)b->value)>>8) : 0;
    default: return 0; /* IN_NONE */
    }
}
/* Sums every binding on `out` (MIX-003), clamped to -127..127. */
static int axis_output_value(const HostState *host, const InputConfig *cfg, InputOutput out, int half_sign) {
    long sum=0;
    for (int i=0;i<cfg->table.binding_count[out];++i)
        sum+=binding_axis_value(host,&cfg->table.bindings[out][i],half_sign);
    return sum<-127 ? -127 : sum>127 ? 127 : (int)sum;
}

/* stick_socd: one axis's two half-axis outputs (minus <= 0, plus >= 0). With last_wins, holding
 * both gives the direction pressed most recently (keyboard "snap tap"), so rolling from A to D
 * never sums to a neutral stick that ends a sprint; otherwise (neutral) they add up and cancel,
 * shadPS4's behavior. `*_since` is when each side became active (0 = not active). */
typedef struct { uint64_t minus_since, plus_since; } AxisPairState;
static int resolve_axis_pair(AxisPairState *s, int minus, int plus, int last_wins, uint64_t now) {
    if (minus) { if (!s->minus_since) s->minus_since=now; } else s->minus_since=0;
    if (plus) { if (!s->plus_since) s->plus_since=now; } else s->plus_since=0;
    if (last_wins && minus && plus) {
        if (s->plus_since>s->minus_since) return plus;
        if (s->minus_since>s->plus_since) return minus;
    }
    return minus+plus; /* one side only, or pressed in the same sample */
}

/* Keys, buttons and a d-pad give each half-axis output exactly 0 or +-127; an analog half stick
 * gives anything in between. Only the digital kind is held or shaped below. */
static int stick_value_is_digital(int v) { return v==0 || v==127 || v==-127; }

/* stick_release_delay_ms: when the digital left stick goes back to neutral, keep its last
 * direction for this long, so releasing one key just before pressing the next one does not
 * flash a neutral sample either. Any new direction replaces it immediately. An analog half
 * stick is never held. */
typedef struct { int x, y; uint64_t active_at; } StickReleaseState;
static void hold_stick_on_release(StickReleaseState *s, int *x, int *y, int delay_ms, uint64_t now) {
    if (*x || *y) { s->x=*x; s->y=*y; s->active_at=now; return; }
    if (delay_ms>0 && (s->x || s->y) && stick_value_is_digital(s->x) && stick_value_is_digital(s->y) &&
        now-s->active_at<(uint64_t)delay_ms*1000u) { *x=s->x; *y=s->y; return; }
    s->x=s->y=0;
}

/* stick_circular / stick_turn_rate: make the digital left stick behave like a real thumbstick.
 * Only digital input is shaped (each axis exactly 0 or +-127); an analog half stick and a
 * full-axis binding (the controller default, added after this) are never touched.
 * Measured by cassioKenji (PR #74): the game picks walk or run by the larger axis (a square
 * gate), and it ends a sprint when the stick's direction moves 45 degrees or more between two
 * reads, while the same turn in steps keeps it. So the stick stays on the square (the larger
 * axis is 127 at every angle) unless `circular` puts it on the round gate, and with a turn rate
 * no sample turns more than kStickMaxStepRad. A half turn (A <-> D, W <-> S) has no shortest
 * way round: it goes through forward, or through the right when both ways are sideways. The
 * angle starts fresh from the pressed direction whenever the stick was neutral. */
#define kStickMaxStepRad (30.0*3.14159265358979323846/180.0)
#define kStickHalfTurnRad (170.0*3.14159265358979323846/180.0)
typedef struct { double angle; uint64_t at; int active; } StickShapeState;
static void shape_digital_stick(StickShapeState *s, int *x, int *y, int circular, int turn_rate, uint64_t now) {
    if (!*x && !*y) { s->active=0; return; }
    if (!stick_value_is_digital(*x) || !stick_value_is_digital(*y)) { s->active=0; return; } /* analog: untouched */
    const double pi=3.14159265358979323846;
    double target=atan2((double)*y,(double)*x);
    if (turn_rate>0 && s->active) {
        double diff=fmod(target-s->angle+3.0*pi,2.0*pi)-pi; /* -pi..pi, shortest way round */
        double step=fmin(turn_rate*pi/180.0*(double)(now-s->at)/1e6,kStickMaxStepRad);
        double dir=diff>0 ? 1.0 : -1.0;
        if (fabs(diff)>kStickHalfTurnRad) {
            /* Half way round counter-clockwise is angle+pi/2; forward is y < 0. */
            double hy=sin(s->angle+pi/2.0), hx=cos(s->angle+pi/2.0);
            dir=hy<-1e-9 ? 1.0 : hy>1e-9 ? -1.0 : hx>0 ? 1.0 : -1.0;
        }
        if (fabs(diff)<=step) s->angle=target;
        else s->angle=atan2(sin(s->angle+dir*step),cos(s->angle+dir*step));
    } else {
        s->angle=target;
    }
    s->active=1; s->at=now;
    if (!circular && turn_rate<=0) return; /* off: leave the raw square values untouched */
    /* On the square the larger axis is 127; on the circle the radius is. */
    double c=cos(s->angle), sn=sin(s->angle);
    double k=circular ? 127.0 : 127.0/fmax(fabs(c),fabs(sn));
    int ox=(int)lround(c*k), oy=(int)lround(sn*k);
    *x=ox<-127?-127:ox>127?127:ox;
    *y=oy<-127?-127:oy>127?127:oy;
}
/* The stick and touchpad state a player's sampling keeps between reads (merge step I1: player 1 and each local player
 * 2-4 have their own). */
typedef struct {
    AxisPairState axis_pairs[4]; /* left x, left y, right x, right y */
    StickReleaseState left_release;
    StickShapeState left_shape;
    ComboState combo;
} StickState;
static StickState p1_sticks;
/* Touch ids as the DualShock 4 gives them (touch_ids), per player. next_id starts at 1. */
typedef struct { uint8_t next_id, ids[2]; int down[2]; uint64_t since; } TouchIdState;

/* ---- Local players 2-4 (from LittleBigPlanet 3 PC's runtime_pad.c, merge step I1; console-style joining 2026-12-01)
 * Each further player is another PS4 user (2, 3, 4) with its own pad handle (= the user id), logged in and out through
 * runtime_user_login (sceUserService LOGIN / LOGOUT events: the game's own join and leave). Player 1 keeps the
 * keyboard, the mouse and the controller it last used; the others read their controller through the same input.ini
 * controller bindings, without keyboard or mouse. Called under `lock`.
 *
 * Default (LBPPC_LOCAL_PLAYERS unset), as a PS4: no count to choose. A controller player 1 does not have joins as the
 * next free user when Options/Start or PS/Guide is pressed on it (local_players_join below); once player 1 used its own,
 * no other press on another one changes player 1's ("Player 1's controller", below). Its user stays logged in
 * for LBPPC_COOP_GRACE_MS (5000) after its controller goes, so a dropped Bluetooth link or a replugged cable comes back
 * as the same player (the same controller takes it again without a press); then LOGOUT.
 * LBPPC_LOCAL_PLAYERS=N (a tester's switch, 1..4): the old fixed count instead: players 2..N each take a further
 * controller as soon as it is connected and log out the moment it goes; 1 = one player only, no joining. */
enum { MAX_PLAYERS=4 };
typedef struct {
    SDL_Gamepad *pad;
    int opened, logged_in, hold_after_capture;
    uint8_t connected_count, light[3]; int light_set;
    StickState sticks;
    TouchIdState touch;
    MotionState motion; int motion_sensors; uint64_t motion_last_us;
    /* Console-style joining: joined by a press (logged in while joined), its controller gone since (0: not gone),
     * and that controller's GUID and serial, to know it when it comes back. */
    int joined; uint64_t gone_since; SDL_GUID guid; char serial[64];
} LocalPlayer;
/* [1..3]: users 2-4. [0]: only the guid, serial and gone_since of the controller player 1 used (the rest of player 1 is
 * the code above). */
static LocalPlayer local[MAX_PLAYERS];
static int local_player_count, local_players_fixed; /* read once; tests reset local_player_count to 0 */
static int local_players(void) {
    if (!local_player_count) {
        const char *v=getenv("LBPPC_LOCAL_PLAYERS");
        local_players_fixed=v && *v;
        int count=local_players_fixed ? atoi(v) : MAX_PLAYERS;
        local_player_count=count<1 ? 1 : count>MAX_PLAYERS ? MAX_PLAYERS : count;
        if (local_players_fixed)
            printf("Runtime: %d local players, fixed (LBPPC_LOCAL_PLAYERS)\n",local_player_count);
        else
            printf("Runtime: local co-op: a further controller joins with Options/Start or PS/Guide (up to %d players)\n",
                   local_player_count);
    }
    return local_player_count;
}
static int coop_dynamic(void) { local_players(); return !local_players_fixed; }
/* lbppc.ini local_coop=0 (the launcher's and the in-game menu's "Local co-op", on by default; live): one player, nobody
 * joins, and any controller drives player 1. A tester's LBPPC_LOCAL_PLAYERS wins over it. */
static int coop_off(void) { return coop_dynamic() && !lbp3gpu_local_coop(); }
static int join_down(SDL_Gamepad *g) {
    return g && (SDL_GetGamepadButton(g,SDL_GAMEPAD_BUTTON_START) || SDL_GetGamepadButton(g,SDL_GAMEPAD_BUTTON_GUIDE));
}
static int local_player_owns(SDL_Gamepad *g) {
    for (int p=1;p<MAX_PLAYERS;++p) if (g && local[p].pad==g) return 1;
    return 0;
}
static int sensors_wanted(SDL_Gamepad *g) {
    const char *sensors_env=getenv("LBPPC_MOTION_SENSORS");
    return !(sensors_env && sensors_env[0]=='0') &&
           SDL_GamepadHasSensor(g,SDL_SENSOR_ACCEL) && SDL_GamepadHasSensor(g,SDL_SENSOR_GYRO) &&
           SDL_SetGamepadSensorEnabled(g,SDL_SENSOR_ACCEL,true) && SDL_SetGamepadSensorEnabled(g,SDL_SENSOR_GYRO,true);
}
/* A controller that went away (current_gamepad closes it). */
static void local_player_forget(SDL_Gamepad *g) {
    for (int p=1;p<MAX_PLAYERS;++p) if (local[p].pad==g) local[p].pad=NULL;
}
/* Gives each local player without a controller the next one player 1 does not have; logs them in and out. */
static void pad_identity(LocalPlayer *lp, SDL_Gamepad *g) {
    lp->guid=SDL_GetJoystickGUID(SDL_GetGamepadJoystick(g));
    const char *serial=SDL_GetGamepadSerial(g);
    snprintf(lp->serial,sizeof(lp->serial),"%s",serial ? serial : "");
}
static void local_player_take(LocalPlayer *lp, int p, SDL_Gamepad *g) {
    lp->pad=g;
    ++lp->connected_count;
    lp->motion_sensors=sensors_wanted(lp->pad);
    motion_reset(&lp->motion);
    if (lp->light_set) SDL_SetGamepadLED(lp->pad,lp->light[0],lp->light[1],lp->light[2]);
    pad_identity(lp,g);
    printf("Runtime: player %d controller: %s\n",p+1,SDL_GetGamepadName(lp->pad));
    fflush(stdout);
}

/* ---- Console-style joining (LBPPC_LOCAL_PLAYERS unset) ----
 * A press of Options/Start or PS/Guide on a controller nobody has is confirmed JOIN_CONFIRM_US later, unless in that
 * time a controller somebody has (player 1's included) pressed Options/Start or PS/Guide too, or another free one
 * started its press within that time (then only the first joins): a controller mirrored onto a virtual one (DS4Windows,
 * Steam Input, ViGEm) presses both at once and must not become a second player. */
enum { JOIN_CONFIRM_US=100000 };
typedef struct { SDL_JoystickID id; uint64_t since; int rejected, was_down; } JoinPress;
static JoinPress join_press[MAX_PADS];
static uint64_t coop_grace_us(void) {
    static long ms=-1;
    if (ms<0) {
        const char *v=getenv("LBPPC_COOP_GRACE_MS");
        ms=v && *v ? atol(v) : 5000;
        if (ms<0) ms=0;
    }
    return (uint64_t)ms*1000u;
}
/* `g` is the controller that player `lp` had (the same serial when both have one, else the same GUID). */
static int local_player_same_pad(const LocalPlayer *lp, SDL_Gamepad *g) {
    const char *serial=SDL_GetGamepadSerial(g);
    if (lp->serial[0] && serial && *serial) return strcmp(lp->serial,serial)==0;
    const SDL_GUID guid=SDL_GetJoystickGUID(SDL_GetGamepadJoystick(g));
    return memcmp(&guid,&lp->guid,sizeof(guid))==0;
}
/* A controller nobody has: not player 1's, not a local player's, not chosen on the Players page. */
static int pad_free(SDL_Gamepad *g, SDL_Gamepad *p1) { return g && g!=p1 && !local_player_owns(g) && !pad_reserved(g,-1); }
/* ---- Player 1's controller while others can join (2026-12-02; Ethan's two real controllers) ----
 * Before, player 1 followed every free controller in use while its own was idle: a second player who pressed anything
 * before Start became player 1, and Start then only paused the game. Now, with local co-op on, the controller player 1
 * really used is player 1's as long as it is connected (p1_locked). "Used": a button, a stick or a trigger past half,
 * after the controller was once seen at rest (a wheel's pedal held since it was connected is no use).
 * A mirror (DS4Windows, Steam Input: the same presses on a second controller) is learned: MIRROR_PRESSES presses in a
 * row that both have within JOIN_CONFIRM_US, and not one that only one of them has (that settles it for the connection:
 * somebody else's controller). A mirror never joins and gets no notice; when player 1's own goes silent and the mirror
 * does not, player 1 has the mirror. */
enum { MIRROR_PRESSES=5, MIRROR_BUTTONS=0x7fdf }; /* South .. d-pad right, without Guide: what every kind of pad has */
typedef struct {
    SDL_JoystickID id, vs;         /* vs: player 1's controller the mirror fields are about */
    int idle_seen, active, together, own, mirror, told;
    int press_start;               /* `press` had Start in it: a join press, also when already let go */
    uint32_t inputs;               /* MIRROR_BUTTONS, and the axes past half from bit 16 */
    uint64_t pressed;              /* the last press */
    uint64_t press, p1_press;      /* a press of this one / of player 1's to judge JOIN_CONFIRM_US later (0: none) */
} PadTrack;
static PadTrack pad_tracks[MAX_PADS];
static SDL_JoystickID p1_used_id;  /* player 1's controller, once used */
static int p1_identity_due;        /* local[0] does not have its guid and serial yet */
static uint64_t coop_notice_last; static int coop_notice_count;
static PadTrack *pad_track(SDL_Gamepad *g) {
    const SDL_JoystickID id=g ? SDL_GetGamepadID(g) : 0;
    for (int k=0;id && k<MAX_PADS;++k) if (pad_tracks[k].id==id) return &pad_tracks[k];
    return NULL;
}
static int pad_active(SDL_Gamepad *g) { const PadTrack *t=pad_track(g); return t && t->active; }
static int p1_locked(void) { return gamepad && p1_used_id==SDL_GetGamepadID(gamepad); }
/* After player 1's controller is settled for this read. */
static void p1_note_use(void) {
    if (!gamepad) return;
    if (!p1_locked()) {
        if (!pad_active(gamepad) || background_blocked()) return;
        p1_used_id=SDL_GetGamepadID(gamepad);
        p1_identity_due=1;
    }
    /* While the one that went may still come back (p1_back), that one is remembered, not the one lent meanwhile. */
    if (!p1_identity_due || (local[0].gone_since && now_us()-local[0].gone_since<coop_grace_us())) return;
    pad_identity(&local[0],gamepad);
    local[0].gone_since=0;
    p1_identity_due=0;
}
/* Player 1's controller went away (before it is closed). */
static void p1_gone(SDL_Gamepad *g) {
    if (p1_used_id!=SDL_GetGamepadID(g)) return;
    p1_used_id=0;
    if (p1_identity_due) { p1_identity_due=0; return; } /* only lent: player 1's own is still waited for */
    const uint64_t now=now_us();
    local[0].gone_since=now ? now : 1;
}
/* A controller that just arrived: the one player 1 used, back within the grace time (a Bluetooth drop, a cable), is
 * player 1's again, whatever player 1 had meanwhile. */
static void p1_back(SDL_Gamepad *g) {
    if (!local[0].gone_since || !coop_on() || pad_choice_fixed(0)) return;
    if (now_us()-local[0].gone_since>=coop_grace_us() || !local_player_same_pad(&local[0],g) || pad_reserved(g,0)) return;
    use_gamepad(g);
    p1_used_id=SDL_GetGamepadID(g);
    local[0].gone_since=0;
    p1_identity_due=0;
    printf("Runtime: player 1 controller back\n");
    fflush(stdout);
}
/* How to join, for whoever uses a controller nobody has: once per connection, at most once a minute and five times a
 * session; not for the join press itself, not while the menu is open or everybody plays. */
static void coop_notice(SDL_Gamepad *g, PadTrack *t, uint64_t now) {
    if (t->told || t->press_start || join_down(g) || coop_notice_count>=5 || (coop_notice_last && now-coop_notice_last<60000000u)) return;
    if (bbgpu_overlay_captures_input() || background_blocked()) return;
    for (int p=1;p<local_players();++p) {
        if (pad_choice_fixed(p) || local[p].joined || local[p].pad) continue;
        char text[96];
        snprintf(text,sizeof(text),"Press Options / Start on this controller to join as player %d",p+1);
        const char *name=SDL_GetGamepadName(g);
        lbp3gpu_notice(name ? name : "Controller",text);
        t->told=1;
        ++coop_notice_count;
        coop_notice_last=now;
        printf("Runtime: notice on %s: %s\n",name ? name : "a controller",text);
        fflush(stdout);
        return;
    }
}
/* What each controller does, at every read, before player 1's is chosen. */
static void pads_track(void) {
    const uint64_t now=now_us();
    for (int k=0;k<MAX_PADS;++k) {
        int there=0;
        for (int i=0;i<pad_count;++i) there|=pad_tracks[k].id==SDL_GetGamepadID(pads[i]);
        if (!there) memset(&pad_tracks[k],0,sizeof(pad_tracks[k]));
    }
    uint32_t p1_new=0;
    for (int i=0;i<pad_count;++i) {
        PadTrack *t=pad_track(pads[i]);
        for (int k=0;k<MAX_PADS && !t;++k)
            if (!pad_tracks[k].id) { t=&pad_tracks[k]; t->id=SDL_GetGamepadID(pads[i]); }
        if (!t) continue;
        uint32_t inputs=0;
        for (int b=0;b<15;++b)
            if ((MIRROR_BUTTONS>>b & 1) && SDL_GetGamepadButton(pads[i],(SDL_GamepadButton)b)) inputs|=1u<<b;
        for (int a=0;a<SDL_GAMEPAD_AXIS_COUNT;++a) {
            const int v=SDL_GetGamepadAxis(pads[i],(SDL_GamepadAxis)a);
            if (v>16384 || v<-16384) inputs|=1u<<(16+a);
        }
        const int in_use=pad_in_use(pads[i]);
        if (!in_use) t->idle_seen=1;
        t->active=t->idle_seen && in_use;
        const uint32_t fresh=t->idle_seen ? inputs&~t->inputs : 0;
        t->inputs=inputs;
        if (fresh) {
            t->pressed=now;
            if (!t->press) { t->press=now; t->press_start=0; }
            if (fresh>>SDL_GAMEPAD_BUTTON_START & 1) t->press_start=1;
        }
        if (pads[i]==gamepad) p1_new=fresh&0xffffu;
    }
    const PadTrack *p1=pad_track(gamepad);
    for (int i=0;i<pad_count;++i) {
        PadTrack *t=pad_track(pads[i]);
        if (!t) continue;
        if (!coop_on() || !pad_free(pads[i],gamepad)) { t->press=t->p1_press=0; continue; }
        const SDL_JoystickID vs=p1 ? p1->id : 0;
        if (t->vs!=vs) { t->vs=vs; t->together=t->own=t->mirror=0; t->p1_press=0; }
        if (p1_new && !t->p1_press) t->p1_press=now;
        if (t->p1_press && now-t->p1_press>=JOIN_CONFIRM_US) { /* player 1's press: did this one have it too? */
            if (!t->mirror && t->pressed+JOIN_CONFIRM_US<t->p1_press) t->own=1;
            t->p1_press=0;
        }
        if (!t->press || now-t->press<JOIN_CONFIRM_US) continue;
        const uint64_t press=t->press;
        t->press=0;
        if (p1 && p1->pressed+JOIN_CONFIRM_US>=press) { /* player 1's had it too */
            if (!t->own && !t->mirror && ++t->together>=MIRROR_PRESSES) {
                t->mirror=1;
                printf("Runtime: %s presses what player 1's controller does: taken as its mirror\n",
                       SDL_GetGamepadName(pads[i]));
                fflush(stdout);
            }
            continue;
        }
        if (t->mirror) {
            if (pad_choice_fixed(0) || pad_active(gamepad)) continue;
            printf("Runtime: player 1's controller is silent, its mirror is not: player 1 has the mirror\n");
            use_gamepad(pads[i]);
            p1_used_id=t->id;
            p1_identity_due=1;
            return;
        }
        if (p1) t->own=1;
        int another=0; /* a mirror of another player's controller */
        for (int p=1;p<MAX_PLAYERS;++p) {
            const PadTrack *o=pad_track(local[p].pad);
            another|=o && o->pressed+JOIN_CONFIRM_US>=press;
        }
        /* Only where the press goes nowhere: otherwise player 1 takes this controller (above). */
        if (!another && (p1_locked() || pad_choice_fixed(0))) coop_notice(pads[i],t,now);
    }
}
/* The free controllers whose join press is confirmed now, the earliest first; returns how many. */
static int join_presses(SDL_Gamepad *const *all, int count, SDL_Gamepad *p1, uint64_t now, SDL_Gamepad **ready) {
    int owned_down=join_down(p1);
    for (int p=1;p<MAX_PLAYERS;++p) owned_down|=join_down(local[p].pad);
    /* Forget the presses of controllers that went or were taken. */
    for (int k=0;k<MAX_PADS;++k) {
        if (!join_press[k].id) continue;
        int still=0;
        for (int i=0;i<count;++i) if (SDL_GetGamepadID(all[i])==join_press[k].id && pad_free(all[i],p1)) still=1;
        if (!still) memset(&join_press[k],0,sizeof(join_press[k]));
    }
    for (int i=0;i<count;++i) {
        if (!pad_free(all[i],p1)) continue;
        const SDL_JoystickID id=SDL_GetGamepadID(all[i]);
        JoinPress *e=NULL;
        for (int k=0;k<MAX_PADS && !e;++k) if (join_press[k].id==id) e=&join_press[k];
        for (int k=0;k<MAX_PADS && !e;++k) if (!join_press[k].id) { e=&join_press[k]; e->id=id; }
        if (!e) continue;
        const int down=join_down(all[i]);
        /* Background input off and the game not focused: controllers give the game nothing, joining included. */
        /* Local co-op off: no press counts, and one held while it is turned on again needs a new press. */
        if (coop_off()) e->since=0;
        else if (down && !e->was_down && !e->since && !background_blocked()) {
            e->since=now ? now : 1; e->rejected=owned_down;
            printf("Runtime: join press on %s\n",SDL_GetGamepadName(all[i]));
            fflush(stdout);
        }
        e->was_down=down;
        const PadTrack *t=pad_track(all[i]);
        if (e->since && (owned_down || (t && t->mirror))) e->rejected=1;
    }
    int n=0;
    uint64_t first=0;
    for (;;) { /* the earliest confirmed press next */
        JoinPress *best=NULL;
        for (int k=0;k<MAX_PADS;++k)
            if (join_press[k].since && now-join_press[k].since>=JOIN_CONFIRM_US &&
                (!best || join_press[k].since<best->since)) best=&join_press[k];
        if (!best) break;
        SDL_Gamepad *g=NULL;
        for (int i=0;i<count;++i) if (SDL_GetGamepadID(all[i])==best->id) g=all[i];
        if (n && best->since-first<JOIN_CONFIRM_US) best->rejected=1; /* pressed with an earlier one: its mirror */
        if (best->rejected) {
            printf("Runtime: join press on %s ignored: another controller pressed with it (a mirrored or virtual "
                   "controller?)\n",g ? SDL_GetGamepadName(g) : "a controller");
            fflush(stdout);
        } else if (g) {
            if (!n) first=best->since;
            ready[n++]=g;
        }
        best->since=0; /* held on: no second join until it is let go and pressed again */
    }
    return n;
}
/* The default: players join with a press and leave when their controller is gone for the grace time. */
static void local_players_join(SDL_Gamepad *const *all, int count, SDL_Gamepad *p1) {
    const int players=local_players();
    const uint64_t now=now_us();
    static int told=1;
    const int off=coop_off();
    if (off==told) { /* told: 1 on, 0 off as last logged */
        told=!off;
        printf("Runtime: local co-op %s\n",off ? "off (lbppc.ini local_coop): one player, no joining" : "on again");
        fflush(stdout);
    }
    if (off) { /* also turned off in play: everybody who joined leaves now (the grace time too), as when unplugged */
        for (int p=1;p<players;++p) {
            LocalPlayer *lp=&local[p];
            lp->pad=NULL; lp->joined=0; lp->gone_since=0;
            if (!lp->logged_in) continue;
            lp->logged_in=0;
            runtime_user_login(p+1,0);
            printf("Runtime: player %d left (local co-op off)\n",p+1);
            fflush(stdout);
        }
        SDL_Gamepad *none[MAX_PADS];
        join_presses(all,count,p1,now,none); /* keeps what is held, joins nobody */
        return;
    }
    for (int p=1;p<players;++p) {
        LocalPlayer *lp=&local[p];
        if (pad_choice_fixed(p)) { /* merge M-R8: the Players page chose this player's controller (or none) */
            SDL_Gamepad *chosen=pad_chosen(p);
            if (chosen==p1) chosen=NULL;
            if (chosen!=lp->pad) {
                lp->pad=NULL;
                if (chosen) local_player_take(lp,p,chosen);
            }
            lp->joined=lp->pad!=NULL;
            lp->gone_since=0;
            continue;
        }
        if (lp->pad && pad_reserved(lp->pad,p)) lp->pad=NULL;
        if (!lp->joined || lp->pad) { lp->gone_since=0; continue; }
        if (!lp->gone_since) {
            lp->gone_since=now ? now : 1;
            printf("Runtime: player %d controller gone (logged out in %llu ms unless it comes back)\n",p+1,
                   (unsigned long long)(coop_grace_us()/1000u));
            fflush(stdout);
        }
        for (int i=0;i<count && !lp->pad;++i)
            if (pad_free(all[i],p1) && local_player_same_pad(lp,all[i])) {
                local_player_take(lp,p,all[i]);
                printf("Runtime: player %d controller back\n",p+1);
            }
        if (!lp->pad && now-lp->gone_since>=coop_grace_us()) { lp->joined=0; lp->gone_since=0; }
    }
    SDL_Gamepad *ready[MAX_PADS];
    const int n=join_presses(all,count,p1,now,ready);
    for (int r=0;r<n;++r) {
        /* The lowest free player; when all are taken, the one whose controller has been gone longest. */
        LocalPlayer *slot=NULL; int sp=0;
        for (int p=1;p<players && !slot;++p)
            if (!pad_choice_fixed(p) && !local[p].joined && !local[p].pad) { slot=&local[p]; sp=p; }
        for (int p=1;p<players;++p)
            if (!pad_choice_fixed(p) && local[p].joined && !local[p].pad &&
                (!slot || (slot->gone_since && local[p].gone_since<slot->gone_since))) { slot=&local[p]; sp=p; }
        if (!slot) {
            printf("Runtime: join press on %s: no free player (%d play)\n",SDL_GetGamepadName(ready[r]),players);
            fflush(stdout);
            continue;
        }
        local_player_take(slot,sp,ready[r]);
        slot->joined=1;
        slot->gone_since=0;
        slot->hold_after_capture=1; /* the join press itself is not the new player's first press */
        printf("Runtime: player %d joined (%s)\n",sp+1,SDL_GetGamepadName(ready[r]));
        fflush(stdout);
    }
    for (int p=1;p<players;++p) {
        LocalPlayer *lp=&local[p];
        /* merge M-R8: a player with the keyboard (keyboard_player) is logged in without a controller too. */
        const int present=lp->joined || keyboard_player()==p+1;
        if (present!=lp->logged_in) {
            lp->logged_in=present;
            runtime_user_login(p+1,lp->logged_in);
            if (!present) { printf("Runtime: player %d left (controller gone)\n",p+1); fflush(stdout); }
        }
    }
}
static void local_players_update(SDL_Gamepad *const *all, int count, SDL_Gamepad *p1) {
    if (coop_dynamic()) { local_players_join(all,count,p1); return; }
    const int players=local_players();
    for (int p=1;p<players;++p) {
        LocalPlayer *lp=&local[p];
        if (pad_choice_fixed(p)) { /* merge M-R8: the Players page chose this player's controller (or none) */
            SDL_Gamepad *chosen=pad_chosen(p);
            if (chosen==p1) chosen=NULL;
            if (chosen!=lp->pad) {
                lp->pad=NULL;
                if (chosen) local_player_take(lp,p,chosen);
            }
        } else {
            if (lp->pad && pad_reserved(lp->pad,p)) lp->pad=NULL;
            for (int i=0;!lp->pad && i<count;++i) {
                if (all[i]==p1 || local_player_owns(all[i]) || pad_reserved(all[i],p)) continue;
                local_player_take(lp,p,all[i]);
            }
        }
        /* merge M-R8: a player with the keyboard (keyboard_player) is logged in without a controller too. */
        const int present=lp->pad!=NULL || keyboard_player()==p+1;
        if (present!=lp->logged_in) {
            lp->logged_in=present;
            runtime_user_login(p+1,lp->logged_in);
            if (!present) { printf("Runtime: player %d controller gone\n",p+1); fflush(stdout); }
        }
    }
}
/* True if any binding on `out` is currently held (MIX-002: OR). */
static int button_output_held(const HostState *host, const InputConfig *cfg, InputOutput out) {
    for (int i=0;i<cfg->table.binding_count[out];++i)
        if (binding_held(host,&cfg->table.bindings[out][i])) return 1;
    return 0;
}
/* DZN-001: shadPS4's ApplyDeadzone, ported -- below inner: 0; inner..outer: linear ramp to 127;
 * above outer: 127. Applied to the magnitude, sign preserved. */
static int apply_deadzone(int value, int inner, int outer) {
    int mag=abs(value);
    if (mag<=inner) return 0;
    if (mag>=outer) return value<0 ? -127 : 127;
    long scaled=(127L*(mag-inner))/(outer-inner);
    return value<0 ? -(int)scaled : (int)scaled;
}

/* MIX-004 / DZN-001: combine the destination trigger's bindings before deadzone.
 * A key/button contributes a full press; a later idle axis must not overwrite it.
 * Config limits use 1..127, scaled to the trigger's 0..255 range. Keep the default
 * (1,127) exactly as before so existing trigger sensitivity is unchanged. */
static uint8_t trigger_output_value(const HostState *host, const InputConfig *cfg,
                                    InputOutput out, DeadzoneTarget target) {
    int value=0;
    for (int i=0;i<cfg->table.binding_count[out];++i) {
        const InputBinding *b=&cfg->table.bindings[out][i];
        if (b->kind==IN_AXIS) {
            if (host->gamepad) value+=trigger(SDL_GetGamepadAxis(host->gamepad,(SDL_GamepadAxis)b->value));
        } else if (binding_held(host,b)) value+=255;
    }
    if (value>255) value=255;
    const AxisDeadzone *dz=&cfg->deadzone[target];
    if (dz->inner==1 && dz->outer==127) return (uint8_t)value;
    const int inner=dz->inner*255/127, outer=dz->outer*255/127;
    /* Outer first also makes equal limits a step, including full travel at 127,127. */
    if (value>=outer) return 255;
    if (value<=inner) return 0;
    return (uint8_t)((value-inner)*255/(outer-inner));
}

/* MOU-009: converts raw mouse motion straight into shadPS4's linear response (magnitude*speed +
 * speed_offset*128, over a 33 ms window -- shadPS4's fixed poll interval, kept as the unit
 * mouse_movement_params' defaults are tuned for), with no filtering of the raw delta itself, and
 * then lerps the *output* stick value toward that target instead of jumping straight to it.
 * `smoothed_mouse_stick_x`/`smoothed_mouse_stick_y` (module-level state, same pattern as
 * `last_mouse_sample_us`, kept under their old names despite now holding a stick value rather
 * than a velocity) persist across calls and are reset to 0 whenever capture starts or ends --
 * MOU-005/CNV-002, see the caller in sample_host.
 *
 * History (four iterations, all found by playing, not by a test): the first port of shadPS4's
 * EmulateJoystick clamped speed up to a hard floor (deadzone_offset*128) whenever any motion was
 * seen -- a step function. At a high sample rate (this port's 150 FPS vs. shadPS4's fixed 33 ms/
 * ~30 Hz poll), a slow mouse move delivers tiny per-sample deltas that each jumped straight to
 * that floor and back to 0 the instant motion stopped: "micro-jumps". A second version replaced
 * the floor with a ramp scaling the linear response by each sample's *instantaneous* magnitude
 * (`1 - exp(-magnitude/k)`); that removed the magnitude=0 jump but was still stateless -- during
 * a fast 180-degree reversal, magnitude dips near zero at the inflection point (the hand
 * decelerates, reverses, accelerates), so the ramp reset mid-gesture and felt like the camera
 * stalled exactly when the reversal needed to be fastest; the same statelessness made even a
 * single fast flick from a standstill start slow, since the first sample always began the ramp
 * at 0. A third version filtered *velocity* (dx/dt, dy/dt) with a per-component EMA before the
 * formula, which fixed the reversal stall and slow start, but amplified the mouse's own sampling
 * noise: velocity is a derivative, and dividing small, irregular per-sample dt/dx by each other
 * at a high poll rate makes the filtered input itself noisy, which read as the camera starting
 * "too fast" and feeling jittery/"crispy" even after turning sensitivity down (the jitter isn't
 * in the sensitivity, it's upstream of it).
 *
 * This version moves the smoothing from input space (velocity) to output space (the stick value
 * the player actually perceives as camera rotation): the raw-delta formula runs unfiltered every
 * call (so it reacts immediately, with no reversal-stall or slow-start risk -- there is no
 * velocity history to reset), and only the final x/y stick value is lerped toward that target
 * with the same `alpha=1-exp(-dt_ms/tau_ms)` shape as before. This damps perceptual jitter
 * (whatever noise is in one sample's raw delta can only move the stick part-way toward it) without
 * reintroducing the reversal stall, since a lerp has no near-zero singularity to stall at -- it
 * just lerps straight through a sign change. `tau_ms=25` keeps a flick's 90%-of-target response
 * under 100 ms (imperceptible as lag) while still visibly damping single-pixel-level jitter at
 * high poll rates (tried 15 ms first; 25 ms cut the residual jitter spread by about a fifth for
 * under 35 ms of extra settle time, found by sweeping the constant and comparing both).
 * deadzone_offset no longer gates a floor or a ramp (there is no branch left to gate): it
 * is unused by this formula and kept in MouseParams only because mouse_movement_params still
 * carries three values in input.ini and the launcher still exposes a "Smoothness" slider for it
 * -- T5's follow-up may repurpose or retire it. */
static void mouse_to_axis(float dx, float dy, double dt_ms, const MouseParams *mouse, int *out_x, int *out_y) {
    const double tau_ms=25.0;
    double alpha=1.0-exp(-dt_ms/tau_ms);
    /* Scale the raw delta to "px per 33 ms" (shadPS4's fixed poll window) so the same physical
     * mouse speed produces the same magnitude regardless of this port's actual frame rate --
     * without this, a 150 FPS sample would see 1/4.5 of the delta a 33 ms/~30 Hz sample would for
     * the same hand motion, making sensitivity depend on FPS. This is a plain per-sample scale,
     * not a time filter, so it adds no state and no lag of its own. */
    double sdx=(double)dx*(33.0/dt_ms), sdy=(double)dy*(33.0/dt_ms);
    double magnitude=sqrt(sdx*sdx+sdy*sdy);
    double target_x=0.0, target_y=0.0;
    if (magnitude>=0.01) {
        /* speed_offset*128 is a sizeable minimum push (shadPS4's default, 0.125, is ~16 of 128
         * units) meant to raise the response for slow movement -- but switching it fully on/off
         * right at this magnitude>=0.01 boundary means the slightest jitter around that boundary
         * (the mouse delivering a 0 px sample, then a 1 px sample, then 0 again) toggles a 16-unit
         * contribution on and off every sample. The output lerp smooths that over several frames,
         * but doesn't remove it, since each toggle still perturbs the lerp's target. Fading
         * speed_offset in linearly over a short ramp (0 to ramp_mag) instead of switching it on
         * at full strength removes that remaining source of jitter without changing how a normal,
         * continuous slow movement feels (the ramp covers less than a pixel of travel). */
        const double ramp_mag=1.0;
        double offset_fade=magnitude<ramp_mag ? magnitude/ramp_mag : 1.0;
        double speed=magnitude*mouse->speed+mouse->speed_offset*128.0*offset_fade;
        if (speed>128.0) speed=128.0;
        double angle=atan2(sdy,sdx);
        target_x=cos(angle)*speed;
        target_y=sin(angle)*speed;
    }
    smoothed_mouse_stick_x+=(target_x-smoothed_mouse_stick_x)*alpha;
    smoothed_mouse_stick_y+=(target_y-smoothed_mouse_stick_y)*alpha;
    int x=(int)lround(smoothed_mouse_stick_x), y=(int)lround(smoothed_mouse_stick_y);
    *out_x=x<-127?-127:x>127?127:x;
    *out_y=y<-127?-127:y>127?127:y;
}

/* GUD-002: the loaded config is immutable once published; a reload (F8) builds a whole new one
 * off the pad lock (I/O stays off the hot path) and only the pointer swap happens under `lock`,
 * which already serializes every call into this file through pad_read_state. */
static InputConfig default_config;
static InputConfig *loaded_config; /* NULL until pad_open's first load; falls back to defaults */
static int config_initialized;

static void ensure_config_loaded(void) {
    if (config_initialized) return;
    config_initialized=1;
    input_config_defaults(&default_config);
    char path[1024];
    InputConfig *fresh=malloc(sizeof(*fresh));
    if (fresh && input_config_path(path,sizeof(path)) && input_config_load(fresh,path)) {
        loaded_config=fresh;
        if (fresh->warnings) printf("Input config: %s loaded, %u line(s) ignored (see above)\n",path,fresh->warnings);
        else printf("Input config: %s loaded\n",path);
    } else {
        free(fresh);
        puts("Input config: using built-in defaults");
    }
    bbgpu_input_configure(loaded_config ? loaded_config->mouse.stick!=0 : 0,
                          loaded_config ? loaded_config->toggle_scancode : default_config.toggle_scancode,
                          loaded_config ? loaded_config->reload_scancode : default_config.reload_scancode);
}
/* CFG-008: called once per sample() (under `lock`), reloads if the window thread set the F8
 * flag. The read of the new file (input_config_load, I/O) happens before the critical section
 * that follows would matter, but since sample() itself always runs under `lock` already, the
 * brief extra time here is the same class of work pad_read_state already does under that lock
 * every frame (SDL calls); a config file is small and local, unlike a blocking I/O wait. */
static void reload_config_if_requested(void) {
    if (!bbgpu_input_reload_requested()) return;
    char path[1024];
    InputConfig *fresh=malloc(sizeof(*fresh));
    if (!fresh) return;
    if (input_config_path(path,sizeof(path)) && input_config_load(fresh,path)) {
        InputConfig *old=loaded_config;
        loaded_config=fresh;
        free(old);
        if (fresh->warnings) printf("Input config: %s reloaded, %u line(s) ignored (see above)\n",path,fresh->warnings);
        else printf("Input config: %s reloaded\n",path);
        bbgpu_input_configure(loaded_config->mouse.stick!=0,loaded_config->toggle_scancode,loaded_config->reload_scancode);
    } else {
        free(fresh);
    }
}
/* CFG-003: loaded lazily on the first sample() after scePadOpen rather than inside pad_open
 * itself -- both run under `lock`, and the first call into sample_host() is effectively
 * "on open" from the game's point of view (nothing reads the pad before scePadOpen returns). */
static const InputConfig *active_config(void) {
    ensure_config_loaded();
    return loaded_config ? loaded_config : &default_config;
}

/* Buttons, triggers and the sticks up to their deadzone, for one player's host state and stick state (player 1:
 * keyboard, mouse buttons and its controller; players 2-4: their controller). */
static void map_controls(PadData *d, const HostState *host, const InputConfig *cfg, StickState *st,
                         int *out_lx, int *out_ly, int *out_rx, int *out_ry) {
    /* MIX-001/002: keyboard, controller (and, from T5, mouse) are read together, buttons ORed.
     * OUT_L2/OUT_R2 are skipped here (button_bit returns 0 for them anyway) and handled below,
     * since they also carry an analog value that a plain button/key binding must snap to 255. */
    static const InputOutput plain_buttons[]={
        OUT_CROSS,OUT_CIRCLE,OUT_SQUARE,OUT_TRIANGLE,OUT_L1,OUT_R1,OUT_L3,OUT_R3,OUT_OPTIONS,
        OUT_PAD_UP,OUT_PAD_DOWN,OUT_PAD_LEFT,OUT_PAD_RIGHT,
    };
    for (size_t i=0;i<sizeof(plain_buttons)/sizeof(*plain_buttons);++i) {
        InputOutput out=plain_buttons[i];
        if (button_output_held(host,cfg,out)) d->buttons|=button_bit(out);
    }
    /* OUT-003/OUT-004: derive both the analog value and button bit from the combined,
     * deadzone-adjusted trigger output. Digital bindings still give a full 255 press. */
    d->l2=trigger_output_value(host,cfg,OUT_L2,DEADZONE_L2);
    d->r2=trigger_output_value(host,cfg,OUT_R2,DEADZONE_R2);
    if (d->l2>INPUT_TRIGGER_BUTTON_THRESHOLD) d->buttons|=BTN_L2;
    if (d->r2>INPUT_TRIGGER_BUTTON_THRESHOLD) d->buttons|=BTN_R2;

    /* MIX-003/HLF-001/DZN-001: sticks, summed across sources, then deadzone, then halfmode. */
    /* Half-axis outputs (keys, buttons, half sticks) first: opposite directions are resolved
     * (stick_socd) and a left-stick release can be held briefly (stick_release_delay_ms), so
     * switching A -> D never passes through neutral. Full-axis bindings are added after. */
    const uint64_t now_sample=now_us();
    const int last_wins=cfg->stick_socd_last;
    int lx=resolve_axis_pair(&st->axis_pairs[0],axis_output_value(host,cfg,OUT_AXIS_LEFT_X_MINUS,-1),
                             axis_output_value(host,cfg,OUT_AXIS_LEFT_X_PLUS,1),last_wins,now_sample);
    int ly=resolve_axis_pair(&st->axis_pairs[1],axis_output_value(host,cfg,OUT_AXIS_LEFT_Y_MINUS,-1),
                             axis_output_value(host,cfg,OUT_AXIS_LEFT_Y_PLUS,1),last_wins,now_sample);
    int rx=resolve_axis_pair(&st->axis_pairs[2],axis_output_value(host,cfg,OUT_AXIS_RIGHT_X_MINUS,-1),
                             axis_output_value(host,cfg,OUT_AXIS_RIGHT_X_PLUS,1),last_wins,now_sample);
    int ry=resolve_axis_pair(&st->axis_pairs[3],axis_output_value(host,cfg,OUT_AXIS_RIGHT_Y_MINUS,-1),
                             axis_output_value(host,cfg,OUT_AXIS_RIGHT_Y_PLUS,1),last_wins,now_sample);
    hold_stick_on_release(&st->left_release,&lx,&ly,cfg->stick_release_delay_ms,now_sample);
    shape_digital_stick(&st->left_shape,&lx,&ly,cfg->stick_circular,cfg->stick_turn_rate,now_sample);
    lx+=axis_output_value(host,cfg,OUT_AXIS_LEFT_X,1);
    ly+=axis_output_value(host,cfg,OUT_AXIS_LEFT_Y,1);
    rx+=axis_output_value(host,cfg,OUT_AXIS_RIGHT_X,1);
    ry+=axis_output_value(host,cfg,OUT_AXIS_RIGHT_Y,1);
    lx=lx<-127?-127:lx>127?127:lx; ly=ly<-127?-127:ly>127?127:ly;
    rx=rx<-127?-127:rx>127?127:rx; ry=ry<-127?-127:ry>127?127:ry;
    *out_lx=apply_deadzone(lx,cfg->deadzone[DEADZONE_LEFT_STICK].inner,cfg->deadzone[DEADZONE_LEFT_STICK].outer);
    *out_ly=apply_deadzone(ly,cfg->deadzone[DEADZONE_LEFT_STICK].inner,cfg->deadzone[DEADZONE_LEFT_STICK].outer);
    *out_rx=apply_deadzone(rx,cfg->deadzone[DEADZONE_RIGHT_STICK].inner,cfg->deadzone[DEADZONE_RIGHT_STICK].outer);
    *out_ry=apply_deadzone(ry,cfg->deadzone[DEADZONE_RIGHT_STICK].inner,cfg->deadzone[DEADZONE_RIGHT_STICK].outer);
}
/* Halfmode, the sticks into the pad data, the physical touchpad and the touchpad outputs. */
static void finish_controls(PadData *d, const HostState *host, const InputConfig *cfg, SDL_Gamepad *g,
                            StickState *st, int lx, int ly, int rx, int ry) {
    if (button_output_held(host,cfg,OUT_LEFTJOYSTICK_HALFMODE)) { lx/=2; ly/=2; }
    if (button_output_held(host,cfg,OUT_RIGHTJOYSTICK_HALFMODE)) { rx/=2; ry/=2; }
    d->left_x=(uint8_t)(128+lx); d->left_y=(uint8_t)(128+ly);
    d->right_x=(uint8_t)(128+rx); d->right_y=(uint8_t)(128+ry);

    /* OUT-002: the physical touchpad (real finger position/click) is unaffected by remap. */
    if (g) {
        if ((!host->back_combo && SDL_GetGamepadButton(g,SDL_GAMEPAD_BUTTON_BACK)) ||
            SDL_GetGamepadButton(g,SDL_GAMEPAD_BUTTON_TOUCHPAD))
            d->buttons|=BTN_TOUCHPAD;
        if (SDL_GetNumGamepadTouchpads(g)>0) {
            const int fingers=SDL_GetNumGamepadTouchpadFingers(g,0);
            for (int finger=0;finger<fingers && d->touch_count<2;++finger) {
                bool down=false;
                float x=0, y=0;
                if (SDL_GetGamepadTouchpadFinger(g,0,finger,&down,&x,&y,NULL) && down) {
                    d->touches[d->touch_count++]=(PadTouch){.x=touch_axis(x,1919),
                        .y=touch_axis(y,942),.id=(uint8_t)finger};
                }
            }
        }
        // Back/Select on pads without a touch surface is a left-side click.
        if ((d->buttons & BTN_TOUCHPAD) && !d->touch_count) touch_click(d,0);
        if (host->back_combo) touchpad_combo(host,d,&st->combo);
    }
    /* OUT-001: touchpad_left/center/right outputs, remappable, independent of the physical pad. */
    if (button_output_held(host,cfg,OUT_TOUCHPAD_LEFT)) touch_click(d,0);
    if (button_output_held(host,cfg,OUT_TOUCHPAD_RIGHT)) touch_click(d,1);
    if (button_output_held(host,cfg,OUT_TOUCHPAD_CENTER)) { d->buttons|=BTN_TOUCHPAD; d->touch_count=1; d->touches[0]=(PadTouch){.x=960,.y=471,.id=0}; }
}

static int sampling_for_dialog; /* sample_host reads the pad even while the overlay has it */
static void sample_host(PadData *d) {
    memset(d,0,sizeof(*d));
    d->left_x=d->left_y=d->right_x=d->right_y=128;
    d->orientation[3]=1.0f;
    d->acceleration[1]=1.0f; /* held level and still: 1 G up */
    d->connected=1; d->connected_count=connected_count ? connected_count : 1;
    d->timestamp=now_us();
    SDL_Gamepad *g=current_gamepad();
    /* The controller as it is now, not as the window thread last took its events (up to a
     * millisecond or two before): SDL locks its joysticks for this itself. */
    if (g) SDL_UpdateGamepads();
    if (!sampling_for_dialog && bbgpu_overlay_captures_input()) return; /* settings menu open: neutral input */
    if (!sampling_for_dialog && background_blocked()) return; /* merge M-R8: background input off, not focused */
    const InputConfig *cfg=active_config();
    alt_enter_update(SDL_WasInit(SDL_INIT_VIDEO) ? SDL_GetKeyboardState(NULL) : NULL);
    BbMouseInput mouse; bbgpu_mouse_take(&mouse); /* MOU-008: drains dx/dy; buttons/wheel persist */
    /* merge M-R8: the keyboard and mouse are another player's (or nobody's): player 1 reads its controller only. */
    const int p1_keyboard=keyboard_player()==1;
    if (!p1_keyboard) { mouse.captured=0; mouse.buttons=0; mouse.wheel=0; }
    static HostState host; /* ~1 KB with the held-combo list: kept off the game thread's stack */
    /* Mouse as the touchpad: its left and middle buttons and wheel are the touchpad's, not their bindings'. */
    const int touch_mouse=mouse.captured && cfg->mouse.stick==3;
    /* For the text dialog only controllers count: the keyboard is typing (Space is often Cross), Enter/Esc end it. */
    host=(HostState){SDL_WasInit(SDL_INIT_VIDEO) && !sampling_for_dialog && p1_keyboard ? SDL_GetKeyboardState(NULL) : NULL, g,
        mouse.captured && !sampling_for_dialog ? mouse.buttons & (touch_mouse ? ~(SDL_BUTTON_LMASK|SDL_BUTTON_MMASK) : ~0u) : 0,
        mouse.captured && !touch_mouse && !sampling_for_dialog ? mouse.wheel : 0, 0, 0, {0}, 0};
    /* The free camera (runtime_lbp3_60fps.c, LBP3_FREECAM) holds the keyboard (bit 1) and the controller (bit 2): the
     * game gets neither while it flies. */
    if (runtime_freecam_capture & 1) host.keys=NULL;
    if (runtime_freecam_capture & 2) { host.gamepad=NULL; g=NULL; }
    host.back_combo=back_combo_wanted(g,cfg);
    host.back_down=host.back_combo && SDL_GetGamepadButton(g,SDL_GAMEPAD_BUTTON_BACK);
    find_held_combos(&host,cfg);
    int lx, ly, rx, ry;
    map_controls(d,&host,cfg,&p1_sticks,&lx,&ly,&rx,&ry);

    /* CNV-001/MOU-009: the mouse contribution is added after the stick's own deadzone, not
     * before it -- mouse_to_axis's own output-value lerp already keeps small/slow motion from
     * producing a jumpy or oversized contribution (see its doc comment), so running the result
     * through apply_deadzone too would just chop off the small end of an already-smooth curve. */
    if (mouse.captured && (cfg->mouse.stick==1 || cfg->mouse.stick==2)) {
        uint64_t now=now_us();
        double dt_ms=last_mouse_sample_us ? (double)(now-last_mouse_sample_us)/1000.0 : 33.0;
        if (dt_ms<1.0) dt_ms=1.0;
        if (dt_ms>100.0) dt_ms=100.0;
        last_mouse_sample_us=now;
        const float sx=mouse.dx*input_mouse_scale_x(&cfg->mouse), sy=mouse.dy*input_mouse_scale_y(&cfg->mouse);
        int mx=0, my=0;
        mouse_to_axis(sx,sy,dt_ms,&cfg->mouse,&mx,&my);
        int *tx=cfg->mouse.stick==1 ? &lx : &rx, *ty=cfg->mouse.stick==1 ? &ly : &ry;
        *tx+=mx; *ty+=my;
        *tx=*tx<-127?-127:*tx>127?127:*tx; *ty=*ty<-127?-127:*ty>127?127:*ty;
    } else {
        /* MOU-005/CNV-002: no stale dt or velocity-filter memory survives a capture gap -- the
         * next capture must start the EMA fresh, not carry over speed from before the gap. */
        last_mouse_sample_us=0;
        smoothed_mouse_stick_x=smoothed_mouse_stick_y=0.0;
    }
    finish_controls(d,&host,cfg,g,&p1_sticks,lx,ly,rx,ry);

    /* PC-02A: the mouse as a finger on the touchpad (runtime_mouse_touch.h), when no real finger is. */
    static MouseTouch mouse_touch;
    static MouseTouchOut touch;      /* the finger as of the last game frame */
    static BbMouseFrame touch_frame; /* the mouse totals it was moved to */
    static int touch_active;
    if (touch_mouse) {
        /* Left is Cross with the finger kept down: held, it keeps placing as Cross does (the
         * touchpad pushed in is one tap to the game). Middle pushes the touchpad in. */
        const int left=(mouse.buttons & SDL_BUTTON_LMASK)!=0, middle=(mouse.buttons & SDL_BUTTON_MMASK)!=0;
        /* The finger moves once a game frame, by the mouse's motion and wheel steps between two
         * flips (bbgpu_mouse_frame): moved at every read, frames got 2 or 3 reads' worth. */
        BbMouseFrame frame; bbgpu_mouse_frame(&frame);
        if (!touch_active) { touch_frame=frame; touch_active=1; }
        if (frame.frame!=touch_frame.frame) {
            const float dx=(float)(frame.dx-touch_frame.dx), dy=(float)(frame.dy-touch_frame.dy);
            const int steps=frame.wheel-touch_frame.wheel;
            touch_frame=frame;
            const int ctrl=host.keys && (host.keys[SDL_SCANCODE_LCTRL] || host.keys[SDL_SCANCODE_RCTRL]);
            mouse_touch_update(&mouse_touch,dx*input_mouse_scale_x(&cfg->mouse),dy*input_mouse_scale_y(&cfg->mouse),
                               MOUSE_TOUCH_SCALE*cfg->mouse.speed,left || middle,steps,ctrl,d->timestamp,&touch);
        }
        if (!d->touch_count) {
            d->touch_count=(uint8_t)touch.count;
            for (int i=0;i<touch.count;++i) d->touches[i]=(PadTouch){.x=touch.x[i],.y=touch.y[i],.id=touch.id[i]};
        }
        if (left) d->buttons|=BTN_CROSS;
        if (middle) d->buttons|=BTN_TOUCHPAD;
    } else {
        mouse_touch_reset(&mouse_touch);
        memset(&touch,0,sizeof(touch));
        touch_active=0;
    }

    /* PC-03: motion. The sensors, then the virtual tilt (tilt_* bindings, or BB_PAD_FILE's
     * tilt=), which replaces their roll and pitch while away from level. */
    const float dt=motion_last_us ? (float)(d->timestamp-motion_last_us)*1e-6f : 0.0f;
    motion_last_us=d->timestamp;
    if (g && motion_sensors) {
        float accel[3], gyro[3];
        if (SDL_GetGamepadSensorData(g,SDL_SENSOR_ACCEL,accel,3) && SDL_GetGamepadSensorData(g,SDL_SENSOR_GYRO,gyro,3)) {
            scale_gyro(gyro); /* merge M-R8: the Players page's motion sensitivity (1 = as read) */
            motion_sensor_sample(&motion,accel,gyro,dt);
        }
    }
    const float roll=(axis_output_value(&host,cfg,OUT_TILT_RIGHT,1)-axis_output_value(&host,cfg,OUT_TILT_LEFT,1))/127.0f
                     +injected_tilt[0];
    const float pitch=(axis_output_value(&host,cfg,OUT_TILT_BACK,1)-axis_output_value(&host,cfg,OUT_TILT_FORWARD,1))/127.0f
                      +injected_tilt[1];
    motion_virtual_tilt(&motion,roll,pitch,dt);
    motion_fill(&motion,d->orientation,d->acceleration,d->angular_velocity);
}
/* BB_PAD_FILE=<file>: scripted input for automated runs. The file holds whitespace-separated
 * tokens, re-read when it changes: button names (cross circle square triangle l1 r1 l2 r2 l3 r3
 * options touchpad touchpad_left touchpad_right up down left right) are held while listed;
 * touchpad defaults to a left-side click; lx= ly= rx= ry= (0..255) override
 * the sticks; tilt=roll,pitch (each -1..1) tilts the pad like the tilt_* bindings; finger=x,y
 * holds a finger on the touchpad there (0..1919, 0..942; with touchpad, pushed in there). An
 * empty file releases everything. */
static struct { uint32_t buttons; int stick[4]; int touch_side; int finger[2]; } injected={0,{-1,-1,-1,-1},-1,{-1,-1}};
static int replay_armed;      /* 1 while a BB_PAD_REPLAY recording plays, 2 once it ended */
static uint64_t replay_start; /* 0: (re)start at the next sample */
static void read_inject(void) {
    static const char *path; static int checked; static uint64_t last_check; static struct timespec mtime;
    if (!checked) { path=getenv("BB_PAD_FILE"); checked=1; }
    if (!path || !*path) return;
    uint64_t now=now_us();
    if (now-last_check<20000) return;
    last_check=now;
    struct stat st;
    if (stat(path,&st)!=0) return;
#ifdef _WIN32
    /* Whole-second mtimes: the size tells two edits within a second apart. */
    if (st.st_mtime==mtime.tv_sec && st.st_size==mtime.tv_nsec) return;
    mtime=(struct timespec){st.st_mtime,(long)st.st_size};
#else
    if (st.st_mtim.tv_sec==mtime.tv_sec && st.st_mtim.tv_nsec==mtime.tv_nsec) return;
    mtime=st.st_mtim;
#endif
    FILE *f=fopen(path,"r");
    if (!f) return;
    static const struct { const char *name; uint32_t ps; } names[]={
        {"cross",BTN_CROSS}, {"circle",BTN_CIRCLE}, {"square",BTN_SQUARE}, {"triangle",BTN_TRIANGLE},
        {"l1",BTN_L1}, {"r1",BTN_R1}, {"l2",BTN_L2}, {"r2",BTN_R2}, {"l3",BTN_L3}, {"r3",BTN_R3},
        {"options",BTN_OPTIONS}, {"touchpad",BTN_TOUCHPAD},
        {"up",BTN_UP}, {"down",BTN_DOWN}, {"left",BTN_LEFT}, {"right",BTN_RIGHT},
    };
    static const char *sticks[]={"lx=","ly=","rx=","ry="};
    injected.buttons=0;
    injected.touch_side=-1;
    for (int i=0;i<4;++i) injected.stick[i]=-1;
    injected_tilt[0]=injected_tilt[1]=0.0f;
    injected.finger[0]=injected.finger[1]=-1;
    char token[64];
    while (fscanf(f,"%63s",token)==1) {
        if (!strcmp(token,"replay") && replay_armed!=1) { replay_armed=1; replay_start=0; } /* BB_PAD_REPLAY */
        if (!strcmp(token,"touchpad_left") || !strcmp(token,"touchpad_right")) {
            injected.buttons|=BTN_TOUCHPAD;
            injected.touch_side=!strcmp(token,"touchpad_right");
        }
        for (size_t i=0;i<sizeof(names)/sizeof(*names);++i) if (!strcmp(token,names[i].name)) injected.buttons|=names[i].ps;
        for (int i=0;i<4;++i) if (!strncmp(token,sticks[i],3)) { int v=atoi(token+3); injected.stick[i]=v<0 ? 0 : v>255 ? 255 : v; }
        if (!strncmp(token,"tilt=",5)) sscanf(token+5,"%f,%f",&injected_tilt[0],&injected_tilt[1]);
        if (!strncmp(token,"finger=",7)) sscanf(token+7,"%d,%d",&injected.finger[0],&injected.finger[1]);
    }
    fclose(f);
    printf("Runtime: pad file: buttons 0x%x sticks %d %d %d %d tilt %.2f %.2f\n",injected.buttons,
           injected.stick[0],injected.stick[1],injected.stick[2],injected.stick[3],injected_tilt[0],injected_tilt[1]);
}
/* BB_PAD_RECORD=<file>: F9 starts and stops recording the pad state (gamepad or keyboard) with
 * the time since F9; BB_PAD_REPLAY=<file> plays such a recording back, started by the token
 * "replay" in BB_PAD_FILE (scripted tests repeat a route the player ran once). Lines: ms buttons
 * lx ly rx ry l2 r2, written when the state changes. */
typedef struct { uint32_t ms, buttons; uint8_t axes[4], l2, r2; } PadSample;
static FILE *record_file;
static uint64_t record_start;
static PadSample record_last;
static void record_sample(const PadData *d) {
    static const char *path; static int checked, f9_was_down;
    if (!checked) { path=getenv("BB_PAD_RECORD"); checked=1; }
    if (!path || !*path || !sdl_ready) return;
    const bool *k=SDL_GetKeyboardState(NULL);
    const int f9=k && k[SDL_SCANCODE_F9];
    if (f9 && !f9_was_down) {
        if (record_file) {
            fclose(record_file); record_file=NULL;
            printf("Runtime: pad recording stopped (%s)\n",path);
        } else if ((record_file=fopen(path,"w"))) {
            record_start=now_us();
            memset(&record_last,0xff,sizeof(record_last));
            printf("Runtime: pad recording started (%s, F9 stops)\n",path);
        } else {
            /* e.g. C:\ itself, which needs administrator rights: said, not silently nothing. */
            printf("Runtime: pad recording cannot write %s: %s\n",path,strerror(errno));
        }
    }
    f9_was_down=f9;
    if (!record_file) return;
    PadSample s={(uint32_t)((now_us()-record_start)/1000),d->buttons,
                 {d->left_x,d->left_y,d->right_x,d->right_y},d->l2,d->r2};
    if (s.buttons==record_last.buttons && !memcmp(s.axes,record_last.axes,4) &&
        s.l2==record_last.l2 && s.r2==record_last.r2) return;
    record_last=s;
    fprintf(record_file,"%u %u %u %u %u %u %u %u\n",s.ms,s.buttons,s.axes[0],s.axes[1],s.axes[2],
            s.axes[3],s.l2,s.r2);
    fflush(record_file);
}
static PadSample *replay; static size_t replay_count, replay_next;
static void replay_sample(PadData *d) {
    if (!replay_armed) return;
    if (!replay_start) {
        /* Read at every start: a test with several routes writes the next one into the same file
         * (read once, every later "replay" played the first route again). */
        {
            replay_count=0;
            const char *path=getenv("BB_PAD_REPLAY");
            FILE *f=path ? fopen(path,"r") : NULL;
            PadSample s; unsigned v[8]; size_t cap=0;
            while (f && fscanf(f,"%u %u %u %u %u %u %u %u",&v[0],&v[1],&v[2],&v[3],&v[4],&v[5],&v[6],&v[7])==8) {
                s=(PadSample){v[0],v[1],{(uint8_t)v[2],(uint8_t)v[3],(uint8_t)v[4],(uint8_t)v[5]},(uint8_t)v[6],(uint8_t)v[7]};
                if (replay_count==cap && !(replay=realloc(replay,(cap=cap ? cap*2 : 1024)*sizeof(*replay)))) break;
                replay[replay_count++]=s;
            }
            if (f) fclose(f);
            printf("Runtime: pad replay of %zu samples from %s\n",replay_count,path ? path : "(unset)");
        }
        replay_start=now_us();
        replay_next=0;
    }
    const uint32_t ms=(uint32_t)((now_us()-replay_start)/1000);
    while (replay_next<replay_count && replay[replay_next].ms<=ms) ++replay_next;
    if (!replay_next) return;
    if (replay_next==replay_count && ms>replay[replay_count-1].ms+500) {
        if (replay_armed==1) { puts("Runtime: pad replay finished"); replay_armed=2; }
        return;
    }
    const PadSample *s=&replay[replay_next-1];
    d->buttons=s->buttons;
    d->left_x=s->axes[0]; d->left_y=s->axes[1]; d->right_x=s->axes[2]; d->right_y=s->axes[3];
    d->l2=s->l2; d->r2=s->r2;
}
/* After the menu or the text dialog closes, buttons still held (the Cross that accepted a
 * name) stay hidden until released: the game would take them as a new press. */
static int hold_after_capture;
/* Touches as the DualShock 4 reports them: every finger that goes down gets a new id (1..127, kept
 * while it stays down) and the time since the first one went down. With id 0 and no hold time
 * the game ignores touchpad presses: no gesture menu from the touchpad, Back or a key. */
static void touch_ids(PadData *d, TouchIdState *s) {
    for (int i=0;i<2;++i) {
        const int now=i<d->touch_count;
        if (now && !s->down[i]) { s->ids[i]=s->next_id; s->next_id=s->next_id>=127 ? 1 : s->next_id+1; }
        s->down[i]=now;
        if (now) d->touches[i].id=s->ids[i];
    }
    if (!d->touch_count) s->since=0;
    else if (!s->since) s->since=d->timestamp;
    d->touch_held_time=d->touch_count ? (uint32_t)(d->timestamp-s->since) : 0;
}
static TouchIdState p1_touch_ids={.next_id=1};
void bbgpu_input_note_read(void); /* gpu/shim/bbgpu.cpp: input freshness log */
/* lbppc (LBPPC_POS_LOG, test): the buttons the game read since the last world step, and the left stick last read. */
uint32_t runtime_pad_buttons_seen;
uint8_t runtime_pad_left_stick[2];
static void sample(PadData *d) {
    bbgpu_input_note_read();
    reload_config_if_requested();
    sample_host(d);
    if (bbgpu_overlay_captures_input()) { hold_after_capture=1; return; }
    { /* buttons held when the free camera lets go stay hidden until released, as after the menu */
        static int was_captured;
        if (was_captured && !runtime_freecam_capture) hold_after_capture=1;
        was_captured=runtime_freecam_capture;
    }
    record_sample(d);
    read_inject();
    replay_sample(d);
    d->buttons|=injected.buttons;
    if (injected.finger[0]>=0) {
        d->touch_count=1;
        d->touches[0]=(PadTouch){.x=(uint16_t)(injected.finger[0]>1919 ? 1919 : injected.finger[0]),
                                 .y=(uint16_t)(injected.finger[1]<0 ? 0 : injected.finger[1]>942 ? 942 : injected.finger[1])};
    } else if (injected.touch_side>=0) touch_click(d,injected.touch_side);
    else if ((d->buttons & BTN_TOUCHPAD) && !d->touch_count) touch_click(d,0);
    if (injected.buttons & BTN_L2) d->l2=255;
    if (injected.buttons & BTN_R2) d->r2=255;
    uint8_t *axes[4]={&d->left_x,&d->left_y,&d->right_x,&d->right_y};
    for (int i=0;i<4;++i) if (injected.stick[i]>=0) *axes[i]=(uint8_t)injected.stick[i];
    touch_ids(d,&p1_touch_ids);
    if (hold_after_capture) {
        if (d->buttons) d->buttons=0;
        else hold_after_capture=0;
    }
    __atomic_fetch_or(&runtime_pad_buttons_seen,d->buttons,__ATOMIC_RELAXED);
    runtime_pad_left_stick[0]=d->left_x; runtime_pad_left_stick[1]=d->left_y;
}

/* Local player 2-4's pad data: its controller through the input.ini controller bindings (no keyboard or mouse, no
 * BB_PAD_FILE / recording: those are player 1's). Neutral and not connected while it has no controller. */
static void sample_local(PadData *d, LocalPlayer *lp) {
    memset(d,0,sizeof(*d));
    d->left_x=d->left_y=d->right_x=d->right_y=128;
    d->orientation[3]=1.0f;
    d->acceleration[1]=1.0f;
    d->timestamp=now_us();
    current_gamepad(); /* controllers that came or went */
    /* merge M-R8: the player the Players page gave the keyboard reads it (with or without a controller). */
    const int keyboard=keyboard_player()==(int)(lp-local)+1;
    d->connected=lp->pad!=NULL || keyboard;
    d->connected_count=lp->connected_count ? lp->connected_count : keyboard ? 1 : 0;
    if (!lp->pad && !keyboard) return;
    if (lp->pad) SDL_UpdateGamepads();
    if (!sampling_for_dialog && bbgpu_overlay_captures_input()) { lp->hold_after_capture=1; return; }
    if (background_blocked()) return; /* merge M-R8: background input off, not focused */
    const InputConfig *cfg=active_config();
    static HostState host; /* under `lock`, as sample_host's */
    host=(HostState){keyboard && !sampling_for_dialog && SDL_WasInit(SDL_INIT_VIDEO) ? SDL_GetKeyboardState(NULL) : NULL,
                     lp->pad,0,0,0,0,{0},0};
    host.back_combo=back_combo_wanted(lp->pad,cfg);
    host.back_down=host.back_combo && SDL_GetGamepadButton(lp->pad,SDL_GAMEPAD_BUTTON_BACK);
    find_held_combos(&host,cfg);
    int lx, ly, rx, ry;
    map_controls(d,&host,cfg,&lp->sticks,&lx,&ly,&rx,&ry);
    finish_controls(d,&host,cfg,lp->pad,&lp->sticks,lx,ly,rx,ry);
    const float dt=lp->motion_last_us ? (float)(d->timestamp-lp->motion_last_us)*1e-6f : 0.0f;
    lp->motion_last_us=d->timestamp;
    if (lp->pad && lp->motion_sensors) {
        float accel[3], gyro[3];
        if (SDL_GetGamepadSensorData(lp->pad,SDL_SENSOR_ACCEL,accel,3) && SDL_GetGamepadSensorData(lp->pad,SDL_SENSOR_GYRO,gyro,3)) {
            scale_gyro(gyro); /* merge M-R8 */
            motion_sensor_sample(&lp->motion,accel,gyro,dt);
        }
    }
    const float roll=(axis_output_value(&host,cfg,OUT_TILT_RIGHT,1)-axis_output_value(&host,cfg,OUT_TILT_LEFT,1))/127.0f;
    const float pitch=(axis_output_value(&host,cfg,OUT_TILT_BACK,1)-axis_output_value(&host,cfg,OUT_TILT_FORWARD,1))/127.0f;
    motion_virtual_tilt(&lp->motion,roll,pitch,dt);
    motion_fill(&lp->motion,d->orientation,d->acceleration,d->angular_velocity);
    touch_ids(d,&lp->touch);
    if (lp->hold_after_capture && !sampling_for_dialog) {
        if (d->buttons) d->buttons=0;
        else lp->hold_after_capture=0;
    }
}
/* The free camera's controller state (runtime_lbp3_60fps.c, from LittleBigPlanet 3 PC; merge steps S1/X1): player 1's
 * controller, sticks -1..1 (lx ly rx ry), triggers 0..1 (l2 r2) and the PS4 button bits of its face buttons, shoulders
 * and d-pad (the controller's own layout: input.ini remaps the game's input, not the camera's); BB_PAD_FILE's sticks
 * and buttons too (tests). 0 = no controller and nothing injected. */
int runtime_pad_freecam_read(float axes[6], uint32_t *buttons) {
    static const struct { SDL_GamepadButton b; uint32_t ps; } map[]={
        {SDL_GAMEPAD_BUTTON_SOUTH,BTN_CROSS}, {SDL_GAMEPAD_BUTTON_EAST,BTN_CIRCLE}, {SDL_GAMEPAD_BUTTON_WEST,BTN_SQUARE},
        {SDL_GAMEPAD_BUTTON_NORTH,BTN_TRIANGLE}, {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER,BTN_L1},
        {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER,BTN_R1}, {SDL_GAMEPAD_BUTTON_LEFT_STICK,BTN_L3},
        {SDL_GAMEPAD_BUTTON_RIGHT_STICK,BTN_R3}, {SDL_GAMEPAD_BUTTON_START,BTN_OPTIONS},
        {SDL_GAMEPAD_BUTTON_DPAD_UP,BTN_UP}, {SDL_GAMEPAD_BUTTON_DPAD_DOWN,BTN_DOWN},
        {SDL_GAMEPAD_BUTTON_DPAD_LEFT,BTN_LEFT}, {SDL_GAMEPAD_BUTTON_DPAD_RIGHT,BTN_RIGHT},
    };
    static const SDL_GamepadAxis ax[6]={SDL_GAMEPAD_AXIS_LEFTX,SDL_GAMEPAD_AXIS_LEFTY,SDL_GAMEPAD_AXIS_RIGHTX,
                                        SDL_GAMEPAD_AXIS_RIGHTY,SDL_GAMEPAD_AXIS_LEFT_TRIGGER,SDL_GAMEPAD_AXIS_RIGHT_TRIGGER};
    pthread_mutex_lock(&lock);
    SDL_Gamepad *g=current_gamepad();
    int ok=0;
    *buttons=0;
    for (int i=0;i<6;++i) axes[i]=0.0f;
    if (g) {
        for (size_t i=0;i<sizeof(map)/sizeof(*map);++i) if (SDL_GetGamepadButton(g,map[i].b)) *buttons|=map[i].ps;
        for (int i=0;i<6;++i) axes[i]=SDL_GetGamepadAxis(g,ax[i])/32767.0f;
        ok=1;
    }
    read_inject();
    if (injected.buttons || injected.stick[0]>=0 || injected.stick[1]>=0 || injected.stick[2]>=0 || injected.stick[3]>=0) {
        for (int i=0;i<4;++i) if (injected.stick[i]>=0) axes[i]=(injected.stick[i]-128)/127.0f;
        *buttons|=injected.buttons;
        if (injected.buttons & BTN_L2) axes[4]=1.0f;
        if (injected.buttons & BTN_R2) axes[5]=1.0f;
        ok=1;
    }
    pthread_mutex_unlock(&lock);
    return ok;
}
/* The local player of a pad handle (2..4, opened), or NULL (handle 1 is player 1's, `opened`). */
static LocalPlayer *local_of(int32_t handle) {
    return handle>=2 && handle<=local_players() && local[handle-1].opened ? &local[handle-1] : NULL;
}
static int handle_ok(int32_t handle) { return (handle==PAD_HANDLE && opened) || local_of(handle); }

static ABI int32_t pad_init(void) { pthread_mutex_lock(&lock); initialized=1; pthread_mutex_unlock(&lock); return 0; }
static ABI int32_t pad_open(int32_t user, int32_t type, int32_t index, const void *param) {
    (void)param;
    if (!initialized) return ERR_NOT_INITIALIZED;
    if (user<1 || user>local_players()) return ERR_INVALID_ARG;
    if (type!=0 && type!=2) return ERR_INVALID_ARG; /* standard / special port */
    if (index) return ERR_INVALID_ARG;
    pthread_mutex_lock(&lock);
    int *flag=user==1 ? &opened : &local[user-1].opened;
    if (user>1 && !local[user-1].touch.next_id) local[user-1].touch.next_id=1;
    int already=*flag; *flag=1;
    pthread_mutex_unlock(&lock);
    if (already) return ERR_ALREADY_OPENED;
    if (user==1) puts("Runtime: pad opened for user 1 (SDL gamepad or keyboard)");
    else printf("Runtime: pad opened for user %d (its own controller)\n",(int)user);
    return user; /* the handle is the user id: PAD_HANDLE for user 1 */
}
static ABI int32_t pad_close(int32_t handle) {
    pthread_mutex_lock(&lock);
    LocalPlayer *lp=local_of(handle);
    int32_t r=0;
    if (lp) lp->opened=0;
    else if (handle==PAD_HANDLE && opened) opened=0;
    else r=ERR_INVALID_HANDLE;
    pthread_mutex_unlock(&lock);
    return r;
}
/* Video recording (from LittleBigPlanet 3 PC's runtime_pad.c, R16b/R16c; merge M-R7): the marker button and this read
 * as the game got it, for the input log next to a video (gpu/shim/lbp3_record_input.cpp). Only while a recording
 * wants inputs (lbp3_record_inputs_wanted). Under `lock`; p = player 0..3, g = its controller (or NULL). */
static void record_marker_check(PadData *d, int p) {
    static int prev[MAX_PLAYERS];
    static const uint32_t bits[]={BTN_TOUCHPAD,BTN_R1,BTN_L1,BTN_R3,BTN_L3,0};
    const int choice=lbp3_record_marker_button();
    const uint32_t bit=choice>=0 && choice<6 ? bits[choice] : 0;
    int down=bit && (d->buttons & bit);
    const int sc=lbp3_record_marker_scancode();
    if (p==0 && sc>0 && sc<SDL_SCANCODE_COUNT && !bbgpu_overlay_captures_input()) { /* the keyboard is player 1's */
        const bool *k=SDL_WasInit(SDL_INIT_VIDEO) ? SDL_GetKeyboardState(NULL) : NULL;
        if (k && k[sc]) down=1;
    }
    if (down && !prev[p]) lbp3_record_marker(p+1);
    prev[p]=down;
    if (down && bit && lbp3_record_marker_swallow()) {
        d->buttons&=~bit;
        if (bit==BTN_TOUCHPAD) { d->touch_count=0; memset(d->touches,0,sizeof(d->touches)); }
    }
}
static void record_pad_read(const PadData *d, int p, SDL_Gamepad *g, int logged_in) {
    Lbp3PadRecord r;
    memset(&r,0,sizeof(r));
    r.player=p+1; r.logged_in=logged_in; r.connected=d->connected;
    r.buttons=d->buttons; r.lx=d->left_x; r.ly=d->left_y; r.rx=d->right_x; r.ry=d->right_y; r.l2=d->l2; r.r2=d->r2;
    r.touch_count=d->touch_count>2 ? 2 : d->touch_count;
    for (int i=0;i<r.touch_count;++i) { r.touch_x[i]=d->touches[i].x; r.touch_y[i]=d->touches[i].y; r.touch_id[i]=d->touches[i].id; }
    for (int i=0;i<3;++i) { r.accel[i]=d->acceleration[i]; r.gyro[i]=d->angular_velocity[i]; }
    for (int i=0;i<4;++i) r.orientation[i]=d->orientation[i];
    r.keyboard=keyboard_player()==p+1; /* merge M-R8: the Players page's keyboard player (1 by default) */
    r.freecam=runtime_freecam_capture;
    r.menu=bbgpu_overlay_captures_input();
    if (g) {
        r.has_pad=1;
        static const SDL_GamepadAxis ax[6]={SDL_GAMEPAD_AXIS_LEFTX,SDL_GAMEPAD_AXIS_LEFTY,SDL_GAMEPAD_AXIS_RIGHTX,
                                            SDL_GAMEPAD_AXIS_RIGHTY,SDL_GAMEPAD_AXIS_LEFT_TRIGGER,SDL_GAMEPAD_AXIS_RIGHT_TRIGGER};
        for (int i=0;i<6;++i) { const float v=SDL_GetGamepadAxis(g,ax[i])/32767.0f; r.raw_axes[i]=v<-1.0f ? -1.0f : v; }
        for (int b=0;b<SDL_GAMEPAD_BUTTON_COUNT && b<32;++b) if (SDL_GetGamepadButton(g,(SDL_GamepadButton)b)) r.raw_buttons|=1u<<b;
        const char *name=SDL_GetGamepadName(g);
        snprintf(r.device,sizeof(r.device),"%s%s",name ? name : "controller",r.keyboard ? " + keyboard" : "");
    } else {
        snprintf(r.device,sizeof(r.device),"%s",r.keyboard ? "keyboard" : "none");
    }
    lbp3_record_pad(&r);
}
/* The controller of a pad handle now (player 1: the one it last used). Under `lock`. */
static SDL_Gamepad *handle_gamepad(int32_t handle) {
    SDL_Gamepad *g=current_gamepad();
    return handle==PAD_HANDLE ? g : local[handle-1].pad;
}
/* The work behind the game's four pad calls. */
static void do_read(int32_t handle, PadData *data) {
    pthread_mutex_lock(&lock);
    if (handle!=PAD_HANDLE) {
        sample_local(data,&local[handle-1]); ++reads;
        if (lbp3_record_inputs_wanted()) {
            record_marker_check(data,handle-1);
            record_pad_read(data,handle-1,local[handle-1].pad,local[handle-1].logged_in);
        }
    } else {
        sample(data); ++reads;
        if (lbp3_record_inputs_wanted()) { record_marker_check(data,0); record_pad_read(data,0,gamepad,1); }
    }
    pthread_mutex_unlock(&lock);
}
typedef struct { uint8_t connected, count; } PadLink;
static void do_info(int32_t handle, PadLink *link) {
    pthread_mutex_lock(&lock);
    current_gamepad();
    const LocalPlayer *lp=&local[handle-1];
    if (handle==PAD_HANDLE) *link=(PadLink){1,(uint8_t)(connected_count ? connected_count : 1)};
    else *link=(PadLink){lp->pad!=NULL,(uint8_t)lp->connected_count};
    pthread_mutex_unlock(&lock);
}
static void do_rumble(int32_t handle, const uint8_t *motors) {
    pthread_mutex_lock(&lock);
    SDL_Gamepad *g=handle_gamepad(handle);
    if (g) SDL_RumbleGamepad(g,(uint16_t)(motors[0]*257),(uint16_t)(motors[1]*257),1000);
    pthread_mutex_unlock(&lock);
}
static void do_light(int32_t handle, const uint8_t *rgb) {
    pthread_mutex_lock(&lock);
    memcpy(handle==PAD_HANDLE ? p1_light : local[handle-1].light,rgb,3);
    if (handle==PAD_HANDLE) p1_light_set=1; else local[handle-1].light_set=1;
    SDL_Gamepad *g=handle_gamepad(handle);
    if (g) SDL_SetGamepadLED(g,rgb[0],rgb[1],rgb[2]);
    pthread_mutex_unlock(&lock);
}
/* lbppc: the controller thread. When a controller is plugged in, wakes up or goes away, SDL looks at every device again
 * and holds its joystick lock for 130 to 200 ms while it does. The game's main thread waited for that in
 * scePadSetVibration (and in locks held by its thread that reads the pad), so the picture stood still that long. These
 * calls run on a thread of their own instead: rumble and light go there and the game does not wait, and a read that is
 * not back in pad_wait_ms gets the last input again, until SDL is done. Every other read is as fresh as before.
 * LBPPC_PAD_THREAD=0: in the game's threads, as before. */
static unsigned pad_wait_ms=8; /* tests/test_pad.c waits longer: a busy PC is not a stuck controller */
static struct {
    SDL_Mutex *m; /* SDL's, not pthread's: on Windows a timed pthread wait only looks every millisecond or so */
    SDL_Condition *work, *done;
    int on;
    uint64_t busy_since; /* us; 0: the thread waits for work */
    struct {
        uint32_t read_want, read_done, info_want, info_done;
        PadData data;
        PadLink link;
        uint8_t rumble[2], light[3];
        int rumble_new, light_new;
    } of[MAX_PLAYERS];
} worker;
static void *worker_main(void *arg) {
    (void)arg;
    unsigned told=0;
    SDL_LockMutex(worker.m);
    for (;;) {
        int any=0;
        for (int i=0;i<MAX_PLAYERS;++i) {
            const int32_t handle=i+1;
            const uint32_t read=worker.of[i].read_want, info=worker.of[i].info_want;
            const int want_read=read!=worker.of[i].read_done, want_info=info!=worker.of[i].info_done;
            const int rumble=worker.of[i].rumble_new, light=worker.of[i].light_new;
            if (!want_read && !want_info && !rumble && !light) continue;
            any=1;
            uint8_t motors[2], rgb[3];
            memcpy(motors,worker.of[i].rumble,2); memcpy(rgb,worker.of[i].light,3);
            worker.of[i].rumble_new=worker.of[i].light_new=0;
            const uint64_t start=now_us();
            worker.busy_since=start;
            SDL_UnlockMutex(worker.m);
            PadData data; PadLink link={0,0};
            if (want_read) do_read(handle,&data);
            if (want_info) do_info(handle,&link);
            if (light) do_light(handle,rgb);
            if (rumble) do_rumble(handle,motors);
            const uint64_t took=now_us()-start;
            if (took>50000 && told<20) {
                ++told;
                printf("Input: the controllers took %.0f ms to answer (one came or went?); the game went on with the last input\n",took/1000.0);
                fflush(stdout);
            }
            SDL_LockMutex(worker.m);
            worker.busy_since=0;
            if (want_read) { worker.of[i].data=data; worker.of[i].read_done=read; }
            if (want_info) { worker.of[i].link=link; worker.of[i].info_done=info; }
            SDL_BroadcastCondition(worker.done);
        }
        if (!any) SDL_WaitCondition(worker.work,worker.m);
    }
    return NULL;
}
static void worker_start(void) {
    const char *v=getenv("LBPPC_PAD_THREAD");
    if (v && v[0]=='0') return;
    worker.m=SDL_CreateMutex(); worker.work=SDL_CreateCondition(); worker.done=SDL_CreateCondition();
    pthread_t thread;
    if (!worker.m || !worker.work || !worker.done || pthread_create(&thread,NULL,worker_main,NULL)) return;
    pthread_detach(thread);
    worker.on=1;
}
static int worker_on(void) {
    static pthread_once_t once=PTHREAD_ONCE_INIT;
    pthread_once(&once,worker_start);
    return worker.on;
}
/* worker.m held: until *done reaches `want`, or pad_wait_ms (at once while the thread is stuck already). The first
 * answer is always waited for, and so is a replay (BB_PAD_REPLAY): it gives each read its own entry. */
static void worker_wait(const uint32_t *done, uint32_t want) {
    SDL_SignalCondition(worker.work);
    const uint64_t start=now_us();
    while ((int32_t)(*done-want)<0) {
        if (!*done || __atomic_load_n(&replay_armed,__ATOMIC_RELAXED)==1) { SDL_WaitCondition(worker.done,worker.m); continue; }
        const uint64_t now=now_us();
        if (now-start>=pad_wait_ms*1000u || (worker.busy_since && now-worker.busy_since>=pad_wait_ms*1000u)) return;
        SDL_WaitConditionTimeout(worker.done,worker.m,(Sint32)pad_wait_ms);
    }
}
static ABI int32_t pad_read_state(int32_t handle, PadData *data) {
    if (!handle_ok(handle)) return ERR_INVALID_HANDLE;
    if (!data) return ERR_INVALID_ARG;
    if (worker_on()) {
        SDL_LockMutex(worker.m);
        const uint32_t want=++worker.of[handle-1].read_want;
        worker_wait(&worker.of[handle-1].read_done,want);
        *data=worker.of[handle-1].data;
        const int late=(int32_t)(worker.of[handle-1].read_done-want)<0;
        SDL_UnlockMutex(worker.m);
        if (late) data->timestamp=now_us();
    } else {
        do_read(handle,data);
    }
    if (handle!=PAD_HANDLE) return 0;
    /* Online: each change of the buttons and touches, to see what opened something in a shared game. */
    static int online=-1, told;
    static uint32_t last_buttons;
    static uint8_t last_touches;
    if (online<0) { const char *v=getenv("BB_ONLINE"); online=v && v[0]=='1'; }
    if (online && (data->buttons!=last_buttons || data->touch_count!=last_touches) && told<2000) {
        ++told;
        last_buttons=data->buttons; last_touches=data->touch_count;
        printf("Input: pad buttons 0x%x, %d touches%s\n",data->buttons,data->touch_count,data->buttons&BTN_TOUCHPAD ? ", touchpad clicked" : "");
    }
    return 0;
}
/* Buffered read: the port samples once per call, so one entry is returned. */
static ABI int32_t pad_read(int32_t handle, PadData *data, int32_t count) {
    if (!handle_ok(handle)) return ERR_INVALID_HANDLE;
    if (!data || count<1 || count>64) return ERR_INVALID_ARG;
    pad_read_state(handle,data);
    return 1;
}
static ABI int32_t pad_info(int32_t handle, ControllerInfo *info) {
    if (!handle_ok(handle)) return ERR_INVALID_HANDLE;
    if (!info) return ERR_INVALID_ARG;
    memset(info,0,sizeof(*info));
    info->pixel_density=44.86f; info->resolution_x=1920; info->resolution_y=943;
    info->dead_zone_left=info->dead_zone_right=2;
    info->connection_type=0; info->connected=1; info->device_class=0;
    PadLink link;
    if (worker_on()) {
        SDL_LockMutex(worker.m);
        worker_wait(&worker.of[handle-1].info_done,++worker.of[handle-1].info_want);
        link=worker.of[handle-1].link;
        SDL_UnlockMutex(worker.m);
    } else {
        do_info(handle,&link);
    }
    info->connected=link.connected;
    info->connected_count=link.count;
    return 0;
}
static ABI int32_t pad_vibration(int32_t handle, const uint8_t *param) {
    if (!handle_ok(handle)) return ERR_INVALID_HANDLE;
    if (!param) return ERR_INVALID_ARG;
    const int on=worker_on();
    if (on) {
        SDL_LockMutex(worker.m);
        memcpy(worker.of[handle-1].rumble,param,2);
        worker.of[handle-1].rumble_new=1;
        SDL_SignalCondition(worker.work);
        SDL_UnlockMutex(worker.m);
    }
    if (!on) do_rumble(handle,param);
    return 0;
}
/* OrbisPadLightBarParam r, g, b: the DualShock 4 / DualSense light bar (the player's colour; from LittleBigPlanet 3 PC,
 * merge step I1). Kept for the player, so a controller that comes later gets it too. */
static ABI int32_t pad_light_bar(int32_t handle, const uint8_t *rgb) {
    if (!handle_ok(handle)) return ERR_INVALID_HANDLE;
    if (!rgb) return ERR_INVALID_ARG;
    const int on=worker_on();
    if (on) {
        SDL_LockMutex(worker.m);
        memcpy(worker.of[handle-1].light,rgb,3);
        worker.of[handle-1].light_new=1;
        SDL_SignalCondition(worker.work);
        SDL_UnlockMutex(worker.m);
    }
    if (!on) do_light(handle,rgb);
    return 0;
}
/* The in-game menu's Players page (merge M-R7; lbp3gpu_set_runtime): player `player` (0..3) now. Returns the
 * session's local player count: 4 with console-style joining (1 while local co-op is off), LBPPC_LOCAL_PLAYERS when
 * set. */
int runtime_pad_player(int player, Lbp3PadPlayer *out) {
    const int players=coop_off() ? 1 : local_players();
    if (!out) return players;
    memset(out,0,sizeof(*out));
    if (player<0 || player>=MAX_PLAYERS) return players;
    pthread_mutex_lock(&lock);
    SDL_Gamepad *g=player==0 ? gamepad : local[player].pad;
    if (g) {
        const char *name=SDL_GetGamepadName(g);
        snprintf(out->name,sizeof(out->name),"%s",name ? name : "Controller");
        out->connected=1;
        out->motion=player==0 ? motion_sensors : local[player].motion_sensors;
    }
    const uint8_t *light=player==0 ? p1_light : local[player].light;
    out->light_set=player==0 ? p1_light_set : local[player].light_set;
    memcpy(out->light,light,3);
    pthread_mutex_unlock(&lock);
    return players;
}
/* lbppc: the on-screen keyboard's read of player `player` (0..3) now (gpu/shim/osk_overlay.h, through
 * lbp3gpu_set_runtime; the present thread, imgui_mutex held, then `lock`: the Players page's order). It runs while
 * the overlay holds the game's input neutral, so it samples as the text dialog did: the input.ini controller bindings
 * only (the keyboard and mouse type on it instead), and for player 1 BB_PAD_FILE's buttons and sticks and
 * BB_PAD_REPLAY. A touch-pad click counts only from a real touch pad: on pads without one, Back (input.ini's
 * touch-pad combo) does nothing on the keyboard. "Controllers in the background" off and the window not in use: the
 * controller reads neutral. 0 = no controller and nothing injected. */
int runtime_pad_keyboard_read(int player, Lbp3KeyboardPad *out) {
    memset(out,0,sizeof(*out));
    out->lx=out->ly=out->rx=out->ry=128;
    if (player<0 || player>=MAX_PLAYERS) return 0;
    pthread_mutex_lock(&lock);
    PadData d;
    sampling_for_dialog=1;
    if (player==0) sample_host(&d);
    else sample_local(&d,&local[player]);
    sampling_for_dialog=0;
    SDL_Gamepad *g=player==0 ? gamepad : local[player].pad;
    int ok=g!=NULL;
    if (!g || background_blocked()) {
        memset(&d,0,sizeof(d));
        d.left_x=d.left_y=d.right_x=d.right_y=128;
    }
    d.buttons&=~(uint32_t)BTN_TOUCHPAD;
    if (g && !background_blocked() && SDL_GetGamepadButton(g,SDL_GAMEPAD_BUTTON_TOUCHPAD)) d.buttons|=BTN_TOUCHPAD;
    if (player==0) {
        read_inject();
        replay_sample(&d);
        d.buttons|=injected.buttons;
        uint8_t *axes[4]={&d.left_x,&d.left_y,&d.right_x,&d.right_y};
        for (int i=0;i<4;++i) if (injected.stick[i]>=0) *axes[i]=(uint8_t)injected.stick[i];
        ok=ok || injected.buttons || replay_armed==1 || injected.stick[0]>=0 || injected.stick[1]>=0 ||
           injected.stick[2]>=0 || injected.stick[3]>=0;
    }
    pthread_mutex_unlock(&lock);
    out->buttons=d.buttons;
    out->lx=d.left_x; out->ly=d.left_y; out->rx=d.right_x; out->ry=d.right_y;
    return ok;
}
/* lbppc: the typing player for a text dialog opened for PS4 user `user` (runtime_services.c): users 1..4 are players
 * 1..4 (runtime_services.c's UserService), taken when that player has a controller; else player 1 (0). */
int runtime_pad_typing_player(int32_t user) {
    int player=0;
    pthread_mutex_lock(&lock);
    if (user>=2 && user<=MAX_PLAYERS && local[user-1].pad) player=user-1;
    pthread_mutex_unlock(&lock);
    return player;
}
static ABI int32_t pad_ok_handle(int32_t handle) { return handle_ok(handle) ? 0 : ERR_INVALID_HANDLE; }
static ABI int32_t pad_ok_handle_flag(int32_t handle, uint8_t flag) { (void)flag; return pad_ok_handle(handle); }

static const RuntimeExport exports[]={
    {"scePadSetLightBar",pad_light_bar}, {"scePadResetLightBar",pad_ok_handle},
    {"scePadInit",pad_init}, {"scePadOpen",pad_open}, {"scePadClose",pad_close},
    {"scePadReadState",pad_read_state}, {"scePadRead",pad_read},
    {"scePadGetControllerInformation",pad_info}, {"scePadSetVibration",pad_vibration},
    {"scePadResetOrientation",pad_ok_handle},
    {"scePadSetAngularVelocityDeadbandState",pad_ok_handle_flag}, {"scePadSetTiltCorrectionState",pad_ok_handle_flag},
    {"scePadSetMotionSensorState",pad_ok_handle_flag},
};
uintptr_t runtime_pad_resolve(const char *name) { return RUNTIME_LOOKUP(exports,name); }
void runtime_pad_report(void) { printf("Runtime: pad reads=%zu, gamepad=%s\n",reads,gamepad ? SDL_GetGamepadName(gamepad) : "none"); }
