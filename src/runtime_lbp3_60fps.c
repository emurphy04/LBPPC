/* SPDX-License-Identifier: GPL-2.0-or-later */
/* LittleBigPlanet 3 (CUSA00473 v1.28) at 60 fps: the simulation stays at 30 Hz, every pass of
 * the main loop presents twice (research work/research/R12_60fps.md, sections 9-11).
 *
 * LBP3_60FPS=0 off (default), nothing is patched.
 *                 1 plumbing: flips at 60 Hz, the main loop presents a second frame before the
 *                   real one (same state: duplicated frames); the game must keep its speed.
 *                 2 + camera interpolation: the extra frame uses the render camera halfway
 *                   between the previous and the current pass.
 *                 3 + objects: every PPos world matrix of the extra frame halfway between the
 *                   two shown states around it (lbp3_after_predict_hook). LBP3_60FPS_OBJECTS
 *                   =pal: the engine's dormant PAL path instead (PBodyUpdate frac -0.5: moves
 *                   bodies back along their velocity, overshoots at take-off and landing).
 *                 4 (test D, re-show the last buffer) was removed: resubmitting a consumed
 *                   command buffer crashed the GPU ("Unimplemented PM4 type 0"); 4 runs E.
 *                 5 test E: as 1, but GetNumPredictedFrames returns 0 in the extra frame's
 *                   RenderPrep (= LBP3_60FPS_PREDICT=1): no predicted step there.
 *                 6 test G, render twice, flip once: E's extra frame (RenderPrep without
 *                   prediction + the render-only calls) runs and its commands are submitted, but
 *                   it is never shown: the host completes that flip at once without presenting it
 *                   (lbp3gpu_discard_next_flip), the flip rate stays 1 (30 fps on screen),
 *                   and the flip is hidden from the game as in H. The guest flip itself cannot be
 *                   left out: without it the next real flip spins forever in 0x432340 (the
 *                   frame's command rings are never closed). Diagnostic: is the animation fast
 *                   without any extra flip the game can see?
 *                 8 test I, extra render prep only: G, but the extra pass skips the render-only
 *                   calls before the flip (extra_calls 4, 5, 7, 8, 10..16; the logic calls are
 *                   off anyway): RenderPrep (no prediction), then the hidden, never-presented
 *                   flip and the post-flip calls (scene wait, scene counters, 0x24aef0).
 *                 9 test J, extra render-only calls only: G, but the extra pass skips RenderPrep
 *                   (game+0x3e4 keeps the last real prep's result); the render-only calls, the
 *                   hidden flip and the post-flip calls run as in G.
 *                10 test K: J, but the extra pass also skips call 14 (players render)
 *                11 test L: J, but the extra pass also skips call 15 (frontend/UI render)
 *                12 test M: J + skip 5, 7, 8, 10, 11; 13 test N: J + skip 12, 16; 14 test O: J + skip 18, 19, 20
 *                15..18 tests P..S: J + skip 8 / 7 / 12 / 16
 *                20 U: T, and the extra frame's objects go halfway to the state the next real frame will
 *                   show (its predicted step), estimated as the extra frame's own state plus the prediction
 *                   offset measured in the last pass (real frame minus extra frame before interpolation).
 *                   T interpolated toward the extra frame's own unpredicted state, which for the predicted
 *                   local player equals the last real frame: Sackboy stood still for one present, then
 *                   jumped a whole step (R12_60fps.md section 16). LBP3_60FPS_PREDCOMP=0/1 A/B.
 *                22 W: V, and things whose basis rows are not perpendicular (non-uniform scale after the rotation,
 *                   e.g. the intro level's spinning globe) are blended linearly instead of by quaternion: the
 *                   quaternion of such a basis is wrong and the extra frame drew them turned and stretched while the
 *                   skew was small enough to pass the determinant test (R12_60fps.md section 18). SKEWFIX=0/1 A/B.
 *                23 X: W, and every creature's pose (Sackboy, sackbots) is extrapolated half a step in the extra frame
 *                   (bone locals from the last two real poses at t = 1.5, model matrices rebuilt, restored after the
 *                   extra pass): T held the pose there, so limbs moved at 30 Hz on a body moving at 60 (pose_apply;
 *                   R12_60fps.md section 19). LBP3_60FPS_POSE=0/1 A/B.
 *                21 V: U, and the Popit/UI animation state the extra frame's UI draw advances is held there:
 *                   widget flipbook counters (code sites nopped during the extra frame) and the HUD/prompt
 *                   springs of 0x519380 (saved/restored around #12); see ui_flipbook_patch, R12_60fps.md
 *                   section 17. LBP3_60FPS_UIHOLD=0/1 A/B.
 *                19 T, candidate fix: 3 (camera + objects), no predicted step in the extra frame (E), and
 *                   the per-draw clocks of extra-pass calls #8 and #12 held in the extra frame (see
 *                   hold_skip_calls / held_before; R12_60fps.md section 15). LBP3_60FPS_HOLD=0/1.
 *                 7 test H: E, with the extra flip hidden from the game: everything the flip
 *                   0x5caf0 advances is saved before and restored after it (FlipState): the
 *                   GPU frame counter 0x1202b54 (all 235 readers; also the main loop's fps
 *                   statistic 0x10cf50c, which counts flips by it) and its copy
 *                   [*0x1078988]+0x14, the frame times 0x1202b20..0x1202b37 (0x1202b28 frame dt,
 *                   0x1202b34 flip interval read by 0x25485f, 0x1202b24, safe-area lerp
 *                   0x1202b2c/30), the flip timestamps 0x1202b48 (read by 0xaaec0 "time since
 *                   flip") and 0x1296390/0x1296398, and the frame-time statistics 0x120ac70
 *                   (0x110 bytes, read by 0x254872). Kept: the frame context index 0x1202b50
 *                   (GPU buffers). The game reads no flip-event data (its only flip-equeue use is
 *                   the pacing wait at 0x5ce2f; no sceVideoOutGetFlipStatus import).
 *
 * F1 > Display > "60 fps (interpolated, experimental)" (lbp3.ini lbp3_60fps=1) makes run.py set
 * mode 3. Switching the option off, or frame generation on, is honoured live: every pass then
 * presents once (lbp3gpu_60fps_wanted()).
 *
 * How (all sites byte-checked; any mismatch leaves the game untouched):
 *  - flip rate: sceVideoOutSetFlipRate(0) before the extra frame, (1) = the game's own 30 Hz for
 *            every pass that presents once and for every other flip, so the game's speed never
 *            depends on how many frames a pass shows.
 *  - 0xb89c  call RenderPrep(gGame, alpha) -> lbp3_render_prep_hook: runs the render-only part
 *            of the main loop once (prep, culling, scene, flip, scene-thread wait, and 0x24aef0
 *            which takes the world out of its render stage again: without it the next level
 *            load faulted at 0x1e2167) with the interpolated camera, restores the camera bytes,
 *            then the original RenderPrep.
 *  - 0xbb09  main-loop flip -> timing, statistics, the measured frame time 0x1202b28 set to the
 *            pass time (its only reader, the lateness test 0x254077, expects 33 ms), and the
 *            adaptive pacing (F34, ADAPT=3): a pass over 40 ms skips only the next extra frame
 *            (catch-up); 6 such passes among the last 30 -> present once for 1 s; load hitches
 *            (> 200 ms, or not one sim step) are not counted. ADAPT=1 = the old F05 fallback.
 *  - the 13 other callers of the flip 0x5caf0 (loading screens, movies, dialogs, catch-up)
 *            -> flip rate 1 while the game wants 30 Hz.
 *  - 0x25421b (input preview after RenderPrep's predicted step) -> lbp3_after_predict_hook:
 *            object interpolation (extra frame) / recording of the shown matrices (real frame);
 *            the preview itself runs once per pass (LBP3_60FPS_PREVIEW=1: also in the extra).
 *  - extra_skip_calls: per-draw state advances the extra frame skips (in-world Bink videos).
 *  - 0x251260 GetNumPredictedFrames -> LBP3_60FPS_PREDICT (diagnostics).
 *  - 45 readers of the render frame counter 0x1202b54 that turn it into an animation phase
 *            (texture scroll, blink, UI pulse) read a 30 Hz mirror instead (LBP3_60FPS_ANIMFIX=0
 *            keeps them on the doubled counter).
 * Options: LBP3_60FPS_MID=render|all|0x<mask> (calls replayed for the extra frame, see
 * mid_steps), LBP3_60FPS_CUT=<units> (camera jump that counts as a cut, default 1000),
 * LBP3_60FPS_BLUR=0 (keep the 33 ms motion-blur camera on the real frame),
 * LBP3_60FPS_ADAPT=0 (no fallback: the game slows down where two frames do not fit),
 * LBP3_60FPS_DBG=<bits> (bisecting: bit 0 extra RenderPrep, bit 1 extra flip),
 * LBP3_60FPS_TRACE=<file> (one CSV line per present: time, kind, steps, sim frame,
 * camera position), LBP3_60FPS_LOG=0 (no 5 s statistics line), LBP3_60FPS_OBJCUT=<units>
 * (object jump shown without interpolation, default 300), LBP3_60FPS_GUARDS=0 (A/B: extra
 * frame does not skip the per-draw advances; was LBP3_60FPS_SKIP=0),
 * LBP3_60FPS_SKIP=<list> (bisecting: comma list of extra_calls indices, decimal, or target
 * addresses, 0x..., left out of the extra pass; the list is logged at startup), LBP3_60FPS_PROBE_CALL=<i>[-<j>]
 * (the write probe around extra-pass calls i..j only), LBP3_60FPS_OBJDBG=<units>[,<seconds>] (log interpolated
 * object matrices from that time), LBP3_60FPS_HOLDMASK=<bits> (T holds: 1 creature animation, 2 layer depth, 4 scene
 * clocks, 8 mesh times), LBP3_60FPS_SKEWFIX=0/1 (W: skewed bases blended linearly), LBP3_60FPS_CALLS=<sites> (call counts per
 * phase), LBP3_60FPS_PROBE=<s>[,file] (which memory the extra frame writes, and who). */
#include "runtime.h"
#include "gpu/lbp3gpu.h"
#include "record_pad.h"
#include <math.h>
#include <immintrin.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#include <intrin.h> /* lbppc: __readgsqword (FLUID60) */
#else
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#endif

/* lbppc (merge step S1): Windows only for now. Their file uses Win32 in places throughout (files, page guards, threads);
 * the Linux build gets the stubs at the end (nothing installed, as mode 0). */
#ifdef _WIN32

/* ---- guest addresses (eboot vaddr = image offset) ---- */
enum {
    G_RENDER_PREP = 0x2514d0,   /* int RenderPrep(CGame *, float alpha) */
    G_FLIP = 0x5caf0,           /* Flip(int) */
    G_SET_CAMERA = 0x963d10,    /* SetRenderCamera(Matrix camToWorld, Matrix proj) (by value) */
    G_UI_UPDATE = 0x41820, G_FRONTEND = 0x53a0a0, G_PLAYER_COLOURS = 0x548dd0,
    G_WORLD_DEFERRED = 0x256f90, G_WEBCAM = 0x877810, G_UI_SMOOTH = 0x52d720,
    G_CULL = 0x1a8c70, G_IS_ONLINE = 0x254270, G_THINGS_ONLINE = 0x2570f0, G_THINGS_OFFLINE = 0x257070,
    G_THINGS_EVERY_PASS = 0x257000, G_FADE = 0x266300, G_CAMERA_CONSTANTS = 0x3f40e0, G_SCENE = 0x43a0,
    G_DRAW_LISTS_RESET = 0x2af450, G_PLAYERS_RENDER = 0x42b760, G_WORLD_RENDER_NOTE = 0x40480,
    G_GENERATED_MESHES = 0x15a0b0, G_SCENE_WAIT = 0x1a8c50, G_SCENE_COUNTERS = 0x466eb0,
    G_END_RENDER_STAGE = 0x24aef0, /* camera prev <- cur, world back to the synced stage (0xbc16) */
    G_INPUT_PREVIEW = 0x254280,     /* local input preview (game, 1), end of RenderPrep */
    G_NUM_PREDICTED = 0x35da40,     /* InputManager::GetNumPredictedFrames */
    D_GAME = 0x12ecc80,          /* CGame * */
    D_RENDER_CAMERA = 0x13a2a60, /* render camera * */
    D_PAL = 0x120ac62,           /* dormant PAL sub-frame flag (byte) */
    D_RENDER_COUNTER = 0x1202b54,/* ++ per flip */
    D_UI_MANAGER = 0x119a588, D_PLAYER_COLOURS = 0x13ab970, D_DRAW_LISTS = 0x12ec980,
    D_WORLD_RENDER_NOTE = 0x119a3f8,
    D_FLIP_MODE = 0x1060a10,     /* SetFlipMode argument: 2 = the game wants 30 Hz, 0 = 60 Hz (boot flow) */
    D_VIDEO_HANDLE = 0x1296338,  /* sceVideoOut handle (int) */
    D_FRAME_DT = 0x1202b28,      /* measured frame time, float ms (written by the flip) */
};
/* Render camera layout (setter 0x963d10): +0x20 view*proj, +0x60 view, +0xa0 camera-to-world
 * (row 3 = position, +0xd0), +0xe0 projection, +0x120 inverse view*proj, +0x160 previous
 * view*proj (motion blur, copied from +0x20 by 0x24aef0 after the flip). */
enum { CAM_VIEWPROJ = 0x20, CAM_TO_WORLD = 0xa0, CAM_POS = 0xd0, CAM_PROJ = 0xe0, CAM_PREV = 0x160,
       CAM_SAVE_BEGIN = 0x20, CAM_SAVE_END = 0x1a0 };

static const uint32_t flip_calls[] = {0x784, 0x19bf, 0x739c, 0xb73f, 0x4c88b, 0x4cc60, 0x4d8c9,
                                      0x2360ef, 0x33ea36, 0x343d95, 0x354096, 0x3a5db0, 0x4f3c57};
/* Calls that advance state every time the scene is drawn: the extra frame skips them (the call
 * returns `ret` instead). The in-world Bink video players (tutorial TVs) call 0x4c810 on every
 * draw; it waits for the frame decoded last time, steps Bink to the next frame, starts the next
 * decode and draws the current frame (0x4cf20). The extra frame played the videos at twice their
 * speed (audio unaffected). Skipped there: the decode wait (0x4ca69, ret 1 = done), BinkNextFrame
 * (0x4ca8a), the skip test (0x4ca92, ret 0 = no catch-up), the yields of the GPU-label guard
 * (0x4cb09: no waiting, nothing new is decoded), the decode start (0x4cb6b) and its optional wait
 * (0x4cb82): the extra frame draws the frame the real one drew.
 * 0x5cbc8: the flip steps the screen fade (0x1296384) toward its target once per call
 * (0x4c1060(cur, target, rate) -> xmm0): the extra flip leaves xmm0 = the current value, so
 * fades (loading, level entry) keep their 30 fps duration. */
static const struct { uint32_t site, target, ret; } extra_skip_calls[] = {
    {0x4ca69, 0xde7210, 1}, {0x4ca8a, 0xde4f80, 0}, {0x4ca92, 0xde4e10, 0},
    {0x4cb09, 0xe0e260, 0}, {0x4cb6b, 0xde7090, 0}, {0x4cb82, 0xde7210, 1},
    {0x5cbc8, 0x4c1060, 0}};
enum { MAIN_FLIP_CALL = 0xbb09, RENDER_PREP_CALL = 0xb89c, FLIP_RATE_SITE = 0x5d2d3,
       AFTER_PREDICT_CALL = 0x25421b, /* in RenderPrep: input preview after the predicted step */
       NUM_PREDICTED_CALL = 0x251260 /* in RenderPrep's 0x251240 */ };
/* PWorld: +0x100 array of every PPos (count +0x108), walked by the stage switch 0x1abf40.
 * PPos: +0x10 current buffer, +0x20 sync buffer A (local +0x20, world +0x60), +0xa0 render
 * buffer B (local +0xa0, world +0xe0); 0x1c2870 copies A to B when the render stage starts. */
enum { WORLD_PPOS = 0x100, WORLD_PPOS_COUNT = 0x108, PPOS_WORLD_A = 0x60, PPOS_WORLD_B = 0xe0 };
/* lea r64, [rip + 0x1202b54] sites whose value becomes an animation phase (float conversion,
 * shifts, "/30" or bit blinks). Left alone: frame stamps, buffer ages, parity choices and the
 * "% 30 == 0" triggers (0x948d06, 0x9493c6). */
static const uint32_t anim_sites[] = {
    0xa60cc, 0x2eb937, 0x2ebfc1, 0x4811ae, 0x4fd866, 0x4fda65, 0x5303b9, 0x53128c, 0x54acd3, 0x577d71,
    0x57bff3, 0x57c02c, 0x57c082, 0x57c0b9, 0x639300, 0x639435, 0x639674, 0x6397a9, 0x6399a7, 0x639bbd,
    0x63f805, 0x66fb36, 0x680fbf, 0x698876, 0x698b2f, 0x6bbeb1, 0x6bbed6, 0x6be0a0, 0x6be0c3, 0x6bfeab,
    0x6c23e8, 0x6c7ecd, 0x6c9dd9, 0x6e644b, 0x74df34, 0x74f5c1, 0x7a0324, 0x87687a, 0x8b85f7, 0x8ee2eb,
    0x8fbf34, 0x959275, 0x517cc9, 0xbed236, 0x91cbf5};

/* Calls of the main loop between RenderPrep (0xb89c) and the flip's aftermath (0xbb85), NTSC
 * path. 'L' = also run by the PAL "skip" pass (0xb8d4: no render), i.e. once-per-pass logic;
 * 'R' = render only. The extra frame replays the steps in the mask (default: R without the two
 * list resets, so lists filled by the simulation stay for the real frame). */
enum { MID_UI_UPDATE, MID_FRONTEND_UPDATE, MID_PLAYER_COLOURS, MID_WORLD_DEFERRED, MID_WEBCAM,
       MID_UI_SMOOTH, MID_CULL, MID_THINGS, MID_THINGS_EVERY_PASS, MID_FADE, MID_CAMERA_CONSTANTS,
       MID_SCENE, MID_DRAW_LISTS_RESET, MID_PLAYERS_RENDER, MID_FRONTEND_RENDER, MID_GENERATED_MESHES,
       MID_SCENE_WAIT, MID_SCENE_COUNTERS, MID_END_RENDER_STAGE, MID_COUNT };
#define MID_LOGIC ((1u<<MID_UI_UPDATE)|(1u<<MID_FRONTEND_UPDATE)|(1u<<MID_PLAYER_COLOURS)| \
                   (1u<<MID_UI_SMOOTH)|(1u<<MID_THINGS_EVERY_PASS))
#define MID_ALL ((1u<<MID_COUNT)-1)
#define MID_RENDER (MID_ALL & ~MID_LOGIC)
#define MID_DEFAULT (MID_RENDER & ~((1u<<MID_WORLD_DEFERRED)|(1u<<MID_DRAW_LISTS_RESET)))

typedef struct { float m[16]; } __attribute__((aligned(16))) Mat16;
typedef int (ABI *PrepFn)(uint64_t game, float alpha);
typedef uint64_t (ABI *FlipFn)(int arg);
typedef void (ABI *VoidFn)(void);
typedef void (ABI *PtrFn)(uint64_t p);
typedef void (ABI *IntFn)(int v);
typedef uint64_t (ABI *GetFn)(void);
typedef int (ABI *BoolFn)(void);
typedef void (ABI *Ptr2Fn)(uint64_t a, uint64_t b);
typedef void (ABI *SetCameraFn)(Mat16 camera_to_world, Mat16 projection);

static unsigned char *g;            /* guest image */
static unsigned char *place_g;      /* lbppc (merge X2): the image for the Discord status's reads, any mode */
static int mode, animfix, blur = 1, log_stats = 1;
static int test_mode;               /* 5 = E (no prediction in the extra frame), 6 = G (not flipped), 7 = H (flip hidden),
                                     * 8 = I (G without the render-only calls), 9 = J (G without RenderPrep); mode is then 1 */
static int hold_mask = 0xf;          /* LBP3_60FPS_HOLDMASK (bisecting): 1 creature anim, 2 layer depth, 4 scene clocks, 8 mesh times */
static int hold_clocks;             /* T: per-draw clocks held in the extra frame; LBP3_60FPS_HOLD=0 off */
static int cam_fix;                 /* CAMFIX: frontend cameras in even half steps (see lbp3_after_frontend_hook) */
static int ui60, ui_node_window, ui_nnodes, ui_nodes_mod, ui_nanims, ui_anims_mod, ui_ntails, ui_tails_mod; /* UI60 (F26), see lbp3_node_set_hook */
static void ui_nodes_mid(int interpolate);
static int ui_grow_set(uint64_t node, Mat16 *dst, const Mat16 *m); static void ui_grow_restore(void); /* lbppc: UIGROW */
static void ui_script_begin(void); static void ui_script_end(void); static void ui_script_mid(int interpolate); static void ui_script_restore(void); static void ui_script_drop(void); /* lbppc: UISCRIPT */
static int ui_dialog; static unsigned dlg_recorded, dlg_blended, dlg_kept, dlg_cut; static void dlg_mid(float t); static void dlg_restore(void); static void dlg_end_pass(void); /* UIDIALOG (F48) */
static void ui_nodes_restore(void);
static unsigned ui_calls[2][3][2]; /* COMPDBG=2: [component, node anim][phase][in window] */
static int comp_class_ok(uint64_t vt);
static void ui_hash_begin(void);
static int ui_spring_blend, spring_mod; /* UIHOLD=2 (F28): HUD springs on the UI60 scheme, see lbp3_spring_hook */
static void springs_restore(void);
static double ui_cost_ms, ui_cost_mid, ui_cost_rest; static unsigned ui_rec_max_sps; static unsigned ui_rec_max_anims, ui_rec_max_comps, ui_rec_max_nodes; /* F30 cost of the UI hooks */
static int ui_cursor, ui_ncur, ui_cur_mod; static void ui_cur_mid(int interpolate); static void ui_cur_restore(void); /* UICURSOR (F31) */
static int ui_ncarry, f100_carry = 1; /* lbp3: F100 CURCARRY (LBP3_60FPS_F100CARRY=0 off): the F94 cursor carry lasts one pass */
static int ui_spring_states, ui_nsps, ui_sps_mod; static void ui_sps_mid(int interpolate); static void ui_sps_restore(void); /* UISPRING (F31) */
static uint32_t *node_snap; static int comp_dbg; static int comp_float_ok(uint32_t w); /* COMPDBG=6 */
static int ui_menu, ui_ncomps, ui_comps_mod, ui_menu_pending, ui_menu_interp, ui_popit; /* UIMENU (F27): gooey component updates (lbp3_comp_update_hook) */
static int fe_obj;                  /* FEOBJ: frontend world things in even half steps (see fe_objects_mid) */
static unsigned fe_obj_mid, fe_obj_seen, fe_set_mid;
static int moon_ui; static unsigned moon_pivot_kept; /* MOONUI (F42) */
static int moon_dbg; static unsigned moon_dbg_lines, moon_marker_fixed, moon_marker_seen; static float moon_marker_c = 0.402f;
static int ui_prompt, prompt_dbg; static unsigned prompt_draws, prompt_blended, prompt_words, prompt_kept, prompt_dbg_lines; /* UIPROMPT (F53) */
static unsigned long long paced_main_passes; /* F54 diagnostics */
static int load60; static unsigned load60_flips, load60_mirror; static double load60_mirror_ms; /* LOAD60 (F54) */
static int load_fade = 0, ring60 = 1; static unsigned load_fade_n; /* LOADFADE / RING60 (F63) */
static int load_game = 1, load_game_fade = 1; static unsigned load_game_flips; /* LOADGAME (F70) */
/* LOADUI (F63; LBP3_60FPS_LOADUI=0 off): the loading screen's UI state (fade alpha 0x13a8010 +0.1 per draw, gradient
 * colours 0x13a8130.. / 0x13a81c0.. approaching per draw, the F19 springs block 0x13a8200..0x13a8c6b) is stepped by every
 * draw the loader makes after its flip (0x2360f4 -> 0x63c00/0x62c70/0x406600/0x6fe00). LOAD60 doubled the draws, so the
 * loading screen's fades ran at 2x. Now the draws after a flip that ticks the 30 Hz mirror run as the game (s(n) ->
 * s(n+1)); the in-between draw starts from lerp(s(n), s(n+1), 0.5) (changed normal floats) so it shows about the half step
 * ahead, and the block is put back to s(n+1) at the next flip (or at the next RenderPrep): one game step per 30 Hz tick. */
enum { LU_BEG = 0x13a7f80, LU_SPR = 0x13a8200, LU_END = 0x13a8c6c };
static int load_ui = 1, lu_pending, lu_have_prev; static double lu_last; static unsigned load_ui_n;
static uint32_t lu_prev[(LU_END - LU_BEG) / 4], lu_cur[(LU_END - LU_BEG) / 4];
static void load_ui_restore(void);
static int page_dbg, page_dbg_left; static unsigned page_dbg_lines; static const char *page_dbg_trig;
static int node_dbg; /* lbp3: F112: tentative, defined with node_dbg_watch below (UIWIN lines) */
static void f112_sub_restore(void); static int f112_sub; static int f112_keep = 1; static unsigned f112_keep_pass, f112_keep_n; static unsigned moon_pass_no; static int f112_sh; /* lbp3: F112 SUBMENU (lbp3_node_set_hook), PROMPTKEEP (lbp3_spring_hook); F112SH = LIVEFILE diagnostics bits: 1 no blend, 2 no fold, 4 no put-back, 8 no real fold, 16 no PROMPTKEEP */
static int moon_sc_from_ok; static float moon_sc_from[8]; /* lbp3: F94 */
static int moon_scale = 1, moon_sc_active; static unsigned moon_pass_no, moon_sc_pass, moon_sc_blended; static uint64_t moon_sc_obj; static float moon_sc_prev[8]; /* MOONSCALE (F42 round 6) */   /* LBP3_60FPS_MOONDBG=1: MVP lines (F42 round 5) */
static int moon_pv_armed; static uint64_t moon_pv_pp; static Mat16 moon_pv_new, moon_pv_mid; /* pivot blended this pass */
static uint64_t fe_obj_skip[64]; static int fe_obj_skip_n, fe_obj_log; static unsigned fe_obj_log_lines; /* F42 diagnostics */
static int fe_anim3 = 1; static unsigned fe_anim3_n; /* F56 FEANIM3 */
static int fe_anim3_rev = 0; static unsigned fe_anim3_rev_n; /* F63 FEANIM3REV (experiment, default off: LBP3_60FPS_FEANIM3REV=1 on) */
static int fe_anim, fe_poses_mod, fe_nposes, fe_pose_window; static unsigned fe_anim_fixed, fe_anim_seen; /* FEANIM (F39), see lbp3_fe_pose_hook */
static void fe_poses_mid(int interpolate);
static void fe_poses_restore(void);
static unsigned fe_pose_diff[2];
static int f97_feanimn = 2; static unsigned f97_derived_noted; /* lbp3: F97 FEANIMN (LBP3_60FPS_FEANIMN=0 off, 1 delay journal only, 2 derive per extra): see f94_fe_poses_apply */
static int fe_nderived; static int fe_is_derived(uint64_t p);
static unsigned fe_step_n; static int fe_anim_rederive; static unsigned fe_rederived; static unsigned fe_mesh_dead, fe_dead_why[16]; /* F59 */
static int fe_anim_test, fe_anim_imm, fe_anim_late, fe_anim_scan; static double fe_anim_scan_at; /* FEANIM flags (F39) */
static int fe_nsets, fe_window, fe_sets_mod;
static float fe_real_t;
/* lbp3: F94 (LBP3_60FPS_RATE=120, F1 > Display): N presents per 30 Hz pass instead of 2. Gameplay scheme (the state of this pass is
 * known before the extra frames): extra k at t = k / N of the step, the real frame at 1. Delay scheme (state set after RenderPrep:
 * the real frame at 1 / N of the segment, the extra frames of the next pass on it up to the new state): delay_t = 2 / N .. 1.
 * With N = 2 extra_t is 0.5 and delay_t is 1: every use below gives the values of the 60 fps build. */
void lbp3gpu_timed_flips(int on); void lbp3gpu_flip_target_ms(double ms); void lbp3gpu_rate_take(double *out);
/* lbp3: F119 (playtest 2): lbp3.ini frame_rate_limit (gpu/shim/lbp3_frame_rate.h), read every pass: 30 / 31..1000 / 0 = the display's refresh / -1 unlimited */
double lbp3gpu_display_refresh_hz(void); int lbp3gpu_frame_rate_limit(void); int lbp3gpu_vsync(void);
void lbp3gpu_frame_rate_report(double target_fps, double controller_fps, int live);
/* lbppc (merge M-R6): every 5 s stats window: synced sim steps and shown extra frames per second (slow-PC rule). */
void lbp3gpu_60fps_window(double steps_per_s, double extra_per_s);
static int fps_n = 2, pass_n = 2, extra_k = 1; /* most presents per pass (2 = the 60 mode), this pass's presents, extra frame being drawn */
static float extra_t = 0.5f, delay_t = 1.0f;
/* lbp3: F94 round 2: variable rate. Each pass (33.3 ms) presents pass_n = 2 .. fps_n frames, spaced evenly on the clock (timed flips, driver.cpp),
 * each drawn at the time it will be shown: t = (shown - last real frame's time) / pass length. vr_control picks pass_n from the measured frame
 * cost, with hysteresis. Delay scheme: the real frame always at r = fe_real_t = 1 / fps_n of its segment and an extra frame at delay_t = t + r:
 * one constant lag, so the rate can change from pass to pass without a step, and it never passes the newest state. fps_n = 2: all of this off. */
/* lbp3: F94 round 3: the rate is continuous: vr_q presents per pass (2 .. vr_cap, in steps of 5 presents/s), a fractional vr_q mixes floor(q) and floor(q) + 1 evenly
 * (Bresenham, vr_acc; 72/s = 2.4: 2,2,3,2,3). The real frame stays at exactly t = 1 on the 30 Hz grid, so frames are evenly spaced within a pass, not across different counts
 * (work/research/F94_120hz_readiness.md section 9); r stays 1 / fps_n, the largest count that can occur, which keeps t + r <= 1 for every smaller count too. */
#define VR_STEP (1.0 / 6.0)
#define FR_N_MAX 34 /* lbp3: F119: most presents per 30 Hz pass (1000/s; F94 stopped at 6 = 180/s) */
static double vr_q = 3.0, vr_lock_q;
static double vr_gpu_free; static int vr_cut_flag, vr_cut_score; /* GPU timeline estimate; a cut extra frame = this rate does not fit */
static uint32_t vr_real_fold; /* how far this pass's real frame is past the second present */
static int vr_down_wait, vr_late_run, vr_two_run;
static int vr_on, vr_pass_active, vr_rate, vr_level, vr_up_ok, vr_up_lock, vr_lock_len = 60, vr_since_up = 1 << 20, vr_fixed;
static double vr_P = 1000.0 / 30.0, vr_R0, vr_R1, vr_pred, vr_cap = 4.0, vr_acc;
static double vr_f = 8.0, vr_x = 2.0, vr_b = 4.0, vr_y = 3.0; /* GPU per frame, main thread per extra, main thread per pass, recording per frame */
static double vr_ex_start, vr_ex_sum; static int vr_ex_n;
static int fr_vr_ok, fr_live; static double fr_applied = 60.0, fr_low, fr_low_acc; /* lbp3: F119 */
static unsigned vr_cnt[8], vr_aborts, vr_downs, vr_ups, vr_late_frames, vr_frames, vr_singles; static double vr_late_sum, vr_late_max, vr_f_max, vr_f_win, vr_f_n;
static FILE *vr_log;
/* lbppc F120 (beta2 report, monstertrex: uncapped "sits at 60, randomly unlocks, back to 60 on a prize bubble"): the up-lock (vr_step_failed, 2 s .. 32 s) is for a
 * rate that really did not fit. (a) A down within VR_HITCH_PASSES passes of a hitch pass (over vr_hitch_ms: a pipeline-build wait, a load, a pickup's first effect) steps
 * down as before but starts no lock (LBP3_60FPS_VRHITCH=<ms>, 0 = off). (b) A lock ends early, once per lock streak, when the up-fit stays 15/s above the rate
 * that failed for 45 passes: the scene got lighter (his log: 30 s at 60 with every fit above 128/s and 0 late frames) (LBP3_60FPS_VRRELEASE=0 off). */
#define VR_HITCH_PASSES 8
static double vr_hitch_ms = 55.0; static int vr_hitch_recent, vr_release = 1, vr_release_ok, vr_released; static unsigned vr_free_downs, vr_releases;
static size_t dj_n; static unsigned dj_applied, dj_skipped; /* delay journal, see dj_word */
float lbp3_60fps_extra_t(void) { return extra_t; } /* runtime_lbp3_mouse.c */
static int pass_has_mid; /* (defined with the adaptive fallback state) */
/* lbp3: B1-CREATE TETHER (runtime_lbp3_mouse.c): the real frame's point on its segment (1 = no extra frame shown this pass: as is) and the extra frame's */
float lbp3_60fps_real_t(void) { return pass_has_mid ? fe_real_t : 1.0f; }
float lbp3_60fps_delay_t(void) { return delay_t; }
static unsigned camx_lines;
static int camx_dbg(void) { static int v = -1; if (v < 0) { const char *e = getenv("LBP3_60FPS_CAMX"); v = e && *e == '1'; } return v; }
static int cam_dbg;                  /* LBP3_60FPS_CAMDBG (diagnostics, see lbp3_set_camera_hook) */
static unsigned cam_dbg_lines;
static int ui_hold;                 /* V: Popit/UI animation state held in the extra frame; LBP3_60FPS_UIHOLD=0 off */
static unsigned tv_swapped, tv_kept;    /* TV fix: extra-frame plane binds from the finished buffer / kept (5 s stats) */
static unsigned ui_held_scenes;     /* V: scene draws with the UI state held (statistics) */
static struct { unsigned mesh, layered, scenes; } held_stats;
/* F40 REVEAL (see lbp3_mesh_time_hook) */
static float reveal_back = 0.5f; /* LBP3_60FPS_REVEAL_BACK (diagnostics): extra frame draws t + (1 - back) * step */
static int reveal_dumpat, reveal_dump_nth = 1, reveal_dump_fired; static uint32_t reveal_world_pass0; /* LBP3_60FPS_REVEAL_DUMPAT=<passes after a world (level) start>[,<n-th such world>] */
static int reveal_on;
static int reveal_delay; /* F69 REVEALDELAY (LBP3_60FPS_REVEAL=2, default): see lbp3_mesh_time_hook */
static int b4b_clock = 1; static unsigned b4b_clock_n; /* lbp3: B4-BLINK CLOCK (see lbp3_texclock_hook) */
static int tex_frame = 1; static unsigned tex_frame_n, tex_frame_calls; /* lbp3: F101 TEXFRAME (see lbp3_tex_frame_hook) */
static int b4p_blend = 1; static unsigned b4p_blend_n; /* lbp3: B4-PULLEY BLEND (see lbp3_tex_frame_hook) */
static uint32_t b4p_keys[16] = {0x8a706}; static int b4p_nkeys = 1;
static int reveal_fx = 3; static unsigned reveal_fx_n; /* lbp3: REVEALFX default on (Seth OK 2026-11-03) */ /* lbp3: F88b round 2 REVEALFX (see lbp3_mesh_time_hook) */
static unsigned fin_used; /* F69b REVEALFINISH stats */
static int reveal_dbg;
static uint32_t reveal_dbg_pass0 = 0xffffffffu; /* F69 REVEALDBG=3: MESHE lines for 40 passes from the REVEAL_DUMPAT trigger */
static uint64_t reveal_skip_item; /* F69 diagnostics: LBP3_60FPS_REVEAL_SKIP=<item hex>: that item keeps the game time in the extra frame */
static unsigned reveal_dbg_lines;
static struct { unsigned recorded, used, fallback, differs, rewritten, rused, rstopped, rrewritten; } reveal_st; /* 5 s */
static int pfx_on; /* F71 PARTICLES (see lbp3_pfx_step_hook) */
static struct { unsigned skipped, systems, moved, still, rewritten, bad, dup, overlap; } pfx_st; /* 5 s */
static int layer_fix; static float layer_t; static unsigned layer_fixed; /* LAYERFIX (F33), see held_after */
/* LAYERCLAMP (F57, LBP3_60FPS_LAYERCLAMP=0/1, default 1 with LAYERFIX). LAYERFIX halves the extra frame's depth step
 * s_old -> s_new of #8's layer smoothing (0x19d920: s_new = clamp(target, s_old -+ 35)). That is right only while the step is
 * clamped (a layer change: the real frame steps the same 35 u). When the step is not clamped, s_new is already the target,
 * i.e. the extra frame's own interpolated (halfway) B z, and halving it again is wrong; for things whose smoothed depth
 * +0x1a0 is moved by the simulation itself (s_old = the NEW sim z, e.g. the intro level's bouncing "SUMO DIGITAL" sign,
 * which moves in depth) it put the extra frame 3/4 of the way: the sign's motion went 0.8 into the extra frames
 * (share 0.17 into real). Now only clamped steps are halved; unclamped ones keep the game's own result. */
static int layer_clamp; static float layer_clamp_lim = 34.9f; static unsigned layer_unclamped;
static int hide_flip;              /* G..S: the game does not see the extra flip (FlipState) */
static int extra_unshown;           /* G, I, J: the extra flip is never presented (30 fps on screen) */
static uint32_t extra_skip;         /* extra-pass calls left out (bit = index in extra_calls) */
static int b3m_cull;                /* lbp3: B3-MANGLE CULL: no culling in the extra frames (see where it is set) */
static int b5_scene; static uint32_t b5_n; /* lbp3: B5-CULL SCENELIST (see b5_gate) */
static unsigned hidden_flips;       /* H: extra flips hidden since the last statistics line */
static unsigned mid_mask = MID_DEFAULT;
static int dbg_mid_prep = 1, dbg_mid_flip = 1; /* LBP3_60FPS_DBG: bit 0 prep, bit 1 flip */
static float cut_distance = 1000.0f;
static volatile uint32_t *mirror;   /* 30 Hz copy of the render counter (anim readers) */
static volatile uint32_t *f96_tick60_p; /* lbp3: F96 COUNTERS, a counter at the 60 fixed pace */
static int f96_tick_new = 1; /* this present advanced it */
static int f98_tick_old = 1, f98_dwell_off, f98_dim_off, f98_dim_old; /* lbp3: F98 diagnostics: extra frames' 60 pace counter: 1 (default) = F96 (2m - 2 before t = .5, then 2m - 1), 0 = every extra 2m - 1, 2 = every extra 2m - 2 (LBP3_60FPS_F98TICK=1 / LIVEFILE F98TICK=1 for 0) */
static volatile float *f96_dim_p; static float f96_dim_step; /* lbp3: F96 COUNTERS, the My Moon dim fade 0x57cc1c, see f96_counter_sites */
static int f96_fade_tick = 1; static unsigned f96_fade_skipped; /* lbp3: F96 FADETICK (LBP3_60FPS_FADETICK=0 off) */
/* WOBBLE (F55): the gooey "sketch wobble" of Popit icons/widgets (draw 0x6bbe..: at 0x6bc9bb `lea rax,[counter]; test byte
 * [rax],1`) picks a new random offset (LCG gGame+0x514 -> 0x13b0bc0 -> shader param 0x0da4fa01 via 0x6716e0) whenever the
 * render counter is odd, i.e. every 2nd flip = 15 Hz at 30 fps but every real frame (30 Hz) with the doubled counter.
 * The lea reads this word instead: the 30 Hz mirror in real frames, the mirror with bit 0 clear in extra frames. */
static volatile uint32_t *wobble; static int wobble_fix = 1;
enum { WOBBLE_SITE = 0x6bc9bb };
/* RING60 (F63; LBP3_60FPS_RING60=0 off): the loading screen's "Loading..." ring (anim site 0x54acd3: angle = fmodf(counter
 * x [0xe91d84], [0xe91d88])) read the 30 Hz mirror, so it turned on every 2nd present. Its lea reads a half-tick counter
 * instead (2 x mirror, +1 in the in-between present: the extra frame of a main-loop pass shows 2m-1, the real frame 2m; a
 * LOAD60 loading flip that does not tick the mirror shows 2m+1) and its multiplier operand reads half the constant:
 * same speed, a new angle on every present. */
static volatile uint32_t *ring_fine;
static inline void wobble_set(int extra) {
    if ((fps_n > 2 || f96_tick60_p) && mirror) { /* lbp3: F96 COUNTERS (F119: also at 2 presents per pass once patched: a live session can run at 60) */
        /* lbp3: F98 diagnostics (f98_tick_old): variants of the extras' value for bisecting; the default is F96's */
        const uint32_t tv = extra ? *mirror * 2u - (f98_tick_old == 1 ? (extra_t < 0.5f ? 2u : 1u) : f98_tick_old == 2 ? 2u : 1u) : *mirror * 2u;
        static uint32_t last_extra, last_real;
        if (extra) { f96_tick_new = tv != last_extra; last_extra = tv; }
        else { f96_tick_new = 1; if (tv != last_real) { last_real = tv; last_extra = tv - 2u; } } /* the wobble_set(0) after each extra repeats the real value */
        if (f96_tick60_p) *f96_tick60_p = tv;
        /* lbp3: F98: the same share of the 60 pace in every present (2 steps per pass over pass_n presents). F96 gave the whole step only to the presents that
         * advanced the 60 pace counter (E1, the first extra past t = .5, R) and 0 to the others: the function stepping it (0x57cc14, a per-draw fade + spring) then
         * drew E1 differently once per pass (Popit Costumes OUTFITS highlight bar, top edge 365 in E1 against 371-372 elsewhere; F98). F98DIMOFF=1: the game's step */
        if (f96_dim_p) *f96_dim_p = f98_dim_off ? f96_dim_step : f98_dim_old ? (f96_tick_new ? f96_dim_step : 0.0f) : f96_dim_step * 2.0f / (float)(pass_n > 2 ? pass_n : 2);
    }
    if (wobble && mirror) *wobble = extra ? (*mirror & ~1u) : *mirror;
    if (ring_fine && mirror) *ring_fine = extra ? *mirror * 2u - (fps_n > 2 && extra_t < 0.5f ? 2u : 1u) : *mirror * 2u; /* lbp3: F96: N > 2: no back-step between E1 and R */
}
static double last_flip_ms;
/* menu status (gpu/shim/lbp3_settings.h Lbp3FpsStatus) */
enum { LBP3_STATUS_ACTIVE = 1, LBP3_STATUS_FALLBACK, LBP3_STATUS_WAITING, LBP3_STATUS_OFF };
typedef int (ABI *SetFlipRateFn)(int handle, int rate);
static SetFlipRateFn set_flip_rate;
static FILE *trace;

#define GADDR(off) ((uintptr_t)(g + (off)))
/* lbppc (merge step S1, docs/merge/CLASH.md): spu.prx addresses are module-relative. Their link order put spu.prx at
 * 0x1680000; LBPPC links the FMOD plugins first, so spu.prx sits elsewhere (0x16c0000 for CUSA00473 1.28). run.py
 * passes its base from out/link.json (LBPPC_SPU_PRX_BASE); without it the LBPPC layout is assumed. SPUADDR takes the
 * address as their code names it. */
static uintptr_t spu_prx_base(void) {
    static uintptr_t base;
    if (!base) {
        const char *env = getenv("LBPPC_SPU_PRX_BASE");
        base = env && *env ? (uintptr_t)strtoull(env, NULL, 0) : 0x16c0000;
    }
    return base;
}
#define SPUADDR(their) GADDR(spu_prx_base() + ((their) - 0x1680000))
#define RD64(addr) (*(volatile uint64_t *)(uintptr_t)(addr))
#define RD32(addr) (*(volatile uint32_t *)(uintptr_t)(addr))
#define RD16(addr) (*(volatile uint16_t *)(uintptr_t)(addr))
#define RD8(addr) (*(volatile uint8_t *)(uintptr_t)(addr))
#define RDF(addr) (*(volatile float *)(uintptr_t)(addr))
/* sceVideoOutSetFlipRate: 0 = a flip at every vblank (the passes that present twice), 1 = every
 * second vblank, the game's own 30 Hz (every other flip). The driver reads it at each vblank. */
static void flip_rate(int rate) {
    if (set_flip_rate) set_flip_rate((int)RD32(GADDR(D_VIDEO_HANDLE)), rate);
}
/* lbp3: F94: the extra frame's flip: on the 60 Hz vblank in the 60 mode, at the planned time otherwise */
static void flip_rate_extra(void) {
    if (!vr_on) flip_rate(0);
    else lbp3gpu_flip_target_ms(vr_pred);
}

/* ---- time ---- */
static double now_ms(void) {
#ifdef _WIN32
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)f.QuadPart;
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
#endif
}
/* ---- statistics (main thread only) ---- */
static struct {
    double window_start;
    unsigned passes, steps, mids, interp_cam, interp_obj, cuts, cam_ahead, cam_fe_extra, cam_fe_real, main_flips, other_flips, paced, skipped, late, fallbacks;
    double mid_ms, mid_max_ms, paced_ms, mid_cpu_ms, mid_cpu_max_ms;
    uint32_t sim_frame_start;
    int sim_frame_valid;
} st;
/* PWorld of the loaded level: gGame->level(+0x70) (state byte +0x45 & ~1 == 4) ->world thing
 * (+0x68) -> part 2 (PWorld) through the thing's part table (same as the inline code at 0xb8ff). */
static uint64_t world_of(uint64_t game) {
    if (!game) return 0;
    const uint64_t level = RD64(game + 0x70);
    if (!level || (RD8(level + 0x45) & 0xfe) != 4) return 0;
    const uint64_t t = RD64(level + 0x68);
    if (!t) return 0;
    const uint64_t table = RD64(t + 0x50) + 0x10;
    const uint64_t inline_slot = t + 2 * (RD64(t + 0x20) & 0xc) + 0x58;
    uint64_t select = ((RD32(t + 0x28) >> 1) & 1) - 1; /* all ones: part in the table */
    const uint64_t present = 0 - ((RD64(t + 0x18) >> 2) & 1);
    select &= present;
    const uint64_t slot = (~select & inline_slot) | (select & table);
    return present & RD64(slot);
}
static uint32_t sim_frame(uint64_t game) { /* PWorld+0x414 Game.SimFrame */
    const uint64_t w = world_of(game);
    return w ? RD32(w + 0x414) : 0;
}
/* ---- lbppc: FREERING (LBP3_FREERING=0 off, default on in every mode): the last FR_N frees of the game's heap ----
 * The game's free 0x16ad0(heap, bucket, ptr) (6516 callers + the thunk 0x14f20 = free(ptr)) and its twin 0x16e00 (1577 callers)
 * enter through a jump at their first 5 bytes (test rdx, rdx; je ret) to lbp3_free_hook_a/b: ptr and the caller go into a ring
 * (one atomic add and three stores per free, any thread), then the game's code from +5 runs as before. Used by the fault report
 * (probe.c: a register pointing into a block freed lately is named with its caller, runtime_lbp3_free_lookup) and by TEARDOWN
 * (frees per pass). Tickets #122/#124/#130/#137. */
enum { FR_N = 1 << 16 };
typedef struct { uint64_t ptr, ret, seq; } FrEntry;
static FrEntry fr_ring[FR_N];
static volatile uint64_t fr_seq; /* frees so far */
static int fr_on;
static uint64_t fr_pass_max, fr_win_start, fr_pass_start; /* statistics: most frees in one pass, frees at the 5 s window's start / this pass's start */
/* ---- lbppc: TEARDOWN (LBP3_60FPS_TEARDOWN_FLUSH=0 off = the old behaviour; default on). Records of guest objects that outlive the
 * logic between them and their write (UI60 window -> 0xbc16, real frame -> the next pass's extra frames: poses, delay journal, carries,
 * frontend things, ...) are dropped, with every pending "put the game's value back" discarded, at the first sign that the level or
 * its UI went away: the world / level pointer or the level's loaded state changed, a loading screen flipped, the main loop paused
 * (> 250 ms between passes: the pass counters the records rely on do not advance while a level loads), or the game freed more than
 * LBP3_60FPS_TEARDOWN_FREES blocks (FREERING) since the records were made. Checked at the pass start (before any extra frame
 * writes), at the UI60 window close and at 0xbc16 (before the restores). One "TEARDOWN:" log line per flush. */
static int tf_on = 1; static uint64_t tf_mass = 20000;
static void teardown_check_prep(uint64_t game);
static int teardown_check_end(uint64_t game);
static int teardown_check_window(void);
static volatile uint32_t tf_load_flips; /* loading-screen flips (lbp3_paced_flip), any mode */
static unsigned tf_flushes, tf_in_pass; /* flushes so far; of them inside a pass (UI60 window close or 0xbc16) */
static int comp_bounds; /* lbppc: COMPBOUNDS (defined with comp_field_ok) */
static unsigned fe_sets_dead; /* lbppc: (defined with fe_sets_restore) */
static unsigned comp_oob_words, comp_oob_array; /* lbppc: COMPBOUNDS: words the old whitelist would have blended beyond the object; of them at the next block's +0x50..+0x5f */

/* ---- camera interpolation ---- */
typedef struct { float x, y, z, w; } Quat;
static Quat quat_from_rows(const float r[3][3]) {
    Quat q;
    const float tr = r[0][0] + r[1][1] + r[2][2];
    if (tr > 0) {
        const float s = sqrtf(tr + 1.0f) * 2.0f;
        q.w = 0.25f * s; q.x = (r[1][2] - r[2][1]) / s; q.y = (r[2][0] - r[0][2]) / s; q.z = (r[0][1] - r[1][0]) / s;
    } else if (r[0][0] > r[1][1] && r[0][0] > r[2][2]) {
        const float s = sqrtf(1.0f + r[0][0] - r[1][1] - r[2][2]) * 2.0f;
        q.w = (r[1][2] - r[2][1]) / s; q.x = 0.25f * s; q.y = (r[1][0] + r[0][1]) / s; q.z = (r[2][0] + r[0][2]) / s;
    } else if (r[1][1] > r[2][2]) {
        const float s = sqrtf(1.0f + r[1][1] - r[0][0] - r[2][2]) * 2.0f;
        q.w = (r[2][0] - r[0][2]) / s; q.x = (r[1][0] + r[0][1]) / s; q.y = 0.25f * s; q.z = (r[2][1] + r[1][2]) / s;
    } else {
        const float s = sqrtf(1.0f + r[2][2] - r[0][0] - r[1][1]) * 2.0f;
        q.w = (r[0][1] - r[1][0]) / s; q.x = (r[2][0] + r[0][2]) / s; q.y = (r[2][1] + r[1][2]) / s; q.z = 0.25f * s;
    }
    return q;
}
static void rows_from_quat(Quat q, float r[3][3]) {
    const float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z, xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
    const float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
    r[0][0] = 1 - 2 * (yy + zz); r[0][1] = 2 * (xy + wz);     r[0][2] = 2 * (xz - wy);
    r[1][0] = 2 * (xy - wz);     r[1][1] = 1 - 2 * (xx + zz); r[1][2] = 2 * (yz + wx);
    r[2][0] = 2 * (xz + wy);     r[2][1] = 2 * (yz - wx);     r[2][2] = 1 - 2 * (xx + yy);
}
static float len3(const float *v) { return sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }
/* W: a basis whose rows are not perpendicular (a non-uniform scale applied after the rotation, e.g.
 * the intro level's spinning globe, scales about 0.95/0.36/12.7) is not a rotation times per-row
 * scales: the quaternion of its normalised rows is wrong, and while the skew is small enough to pass
 * the determinant test the extra frame drew such things turned and stretched (the globe jumping out of
 * place every ~2 s, R12_60fps.md section 18). skew_check: such bases are blended linearly instead
 * (LBP3_60FPS_SKEWFIX=0/1 A/B). */
static int skew_check;
/* Rows 0-2 of a camera-to-world matrix: unit axes (scale kept separately). 0 if degenerate. */
static int axes(const Mat16 *m, float r[3][3], float scale[3]) {
    for (int i = 0; i < 3; ++i) {
        scale[i] = len3(&m->m[i * 4]);
        if (!(scale[i] > 1e-6f)) return 0;
        for (int j = 0; j < 3; ++j) r[i][j] = m->m[i * 4 + j] / scale[i];
    }
    const float det = r[0][0] * (r[1][1] * r[2][2] - r[1][2] * r[2][1]) - r[0][1] * (r[1][0] * r[2][2] - r[1][2] * r[2][0]) +
                      r[0][2] * (r[1][0] * r[2][1] - r[1][1] * r[2][0]);
    if (skew_check) /* perpendicular rows (cos < 0.01, ~0.6 degrees) */
        for (int i = 0; i < 3; ++i) {
            const float *u = r[i], *w = r[(i + 1) % 3];
            if (fabsf(u[0] * w[0] + u[1] * w[1] + u[2] * w[2]) > 0.01f) return 0;
        }
    return fabsf(det - 1.0f) < 0.05f; /* a rotation (mirrored or skewed bases: no slerp) */
}
/* Matrix (rows 0-2 axes with scale, row 3 position) a fraction t from a (previous) to b
 * (current): nlerp of the rotation, lerp of scales and position. 0 = a cut (moved further than
 * max_distance, or turned more than the quaternion dot min_dot allows). */
static int matrix_mid(const Mat16 *a, const Mat16 *b, float t, float max_distance, float min_dot, Mat16 *out) {
    const float *pa = &a->m[12], *pb = &b->m[12];
    const float d[3] = {pb[0] - pa[0], pb[1] - pa[1], pb[2] - pa[2]};
    if (!(len3(d) <= max_distance)) return 0;
    float ra[3][3], rb[3][3], sa[3], sb[3];
    if (!axes(a, ra, sa) || !axes(b, rb, sb)) {
        for (int i = 0; i < 16; ++i) out->m[i] = a->m[i] + (b->m[i] - a->m[i]) * t;
        return 1;
    }
    Quat qa = quat_from_rows(ra), qb = quat_from_rows(rb);
    float dot = qa.x * qb.x + qa.y * qb.y + qa.z * qb.z + qa.w * qb.w;
    if (dot < 0) { qb.x = -qb.x; qb.y = -qb.y; qb.z = -qb.z; qb.w = -qb.w; dot = -dot; }
    if (dot < min_dot) return 0;
    Quat q = {qa.x + (qb.x - qa.x) * t, qa.y + (qb.y - qa.y) * t, qa.z + (qb.z - qa.z) * t, qa.w + (qb.w - qa.w) * t};
    const float n = sqrtf(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    q.x /= n; q.y /= n; q.z /= n; q.w /= n;
    float r[3][3];
    rows_from_quat(q, r);
    for (int i = 0; i < 3; ++i) {
        const float sc = sa[i] + (sb[i] - sa[i]) * t;
        for (int j = 0; j < 3; ++j) out->m[i * 4 + j] = r[i][j] * sc;
        out->m[i * 4 + 3] = a->m[i * 4 + 3] + (b->m[i * 4 + 3] - a->m[i * 4 + 3]) * t;
    }
    for (int j = 0; j < 4; ++j) out->m[12 + j] = pa[j] + (pb[j] - pa[j]) * t;
    return 1;
}
/* camera-to-world halfway between a (previous) and b (current); 0 = treat as a cut
 * (> cut_distance, or > 30 degrees in one sim step) */
static int camera_mid(const Mat16 *a, const Mat16 *b, float t, Mat16 *out) {
    return matrix_mid(a, b, t, cut_distance, 0.9659f, out);
}

/* ---- object interpolation: every PPos of the world, previous -> current shown state ----
 * RenderPrep copies each PPos sync matrix (buffer A) into its render copy (buffer B), runs the
 * game's one predicted step on B (the local player, scripts, PBodyUpdate frac 1), then the scene
 * is drawn from B. The real frame of pass n therefore shows B_n (state n+1 offline). In the extra
 * frame, right after its predicted step (call of the input preview at 0x25421b), every PPos world
 * matrix becomes halfway between the B the previous real frame showed and the B just predicted:
 * true interpolation between two shown states (the engine's PAL path instead moved bodies back
 * along their current velocity, which overshoots wherever the velocity changed: jump take-off,
 * landing). It covers every positioned thing, bones included, physics body or not (sackbots,
 * scripted movers). Things that moved further than obj_cut units or turned more than ~90 degrees
 * in one step are shown at their new state (respawn, teleport). */
/* m: the matrix the last real frame showed (pass); pre: the extra frame's own matrix before the
 * interpolation (pre_pass = obj_pass then); mid: what the extra frame showed (mid_pass). */
/* PLAYERFIX (F32): m_prev = the m before (p2_ok: of the pass before m's), pred_pass = last real frame whose B differed
 * from the sync state A (a predicted mover), delayed_pass = last real frame that showed it halfway (m_prev -> m). */
typedef struct { uint64_t key; uint32_t pass, pre_pass, mid_pass, pred_pass, delayed_pass, p2_ok, moved_pass, p3_ok, alt, ahold, comp_pass, comp_ok; Mat16 comp; Mat16 m, pre, mid, m_prev; float mp2[3], a1[3], a0[3]; float sp_off[2], sp_graw[2]; uint32_t sp_gpass; uint8_t sp_in, sp_out, sp_on, sp_act; uint8_t sjoin; uint32_t sjoin_pass; Mat16 sj_a; } PrevPos; /* sp_*: F89a SYNCPATH */
/* ALTPRED (F62c, LBP3_60FPS_ALTPRED=0/1, default 1 with PLAYERFIX): predicted movers whose shown state alternates every
 * pass (Create material brushes other than the square: the game moves them every other pass and the local prediction adds
 * the next 2-pass step only on the move pass, so the predicted state goes +2s, -s, +2s, -s ...). PLAYERFIX's real frames
 * show lerp(m(n-1), m(n), 1/2) = the even path S(n), but its extra frames showed m(n) itself: +-1.5 s twitch per present.
 * F62f (ALTPRED=1, default): for those (three reversals in a row, sticky for 30 passes) both frames show the SYNC path
 * instead of the prediction, without extrapolation: T(n) = (A(n-1) + A(n)) / 2 (the game's own placed position, even
 * steps for every-other-pass movers); real frame n shows T(n), the extra frame after it (A(n+1) known) shows
 * (T(n) + T(n+1)) / 2. Never past the brush's real position (stops / reversals / speed changes), half a step later.
 * ALTPRED=2: the F62c path (extra frame = S(n) + (S(n) - S(n-1)) / 2, overshoots at speed changes). */
static int alt_pred = 1, alt_dbg; static int alt_rows = 1; /* lbp3: F97 ALTROWS */
extern volatile uint64_t lbp3_mouse_brush_ppos; /* runtime_lbp3_mouse.c (F62f): the Create material brush thing's PPos, 0 = none */
/* LBP3_60FPS_ALTTEST (diagnostics): 1 = ALTPRED movers' B +150 y in the extra frame, 2 = in the real frame,
 * 3 = A (sync) +150 y in the extra frame, 4 = A in the real frame (restored after the frame) */
static int alt_test; static uint64_t alt_test_p; static float alt_test_a;
static void alt_test_apply(uint64_t p, Mat16 *show, int extra) {
    if ((alt_test == 1 && extra) || (alt_test == 2 && !extra)) { show->m[13] += 150.0f; return; }
    if ((alt_test == 3 && extra) || (alt_test == 4 && !extra)) {
        float *a = (float *)(uintptr_t)(p + 0x60 + 52); alt_test_p = p; alt_test_a = *a; *a += 150.0f;
    }
}
static void alt_test_restore(void) { if (alt_test_p) { *(float *)(uintptr_t)(alt_test_p + 0x60 + 52) = alt_test_a; alt_test_p = 0; } }
static PrevPos *prev_pos;
static size_t prev_cap, prev_used;
static uint32_t obj_pass = 1;
static uint64_t obj_world;
static int obj_lerp = 1;            /* LBP3_60FPS_OBJECTS=pal: the engine's PBodyUpdate path */
static float obj_cut = 300.0f;      /* LBP3_60FPS_OBJCUT */
static int interp_now;              /* the extra frame's RenderPrep: write the halfway matrices */
static int pred_comp;               /* U: halfway toward the extra frame's state + the last prediction offset */
/* PLAYERFIX (F32): predicted movers (the local player and what moves with him: their real frame's B differs from the
 * sync state A) are shown one half step late instead of estimated: the real frame shows lerp(previous predicted
 * state, new predicted state, fe_real_t), the next extra frame the new predicted state itself (CAMFIX/FEOBJ scheme).
 * U estimated the next predicted state from last pass's offset, which lags one step at every speed change. */
static int player_fix;
/* lbp3: F89a SYNCPATH (LBP3_60FPS_F89A=0/1, default 0 for the A/B; needs PLAYERFIX). Climbing (R1 on the hanging
 * chicken-wire frames, Needlepoint Peaks slot 2) the game's local prediction stops moving the player: RenderPrep's predicted
 * B is only pulled toward the sync state A by ~11 % per pass (B lags A by up to ~190 u) and is snapped to A + one step every
 * 1-3 s (60-220 u jumps, 0.1-0.2 of the screen height). Measured the same at 30 fps (60 fps off live and off at launch), so
 * it is the game's prediction, not the extra frame. For a PLAYERFIX mover whose predicted B is far from where its sync path
 * extrapolates (|B - (2 A(n) - A(n-1))| > F89A_ENTER u for 3 passes in a row), the PLAYERFIX scheme takes the sync path
 * instead: target x/y = B + s (A - B), s ramping 0 -> 1 by 0.2 per pass (and back to 0 after F89A_EXIT u or less for 10
 * passes), z and the basis stay the game's. Real frame = lerp(target n-1, target n, fe_real_t), extra frame = target n, as
 * PLAYERFIX. Only the shown copy changes (restored at 0xbc16 by player_fix_restore, which keeps the game's B).
 * lbp3: F89a round 2 (GRAB, LBP3_60FPS_F89A_GRAB=0/1, default 1 with F89A): it also enters on the first pass whose game B
 * creeps toward A (B(n) - B(n-1) = k (A(n) - B(n-1)), k < 0.35, B > 10 u from A), i.e. at the grab itself, and enters halfway
 * between last pass's shown target and A (offset decaying 40 % per pass); a creeping pass also blocks the exit. */
static int tween30 = 1; /* lbp3: F89c TWEEN30, see the anim_sites install; default on (Seth OK 2026-11-03) */
static int sync_path = 1, sp_dbg; /* lbp3: F89a SYNCPATH default on (Seth OK 2026-11-03) */ static unsigned sp_dbg_lines; static float sp_enter = 30.0f, sp_exit = 8.0f;
/* lbp3: F89a round 2 GRAB (LBP3_60FPS_F89A_GRAB=0/1, default 1 with F89A): enter on the first creeping pass, see objects_record */
/* lbp3: F99 SYNCJOIN (LBP3_60FPS_SYNCJOIN=0 off, default 1): a thing that is already moving on the plain path (shown = the game's
 * state, extra frames toward the next one) and only then gets a predicted render state from the game (B != A; Introduction F3: the
 * things on the rail get it for a few passes as they swing past Sackboy) was switched to PLAYERFIX for the 30 sticky passes (and from there
 * to F89a SYNCPATH and F62f ALTPRED). Each of those shows the thing at another time (PLAYERFIX r = 1/N of a pass later than the plain path with
 * a full prediction, ALTPRED half a pass earlier), so entering and leaving stalled it for a present and then jumped it forward (60: half a pass,
 * N = 4: a quarter, plus the sub-switches). Such a thing now stays on the plain path's time, on its sync state A: real frame A(n), extra
 * frames matrix_mid(A(n), A(n+1), extra_t). The local player and the Create brush keep PLAYERFIX. */
static int sync_join = 1; static float sj_near = 300.0f; static unsigned sj_entered, sj_passes; static unsigned players_ppos(uint64_t game, uint64_t *out, unsigned max);
static int sp_grab = 1; static float sp_grab_r = 12.0f, sp_grab_lag = 10.0f, sp_grab_k = 0.35f;
static struct { unsigned on_passes, entered, left, grab; double err_on, err_off; unsigned n_on, n_off; float max_err; } spst; /* 5 s */
enum { PFX_MAX = 256, PFX_STICKY = 30 };
static struct { uint64_t p; Mat16 shown, real; } pfx_mod[PFX_MAX];
static unsigned pfx_n;
static int pass_has_mid; /* (defined with the adaptive fallback state) */
/* PASSDELAY (F38): a single-present pass (ADAPT catch-up / fallback) keeps the PLAYERFIX/POSEDELAY/LAYERDELAY delay, so the
 * player is not shown P(n) after P(n-1/2) and then P(n+1/2) (a 1.5-step lurch in 33 ms) at every catch-up.
 * LBP3_60FPS_PASSDELAY=0/1 (default 1 with PLAYERFIX). */
static int pass_delay_on, pass_delay;
/* POSEDELAY (F38) / LAYERDELAY (F38) statistics, see pose_delay_real / lbp3_layer_set_hook */
static int pose_delay, pose_delay_test;
static float pdl_max_deg = 150.0f, pdl_max_move = 60.0f;
/* POSEMID (F57, LBP3_60FPS_POSEMID=0/1, default 1 with POSEDELAY; _POSEMID_MAXMOVE = root move per pass, default 2 u):
 * creatures that PLAYERFIX does not delay and whose root stands (or nearly: the intro level's Sackboy statue on the globe
 * under SUMO DIGITAL, idle creatures) get POSEDELAY's scheme instead of X's t = 1.5 extrapolation: real frame = lerp(pose
 * n-1, pose n, fe_real_t), extra frame = pose n (the game's own, restored at 0xbc16). X extrapolated their bobbing
 * (non-linear) animation: share 0.64 into real with back-steps. Moving creatures keep X (their root is on the objects
 * scheme, a delayed pose would lag it). */
static int pose_mid; static float pose_mid_move = 2.0f; static unsigned pose_mid_blended, pose_mid_extra, pose_mid_skipped_pred;
static struct {
    unsigned blended, not_delayed, cut, no_history, layout, reapplied, overwritten, changed_before_scene, extra_delayed, pass_delayed;
    double phase_d[2], phase_max[2], phase_p[2], phase_r[2], scheme_max[2]; unsigned phase_n[2], scheme_n[2]; /* [0] real, [1] extra */
} pdl;
static int layer_delay;
static struct { unsigned set, unset, extra_set, rewritten; double err[2], err_max[2], share, share_n; unsigned err_n[2]; } ldl; /* [0] real, [1] extra */
static int thing_rot; static unsigned thing_rot_fixed; /* THINGROT (F46), see thing_rot_after_things */
static double ld_cost_ms, ld_present_ms, ld_set_ms; static unsigned ld_layered_max, ld_set_calls;
static int pose_root_dbg;
static struct { unsigned real_delayed, extra_held, overwritten, cut, turned, alt; double pred_vs_sim, pred_vs_sim_n, truth_err, truth_max, truth_n; } pfx; /* 5 s */
enum { EV_STEADY, EV_START, EV_STOP, EV_TURN, EV_LAND, EV_JUMP, EV_LAYER, EV_OTHER, EV_ENTRY, EV_N };
static const char *const ev_names[EV_N] = {"steady", "start", "stop", "turn", "landing", "take-off", "layer", "other change",
                                           "delay entry (first delayed real frame: after a fallback pass, a cut or 1 s at rest)"};
static double ev_err[EV_N], ev_max[EV_N]; static unsigned ev_n[EV_N]; /* cumulative since start */
static unsigned obj_compensated;
static float obj_dbg;               /* LBP3_60FPS_OBJDBG=<units>: log objects whose shown matrix jumps */
static unsigned obj_dbg_lines;
static double obj_dbg_from; /* ms (now_ms) from which to log: LBP3_60FPS_OBJDBG=<units>,<seconds after start> */
static void obj_dbg_log(const char *what, uint64_t p, const Mat16 *a, const Mat16 *b, const Mat16 *c, const Mat16 *d) {
    if (now_ms() < obj_dbg_from || obj_dbg_lines++ > 400000) return;
    printf("OBJDBG %.1f %s %llx", now_ms(), what, (unsigned long long)p);
    const Mat16 *ms[4] = {a, b, c, d};
    for (int k = 0; k < 4; ++k) if (ms[k])
        printf(" | %.4g %.4g %.4g %.4g %.4g %.4g %.4g %.4g %.4g %.4g %.4g %.4g %.3f %.3f %.3f", ms[k]->m[0], ms[k]->m[1],
               ms[k]->m[2], ms[k]->m[3], ms[k]->m[4], ms[k]->m[5], ms[k]->m[6], ms[k]->m[7], ms[k]->m[8], ms[k]->m[9],
               ms[k]->m[10], ms[k]->m[11], ms[k]->m[12], ms[k]->m[13], ms[k]->m[14]);
    printf("\n");
}
/* quality: how far each extra frame's shown position was from the midpoint of the two real frames
 * around it, summed over moving objects, relative to their step (0 = exact midpoint; 0.5 = shown at
 * one of the real positions, i.e. a held frame) */
static double mid_err_sum, mid_step_sum, mid_err_player, mid_step_player;
static unsigned mid_err_n;
static int skip_preview = 1;        /* LBP3_60FPS_PREVIEW=1: also run the input preview in the extra frame */
static unsigned obj_interpolated, obj_cut_count;
/* diagnostics: summed position change from the last shown state to the extra frame's state before
 * interpolation, and between consecutive shown states (ratio 1 = the extra frame starts one shown
 * step ahead, as with its own prediction; 0 = at the last shown state) */
static double obj_dist_extra, obj_dist_shown;
static size_t prev_slot(uint64_t key) { return (size_t)((key >> 4) * 0x9e3779b97f4a7c15ull >> 20) & (prev_cap - 1); }
static PrevPos *prev_find(uint64_t key) {
    if (!prev_cap) return NULL;
    for (size_t i = prev_slot(key);; i = (i + 1) & (prev_cap - 1)) {
        if (prev_pos[i].key == key) return &prev_pos[i];
        if (!prev_pos[i].key) return NULL;
    }
}
static void prev_insert(uint64_t key, const Mat16 *m);
static void prev_rebuild(size_t cap) {
    PrevPos *old = prev_pos;
    const size_t old_cap = prev_cap;
    prev_pos = calloc(cap, sizeof(PrevPos));
    prev_cap = cap; prev_used = 0;
    for (size_t i = 0; i < old_cap; ++i)
        if (old[i].key && old[i].pass + 1 >= obj_pass) { prev_insert(old[i].key, &old[i].m); *prev_find(old[i].key) = old[i]; }
    free(old);
}
static void prev_insert(uint64_t key, const Mat16 *m) {
    if (!prev_cap || prev_used * 2 >= prev_cap) prev_rebuild(prev_cap ? prev_cap * 2 : 8192);
    PrevPos *e = prev_find(key);
    if (!e) {
        for (size_t i = prev_slot(key);; i = (i + 1) & (prev_cap - 1)) {
            if (!prev_pos[i].key) { e = &prev_pos[i]; ++prev_used; break; }
            if (prev_pos[i].pass + 1 < obj_pass) { e = &prev_pos[i]; break; } /* stale: reuse */
        }
        memset(e, 0, sizeof(*e));
        e->key = key;
    }
    const uint32_t p2_was = e->p2_ok;
    e->p2_ok = e->pass && e->pass + 1 == obj_pass;
    e->p3_ok = p2_was && e->p2_ok;
    memcpy(e->mp2, &e->m_prev.m[12], sizeof(e->mp2));
    e->m_prev = e->m;
    e->pass = obj_pass;
    e->m = *m;
}
static uint64_t world_ppos(uint64_t world, uint32_t *count) {
    *count = RD32(world + WORLD_PPOS_COUNT);
    return RD64(world + WORLD_PPOS);
}
/* LBP3_60FPS_OBJLOG=<file>[,<from s>[,<to s>]] (F41 diagnostics, default off): per present just before its flip
 * (= what the scene draw used), every game-world PPos that moved in the last 60 passes: kind (M extra, R real after an
 * extra, S single present), pass, ms, PPos, B (shown) and A (sync) translation, basis row 0, flags d = delayed by
 * PLAYERFIX this pass, p = PLAYERFIX predicted (sticky), m = interpolated in the extra frame this pass.
 * LBP3_60FPS_OBJSNAP=<trigger file>: when it exists at a real/single present, every PPos is logged once (kind
 * lowercase) and the file deleted (E: compare a static scene with 60 fps on and off). */
static FILE *obj_log; static double obj_log_from, obj_log_to; static const char *obj_snap_trigger; static uint64_t obj_raw;
/* lbp3: F88c diagnostics: LBP3_60FPS_OBJLOG_TRIG=<file>: when the file exists, OBJLOG logs the next 1 s and the file
 * is deleted; LBP3_60FPS_OBJLOG_ALL=1: every PPos, not only movers (with _TRIG: a short window) */
static const char *obj_log_trig; static int obj_log_all;
/* F50 EYEDBG (diagnostics, LBP3_60FPS_EYEDBG=<file>[,<from s>[,<to s>]]): per present, the world's
 * render-update parts (world+0x280 list, count +0x288; type +0x10: 1 = eye 0x14f5b0, 4 = 0x1525b0) with
 * the eye state (+0xf0, blink timers +0x168/+0x16c/+0x170) and its four bone things (+0x90 eyeball,
 * +0xa8 pupil, +0xc0 lid top, +0xd8 lid bottom: thing+0x40 = PPos, current buffer [PPos+0x10]). */
static FILE *eye_dbg; static double eye_dbg_from, eye_dbg_to;
static void eye_dbg_present(char kind) {
    if (!eye_dbg) return;
    const double t = now_ms();
    if (t < eye_dbg_from || t > eye_dbg_to) return;
    const uint64_t game = RD64(GADDR(D_GAME));
    const uint64_t world = game ? world_of(game) : 0;
    if (!world) return;
    const uint32_t n0 = RD32(world + 0x288); const uint64_t arr = RD64(world + 0x280);
    const uint32_t n = (arr && n0 < 100000) ? n0 : 0;
    unsigned c1 = 0, c4 = 0;
    for (uint32_t i = 0; i < n; ++i) { const uint64_t p = RD64(arr + 8ull * i); if (!p) continue;
        const uint32_t ty = RD32(p + 0x10); if (ty == 1) ++c1; else if (ty == 4) ++c4; }
    fprintf(eye_dbg, "%c %.1f n %u eyes %u t4 %u\n", kind, t, n, c1, c4);
    unsigned k = 0;
    for (uint32_t i = 0; i < n && k < 24; ++i) {
        const uint64_t p = RD64(arr + 8ull * i);
        if (!p) continue;
        const uint32_t ty = RD32(p + 0x10);
        if (ty != 1 && ty != 4) continue;
        ++k;
        {   float sx = 0, sy = 0; const uint64_t th0 = RD64(p + 0x90), pp0 = th0 ? RD64(th0 + 0x40) : 0, cam = RD64(GADDR(D_RENDER_CAMERA));
            if (pp0 && cam) { const float *B = (const float *)(uintptr_t)(pp0 + 0xe0), *vp = (const float *)(uintptr_t)(cam + CAM_VIEWPROJ); float h[4];
                for (int j = 0; j < 4; ++j) h[j] = B[12] * vp[j] + B[13] * vp[4 + j] + B[14] * vp[8 + j] + vp[12 + j];
                if (h[3]) { sx = h[0] / h[3]; sy = h[1] / h[3]; } }
            fprintf(eye_dbg, "%c %llx ty %u f0 %u %u %u %.3f scr %.3f %.3f", kind, (unsigned long long)p, ty, RD32(p + 0xf0), RD32(p + 0x16c), RD32(p + 0x170), RDF(p + 0x168), sx, sy); 
            static int trig_done = -1; /* LBP3_60FPS_EYEDBG_TRIG=1: one present-dump window when an active eye is on screen */
            if (trig_done < 0) { const char *e = getenv("LBP3_60FPS_EYEDBG_TRIG"); trig_done = !(e && *e == '1'); }
            if (!trig_done && pp0 && fabsf(sx) < 0.9f && fabsf(sy) < 0.9f && RD32(p + 0x170) > 0 && RD32(p + 0x170) < 1000) {
                const char *tf = getenv("LBP3_PRESENT_DUMP_TRIGGER"); FILE *f = tf ? fopen(tf, "w") : NULL;
                if (f) { fputs("x", f); fclose(f); }
                trig_done = 1; fprintf(eye_dbg, "TRIG %.1f\n", t); } }
        if (ty == 1) for (int b = 0; b < 4; ++b) {
            const uint64_t th = RD64(p + 0x90 + 0x18 * b);
            const uint64_t pp = th ? RD64(th + 0x40) : 0;
            if (!pp) { fprintf(eye_dbg, " | -"); continue; }
            const uint64_t cur = RD64(pp + 0x10);
            const float *C = (const float *)(uintptr_t)cur, *A = (const float *)(uintptr_t)(pp + 0x60), *B = (const float *)(uintptr_t)(pp + 0xe0);
            fprintf(eye_dbg, " | %llx c+%llx T %.3f %.3f %.3f r1 %.4f %.4f %.4f r2 %.4f %.4f %.4f A %.3f %.3f %.3f a1 %.4f %.4f %.4f",
                    (unsigned long long)pp, (unsigned long long)(cur - pp), B[12], B[13], B[14], B[4], B[5], B[6], B[8], B[9], B[10],
                    A[12], A[13], A[14], A[4], A[5], A[6]);
            fprintf(eye_dbg, " r0 %.4f %.4f %.4f", B[0], B[1], B[2]);
            (void)C;
        }
        if (ty == 1) { /* F50c: the head (the part's thing) */
            const uint64_t ow = RD64(p + 0x8), hp = ow ? RD64(ow + 0x40) : 0;
            if (hp) { const float *H = (const float *)(uintptr_t)(hp + 0xe0); const PrevPos *he = prev_find(hp);
                fprintf(eye_dbg, " | H %llx %c%c T %.3f %.3f %.3f r0 %.4f %.4f %.4f r1 %.4f %.4f %.4f r2 %.4f %.4f %.4f", (unsigned long long)hp,
                        he && he->delayed_pass == obj_pass ? 'd' : '-', he && he->mid_pass == obj_pass ? 'm' : '-',
                        H[12], H[13], H[14], H[0], H[1], H[2], H[4], H[5], H[6], H[8], H[9], H[10]); }
        }
        fprintf(eye_dbg, "\n");
    }
    static int bt_log = -1; /* LBP3_60FPS_EYEDBG_BT=0: eye parts only */
    if (bt_log < 0) { const char *b = getenv("LBP3_60FPS_EYEDBG_BT"); bt_log = !(b && *b == '0'); }
    if (bt_log) {   /* bone things: world PPos with thingOfWhichIAmABone (+0x128) set; render buffer +0xe0 (world) vs sync +0x60 */
        uint32_t np; const uint64_t pa = world_ppos(world, &np);
        unsigned nb = 0;
        for (uint32_t i = 0; pa && np < 1000000 && i < np && nb < 400; ++i) {
            const uint64_t p = RD64(pa + 8ull * i);
            if (!p || !RD64(p + 0x128)) continue;
            ++nb;
            const float *B = (const float *)(uintptr_t)(p + 0xe0), *A = (const float *)(uintptr_t)(p + 0x60);
            float h[4] = {0, 0, 0, 0};
            const uint64_t cam = RD64(GADDR(D_RENDER_CAMERA));
            if (cam) { const float *vp = (const float *)(uintptr_t)(cam + CAM_VIEWPROJ);
                       for (int j = 0; j < 4; ++j) h[j] = B[12] * vp[j] + B[13] * vp[4 + j] + B[14] * vp[8 + j] + vp[12 + j]; }
            fprintf(eye_dbg, "%c BT %llx o %llx h %08x T %.3f %.3f %.3f r0 %.4f %.4f %.4f r1 %.4f %.4f %.4f A %.3f %.3f %.3f a0 %.4f %.4f %.4f s %.4f %.4f %.2f\n", kind,
                    (unsigned long long)p, (unsigned long long)RD64(p + 0x128), RD32(p + 0x120), B[12], B[13], B[14], B[0], B[1], B[2], B[4], B[5], B[6],
                    A[12], A[13], A[14], A[0], A[1], A[2], h[3] ? h[0] / h[3] : 0.0f, h[3] ? h[1] / h[3] : 0.0f, h[3]);
        }
    }
    fflush(eye_dbg);
}
static void obj_log_present(char kind) {
    if (!obj_log) return;
    const double t = now_ms();
    int snap = 0;
    if (kind != 'M' && obj_snap_trigger && GetFileAttributesA(obj_snap_trigger) != INVALID_FILE_ATTRIBUTES) {
        snap = 1; DeleteFileA(obj_snap_trigger);
    }
    if (obj_log_trig && kind != 'M' && GetFileAttributesA(obj_log_trig) != INVALID_FILE_ATTRIBUTES) {
        DeleteFileA(obj_log_trig); obj_log_from = t; { const char *ts = getenv("LBP3_60FPS_OBJLOG_TRIG_S"); obj_log_to = t + (ts && *ts ? atof(ts) * 1000.0 : 1000.0); } /* lbp3: F97 window length */
    }
    if (!snap && (t < obj_log_from || t > obj_log_to)) return;
    const uint64_t game = RD64(GADDR(D_GAME));
    const uint64_t world = game ? world_of(game) : 0;
    if (!world || world != obj_world) return;
    uint32_t n;
    const uint64_t arr = world_ppos(world, &n);
    if (!arr || n > 1000000) return;
    const uint64_t cam = RD64(GADDR(D_RENDER_CAMERA));
    if (cam) { const float *c = (const float *)(uintptr_t)(cam + CAM_TO_WORLD + 48);
               fprintf(obj_log, "%c %u %.1f cam %.3f %.3f %.3f n %u\n", snap ? kind + 32 : kind, obj_pass, t, c[0], c[1], c[2], n); }
    for (uint32_t i = 0; i < n; ++i) {
        const uint64_t p = RD64(arr + 8ull * i);
        if (!p) continue;
        const PrevPos *e = prev_find(p);
        const int mover = e && e->moved_pass && e->moved_pass + 60 > obj_pass;
        if (!snap && !mover && !obj_log_all) continue;
        const float *B = (const float *)(uintptr_t)(p + PPOS_WORLD_B), *A = (const float *)(uintptr_t)(p + PPOS_WORLD_A);
        /* F46: layered-depth entry (world+0xc0: smoothed z +0x1a0, flags +0x1a8) and the screen position of B */
        float lz = 0.0f; int lfl = -1;
        { const uint32_t ln = RD32(world + 0xc8); const uint64_t la = RD64(world + 0xc0);
          for (uint32_t k = 0; la && ln < 1000000 && k < ln; ++k) { const uint64_t t = RD64(la + 8ull * k);
              if (t && RD64(t + 0x198) == p) { lz = RDF(t + 0x1a0); lfl = RD8(t + 0x1a8); break; } } }
        int wfl = -1; /* F46: R: B rows 0-2 vs PLAYERFIX's shown matrix (-1 not delayed), M: vs objects_interpolate's (e->mid) */
        if (kind == 'M') { if (e && e->mid_pass == obj_pass) wfl = memcmp(B, e->mid.m, 48) != 0; }
        else for (unsigned q = 0; q < pfx_n; ++q) if (pfx_mod[q].p == p) { wfl = memcmp(B, pfx_mod[q].shown.m, 48) != 0; break; }
        float h[4] = {0, 0, 0, 0};
        if (cam) { const float *vp = (const float *)(uintptr_t)(cam + CAM_VIEWPROJ);
                   for (int j = 0; j < 4; ++j) h[j] = B[12] * vp[j] + B[13] * vp[4 + j] + B[14] * vp[8 + j] + vp[12 + j]; }
        fprintf(obj_log, "%c %u %llx B %.3f %.3f %.3f A %.3f %.3f %.3f r0 %.4f %.4f %.4f f %c%c%c%c%c c%llx L %d %.3f s %.5f %.5f %.3f r1 %.5f %.5f %.5f r2 %.5f %.5f %.5f a0 %.5f %.5f %.5f a1 %.5f %.5f %.5f w %d P %.5f %.5f %.5f Pt %.3f %.3f %.3f o %llx\n", snap ? kind + 32 : kind, obj_pass,
                (unsigned long long)p, B[12], B[13], B[14], A[12], A[13], A[14], B[0], B[1], B[2],
                e && e->delayed_pass == obj_pass ? 'd' : '-', e && e->pred_pass && e->pred_pass + PFX_STICKY > obj_pass ? 'p' : '-',
                e && e->mid_pass == obj_pass ? 'm' : '-', e && e->sjoin ? 'j' : e && e->ahold ? 'a' : '-', e && (e->sp_on || e->sp_act) ? 's' : '-', /* lbp3: F99: SYNCJOIN (j), ALTPRED sync path (a), F89a SYNCPATH (s) */
                (unsigned long long)(RD64(p + 0x10) - p), lfl, lz,
                h[3] ? h[0] / h[3] : 0.0f, h[3] ? h[1] / h[3] : 0.0f, h[3], B[4], B[5], B[6], B[8], B[9], B[10], A[0], A[1], A[2], A[4], A[5], A[6], wfl, e ? e->m.m[0] : 0.0f, e ? e->m.m[1] : 0.0f, e ? e->m.m[2] : 0.0f, e ? e->m.m[12] : 0.0f, e ? e->m.m[13] : 0.0f, e ? e->m.m[14] : 0.0f, /* lbp3: F99: the game's B of the last real frame */
                (unsigned long long)RD64(p + 0x128));
    }
    if (obj_raw && snap) { /* OBJSCAN (F41): where else are this PPos's shown B y, or its B-A y, stored? (guest heap 0x10_0000_0000..+4 GB) */
        const uint32_t by = RD32(obj_raw + PPOS_WORLD_B + 52);
        float off; { float b, a; memcpy(&b, &by, 4); a = RDF(obj_raw + PPOS_WORLD_A + 52); off = b - a; }
        unsigned hits = 0;
        fprintf(obj_log, "SCAN %llx By %08x off %.3f\n", (unsigned long long)obj_raw, by, off);
        for (uint64_t a = 0x1040000000ull; a < 0x1100000000ull && hits < 400;) {
            MEMORY_BASIC_INFORMATION mbi;
            if (!VirtualQuery((void *)(uintptr_t)a, &mbi, sizeof(mbi))) break;
            const uint64_t end = (uint64_t)(uintptr_t)mbi.BaseAddress + mbi.RegionSize;
            if (mbi.State == MEM_COMMIT && (mbi.Protect & (PAGE_READWRITE | PAGE_READONLY | PAGE_EXECUTE_READWRITE)) && !(mbi.Protect & PAGE_GUARD)) {
                for (uint64_t q = (uint64_t)(uintptr_t)mbi.BaseAddress; q + 4 <= end && hits < 400; q += 4) {
                    const uint32_t w = RD32(q);
                    float f; memcpy(&f, &w, 4);
                    if ((w == by && (q < obj_raw || q >= obj_raw + 0x160)) || (off < -1.0f && fabsf(f - off) < 0.02f) || (off < -1.0f && fabsf(f + off) < 0.02f)) {
                        fprintf(obj_log, "SCANHIT %llx %08x %.4f\n", (unsigned long long)q, w, f); ++hits;
                    }
                }
            }
            a = end > a ? end : a + 0x1000;
        }
        { const char *pk = getenv("LBP3_60FPS_OBJPEEK"); /* <hex addr>: 0x400 bytes around it (8-byte words) */
          if (pk && *pk) { const uint64_t a0 = (strtoull(pk, NULL, 16) & ~7ull) - 0x200;
              fprintf(obj_log, "PEEK %llx", (unsigned long long)a0);
              for (int k = 0; k < 0x400; k += 8) fprintf(obj_log, " %016llx", (unsigned long long)RD64(a0 + k));
              fprintf(obj_log, "\n"); } }
        fflush(obj_log);
    }
    if (obj_raw && (t >= obj_log_from && t <= obj_log_to)) { /* OBJRAW=<hex ppos>: raw words of that PPos (+ 0x300 of each heap pointer in it) */
        int live = 0;
        for (uint32_t i = 0; i < n && !live; ++i) live = RD64(arr + 8ull * i) == obj_raw;
        if (live) {
            fprintf(obj_log, "RAW %c %u %llx", kind, obj_pass, (unsigned long long)obj_raw);
            for (int k = 0; k < 0x300; k += 4) fprintf(obj_log, " %08x", RD32(obj_raw + k));
            fprintf(obj_log, "\n");
            for (int k = 0; k < 0x300; k += 8) {
                const uint64_t q = RD64(obj_raw + k);
                if ((q >> 32) != (obj_raw >> 32) || q == obj_raw || (q >= obj_raw && q < obj_raw + 0x300)) continue;
                fprintf(obj_log, "RAWP %c %u +%x %llx", kind, obj_pass, k, (unsigned long long)q);
                for (int j = 0; j < 0x300; j += 4) fprintf(obj_log, " %08x", RD32(q + j));
                fprintf(obj_log, "\n");
            }
        }
    }
    static unsigned flushes;
    if (++flushes % 16 == 0 || snap) fflush(obj_log);
}
/* F52b OFFJUMP (diagnostics, LBP3_OFFJUMP=<file>[,<from s>[,<to s>]], default off): at every real/single present,
 * every game-world PPos: shown translation T (B), sync A, NDC of T with the render camera. A "jump" = the step
 * T(n)-T(n-1) differs from the previous step by > max(6 u, 1.5 |previous step|) (or the basis rows turn > 0.25 after
 * < 0.03). Logged with the on-screen state now / one present before and the presents since the last on/off-screen
 * change of that PPos (screen = |ndc x|,|ndc y| <= 1, w > 0), to see whether jumps happen when things cross the edge. */
typedef struct { uint64_t key; uint32_t n, trans_n; int on, trans_dir, moved; float T[3], step[3], Ta[3], r0[3], r1[3], dr, sx, sy; } OffJ;
static OffJ *oj_tab; static FILE *oj_log; static double oj_from, oj_to; static uint32_t oj_n; static uint64_t oj_world; static uint32_t oj_used; static double oj_t0; static uint64_t oj_track[8]; static unsigned oj_ntrack; static float oj_track_ba;
static OffJ *oj_get(uint64_t key) {
    for (uint32_t i = (uint32_t)((key >> 4) * 2654435761u) & 65535u;; i = (i + 1) & 65535u) {
        if (oj_tab[i].key == key) return &oj_tab[i];
        if (!oj_tab[i].key) { memset(&oj_tab[i], 0, sizeof(OffJ)); oj_tab[i].key = key; ++oj_used; return &oj_tab[i]; }
    }
}
static DWORD WINAPI oj_close_thread(LPVOID f) { fclose((FILE *)f); return 0; }
static void off_jump_present(char kind) {
    if (!oj_log || kind == 'M') return;
    const double t = now_ms();
    if (t > oj_to) { FILE *f = oj_log; oj_log = NULL; HANDLE h = CreateThread(NULL, 0, oj_close_thread, f, 0, NULL); if (h) CloseHandle(h); return; }
    if (t < oj_from) return;
    const uint64_t game = RD64(GADDR(D_GAME));
    const uint64_t world = game ? world_of(game) : 0;
    const uint64_t cam = RD64(GADDR(D_RENDER_CAMERA));
    if (!world || !cam) return;
    if (oj_used > 32768) { memset(oj_tab, 0, 65536 * sizeof(OffJ)); oj_used = 0; fprintf(oj_log, "RESET\n"); } /* PPos churn: keep the probe chains short */
    if (world != oj_world) { oj_world = world; memset(oj_tab, 0, 65536 * sizeof(OffJ)); oj_used = 0; fprintf(oj_log, "WORLD %llx\n", (unsigned long long)world); }
    uint32_t n; const uint64_t arr = world_ppos(world, &n);
    if (!arr || n > 30000) return;
    ++oj_n;
    const float *vp = (const float *)(uintptr_t)(cam + CAM_VIEWPROJ), *c = (const float *)(uintptr_t)(cam + CAM_TO_WORLD + 48);
    unsigned jumps = 0, ton = 0, toff = 0, onc = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const uint64_t p = RD64(arr + 8ull * i);
        if (!p) continue;
        const float *B = (const float *)(uintptr_t)(p + PPOS_WORLD_B), *A = (const float *)(uintptr_t)(p + PPOS_WORLD_A);
        float h[4];
        for (int j = 0; j < 4; ++j) h[j] = B[12] * vp[j] + B[13] * vp[4 + j] + B[14] * vp[8 + j] + vp[12 + j];
        const float sx = h[3] > 0 ? h[0] / h[3] : 9.0f, sy = h[3] > 0 ? h[1] / h[3] : 9.0f;
        const int on = h[3] > 0 && fabsf(sx) <= 1.0f && fabsf(sy) <= 1.0f;
        onc += on;
        OffJ *e = oj_get(p);
        int trk = 0;
        for (unsigned q = 0; q < oj_ntrack; ++q) trk |= oj_track[q] == p;
        if (oj_track_ba > 0 && fabsf(B[12] - A[12]) + fabsf(B[13] - A[13]) + fabsf(B[14] - A[14]) > oj_track_ba) trk = 1; /* _TRACKBA=<u>: every PPos shown that far from its sync state */
        if (trk && oj_track_ba > 0 && on && getenv("LBP3_OFFJUMP_TRIG")) { /* one present-dump window when a tracked thing is first on screen */
            static int done; const char *tf = getenv("LBP3_PRESENT_DUMP_TRIGGER"); FILE *f = (!done && tf) ? fopen(tf, "w") : NULL;
            if (f) { fputs("x", f); fclose(f); fprintf(oj_log, "TRIG %u %.1f\n", oj_n, t); }
            done = 1; }
        if (trk && oj_track_ba > 0) { /* once per tracked thing (max 8): heap scan for structs pointing at its thing at +8 (body candidates: +0x140 state) */
            static uint64_t scanned[8]; static unsigned nscan; const uint64_t th = RD64(p + 8); int seen = 0;
            for (unsigned q = 0; q < nscan; ++q) seen |= scanned[q] == th;
            if (!seen && nscan < 8 && (th >> 36) == 1) {
                scanned[nscan++] = th; unsigned hits = 0;
                for (uint64_t a = 0x1040000000ull; a < 0x1100000000ull && hits < 64;) {
                    MEMORY_BASIC_INFORMATION mbi;
                    if (!VirtualQuery((void *)(uintptr_t)a, &mbi, sizeof(mbi))) break;
                    const uint64_t end = (uint64_t)(uintptr_t)mbi.BaseAddress + mbi.RegionSize;
                    if (mbi.State == MEM_COMMIT && (mbi.Protect & (PAGE_READWRITE | PAGE_READONLY | PAGE_EXECUTE_READWRITE)) && !(mbi.Protect & PAGE_GUARD))
                        for (uint64_t q = (uint64_t)(uintptr_t)mbi.BaseAddress; q + 8 <= end && hits < 64; q += 8)
                            if (RD64(q) == th) {
                                ++hits; const uint64_t b = q - 8, s2 = RD64(b + 0x140);
                                fprintf(oj_log, "SCAN %u th %llx ref %llx (-8 = %llx) +0x140 %llx", oj_n, (unsigned long long)th, (unsigned long long)q, (unsigned long long)b, (unsigned long long)s2);
                                if ((s2 >> 36) == 1) for (int k = 0; k < 0xc0; k += 4) fprintf(oj_log, " %.4g", RDF(s2 + k));
                                fprintf(oj_log, " | b"); for (int k = 0x100; k < 0x200; k += 4) fprintf(oj_log, " %08x", RD32(b + k));
                                fprintf(oj_log, "\n");
                            }
                    a = end > a ? end : a + 0x1000;
                }
                fprintf(oj_log, "SCANEND %u th %llx hits %u\n", oj_n, (unsigned long long)th, hits);
            }
        }
        if (trk) { /* LBP3_OFFJUMP_TRACK=<hex>[,<hex>...]: every present + raw words */
            fprintf(oj_log, "TR %u %llx B %.2f %.2f %.2f A %.2f %.2f %.2f r0 %.3f %.3f %.3f a0 %.3f %.3f %.3f s %.3f %.3f th %llx", oj_n, (unsigned long long)p, B[12], B[13], B[14], A[12], A[13], A[14], B[0], B[1], B[2], A[0], A[1], A[2], sx, sy, (unsigned long long)RD64(p + 8));
            for (int k = 0; k < 0x60; k += 4) fprintf(oj_log, " %08x", RD32(p + k));
            for (int k = 0x120; k < 0x160; k += 4) fprintf(oj_log, " %08x", RD32(p + k));
            {   /* thing (+8) -> body (+0x30) -> state (+0x140): body 0x140..0x180 words, state 0x00..0x80 floats */
                const uint64_t th = RD64(p + 8), bo = (th >> 36) == 1 ? RD64(th + 0x30) : 0, stt = (bo >> 36) == 1 ? RD64(bo + 0x140) : 0;
                fprintf(oj_log, " | body %llx", (unsigned long long)bo);
                if ((bo >> 36) == 1) { for (int k = 0x140; k < 0x180; k += 4) fprintf(oj_log, " %08x", RD32(bo + k)); }
                fprintf(oj_log, " | st %llx", (unsigned long long)stt);
                if ((stt >> 36) == 1) { for (int k = 0; k < 0x80; k += 4) fprintf(oj_log, " %.3f", RDF(stt + k)); }
            }
            fprintf(oj_log, "\n"); }
        float step[3], dr = 0;
        for (int k = 0; k < 3; ++k) { step[k] = B[12 + k] - e->T[k]; dr += fabsf(B[k] - e->r0[k]) + fabsf(B[4 + k] - e->r1[k]); }
        if (e->n && e->n + 1 == oj_n) {
            if (on != e->on) { e->trans_n = oj_n; e->trans_dir = on ? 1 : -1; if (on) ++ton; else ++toff; }
            const float acc = sqrtf((step[0] - e->step[0]) * (step[0] - e->step[0]) + (step[1] - e->step[1]) * (step[1] - e->step[1]) + (step[2] - e->step[2]) * (step[2] - e->step[2]));
            const float ls = sqrtf(e->step[0] * e->step[0] + e->step[1] * e->step[1] + e->step[2] * e->step[2]);
            const float ss = sqrtf(step[0] * step[0] + step[1] * step[1] + step[2] * step[2]);
            if (ss > 0.01f || dr > 1e-4f) e->moved = 1;
            const int pj = acc > 6.0f && acc > 1.5f * ls, rj = dr > 0.25f && e->dr < 0.03f;
            if ((pj || rj) && acc < 5000.0f) {
                ++jumps;
                float da[3]; for (int k = 0; k < 3; ++k) da[k] = A[12 + k] - e->Ta[k];
                fprintf(oj_log, "J %u %c %llx %c%c on %d>%d tr %d %u T %.2f %.2f %.2f st %.2f %.2f %.2f prev %.2f %.2f %.2f dA %.2f %.2f %.2f BA %.2f %.2f %.2f dr %.3f/%.3f s %.3f %.3f > %.3f %.3f o %llx\n",
                        oj_n, kind, (unsigned long long)p, pj ? 'P' : '-', rj ? 'R' : '-', e->on, on, e->trans_dir, oj_n - e->trans_n,
                        B[12], B[13], B[14], step[0], step[1], step[2], e->step[0], e->step[1], e->step[2], da[0], da[1], da[2],
                        B[12] - A[12], B[13] - A[13], B[14] - A[14], e->dr, dr, e->sx, e->sy, sx, sy, (unsigned long long)RD64(p + 0x128));
            }
            if (on != e->on && e->moved)
                fprintf(oj_log, "X %u %llx %d T %.2f %.2f %.2f st %.2f %.2f %.2f BA %.2f %.2f %.2f s %.3f %.3f\n", oj_n, (unsigned long long)p, on ? 1 : -1,
                        B[12], B[13], B[14], step[0], step[1], step[2], B[12] - A[12], B[13] - A[13], B[14] - A[14], sx, sy);
        } else { e->trans_n = oj_n; e->trans_dir = 0; }
        if (e->n + 1 == oj_n) { memcpy(e->step, step, 12); e->dr = dr; } else { memset(e->step, 0, 12); e->dr = 0; }
        e->n = oj_n; e->on = on; e->sx = sx; e->sy = sy;
        memcpy(e->T, &B[12], 12); memcpy(e->Ta, &A[12], 12); memcpy(e->r0, &B[0], 12); memcpy(e->r1, &B[4], 12);
    }
    fprintf(oj_log, "P %u %c %.1f n %u on %u +%u -%u jumps %u cam %.2f %.2f %.2f\n", oj_n, kind, t, n, onc, ton, toff, jumps, c[0], c[1], c[2]);
}
static int pose_track;
static void pose_root_check(void);
static void pose_stats_line(void);
static void ui_anchor_stats(void);
/* Every real frame, after its predicted step: remember every shown world matrix (B). */
static void objects_record(uint64_t game) {
    const uint64_t world = world_of(game);
    if (world != obj_world) { /* level change: nothing to interpolate from */
        obj_world = world;
        if (prev_pos) memset(prev_pos, 0, prev_cap * sizeof(PrevPos));
        prev_used = 0;
        reveal_world_pass0 = obj_pass;
    }
    ++obj_pass;
    if (reveal_dumpat > 0 && world) { /* F40 diagnostics: present dumps N passes after the level (world) started */
        const uint32_t wp = obj_pass - reveal_world_pass0;
        if (wp % 30 == 0) printf("REVEALPASS %u at %.1f\n", wp, now_ms());
        if (wp == (uint32_t)reveal_dumpat && ++reveal_dump_fired == reveal_dump_nth) {
            const char *trig = getenv("LBP3_PRESENT_DUMP_TRIGGER");
            FILE *f = trig ? fopen(trig, "w") : NULL;
            if (f) { fputs("x", f); fclose(f); }
            reveal_dbg_pass0 = obj_pass;
            printf("REVEALPASS dump trigger at world pass %u (%.1f)\n", wp, now_ms()); if (obj_log && getenv("LBP3_60FPS_OBJLOG_AT_DUMP")) { obj_log_from = now_ms(); obj_log_to = obj_log_from + 2500.0; } /* F57: OBJLOG window = the dump window */
        }
    }
    if (!world) return;
    uint32_t n;
    const uint64_t arr = world_ppos(world, &n);
    if (!arr || n > 1000000) return;
    if (pose_track) pose_root_check();
    uint64_t sj_pl[8]; const unsigned sj_npl = sync_join ? players_ppos(game, sj_pl, 8) : 0; /* lbp3: F99: every local player's PPos (yellowheads) keeps PLAYERFIX */
    for (uint32_t i = 0; i < n; ++i) {
        const uint64_t p = RD64(arr + 8ull * i);
        if (!p) continue;
        const PrevPos *e = prev_find(p);
        const float *now = (const float *)(uintptr_t)(p + PPOS_WORLD_B + 48);
        if (e && e->pass + 1 == obj_pass) {
            const float d[3] = {now[0] - e->m.m[12], now[1] - e->m.m[13], now[2] - e->m.m[14]};
            const float l = len3(d);
            { /* predicted movers: the last real frame's prediction against the simulation's step that followed */
                const float *sync = (const float *)(uintptr_t)(p + PPOS_WORLD_A + 48);
                const float pd[3] = {now[0] - sync[0], now[1] - sync[1], now[2] - sync[2]};
                if (l > 5.0f && l < obj_cut && len3(pd) > 0.5f * l) {
                    const float ps[3] = {sync[0] - e->m.m[12], sync[1] - e->m.m[13], sync[2] - e->m.m[14]};
                    pfx.pred_vs_sim += len3(ps); pfx.pred_vs_sim_n += 1;
                }
            }
            if (l < obj_cut) obj_dist_shown += l;
            if (obj_dbg > 0 && (l > obj_dbg || memcmp(e->m.m, (const void *)(uintptr_t)(p + PPOS_WORLD_B), 48)))
                obj_dbg_log("R", p, &e->m, (const Mat16 *)(uintptr_t)(p + PPOS_WORLD_B), (const Mat16 *)(uintptr_t)(p + PPOS_WORLD_A), NULL);
            /* the extra frame shown between the last real frame and this one, against their midpoint
             * (PLAYERFIX-delayed movers: against the state it should show, the last real frame's predicted one) */
            if (e->mid_pass + 1 == obj_pass && l > 1.0f && l < obj_cut) {
                const int delayed = e->delayed_pass + 1 == obj_pass;
                float err[3];
                for (int k = 0; k < 3; ++k) err[k] = e->mid.m[12 + k] - (delayed ? e->m.m[12 + k] : e->m.m[12 + k] + extra_t * (now[k] - e->m.m[12 + k]));
                if (delayed) { pfx.truth_err += len3(err); pfx.truth_n += 1; if (len3(err) > pfx.truth_max) pfx.truth_max = len3(err); }
                mid_err_sum += len3(err);
                mid_step_sum += l;
                /* predicted movers (the local player): the real frame's B is about one step from the sync state A */
                const float *sync = (const float *)(uintptr_t)(p + PPOS_WORLD_A + 48);
                const float pd[3] = {now[0] - sync[0], now[1] - sync[1], now[2] - sync[2]};
                if (l > 5.0f && len3(pd) > 0.5f * l) { mid_err_player += len3(err); mid_step_player += l; ++mid_err_n; }
            }
        }
        {   /* OBJLOG (F41): last pass whose shown B translation differed from the previous real frame's */
            const int moved = e && memcmp(&e->m.m[12], now, 12);
            const uint32_t mp = e ? e->moved_pass : 0;
            prev_insert(p, (const Mat16 *)(uintptr_t)(p + PPOS_WORLD_B));
            PrevPos *ne = prev_find(p);
            ne->moved_pass = moved ? obj_pass : mp;
            memcpy(ne->a0, ne->a1, sizeof(ne->a0)); /* ALTPRED: sync state A at the last two real frames */
            memcpy(ne->a1, (const void *)(uintptr_t)(p + PPOS_WORLD_A + 48), sizeof(ne->a1));
            if (alt_pred && ne->p2_ok && ne->p3_ok) { /* ALTPRED: three reversals of the shown (predicted) step in a row */
                float d1[3], d0[3];
                for (int k = 0; k < 3; ++k) { d1[k] = ne->m.m[12 + k] - ne->m_prev.m[12 + k]; d0[k] = ne->m_prev.m[12 + k] - ne->mp2[k]; }
                const float l1 = len3(d1), l0 = len3(d0);
                if (d1[0] * d0[0] + d1[1] * d0[1] + d1[2] * d0[2] < 0.0f && l1 > 2.0f && l0 > 2.0f && l1 < 5000.0f && l0 < 5000.0f)
                    ne->alt = ne->alt < 1000 ? ne->alt + 1 : ne->alt;
                else
                    ne->alt = 0;
                if (ne->alt >= 3 || (alt_pred == 1 && p == lbp3_mouse_brush_ppos)) ne->ahold = 30; else if (ne->ahold) --ne->ahold;
            } else ne->alt = ne->ahold = 0;
        }
        if (player_fix) { /* lbp3: F99 SYNCJOIN: decided when the prediction starts, kept for its sticky window */
            PrevPos *ne = prev_find(p);
            const int was_pred = ne->pred_pass && ne->pred_pass + PFX_STICKY >= obj_pass;
            const int pred_now = memcmp((const void *)(uintptr_t)(p + PPOS_WORLD_A), (const void *)(uintptr_t)(p + PPOS_WORLD_B), sizeof(Mat16)) != 0;
            int is_pl = p == lbp3_mouse_brush_ppos;
            for (unsigned k = 0; k < sj_npl; ++k) is_pl |= sj_pl[k] == p;
            if (!was_pred && !is_pl) { /* only things away from every player: what a player carries, rides or touches (and things that
                                        * travel with him, e.g. one 135 u above Sackboy at the Introduction spawn) keep PLAYERFIX's time */
                const float *ta = (const float *)(uintptr_t)(p + PPOS_WORLD_A + 48);
                is_pl = !sj_npl; /* players not known yet (level start): no join */
                for (unsigned k = 0; k < sj_npl && !is_pl; ++k) {
                    const float *pa = (const float *)(uintptr_t)(sj_pl[k] + PPOS_WORLD_A + 48);
                    const float dd[3] = {ta[0] - pa[0], ta[1] - pa[1], ta[2] - pa[2]};
                    is_pl = len3(dd) < sj_near;
                }
            }
            if (!was_pred) {
                const float da[3] = {ne->a1[0] - ne->a0[0], ne->a1[1] - ne->a0[1], ne->a1[2] - ne->a0[2]};
                ne->sjoin = (uint8_t)(sync_join && pred_now && ne->p2_ok && len3(da) > 1.0f && len3(da) < obj_cut && !is_pl);
                if (ne->sjoin) ++sj_entered;
            } else if (is_pl) ne->sjoin = 0; /* (a player found only later, e.g. spawning while falling in) */
            if (ne->sjoin) memcpy(&ne->sj_a, (const void *)(uintptr_t)(p + PPOS_WORLD_A), sizeof(Mat16));
        }
        if (player_fix && memcmp((const void *)(uintptr_t)(p + PPOS_WORLD_A), (const void *)(uintptr_t)(p + PPOS_WORLD_B), sizeof(Mat16)))
            prev_find(p)->pred_pass = obj_pass; /* moved by the predicted step (or a constant render offset): delayed */
        if (sync_path && player_fix) { /* lbp3: F89a SYNCPATH: e->m (what PLAYERFIX shows) on the sync path when the prediction stalls */
            PrevPos *ne = prev_find(p);
            if (ne->pred_pass && ne->pred_pass + PFX_STICKY > obj_pass && ne->p2_ok && !ne->sjoin) { /* (lbp3: F99: not for SYNCJOIN things) */
                const float B[2] = {ne->m.m[12], ne->m.m[13]};
                const float ex = 2.0f * ne->a1[0] - ne->a0[0] - B[0], ey = 2.0f * ne->a1[1] - ne->a0[1] - B[1];
                const float lx = B[0] - ne->a1[0], ly = B[1] - ne->a1[1];
                /* stalled prediction: far from the extrapolated sync path AND away from the sync state itself (things shown at
                 * their sync state, or with a small constant offset, only measure their own speed here) */
                const float err = sqrtf(lx * lx + ly * ly) > 0.5f * sp_enter ? sqrtf(ex * ex + ey * ey) : 0.0f;
                /* and the prediction itself (the game's B, before our change last pass) moves much less than the sync state:
                 * a stop or turn only lags for a pass or two, a stalled prediction for as long as the move lasts */
                const float gbx = B[0] - ne->sp_graw[0], gby = B[1] - ne->sp_graw[1];
                const float sax = ne->a1[0] - ne->a0[0], say = ne->a1[1] - ne->a0[1];
                const float gstep = sqrtf(gbx * gbx + gby * gby), astep = sqrtf(sax * sax + say * say);
                const int stalled = astep > 8.0f && gstep < 0.6f * astep;
                /* lbp3: F89a round 2 GRAB: the stall's own signature, from its first pass. Grabbing the wire (and starting to
                 * climb) the game's B only creeps toward A: B(n) - B(n-1) = k (A(n) - B(n-1)), k ~ 0.1-0.15, while B is
                 * already > 10 u from A. Walking/jumping B stays within ~3 u of A and steps ~1x (A(n) - B(n-1)). Waiting
                 * for 3 stalled passes let the grab itself show the creep (Sackboy stops dead in the jump, then oozes up
                 * ~35 u), which Seth saw as "weird when he first grabs on". */
                int creep = 0;
                if (ne->sp_gpass + 1 == obj_pass) {
                    const float rx = ne->a1[0] - ne->sp_graw[0], ry = ne->a1[1] - ne->sp_graw[1];
                    const float rl2 = rx * rx + ry * ry, rl = sqrtf(rl2);
                    if (rl > sp_grab_r && sqrtf(lx * lx + ly * ly) > sp_grab_lag) {
                        const float kk = (gbx * rx + gby * ry) / rl2;
                        const float px = gbx - kk * rx, py = gby - kk * ry;
                        creep = kk > -0.05f && kk < sp_grab_k && sqrtf(px * px + py * py) < 0.35f * rl;
                    }
                }
                ne->sp_graw[0] = B[0]; ne->sp_graw[1] = B[1]; ne->sp_gpass = obj_pass;
                const float jump = fabsf(ne->a1[0] - ne->a0[0]) + fabsf(ne->a1[1] - ne->a0[1]);
                const int was_on = ne->sp_on;
                if (jump > obj_cut) { ne->sp_in = ne->sp_out = ne->sp_on = ne->sp_act = 0; ne->sp_off[0] = ne->sp_off[1] = 0.0f; } /* respawn, teleport */
                else if (!ne->sp_on) {
                    ne->sp_in = err > sp_enter && stalled ? (uint8_t)(ne->sp_in < 255 ? ne->sp_in + 1 : 255) : 0;
                    if (ne->sp_in >= 3 || (sp_grab && creep)) { ne->sp_on = 1; ne->sp_out = 0; ++spst.entered; if (creep && ne->sp_in < 3) ++spst.grab; }
                } else {
                    ne->sp_out = err <= sp_exit && !(sp_grab && creep) ? (uint8_t)(ne->sp_out < 255 ? ne->sp_out + 1 : 255) : 0;
                    if (ne->sp_out >= 10) { ne->sp_on = 0; ne->sp_in = 0; ++spst.left; }
                }
                /* shown x/y = base + offset, base = A (on the sync path) or the game's B; at a switch the offset takes over the
                 * difference so the shown path stays continuous, then decays by 40 % per pass */
                if (ne->sp_on && !was_on && sp_grab) {
                    /* lbp3: F89a round 2: enter halfway between last pass's shown target and A(n) (not at the game's stalled
                     * B), then the offset decays: at the grab the shown steps go 27, 3, 18, 6 (u/pass) with the target at A(n)
                     * (c1m) and 27, 4, 11, 22, 9 with the half step (c1n; the one stalled pass before the creep is the game's, unknowable) */
                    for (int k = 0; k < 2; ++k) ne->sp_off[k] = 0.5f * (ne->m_prev.m[12 + k] - ne->a1[k]);
                } else if (ne->sp_on != was_on && ne->sp_act) {
                    const float *ob = was_on ? ne->a1 : B, *nb = ne->sp_on ? ne->a1 : B;
                    for (int k = 0; k < 2; ++k) ne->sp_off[k] += ob[k] - nb[k];
                } else if (ne->sp_on && !was_on) {
                    for (int k = 0; k < 2; ++k) ne->sp_off[k] = B[k] - ne->a1[k];
                }
                if (ne->sp_on || ne->sp_act) {
                    const float *base = ne->sp_on ? ne->a1 : B;
                    ne->m.m[12] = base[0] + ne->sp_off[0];
                    ne->m.m[13] = base[1] + ne->sp_off[1];
                    ne->sp_off[0] *= 0.6f; ne->sp_off[1] *= 0.6f;
                    ne->sp_act = ne->sp_on || fabsf(ne->sp_off[0]) + fabsf(ne->sp_off[1]) > 0.05f;
                    if (sp_dbg && sp_dbg_lines < 2000 && ne->sp_on != was_on) {
                        ++sp_dbg_lines;
                        printf("F89A %s%s %llx pass %u B %.1f %.1f A %.1f %.1f err %.1f\n", ne->sp_on ? "enter" : "leave",
                               ne->sp_on && creep && ne->sp_in < 3 ? " (grab)" : "", (unsigned long long)p, obj_pass,
                               B[0], B[1], ne->a1[0], ne->a1[1], err);
                    }
                }
                if (ne->sp_on) { spst.err_on += err; ++spst.n_on; ++spst.on_passes; } else { spst.err_off += err; ++spst.n_off; }
                if (err > spst.max_err) spst.max_err = err;
            } else { ne->sp_in = ne->sp_out = ne->sp_on = ne->sp_act = 0; ne->sp_off[0] = ne->sp_off[1] = 0.0f; }
        }
    }
}
/* PLAYERFIX, real frame after objects_record (pass with an extra frame): every predicted mover is shown at
 * lerp(its previous predicted state, the new one, fe_real_t); restored at 0xbc16 (player_fix_restore). */
static void player_fix_real(uint64_t game) {
    pfx_n = 0;
    const uint64_t world = world_of(game);
    if (!world || world != obj_world) return;
    uint32_t n;
    const uint64_t arr = world_ppos(world, &n);
    if (!arr || n > 1000000) return;
    for (uint32_t i = 0; i < n; ++i) {
        const uint64_t p = RD64(arr + 8ull * i);
        if (!p) continue;
        PrevPos *e = prev_find(p);
        if (!e || e->pass != obj_pass || !e->p2_ok || !e->pred_pass || e->pred_pass + PFX_STICKY <= obj_pass) continue;
        Mat16 *cur = (Mat16 *)(uintptr_t)(p + PPOS_WORLD_B);
        if (e->sjoin) { /* lbp3: F99 SYNCJOIN: the plain path's real frame: the sync state A(n) */
            if (pfx_n >= PFX_MAX) break;
            pfx_mod[pfx_n].p = p; pfx_mod[pfx_n].real = *cur; pfx_mod[pfx_n].shown = e->sj_a; ++pfx_n;
            *cur = e->sj_a;
            e->sjoin_pass = obj_pass; ++sj_passes;
            continue;
        }
        Mat16 mid;
        Mat16 sp_tgt; /* lbp3: F89a: the target PLAYERFIX moves toward (e->m = B unless SYNCPATH moved it) */
        const Mat16 *tgt = cur;
        if (sync_path && (e->sp_on || e->sp_act) && memcmp(&e->m, cur, sizeof(Mat16))) { sp_tgt = e->m; tgt = &sp_tgt; }
        if (alt_pred == 1 && e->ahold && e->p2_ok) { /* F62f: the sync path T(n) = (A(n-1) + A(n)) / 2 (a1 = A(n) after objects_record) */
            Mat16 t = *cur;
            /* lbp3: F97 ALTROWS (LBP3_60FPS_ALTROWS=0 off): only x/y were on the sync path; basis rows and z stayed at the game's newest state here and frozen at it in every
             * extra frame, so anything that wobbles enough to get this path (Introduction, F3 spot: the things hanging on the rail) turned only into real frames, at any rate. */
            if (alt_rows && p != lbp3_mouse_brush_ppos) { Mat16 rm; if (matrix_mid(&e->m_prev, cur, fe_real_t, obj_cut, 0.7071f, &rm)) t = rm; } /* (the Create brush stays exactly on F62f) */
            for (int k = 0; k < 2; ++k) t.m[12 + k] = 0.5f * (e->a0[k] + e->a1[k]);
            if (alt_test) alt_test_apply(p, &t, 0);
            if (pfx_n >= PFX_MAX) break;
            pfx_mod[pfx_n].p = p; pfx_mod[pfx_n].real = *cur; pfx_mod[pfx_n].shown = t; ++pfx_n;
            *cur = t;
            e->delayed_pass = obj_pass;
            ++pfx.real_delayed;
            continue;
        }
        if (!memcmp(&e->m_prev, tgt, sizeof(Mat16))) {
            e->delayed_pass = obj_pass;
            if (tgt != cur && pfx_n < PFX_MAX) { /* F89a: standing on the sync path, the game's B differs: show the target */
                pfx_mod[pfx_n].p = p; pfx_mod[pfx_n].real = *cur; pfx_mod[pfx_n].shown = *tgt; ++pfx_n; *cur = *tgt; }
            continue;
        } /* standing still */
        if (!matrix_mid(&e->m_prev, tgt, fe_real_t, obj_cut, 0.7071f, &mid)) {
            /* turned more than 90 degrees in one step (turning round): the new basis at the halfway position, so the delay
             * goes on; moved further than obj_cut (respawn, teleport): shown as is */
            const float d[3] = {tgt->m[12] - e->m_prev.m[12], tgt->m[13] - e->m_prev.m[13], tgt->m[14] - e->m_prev.m[14]};
            if (!(len3(d) <= obj_cut)) { ++pfx.cut; continue; }
            mid = *tgt;
            for (int k = 12; k < 15; ++k) mid.m[k] = e->m_prev.m[k] + (tgt->m[k] - e->m_prev.m[k]) * fe_real_t;
            ++pfx.turned;
        }
        if (pfx_n >= PFX_MAX) break;
        if (alt_test && e->alt >= 3) alt_test_apply(p, &mid, 0);
        pfx_mod[pfx_n].p = p; pfx_mod[pfx_n].real = *cur; pfx_mod[pfx_n].shown = mid; ++pfx_n;
        *cur = mid;
        e->delayed_pass = obj_pass;
        ++pfx.real_delayed;
    }
}
static void player_fix_restore(void) {
    for (unsigned i = 0; i < pfx_n; ++i) {
        Mat16 *cur = (Mat16 *)(uintptr_t)(pfx_mod[i].p + PPOS_WORLD_B);
        if (memcmp(cur, &pfx_mod[i].shown, sizeof(Mat16))) {
            static unsigned lines;
            if (pose_root_dbg && lines++ < 100) {
                const float *c = &cur->m[12], *m = &pfx_mod[i].shown.m[12], *r = &pfx_mod[i].real.m[12];
                const uint64_t pp = pfx_mod[i].p;
                printf("LBP3 60fps: PLAYERFIX overwritten %llx now %.2f %.2f %.2f shown %.2f %.2f %.2f real %.2f %.2f %.2f A %.2f %.2f %.2f "
                       "bone of %llx cur+%llx\n", (unsigned long long)pp, c[0], c[1], c[2], m[0], m[1], m[2], r[0], r[1], r[2],
                       RDF(pp + PPOS_WORLD_A + 48), RDF(pp + PPOS_WORLD_A + 52), RDF(pp + PPOS_WORLD_A + 56),
                       (unsigned long long)RD64(pp + 0x128), (unsigned long long)(RD64(pp + 0x10) - pp));
            }
            ++pfx.overwritten; continue;
        }
        *cur = pfx_mod[i].real;
    }
    pfx_n = 0;
}
/* F50 BONETHINGS (LBP3_60FPS_BONETHINGS=0/1, default 1 in mode 23): things driven by another thing's bone
 * (PPos +0x128 thingOfWhichIAmABone set: creature eyes and eyelids, the Pod controller's sticks and buttons, held props)
 * get their render matrices (+0xa0..+0x11f) at render time after RenderPrep from the owner's bones (the creature
 * animation batch 0x32e280 in #8, held in the extra frame since T). RenderPrep's copy (0x1c2870) resets the render block
 * to the sync block (+0x20..+0x9f), which for these things is a rest/default placement, so the extra frame drew them
 * there (eyes closed, sticks centred). The real frame's render and sync blocks are recorded at its flip; in the extra
 * frame (after objects_interpolate) a bone thing whose render block is still the sync copy, and whose last real render
 * block differed from its sync block, gets R(n) + 0.5 (S(n+1) - S(n)) (render-only poses: as in the last real frame). */
typedef struct { uint64_t p, owner; float blk[32], syn[32], own[32]; float pt[6]; uint32_t seq, cand_id, done_id; int own_ok, scheme, pt_ok; } BoneRec; /* pt: F88c HALF, the real frame before's translations (+0xd0, +0x110) */
/* F50c: row-vector affine helpers (rows 0-2 basis with scale, row 3 position): out = a x b; inverse */
static void aff_mul(const float *a, const float *b, float *out) {
    float o[16];
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) o[i * 4 + j] = a[i * 4] * b[j] + a[i * 4 + 1] * b[4 + j] + a[i * 4 + 2] * b[8 + j] + a[i * 4 + 3] * b[12 + j];
    memcpy(out, o, sizeof(o));
}
static int aff_inv(const float *m, float *out) {
    const float a = m[0], b = m[1], c = m[2], d = m[4], e = m[5], f = m[6], g = m[8], h = m[9], k = m[10];
    const float det = a * (e * k - f * h) - b * (d * k - f * g) + c * (d * h - e * g);
    if (!(fabsf(det) > 1e-9f) || !isfinite(det)) return 0;
    const float r = 1.0f / det;
    float o[16] = {(e * k - f * h) * r, (c * h - b * k) * r, (b * f - c * e) * r, 0,
                   (f * g - d * k) * r, (a * k - c * g) * r, (c * d - a * f) * r, 0,
                   (d * h - e * g) * r, (b * g - a * h) * r, (a * e - b * d) * r, 0, 0, 0, 0, 1};
    for (int j = 0; j < 3; ++j) o[12 + j] = -(m[12] * o[j] + m[13] * o[4 + j] + m[14] * o[8 + j]);
    memcpy(out, o, sizeof(o));
    return 1;
}
/* the owner thing's PPos in the render stage (validated), or 0 */
static uint64_t bone_owner_ppos(uint64_t owner) {
    if (owner < 0x10000) return 0;
    const uint64_t op = RD64(owner + 0x40);
    if (op < 0x10000 || RD64(op + 0x10) != op + 0xa0) return 0;
    return op;
}
#define BONE_CAP 8192u
static BoneRec *bone_recs; static uint32_t bone_seq, bone_n; static uint64_t bone_world;
static int bone_fix;
static struct { uint64_t applied, recorded, cand, extras, cut, rel, scheme, chained, stale, stale_owner; } bone_st;
/* F60 BONECHAIN (LBP3_60FPS_BONECHAIN=0 off): a bone thing whose owner is itself a bone thing placed in this extra frame
 * (wheel -> bogie -> body) is placed after its owner: BONEREL reads the owner's extra-frame matrix, which before the owner's
 * own placement is still RenderPrep's sync copy (rest pose), so the child was put on the owner's rest pose. */
static int bone_chain = 1; static uint32_t bone_apply_id;
/* F60 BONESCHEME (LBP3_60FPS_BONESCHEME=0 off): a "bone thing" (+0x128 set) whose last real frame drew exactly what the
 * objects scheme put there (PLAYERFIX's halfway matrix, or RenderPrep's own result) was not placed at render time by the
 * game: objects_interpolate's extra-frame matrix (PLAYERFIX: e->m) is already right for it. The level-1 ice cubes have
 * +0x128 set while they tumble (physics pieces of the ice block); BONETHINGS/BONEREL re-placed them relative to an owner
 * on another time base and they jumped ~25 u sideways in every extra frame (F60). */
static int bone_scheme = 1;
/* lbp3: F88c BONESTALE (LBP3_60FPS_BONESTALE=1, default 0 for the A/B): a bone thing that BONESCHEME leaves to the objects
 * scheme although that scheme draws it far from the last real frame. The Hook Hat's hook while Sackboy hangs on a rail (Go Loco):
 * two bone things (owner = a thing of the hat) whose sync state stays where the hook caught the rail while the game places the
 * render state (B) on the rail above Sackboy every real frame. objects_interpolate shows the sync state in the extra frame,
 * so the hook flashed between the catch point and the real hook (h5: B 50027,100214 in R, 50413,100330 in E, 386 u; growing
 * as Sackboy slides). When the extra frame's matrix is further from the last real frame's B than the sync step plus
 * BONESTALE_U (16 u), the thing is placed as any other bone thing. And BONEREL is skipped (R(n) + 0.5 dS, as BONEREL=0) when
 * the owner is drawn at its own stale sync state in this extra frame (owner render block = its sync translation within 1 u,
 * last real frame more than BONESTALE_U from it). That includes things that are their own owner ([thing+0x40] = this PPos:
 * the hook, and one thing in the Pod 2800 u off at y 3840): for them owner-relative is the identity and kept the sync state.
 * Only the render block +0xa0..+0x11f of a validated bone thing is written (as BONETHINGS); RenderPrep copies the sync block
 * over it next pass. _DBG=1[,x] prints BONESTALEDBG / BONESTALEOWN lines (diagnostics). */
static int bone_stale = 1; static float bone_stale_u = 16.0f; /* lbp3: F88c default on (Seth OK 2026-11-03) */
/* lbp3: F88c round 3 BONESTALE_HALF (LBP3_60FPS_BONESTALE_HALF=0/1, default 1 with BONESTALE): a stale bone thing placed
 * from the last real frame (the Hook Hat's hook / white ball on the rail) repeated R(n) in the extra frame: while Sackboy slides it
 * moved in 30 Hz steps against the 60 Hz camera and Sackboy, i.e. twitched between two screen positions. Its render state is made
 * in the real frame's render (after the extra frame), so R(n+1) is not known yet: the translation is put at R(n) + 0.5 (R(n) - R(n-1))
 * (= the half step between R(n) and R(n+1) at constant speed) when the two real frames are consecutive and the step is below
 * _HALF_U (120 u; moving along the rail with the stick is ~50 u per pass, the catch jump is several hundred: R(n) as before). Basis rows as before; only the validated render block is written. */
static int mem_readable(uint64_t a, size_t len); /* (defined below) */
static int bone_stale_half = 1; static float bone_stale_half_u = 120.0f; static uint64_t bone_half_n;
static int bone_stale_dbg; static unsigned bone_stale_dbg_lines; static float bone_stale_dbg_x; /* _DBG=1[,<x>]: diagnostics (near world x) */
static int bone_rel = 1; /* F50c LBP3_60FPS_BONEREL=0: the F50 placement (R(n) + 0.5 dS) instead of owner-relative */
static BoneRec *bone_slot(uint64_t p, int create) {
    uint32_t h = (uint32_t)((p >> 5) * 2654435761u) & (BONE_CAP - 1);
    for (uint32_t k = 0; k < BONE_CAP; ++k, h = (h + 1) & (BONE_CAP - 1)) {
        BoneRec *r = &bone_recs[h];
        if (r->p == p) return r;
        if (!r->p) { if (!create || bone_n >= BONE_CAP * 3 / 4) return NULL; r->p = p; ++bone_n; return r; }
    }
    return NULL;
}
/* at every real (or single) present: the render blocks this frame drew */
static void bone_things_record(void) {
    if (!bone_fix) return;
    const uint64_t game = RD64(GADDR(D_GAME));
    const uint64_t world = game ? world_of(game) : 0;
    if (!bone_recs) { bone_recs = (BoneRec *)calloc(BONE_CAP, sizeof(BoneRec)); if (!bone_recs) { bone_fix = 0; return; } }
    if (world != bone_world) { memset(bone_recs, 0, BONE_CAP * sizeof(BoneRec)); bone_n = 0; bone_world = world; }
    ++bone_seq;
    if (!world) return;
    uint32_t np; const uint64_t pa = world_ppos(world, &np);
    if (!pa || np > 1000000) return;
    for (uint32_t i = 0; i < np; ++i) {
        const uint64_t p = RD64(pa + 8ull * i);
        if (!p) continue;
        const uint64_t owner = RD64(p + 0x128);
        if (!owner) continue;
        if (RD64(p + 0x10) != p + 0xa0) continue; /* not in the render stage */
        BoneRec *r = bone_slot(p, 1);
        if (!r) continue;
        r->pt_ok = r->seq == bone_seq - 1 && r->owner == owner; /* F88c HALF: last real frame's translations */
        r->pt[0] = r->blk[12]; r->pt[1] = r->blk[13]; r->pt[2] = r->blk[14]; r->pt[3] = r->blk[28]; r->pt[4] = r->blk[29]; r->pt[5] = r->blk[30];
        r->owner = owner; r->seq = bone_seq;
        memcpy(r->blk, (const void *)(uintptr_t)(p + 0xa0), sizeof(r->blk));
        r->scheme = 0;
        if (bone_scheme) { /* F60: drawn exactly as the objects scheme left it? */
            const PrevPos *e = prev_find(p);
            const void *B = (const void *)(uintptr_t)(p + PPOS_WORLD_B);
            if (e && e->pass == obj_pass) {
                if (e->delayed_pass == obj_pass) {
                    for (unsigned q = 0; q < pfx_n; ++q)
                        if (pfx_mod[q].p == p) { r->scheme = !memcmp(B, &pfx_mod[q].shown, sizeof(Mat16)); break; }
                } else r->scheme = !memcmp(B, &e->m, sizeof(Mat16));
            }
        }
        memcpy(r->syn, (const void *)(uintptr_t)(p + 0x20), sizeof(r->syn));
        { const uint64_t op = bone_owner_ppos(owner); /* F50c: the owner as this frame drew it */
          r->own_ok = op != 0;
          if (op) memcpy(r->own, (const void *)(uintptr_t)(op + 0xa0), sizeof(r->own)); }
        ++bone_st.recorded;
    }
}
/* extra frame, after RenderPrep (+ objects_interpolate): which bone things still hold RenderPrep's sync copy */
static uint64_t *bone_cand; static uint32_t bone_ncand;
static void bone_things_before_interp(void) {
    bone_ncand = 0;
    if (!bone_fix || !bone_recs) return;
    const uint64_t game = RD64(GADDR(D_GAME));
    const uint64_t world = game ? world_of(game) : 0;
    if (!world || world != bone_world) return;
    if (!bone_cand) { bone_cand = (uint64_t *)calloc(BONE_CAP, sizeof(uint64_t)); if (!bone_cand) return; }
    uint32_t np; const uint64_t pa = world_ppos(world, &np);
    if (!pa || np > 1000000) return;
    for (uint32_t i = 0; i < np && bone_ncand < BONE_CAP; ++i) {
        const uint64_t p = RD64(pa + 8ull * i);
        if (!p || !RD64(p + 0x128)) continue;
        if (RD64(p + 0x10) != p + 0xa0) continue;
        if (memcmp((const void *)(uintptr_t)(p + 0xa0), (const void *)(uintptr_t)(p + 0x20), 0x80)) continue; /* already placed */
        bone_cand[bone_ncand++] = p;
        { BoneRec *r = bone_slot(p, 0); if (r) r->cand_id = bone_apply_id + 1; }
    }
}
static void bone_apply_one(uint64_t p, int depth) {
        BoneRec *r = bone_slot(p, 0);
        if (!r || r->cand_id != bone_apply_id || r->done_id == bone_apply_id) return; /* not a candidate, or placed already */
        r->done_id = bone_apply_id;
        ++bone_st.cand;
        if (r->seq != bone_seq || r->owner != RD64(p + 0x128)) return; /* not drawn by the last real frame */
        if (!memcmp(r->blk, r->syn, sizeof(r->blk))) return; /* the real frame drew the sync state: objects_interpolate's */
        /* the real frame's placement carried half the sync step on: R(n) + 0.5 (S(n+1) - S(n)); a thing that only gets
         * its pose at render time (sync = rest: eyelids, sticks) is shown as in the real frame, one placed relative to
         * a moving sync state (prediction lead) moves on with it */
        const float *sn = (const float *)(uintptr_t)(p + 0x20);
        const float d0[3] = {sn[12] - r->syn[12], sn[13] - r->syn[13], sn[14] - r->syn[14]};
        if (r->scheme) { /* F60 BONESCHEME: drawn on the objects scheme: objects_interpolate's */
            int stale = 0;
            if (bone_stale) { /* F88c BONESTALE: unless that scheme puts it far from where the last real frame drew it */
                const float *eb = (const float *)(uintptr_t)(p + PPOS_WORLD_B + 48), *rb = &r->blk[16 + 12]; /* +0xe0 row 3 */
                const float de[3] = {eb[0] - rb[0], eb[1] - rb[1], eb[2] - rb[2]};
                const float ds[3] = {sn[16 + 12] - r->syn[16 + 12], sn[16 + 13] - r->syn[16 + 13], sn[16 + 14] - r->syn[16 + 14]}; /* +0x60 row 3 */
                stale = isfinite(len3(de)) && len3(de) > len3(ds) + bone_stale_u;
            }
            if (!stale) { ++bone_st.scheme; return; }
            ++bone_st.stale;
        }
        if (len3(d0) >= obj_cut) { ++bone_st.cut; return; } /* sync jumped (teleport, respawn): as before */
        float ev[32];
        for (int k = 0; k < 32; ++k) ev[k] = r->blk[k] + extra_t * (sn[k] - r->syn[k]);
        /* F50c: render-only placements ride on their owner: the last real frame's pose relative to the owner, put on
         * the owner as this extra frame draws it (the head / creature root on its own interpolation or delay scheme) */
        const uint64_t op = bone_owner_ppos(r->owner);
        if (bone_chain && op && depth < 8) { /* F60 BONECHAIN: the owner first, if it is placed in this extra frame too */
            const BoneRec *o = bone_slot(op, 0);
            if (o && o->cand_id == bone_apply_id && o->done_id != bone_apply_id) { ++bone_st.chained; bone_apply_one(op, depth + 1); }
        }
        int own_stale = 0;
        if (bone_stale && bone_rel && r->own_ok && op) { /* F88c BONESTALE: the owner itself drawn at a stale sync state in this extra
            * frame (its render block = its sync copy, while the last real frame drew it more than BONESTALE_U away from that sync
            * state): owner-relative would carry the thing back to the stale place; keep the last real frame's placement */
            const float *oe = (const float *)(uintptr_t)(op + PPOS_WORLD_B + 48), *os = (const float *)(uintptr_t)(op + PPOS_WORLD_A + 48), *orr = &r->own[16 + 12];
            const float es[3] = {oe[0] - os[0], oe[1] - os[1], oe[2] - os[2]}, rs[3] = {orr[0] - os[0], orr[1] - os[1], orr[2] - os[2]};
            own_stale = len3(es) < 1.0f && len3(rs) > bone_stale_u;
            if (own_stale) ++bone_st.stale_owner;
            if (own_stale && bone_stale_dbg && bone_stale_dbg_lines < 4000 && (bone_stale_dbg_x == 0.0f || fabsf(r->blk[28] - bone_stale_dbg_x) < 3000.0f)) { ++bone_stale_dbg_lines; /* F88c diagnostics */
                printf("BONESTALEOWN %llx o %llx op %llx child R %.1f %.1f %.1f S %.1f %.1f %.1f owner E %.1f %.1f %.1f S %.1f %.1f %.1f R %.1f %.1f %.1f\n",
                       (unsigned long long)p, (unsigned long long)r->owner, (unsigned long long)op, r->blk[28], r->blk[29], r->blk[30], sn[28], sn[29], sn[30],
                       oe[0], oe[1], oe[2], os[0], os[1], os[2], orr[0], orr[1], orr[2]); }
        }
        if (bone_rel && r->own_ok && op && !own_stale) {
            float rel[16], inv[16], out[32];
            int ok = 1;
            for (int j = 0; j < 2 && ok; ++j) {
                if (!aff_inv(&r->own[16 * j], inv)) { ok = 0; break; }
                aff_mul(&r->blk[16 * j], inv, rel);
                aff_mul(rel, (const float *)(uintptr_t)(op + 0xa0 + 0x40 * j), &out[16 * j]);
            }
            for (int k = 0; ok && k < 32; ++k) if (!isfinite(out[k])) ok = 0;
            if (ok) { memcpy(ev, out, sizeof(ev)); ++bone_st.rel; }
        }
        if (bone_stale_half && own_stale && r->pt_ok) { /* F88c round 3: the half step on from R(n), not a repeat */
            const float v0[3] = {r->blk[12] - r->pt[0], r->blk[13] - r->pt[1], r->blk[14] - r->pt[2]};
            const float v1[3] = {r->blk[28] - r->pt[3], r->blk[29] - r->pt[4], r->blk[30] - r->pt[5]};
            const int ok = isfinite(len3(v0)) && isfinite(len3(v1)) && len3(v0) < bone_stale_half_u && len3(v1) < bone_stale_half_u;
            if (ok) {
                for (int k = 0; k < 3; ++k) { ev[12 + k] = r->blk[12 + k] + extra_t * v0[k]; ev[28 + k] = r->blk[28 + k] + extra_t * v1[k]; }
                ++bone_half_n;
            }
            if (bone_stale_dbg && bone_stale_dbg_lines < 4000 && (bone_stale_dbg_x == 0.0f || fabsf(r->blk[28] - bone_stale_dbg_x) < 3000.0f)) { ++bone_stale_dbg_lines; /* F88c round 3 diagnostics */
                printf("BONEHALF %llx R %.1f %.1f %.1f prevR %.1f %.1f %.1f step %.2f %s\n", (unsigned long long)p, r->blk[28], r->blk[29], r->blk[30], r->pt[3], r->pt[4], r->pt[5], len3(v1), ok ? "half" : "repeat"); }
        }
        memcpy((void *)(uintptr_t)(p + 0xa0), ev, sizeof(ev));
        PrevPos *e = prev_find(p);
        if (e) memcpy(&e->mid, (const void *)(uintptr_t)(p + PPOS_WORLD_B), sizeof(Mat16));
        ++bone_st.applied;
}
static void bone_things_apply(void) {
    if (!bone_ncand) return;
    ++bone_st.extras;
    ++bone_apply_id; /* = the cand_id bone_things_before_interp gave this extra frame's candidates */
    for (uint32_t i = 0; i < bone_ncand; ++i) bone_apply_one(bone_cand[i], 0);
    bone_ncand = 0;
    if (bone_stale_dbg && bone_recs && bone_stale_dbg_lines < 4000) /* lbp3: F88c diagnostics: bone things drawn > 100 u from the last real frame */
        for (uint32_t h = 0; h < BONE_CAP; ++h) {
            const BoneRec *r = &bone_recs[h];
            if (!r->p || r->seq != bone_seq) continue;
            if (!mem_readable(r->p + PPOS_WORLD_B, 64) || !mem_readable(r->owner + 0x40, 8)) continue; /* F88c round 3: a freed thing at a level load */
            const float *eb = (const float *)(uintptr_t)(r->p + PPOS_WORLD_B + 48), *rb = &r->blk[28];
            const float de[3] = {eb[0] - rb[0], eb[1] - rb[1], eb[2] - rb[2]};
            if (!(len3(de) > 100.0f) || !(fabsf(eb[0] - bone_stale_dbg_x) < 3000.0f || fabsf(rb[0] - bone_stale_dbg_x) < 3000.0f)) continue;
            ++bone_stale_dbg_lines;
            { const uint64_t op = bone_owner_ppos(r->owner);
              if (op) printf("BONESTALEDBG owner %llx E %.1f %.1f %.1f S %.1f %.1f %.1f R %.1f %.1f %.1f\n", (unsigned long long)op, RDF(op + 0x110), RDF(op + 0x114), RDF(op + 0x118),
                             RDF(op + 0x90), RDF(op + 0x94), RDF(op + 0x98), r->own[28], r->own[29], r->own[30]); }
            printf("BONESTALEDBG %llx o %llx d %.1f cand %d done %d scheme %d own %d blk==syn %d 128 %llx stage %d E %.1f %.1f %.1f R %.1f %.1f %.1f S %.1f %.1f %.1f\n",
                   (unsigned long long)r->p, (unsigned long long)r->owner, len3(de), r->cand_id == bone_apply_id, r->done_id == bone_apply_id, r->scheme, r->own_ok,
                   !memcmp(r->blk, r->syn, sizeof(r->blk)), (unsigned long long)RD64(r->p + 0x128), RD64(r->p + 0x10) == r->p + 0xa0,
                   eb[0], eb[1], eb[2], rb[0], rb[1], rb[2], r->syn[28], r->syn[29], r->syn[30]);
        }
}
/* F50b EYEBLINK (LBP3_60FPS_EYEBLINK=0/1, default 1 with BONETHINGS): creature eyes ("magic eye" parts: world+0x280
 * list, type 1) are updated by 0x14f5b0 from #8 (call 0x19dd4e) in BOTH frames. Its blink countdown +0x170 (and the
 * blink/look state +0xf0..+0x17f, random intervals from gGame+0x514) advance per call, so at 60 fps the eyes blinked
 * twice as often and each blink lasted half as long. In the extra frame the call runs on a copy of the state: afterwards
 * the state (except the weak handles +0xf8/+0x110, F59) and the RNG are put back, so the real frame steps exactly as at
 * 30 fps, and the four eye bone things (eyeball, pupil, lids) are shown halfway between the last real frame (BONETHINGS
 * record) and the step the call just computed. */
enum { EYE_UPDATE_CALL = 0x19dd4e, G_EYE_UPDATE = 0x14f5b0 };
static int in_extra_frame; /* (defined again below: tentative) */
static void podfold_stats(void); /* F49b */
static void f104c_stats(void); /* lbp3: F104 */
static uintptr_t pg_pending, pg_target; static void pg_report(void); static void pg_arm(uintptr_t a); static int pg_want_write; static int pb_rw(DWORD pr);
static int eye_blink_fix;
static struct { uint64_t calls, rebound, blended, held, rel, handles, broken; } eb_st;
typedef void (ABI *EyeFn)(uint64_t part);
/* F59 diagnostics: is the guest weak-handle node h {target, next, prev} linked where its fields say (list head target+0x8)? */
static int mem_readable(uint64_t a, size_t len);
static int eb_handle_ok(uint64_t h) {
    const uint64_t t = RD64(h), nx = RD64(h + 8), pv = RD64(h + 0x10);
    if (!t) return 1;
    if (!mem_readable(t + 8, 8) || (pv && !mem_readable(pv + 8, 8)) || (nx && !mem_readable(nx + 0x10, 8))) return 0;
    if (pv ? RD64(pv + 8) != h : RD64(t + 8) != h) return 0;
    if (nx && RD64(nx + 0x10) != h) return 0;
    return 1;
}
static ABI void lbp3_eye_update_hook(uint64_t part) {
    if (!eye_blink_fix || !in_extra_frame || part < 0x10000 || RD32(part + 0x10) != 1 || RD64(part + 0x8) < 0x10000) {
        ((EyeFn)GADDR(G_EYE_UPDATE))(part); /* real frame, or not a valid eye part: as the game */
        return;
    }
    unsigned char save[0x90];
    memcpy(save, (const void *)(uintptr_t)(part + 0xf0), sizeof(save));
    uint64_t refs[4];
    for (int k = 0; k < 4; ++k) refs[k] = RD64(part + 0x90 + 0x18 * k);
    const uint64_t game = RD64(GADDR(D_GAME));
    const uint32_t rng = game ? RD32(game + 0x514) : 0;
    static int ebdbg = -1; if (ebdbg < 0) { const char *e = getenv("LBP3_60FPS_EYEBLINKDBG"); ebdbg = e && *e == '1'; }
    const uint64_t lth = RD64(part + 0xc0), lpp = lth ? RD64(lth + 0x40) : 0;
    const float z0a = lpp ? RDF(lpp + 0xa0 + 24) : 0, z0e = lpp ? RDF(lpp + 0xe0 + 24) : 0; const uint32_t c0 = RD32(part + 0x170);
    ((EyeFn)GADDR(G_EYE_UPDATE))(part);
    ++eb_st.calls;
    if (ebdbg && lpp) { BoneRec *rr = bone_recs ? bone_slot(lpp, 0) : NULL;
        printf("EBDBG %llx c %d->%d z a %.3f->%.3f e %.3f->%.3f rec %.3f/%.3f seq %d\n", (unsigned long long)part, (int)c0, (int)RD32(part + 0x170), z0a, RDF(lpp + 0xa0 + 24),
               z0e, RDF(lpp + 0xe0 + 24), rr ? rr->blk[6] : -9.f, rr ? rr->blk[16 + 6] : -9.f, rr ? (int)(rr->seq == bone_seq) : -1); }
    for (int k = 0; k < 4; ++k) if (RD64(part + 0x90 + 0x18 * k) != refs[k]) { ++eb_st.rebound; return; } /* (re)bound: as the game */
    for (int k = 0; k < 4; ++k) {
        const uint64_t th = refs[k], pp = th ? RD64(th + 0x40) : 0;
        if (!pp || RD64(pp + 0x10) != pp + 0xa0) continue;
        BoneRec *r = bone_recs ? bone_slot(pp, 0) : NULL;
        if (!r || r->seq != bone_seq || RD64(pp + 0x128) != RD64(part + 0x8)) { ++eb_st.held; continue; }
        /* F50c: halfway in the head's frame (relative to the eye's thing, as each frame drew it), then put on the head
         * as this extra frame draws it: the eyes ride on the head's own time base (PLAYERFIX delay / interpolation) */
        const uint64_t hp = bone_owner_ppos(RD64(part + 0x8));
        for (int j = 0; j < 2; ++j) {
            Mat16 a, b, m;
            memcpy(&a, &r->blk[16 * j], sizeof(a));
            memcpy(&b, (const void *)(uintptr_t)(pp + 0xa0 + 0x40 * j), sizeof(b));
            float ih0[16], ih1[16], hnow[16];
            if (bone_rel && hp && r->own_ok && aff_inv(&r->own[16 * j], ih0)) {
                memcpy(hnow, (const void *)(uintptr_t)(hp + 0xa0 + 0x40 * j), sizeof(hnow));
                if (aff_inv(hnow, ih1)) {
                    Mat16 ra, rb;
                    aff_mul(a.m, ih0, ra.m); aff_mul(b.m, ih1, rb.m);
                    if (matrix_mid(&ra, &rb, extra_t, 1e30f, -2.0f, &m)) {
                        aff_mul(m.m, hnow, m.m);
                        int fin = 1; for (int q = 0; q < 16; ++q) if (!isfinite(m.m[q])) fin = 0;
                        if (fin) { memcpy((void *)(uintptr_t)(pp + 0xa0 + 0x40 * j), &m, sizeof(m)); ++eb_st.rel; continue; }
                    }
                }
            }
            if (matrix_mid(&a, &b, extra_t, obj_cut, -2.0f, &m)) memcpy((void *)(uintptr_t)(pp + 0xa0 + 0x40 * j), &m, sizeof(m));
        }
        PrevPos *e = prev_find(pp); /* THINGROT puts delayed things' rows back to e->mid after the extra #8: keep ours */
        if (e) memcpy(&e->mid, (const void *)(uintptr_t)(pp + PPOS_WORLD_B), sizeof(Mat16));
        ++eb_st.blended;
    }
    /* F59: +0xf8 and +0x110 are guest weak-handle nodes {target, next, prev} (bind 0xc3b60 / release 0xc3c10, linked
     * into the target's list at target+0x8). The call may rebind them, and binding another handle to the same target
     * rewrites our node's prev. Putting the saved bytes back left nodes whose links disagree with their lists; the next
     * unlink (level unload) then wrote into freed memory: heap free-list corruption (allocator returning image code,
     * write fault at 0x1aa80; memmove of garbage). Keep both nodes exactly as the call left them. */
    if (memcmp(save + (0xf8 - 0xf0), (const void *)(uintptr_t)(part + 0xf8), 0x30)) ++eb_st.handles;
    static int eb_old = -1; /* LBP3_60FPS_EYEBLINKOLD=1: the pre-F59 restore (crash reproduction only) */
    if (eb_old < 0) { const char *e = getenv("LBP3_60FPS_EYEBLINKOLD"); eb_old = e && *e == '1'; }
    if (eb_old) {
        const uint64_t target = RD64(part + 0xf8);
        memcpy((void *)(uintptr_t)(part + 0xf0), save, sizeof(save));
        *(volatile uint64_t *)(uintptr_t)(part + 0xf8) = target;
        if (game) *(volatile uint32_t *)(uintptr_t)(game + 0x514) = rng;
        if (!eb_handle_ok(part + 0xf8) || !eb_handle_ok(part + 0x110)) ++eb_st.broken;
        return;
    }
    memcpy((void *)(uintptr_t)(part + 0xf0), save, 0xf8 - 0xf0);
    memcpy((void *)(uintptr_t)(part + 0x128), save + (0x128 - 0xf0), sizeof(save) - (0x128 - 0xf0));
    if (game) *(volatile uint32_t *)(uintptr_t)(game + 0x514) = rng;
    if (!eb_handle_ok(part + 0xf8) || !eb_handle_ok(part + 0x110)) ++eb_st.broken;
}
/* In the extra frame's RenderPrep (no predicted step in T/U): B = halfway(previous shown B, target).
 * T and C: target = B. U: target = B + (last real frame's B - last extra frame's B before the
 * interpolation), i.e. the extra frame's own state moved by the offset the real frame's predicted
 * step added in the last pass: an estimate of what the next real frame will show. Without it the
 * predicted local player was shown at the last real frame's position again (B here equals the state
 * that frame predicted), and every thing whose render copy differs from its sync state by a constant
 * offset alternated by half that offset. */
static void objects_interpolate(uint64_t game) {
    const uint64_t world = world_of(game);
    if (!world || world != obj_world) return;
    uint32_t n;
    const uint64_t arr = world_ppos(world, &n);
    if (!arr || n > 1000000) return;
    static int obj_test = -1; /* LBP3_60FPS_OBJTEST=1 (diagnostics): every game-world thing 200 units up in the extra frame */
    if (obj_test < 0) { const char *t = getenv("LBP3_60FPS_OBJTEST"); obj_test = t && *t ? *t - '0' : 0; }
    if (obj_test == 2) { /* list the game world's PPos once a second: address, current buffer, translations A/B */
        static double last;
        if (now_ms() - last > 1000.0) {
            last = now_ms();
            for (uint32_t i = 0; i < n; ++i) {
                const uint64_t p = RD64(arr + 8ull * i);
                if (!p) continue;
                const uint64_t c = RD64(p + 0x10);
                const float *a = (const float *)(uintptr_t)(p + 0x60 + 48), *b = (const float *)(uintptr_t)(p + 0xe0 + 48);
                printf("PPOSLIST %.0f %llx cur+%llx A %.1f %.1f %.1f B %.1f %.1f %.1f\n", last, (unsigned long long)p,
                       (unsigned long long)(c - p), a[0], a[1], a[2], b[0], b[1], b[2]);
            }
        }
    } else if (obj_test == 1) {
        static unsigned logged;
        if (logged++ < 3) printf("LBP3 60fps: OBJTEST: %u game-world PPos\n", n);
        for (uint32_t i = 0; i < n; ++i) {
            const uint64_t p = RD64(arr + 8ull * i);
            if (p) *(volatile float *)(uintptr_t)(p + PPOS_WORLD_B + 52) += 200.0f;
        }
        return;
    }
    for (uint32_t i = 0; i < n; ++i) {
        const uint64_t p = RD64(arr + 8ull * i);
        if (!p) continue;
        PrevPos *e = prev_find(p);
        if (!e || e->pass != obj_pass) continue; /* recorded in the previous pass (obj_pass not yet advanced) */
        Mat16 *cur = (Mat16 *)(uintptr_t)(p + PPOS_WORLD_B);
        Mat16 target = *cur;
        const Mat16 old_pre = e->pre;
        { static int wi; static float wq[4]; static unsigned wl; /* lbp3: B3-MANGLE diagnostics: LBP3_B3MANGLE_OBJWHY=x,y,z,r: extra-frame state of the PPos near there */
          if (!wi) { wi = 1; const char *w = getenv("LBP3_B3MANGLE_OBJWHY"); if (!(w && sscanf(w, "%f,%f,%f,%f", &wq[0], &wq[1], &wq[2], &wq[3]) == 4)) wq[3] = -1.0f; }
          if (wq[3] > 0.0f && wl < 20000 && fabsf(cur->m[12] - wq[0]) + fabsf(cur->m[13] - wq[1]) + fabsf(cur->m[14] - wq[2]) < wq[3]) {
              ++wl;
              const float *A = (const float *)(uintptr_t)(p + PPOS_WORLD_A);
              printf("OBJWHY %.1f %llx o %llx cur+%llx pass %u/%u sj %d/%u del %u pred %u same_m %d | m %.4f %.4f %.2f %.2f | B %.4f %.4f %.2f %.2f | A %.4f %.4f %.2f %.2f\n", now_ms(),
                     (unsigned long long)p, (unsigned long long)RD64(p + 0x128), (unsigned long long)(RD64(p + 0x10) - p), e->pass, obj_pass, e->sjoin, e->sjoin_pass, e->delayed_pass, e->pred_pass,
                     !memcmp(&e->m, &target, sizeof(Mat16)), e->m.m[0], e->m.m[1], e->m.m[12], e->m.m[13], cur->m[0], cur->m[1], cur->m[12], cur->m[13], A[0], A[1], A[12], A[13]);
          } }
        if (e->sjoin && e->sjoin_pass == obj_pass) { /* lbp3: F99 SYNCJOIN: extra frames toward the next sync state, as the plain path */
            Mat16 show;
            const Mat16 *an = (const Mat16 *)(uintptr_t)(p + PPOS_WORLD_A);
            if (!matrix_mid(&e->sj_a, an, extra_t, obj_cut, 0.7071f, &show)) show = *an;
            e->mid = show; e->mid_pass = obj_pass; e->pre = *cur; e->pre_pass = obj_pass;
            if (memcmp(cur, &show, sizeof(Mat16))) *cur = show;
            continue;
        }
        if (alt_pred == 1 && player_fix && e->ahold && e->p2_ok && e->delayed_pass == obj_pass) {
            /* F62f: (T(n) + T(n+1)) / 2 from the sync states (A(n+1) is known in the extra frame) */
            const float *ca = (const float *)(uintptr_t)(p + PPOS_WORLD_A + 48);
            Mat16 show = e->m;
            if (alt_rows && delay_t < 1.0f && p != lbp3_mouse_brush_ppos) { Mat16 rm; if (matrix_mid(&e->m_prev, &e->m, delay_t, obj_cut, 0.7071f, &rm)) show = rm; } /* lbp3: F97 ALTROWS: rows and z on the delay segment; at delay_t = 1 that is e->m */
            for (int k = 0; k < 2; ++k) show.m[12 + k] = fps_n == 2 ? 0.25f * (e->a0[k] + 2.0f * e->a1[k] + ca[k]) : 0.5f * (e->a0[k] + e->a1[k]) + extra_t * 0.5f * (ca[k] - e->a0[k]);
            if (alt_test) alt_test_apply(p, &show, 1);
            e->mid = show; e->mid_pass = obj_pass; e->pre = *cur; e->pre_pass = obj_pass;
            if (memcmp(cur, &show, sizeof(Mat16))) *cur = show;
            ++pfx.alt; ++pfx.extra_held;
            continue;
        }
        if (player_fix && e->delayed_pass == obj_pass && e->pred_pass + PFX_STICKY > obj_pass) {
            /* PLAYERFIX: the last real frame showed this predicted mover halfway from its previous state: the extra frame
             * shows the state that frame predicted (e->m), exactly */
            Mat16 show = e->m;
            if (delay_t < 1.0f && e->p2_ok) { /* lbp3: F94: on the segment the last real frame started */
                Mat16 dm;
                if (matrix_mid(&e->m_prev, &e->m, delay_t, obj_cut, 0.7071f, &dm)) show = dm;
                else {
                    const float d[3] = {e->m.m[12] - e->m_prev.m[12], e->m.m[13] - e->m_prev.m[13], e->m.m[14] - e->m_prev.m[14]};
                    if (len3(d) <= obj_cut) for (int k = 12; k < 15; ++k) show.m[k] = e->m_prev.m[k] + (e->m.m[k] - e->m_prev.m[k]) * delay_t;
                }
            }
            if (alt_pred == 2 && e->p2_ok && e->p3_ok) { /* ALTPRED=2 (F62c, extrapolating; alternation counted in objects_record) */
                const float l1 = 0.0f;
                const float *ca = (const float *)(uintptr_t)(p + PPOS_WORLD_A + 48);
                const int stopped = fabsf(ca[0] - e->a1[0]) + fabsf(ca[1] - e->a1[1]) + fabsf(ca[2] - e->a1[2]) < 0.01f &&
                                    fabsf(e->a1[0] - e->a0[0]) + fabsf(e->a1[1] - e->a0[1]) + fabsf(e->a1[2] - e->a0[2]) < 0.01f;
                if (e->alt >= 3) {
                    for (int k = 0; k < 3; ++k) {
                        const float s1 = 0.5f * (e->m.m[12 + k] + e->m_prev.m[12 + k]), s0 = 0.5f * (e->m_prev.m[12 + k] + e->mp2[k]);
                        show.m[12 + k] = stopped ? s1 : s1 + 0.5f * (s1 - s0);
                    }
                    ++pfx.alt;
                }
                if (alt_dbg && (e->alt || l1 > 2.0f))
                    printf("ALTDBG %u %llx alt %u mp2 %.1f m_prev %.1f m %.1f pre %.1f show %.1f\n", obj_pass, (unsigned long long)p, e->alt,
                           e->mp2[0], e->m_prev.m[12], e->m.m[12], cur->m[12], show.m[12]);
            }
            if (alt_test && (e->alt >= 3 || e->ahold)) alt_test_apply(p, &show, 1);
            e->mid = show;
            e->mid_pass = obj_pass;
            e->pre = *cur;
            e->pre_pass = obj_pass;
            if (memcmp(cur, &show, sizeof(Mat16))) *cur = show;
            ++pfx.extra_held;
            continue;
        }
        if (pred_comp) {
            /* lbp3: F96: one offset per pass for all extras. Only E1 passed the test below (it stamps pre_pass), so E1 aimed at A + offset and E2.. at
             * A, F18's "two places" inside a pass at N >= 3 */
            if (fps_n > 2) {
                if (e->comp_pass != obj_pass) {
                    e->comp_pass = obj_pass; e->comp_ok = 0;
                    if (e->pre_pass && e->pre_pass + 1 == obj_pass) {
                        const float d[3] = {e->m.m[12] - e->pre.m[12], e->m.m[13] - e->pre.m[13], e->m.m[14] - e->pre.m[14]};
                        if (len3(d) < obj_cut) { e->comp_ok = 1; for (int k = 0; k < 16; ++k) e->comp.m[k] = e->m.m[k] - e->pre.m[k]; }
                    }
                }
                if (e->comp_ok) {
                    for (int k = 0; k < 16; ++k) target.m[k] += e->comp.m[k];
                    if (memcmp(&target, cur, sizeof(Mat16))) ++obj_compensated;
                }
            } else
            /* pre_pass + 1 == obj_pass: the last extra frame and the last real frame are of one pass */
            if (e->pre_pass && e->pre_pass + 1 == obj_pass) {
                const float d[3] = {e->m.m[12] - e->pre.m[12], e->m.m[13] - e->pre.m[13], e->m.m[14] - e->pre.m[14]};
                if (len3(d) < obj_cut) {
                    for (int k = 0; k < 16; ++k) target.m[k] += e->m.m[k] - e->pre.m[k];
                    if (memcmp(&target, cur, sizeof(Mat16))) ++obj_compensated;
                }
            }
            e->pre = *cur;
            e->pre_pass = obj_pass;
        }
        e->mid = *cur;
        e->mid_pass = obj_pass;
        if (!memcmp(&e->m, &target, sizeof(Mat16))) {
            if (memcmp(&e->m, cur, sizeof(Mat16))) { *cur = e->m; e->mid = e->m; }
            continue;
        }
        {
            const float d[3] = {cur->m[12] - e->m.m[12], cur->m[13] - e->m.m[13], cur->m[14] - e->m.m[14]};
            const float l = len3(d);
            if (l < obj_cut) obj_dist_extra += l;
        }
        Mat16 mid;
        if (matrix_mid(&e->m, &target, extra_t, obj_cut, 0.7071f, &mid)) {
            if (obj_dbg > 0) obj_dbg_log("M", p, &e->m, cur, &old_pre, &mid);
            memcpy(cur, &mid, sizeof(Mat16));
            e->mid = mid;
            ++obj_interpolated;
        } else {
            ++obj_cut_count;
            if (obj_dbg > 0) obj_dbg_log("C", p, &e->m, cur, &old_pre, NULL);
        }
    }
}
static int in_extra_frame;
/* Phase byte read by the guest-side stubs: 1 while the extra frame runs, 2 during the real
 * frame (RenderPrep to its flip), 0 elsewhere (simulation, logic).
 * LBP3_60FPS_CALLS=<site>,...: diagnostics, guest calls (rel32 call sites) per pass and phase. */
static volatile uint8_t *call_phase;
/* lbppc: FLUID60, the fire, gas and smoke with extra frames (LBPPC_60FPS_FLUID=0 off).
 * The fluid system 0x451f60 runs inside the scene draw (0x42dd60 calls it at 0x42de1d), so every extra frame stepped the
 * simulation again: the smoke and flames moved 2x too fast at 60 fps and 3-5x at 120-240. The extra frame skips the call
 * and returns the last real frame's value instead (bit 0 picks the fluid job queue the render callback 0x42fb20 kicks:
 * 0 drew a haze). The simulation steps once per pass at every frame rate.
 * The extra frames then draw the last real frame's fluid data. The fluid system allocates it every present from the
 * frame's transient allocator (0x414b00 at 0x452075: the gas particle buffer, count x 32 bytes used; at 0x4520be: five
 * 0xa0000 buffers of 16-bit index lists, (count x 5 + 63) & ~63 entries written each, count x 5 drawn) and hands it to the draw passes (0x4537f0,
 * 0x453a90, 0x4547c0 -> 0x4536c0) only through globals: the count 0x133d1bc, the buffer's 32-bit offset 0x133d1c0
 * (pointer - allocator base + [allocator+8], mapped back by 0x57b80), the table 0x133b470 (5 x {0, offset, pointer}),
 * and the previous call's copies 0x133d1c4/c8 and 0x133b4c0 (the depth pass). The allocator hands that memory to a later
 * present, and from the 2nd or 3rd extra frame on its vertices overwrote the particles: a full-screen haze. So once the
 * first extra frame has drawn (the real frame's fluid jobs are done by then: the label 0x8dce00 writes at 0x451d81 reads
 * 1), the data is copied aside; every later extra frame, and the next real frame before its fluid system (whose
 * "previous" copy the depth pass draws), puts the copy in its own transient memory and points the globals at it. */
enum { FL_SYS_CALL = 0x42de1d, FL_SYS_FN = 0x451f60, FL_COUNT = 0x133d1bc, FL_OFF = 0x133d1c0, FL_COUNT_PREV = 0x133d1c4,
       FL_OFF_PREV = 0x133d1c8, FL_TABLE = 0x133b470, FL_TABLE_PREV = 0x133b4c0, FL_TABLE_N = 5, FL_TABLE_STRIDE = 0xa0000,
       FL_GAS_ALLOC = 0x200000, FL_LABEL_INDEX = 0x133d1b8, FL_LABELS = 0x1202ba0, FL_LABEL_FIRST = 0x4e, FL_ALLOC_FN = 0x414b00,
       FL_TLS_SEL = 0x10cc078, FL_TLS_RING = 0x10cc1f0, FL_ALLOCATORS = 0x10cc200, FL_ALLOC_RESERVE = 0xbb800,
       FL_MAX_COUNT = 0x4000 };
static int fl_on;
static uint32_t fl_last_ret;
static int fl_have_ret;
static int fl_noted;             /* a real frame's fluid data is located (fl_src_*) */
static int fl_copied;            /* ... and copied aside (fl_copy) */
static uint64_t fl_src_gas, fl_src_tab[FL_TABLE_N], fl_label;
static uint32_t fl_count, fl_gsize, fl_tsize;
static unsigned char *fl_copy;
static size_t fl_copy_cap;
static unsigned fl_homes, fl_fails, fl_late;
static unsigned fl_real_n, fl_copy_n;   /* real frames noted; the one fl_copy was taken in */
static uint32_t fl_copy_count;          /* the particle count of fl_copy */
typedef ABI uint64_t (*FlAllocFn)(uint64_t allocator, uint64_t size, uint64_t align, uint64_t reserve);
uint32_t runtime_thread_tcb_offset(void); /* runtime_thread.c: the TEB TLS slot holding the guest thread pointer */
/* The transient allocator the fluid system uses on this thread now, as 0x45202b..0x452062 compute it:
 * [0x10cc200] + tls byte [0x10cc078] * 0xc8 + 40 * tls dword [0x10cc1f0]. Its base +0, limit +12, cursor +16. */
static uint64_t fl_allocator(void) {
    const uint64_t tp = __readgsqword(runtime_thread_tcb_offset());
    if (tp < 0x10000) return 0;
    const uint32_t ring = RD32(tp + RD64(GADDR(FL_TLS_RING)));
    const uint8_t sel = *(volatile uint8_t *)(uintptr_t)(tp + RD64(GADDR(FL_TLS_SEL)));
    return RD64(GADDR(FL_ALLOCATORS)) + (uint64_t)sel * 0xc8 + 40ull * ring;
}
/* After a real frame's fluid system: where its draw data is (its jobs may still be running). */
static void fl_note(void) {
    fl_noted = fl_copied = 0;
    ++fl_real_n;
    const uint32_t count = RD32(GADDR(FL_COUNT)), off = RD32(GADDR(FL_OFF));
    const uint64_t t0 = RD64(GADDR(FL_TABLE + 8)), a = fl_allocator();
    if (!count || count > FL_MAX_COUNT || t0 < FL_GAS_ALLOC + 0x10000 || RD32(GADDR(FL_TABLE + 4)) - off != FL_GAS_ALLOC) return;
    fl_src_gas = t0 - FL_GAS_ALLOC;
    if (a < 0x10000 || fl_src_gas < RD64(a) || fl_src_gas >= RD64(a) + RD32(a + 16)) { /* not this thread's allocator */
        if (++fl_fails <= 3) printf("LBPPC FLUID60: the fluid's draw data is not in this thread's transient memory: not copied%c", 10);
        return;
    }
    for (int k = 0; k < FL_TABLE_N; ++k) fl_src_tab[k] = RD64(GADDR(FL_TABLE + 16 * k + 8));
    fl_label = RD64(GADDR(FL_LABELS) + 8ull * (RD32(GADDR(FL_LABEL_INDEX)) + FL_LABEL_FIRST));
    fl_count = count;
    fl_noted = 1;
}
/* After the first extra frame's pass: the real frame's data, complete and still intact, copied aside. */
static void fl_take_copy(void) {
    if (!fl_noted || fl_copied) return;
    fl_noted = 0;
    /* Its fluid jobs: done long before here in tests. This runs on the game's main thread, so the wait is short; when
     * they are late the extra frames draw the previous real frame's copy (if it is that recent: its data is complete,
     * its count and tables match), else they draw what the globals point at, as without FLUID60's copy. */
    if (fl_label >= 0x10000 && RD32(fl_label) != 1) {
        const double t0 = now_ms();
        while (RD32(fl_label) != 1 && now_ms() - t0 < 4.0) SwitchToThread();
        if (RD32(fl_label) != 1) {
            const int reuse = fl_copy && fl_copy_n + 1 == fl_real_n;
            if (reuse) { fl_count = fl_copy_count; fl_copied = 1; }
            if (++fl_late <= 3)
                printf("LBPPC FLUID60: the fluid jobs did not finish in 4 ms: %s%c",
                       reuse ? "the extra frames draw the previous frame's copy" : "not copied", 10);
            return;
        }
    }
    const uint32_t gsize = (fl_count * 32 + 0x7f) & ~0x7fu;          /* count x 32-byte particles */
    /* Each index table: the jobs 0x451b66.. write (count x 5 + 63) & ~63 16-bit entries; the draw (0x4536c0, 16-bit
     * index size) reads count x 5. Rounded to 0x100 so the tables keep their alignment in the copy, and never more than
     * one table's 0xa0000 (the last table ends the game's 0x320000 allocation). */
    uint32_t tsize = ((((fl_count * 5 + 63) & ~63u) * 2) + 0xff) & ~0xffu;
    if (tsize > FL_TABLE_STRIDE) tsize = FL_TABLE_STRIDE;
    const size_t need = gsize + (size_t)FL_TABLE_N * tsize;
    if (fl_copy_cap < need) { free(fl_copy); fl_copy = malloc(need); fl_copy_cap = fl_copy ? need : 0; }
    if (!fl_copy) return;
    memcpy(fl_copy, (const void *)(uintptr_t)fl_src_gas, gsize);
    for (int k = 0; k < FL_TABLE_N; ++k) memcpy(fl_copy + gsize + (size_t)k * tsize, (const void *)(uintptr_t)fl_src_tab[k], tsize);
    fl_gsize = gsize; fl_tsize = tsize; fl_copied = 1;
    fl_copy_count = fl_count; fl_copy_n = fl_real_n;
}
/* The copy into this present's transient memory, the globals (current and previous) pointed at it. */
static void fl_rehome(void) {
    const uint64_t a = fl_allocator();
    if (!fl_copied || a < 0x10000) return;
    const size_t total = fl_gsize + (size_t)FL_TABLE_N * fl_tsize;
    const uint64_t na = ((FlAllocFn)GADDR(FL_ALLOC_FN))(a, total, 0x80, FL_ALLOC_RESERVE);
    if (!na) { if (++fl_fails <= 3) printf("LBPPC FLUID60: no transient memory for the copy (%zu bytes)%c", total, 10); return; }
    memcpy((void *)(uintptr_t)na, fl_copy, total);
    const uint32_t base = RD32(a), gpu = RD32(a + 8);
    RD32(GADDR(FL_COUNT)) = fl_count;      RD32(GADDR(FL_OFF)) = (uint32_t)na - base + gpu;
    RD32(GADDR(FL_COUNT_PREV)) = fl_count; RD32(GADDR(FL_OFF_PREV)) = (uint32_t)na - base + gpu;
    for (int k = 0; k < FL_TABLE_N; ++k) {
        const uint64_t p = na + fl_gsize + (uint64_t)k * fl_tsize, e = GADDR(FL_TABLE + 16 * k);
        RD32(e) = 0; RD32(e + 4) = (uint32_t)p - base + gpu; RD64(e + 8) = p;
    }
    memcpy((void *)(uintptr_t)GADDR(FL_TABLE_PREV), (const void *)(uintptr_t)GADDR(FL_TABLE), 16 * FL_TABLE_N);
    if (++fl_homes == 1) printf("LBPPC FLUID60: extra frames draw a copy of the last real frame's fire and smoke (%u particles)%c", fl_count, 10);
}
/* Replaces the call at 0x42de1d. */
static ABI uint32_t fl_system_call(void) {
    if (!(call_phase && *call_phase == 1)) { /* a real frame */
        if (fl_copied) fl_rehome();           /* its fluid system keeps the current data as "previous" */
        const uint32_t r = ((ABI uint32_t (*)(void))GADDR(FL_SYS_FN))();
        fl_last_ret = r; fl_have_ret = 1;
        fl_note();
        return r;
    }
    if (!fl_have_ret) return 0xffff;          /* no real frame yet: the caller draws no fluid */
    if (fl_copied) fl_rehome();               /* the 2nd and later extra frames */
    return fl_last_ret;
}
/* After an extra frame's pass. */
static void fl_after_extra(void) {
    if (fl_on && fl_noted) fl_take_copy();
}
/* The code FLUID60 relies on, byte for byte (eboot v1.28): any difference leaves it off. */
static int fl_code_ok(void) {
    static const struct { uint32_t at; uint8_t n; uint8_t b[7]; } want[] = {
        {0x42de1d, 5, {0xe8, 0x3e, 0x41, 0x02, 0x00}},              /* call 0x451f60 */
        {0x451d5c, 7, {0x48, 0x8d, 0x05, 0x55, 0xb4, 0xee, 0x00}},  /* lea rax, [0x133d1b8] */
        {0x451d68, 5, {0xe8, 0xa3, 0xba, 0xc0, 0xff}},              /* call 0x5d810 */
        {0x451d74, 5, {0xbf, 0x01, 0x00, 0x00, 0x00}},              /* mov edi, 1 */
        {0x451d81, 5, {0xe8, 0x7a, 0xb0, 0x48, 0x00}},              /* call 0x8dce00 */
        {0x451f91, 7, {0x48, 0x8d, 0x0d, 0x2c, 0xb2, 0xee, 0x00}},  /* lea rcx, [0x133d1c4] */
        {0x451fa3, 7, {0x48, 0x8d, 0x0d, 0x1e, 0xb2, 0xee, 0x00}},  /* lea rcx, [0x133d1c8] */
        {0x451fac, 7, {0x4c, 0x8d, 0x35, 0xbd, 0x94, 0xee, 0x00}},  /* lea r14, [0x133b470] */
        {0x451fb8, 7, {0x48, 0x8d, 0x05, 0x01, 0x95, 0xee, 0x00}},  /* lea rax, [0x133b4c0] */
        {0x452034, 7, {0x48, 0x03, 0x05, 0xb5, 0xa1, 0xc7, 0x00}},  /* add rax, [0x10cc1f0] */
        {0x452046, 7, {0x48, 0x03, 0x05, 0x2b, 0xa0, 0xc7, 0x00}},  /* add rax, [0x10cc078] */
        {0x452050, 4, {0x4c, 0x8d, 0x3c, 0x9b}},                    /* lea r15, [rbx + 4 * rbx] */
        {0x452054, 7, {0x48, 0x69, 0xc0, 0xc8, 0x00, 0x00, 0x00}},  /* imul rax, rax, 0xc8 */
        {0x45205b, 7, {0x48, 0x03, 0x05, 0x9e, 0xa1, 0xc7, 0x00}},  /* add rax, [0x10cc200] */
        {0x452066, 5, {0xbe, 0x00, 0x00, 0x20, 0x00}},              /* mov esi, 0x200000 */
        {0x452075, 5, {0xe8, 0x86, 0x2a, 0xfc, 0xff}},              /* call 0x414b00 */
        {0x4520af, 5, {0xbe, 0x00, 0x00, 0x32, 0x00}},              /* mov esi, 0x320000 */
        {0x4520be, 5, {0xe8, 0x3d, 0x2a, 0xfc, 0xff}},              /* call 0x414b00 */
        {0x453601, 7, {0x48, 0x8d, 0x0d, 0xb4, 0x9b, 0xee, 0x00}},  /* lea rcx, [0x133d1bc] */
        {0x45360a, 7, {0x48, 0x8d, 0x15, 0xaf, 0x9b, 0xee, 0x00}},  /* lea rdx, [0x133d1c0] */
        {0x05d812, 7, {0x48, 0x8d, 0x0d, 0x87, 0x53, 0x1a, 0x01}}}; /* lea rcx, [0x1202ba0] */
    for (size_t i = 0; i < sizeof(want) / sizeof(want[0]); ++i)
        if (memcmp(g + want[i].at, want[i].b, want[i].n)) return 0;
    return 1;
}
enum { MAX_CALL_SITES = 32 };
static uint32_t call_sites[MAX_CALL_SITES];
static volatile uint64_t (*call_counts)[4]; /* [site][phase], data next to the stubs */
static unsigned ncall_sites;
static void set_phase(uint8_t v) { if (call_phase) *call_phase = v; }
/* lbp3: LIGHTTICK (F88a, LBP3_60FPS_LIGHTTICK=1): lights whose brightness a level step overrides flash in the extra
 * frames. A light part L (the scene light gather 0x435f60 walks ctx+0x170 / +0x178) has a one-step brightness override:
 * the sim (0x153400) writes L+0x1a8 (multiplier, e.g. 0 = off) and stamps L+0x1ac with the level's step counter
 * (*[[[gGame+0x70]+0x68] part +0x4d0]). At draw time 0x1d4b00 (calls 0x43750c / 0x437b8f in the gather's two light loops)
 * puts the multiplier back to 1.0 once the stamp is older than one step (L+0x1ac + 1 < counter, unsigned). The real
 * frame's RenderPrep runs one predicted world step that advances the counter, so at 30 fps and in every real frame the
 * override has expired and the light is on; the extra frame runs no predicted step (mode T), sees the counter as the sim
 * left it and keeps the override (Needlepoint Peaks end: 5 lights over the picnic cloth, multiplier 0 in E, 1 in R;
 * DRAWDIFF m375 ps b13eadc4: 1 light quad in E, 6 in R). Fix: in the extra frame the check uses counter + delta, delta =
 * how far the previous pass's real frame saw the counter ahead of its extra frame (measured in this hook: 1 in play,
 * 0 where the predicted step does not advance it, e.g. cutscenes), so the extra frame sees what the real frame sees. Nothing else is changed: the
 * counter itself is not written, and the only write is the game's own (L+0x1a8 = 1.0, which the real frame makes
 * anyway). N-frame note: the extra frames all see "after the predicted step"; the rule does not depend on t. */
enum { LIGHT_TICK_CALL1 = 0x43750c, LIGHT_TICK_CALL2 = 0x437b8f, G_LIGHT_TICK = 0x1d4b00 };
static int light_tick; static unsigned light_tick_n[2];
/* the level's step counter as 0x1d4b00 finds it; 0 = not found (validated on the way) */
static uint64_t level_counter_ptr(void) {
    const uint64_t game = RD64(GADDR(0x12ecc80));
    if (!game || !mem_readable(game + 0x70, 8)) return 0;
    const uint64_t lvl = RD64(game + 0x70);
    if (!lvl || !mem_readable(lvl + 0x68, 8)) return 0;
    const uint64_t th = RD64(lvl + 0x68);
    if (!th || !mem_readable(th, 0x60)) return 0;
    if (!(RD64(th + 0x18) & 4)) return 0; /* part bit 2 (0x1d4b00 bextr 2,1) */
    const uint64_t slot = (RD32(th + 0x28) & 2) ? th + 2 * (RD64(th + 0x20) & 0xc) + 0x58 : RD64(th + 0x50) + 0x10;
    if (!mem_readable(slot, 8)) return 0;
    const uint64_t part = RD64(slot);
    if (!part || !mem_readable(part + 0x4d0, 8)) return 0;
    const uint64_t c = RD64(part + 0x4d0);
    return c && mem_readable(c, 8) ? c : 0;
}
static uint32_t light_tick_cE, light_tick_delta; static int light_tick_hasE;
/* lbp3: F96 FLICKERTICK (LBP3_60FPS_FLICKERTICK=0 off, 2 also at 60; default above 60 fixed only). The light's flicker step 0x1d4840, called per scene
 * render before 0x1d4b00 (LIGHTTICK's), moves L+0x208 towards the logic input and re-rolls L+0x20c from the game's random word at gGame+0x514 when
 * L+0x1fc and L+0x200 are > 0: flicker and its fade ran N times the 30 fps rate, and the extras used up the game's random numbers. Once per pass now:
 * the extra frames draw the real frame's value. Lights without flicker only copy the input, which they still do. */
enum { FLICKER_CALL1 = 0x437504, FLICKER_CALL2 = 0x437b87, G_FLICKER = 0x1d4840 };
static int flicker_tick = 1;
static unsigned flicker_held;
static ABI void lbp3_flicker_hook(uint64_t L) {
    if (in_extra_frame && (fps_n > 2 || flicker_tick == 2) && L >= 0x10000 && mem_readable(L + 0x1fc, 8) && RDF(L + 0x1fc) > 0.0f && RDF(L + 0x200) > 0.0f) { ++flicker_held; return; }
    ((void (ABI *)(uint64_t))GADDR(G_FLICKER))(L);
}
/* lbp3: F96 PLIGHTTICK (LBP3_60FPS_PLIGHTTICK=0 off, 2 also at 60): the timed point lights' draw 0x4830d0 (calls 0x42cb93, 0x42cbcf; 20 slots of 0x40 bytes at [0x13a36a8],
 * +0x34 age, +0x35 lifetime, live count 0x13a36b0) ages them per scene render: lifetime 7 is 233 ms at 30 and 47 ms at 150/s. In an extra frame the age bytes and the count are put back. */
enum { PLIGHT_CALL1 = 0x42cb93, PLIGHT_CALL2 = 0x42cbcf, G_PLIGHT_DRAW = 0x4830d0, D_PLIGHT_ARR = 0x13a36a8, D_PLIGHT_N = 0x13a36b0 };
static int plight_tick = 1;
static ABI void lbp3_plight_hook(uint64_t a, uint64_t b, uint64_t c, uint64_t d) {
    uint8_t age[20]; uint32_t cnt = 0; uint64_t arr = 0;
    const int hold = in_extra_frame && (fps_n > 2 || plight_tick == 2);
    if (hold) {
        arr = RD64(GADDR(D_PLIGHT_ARR));
        if (arr >= 0x10000 && mem_readable(arr, 0x500)) { for (int i = 0; i < 20; ++i) age[i] = RD8(arr + 0x40ull * i + 0x34); cnt = RD32(GADDR(D_PLIGHT_N)); } else arr = 0;
    }
    ((void (ABI *)(uint64_t, uint64_t, uint64_t, uint64_t))GADDR(G_PLIGHT_DRAW))(a, b, c, d);
    if (hold && arr && arr == RD64(GADDR(D_PLIGHT_ARR))) {
        for (int i = 0; i < 20; ++i) *(volatile uint8_t *)(uintptr_t)(arr + 0x40ull * i + 0x34) = age[i];
        *(volatile uint32_t *)(uintptr_t)GADDR(D_PLIGHT_N) = cnt;
    }
}
/* lbp3: F96 TWEENTICK (LBP3_60FPS_TWEENTICK=0 off, 1 default: above 60 fixed the 60 fixed pace, 2: one step per pass at any rate, the 30 fps pace; report for Seth).
 * 0x406600 steps the 0x40-byte colour tween slots at 0x132d6d0 (from +0x0, to +0x10, smoothstep value +0x28, t +0x2c, rate +0x30), the scene's colour and brightness
 * transitions. It runs once per scene render (call 0x43b41c in #12), so these ran N times the 30 fps pace: the dark flash behind a Home menu move took about 450 ms at 30,
 * 220 at 60, 70 at 150/s, and the transitions behind them with it. In a present that does not advance the 60 pace counter the extra frame keeps the last step's output. */
enum { TWEEN_CALL = 0x43b41c, G_TWEEN_STEP = 0x406600 };
static int f96_tween_tick = 1; static unsigned f96_tween_skipped;
static ABI void lbp3_tween_hook(void) {
    if (in_extra_frame && ((f96_tween_tick == 1 && fps_n > 2 && !f96_tick_new) || f96_tween_tick == 2)) { ++f96_tween_skipped; return; }
    ((void (ABI *)(void))GADDR(G_TWEEN_STEP))();
}
static ABI void lbp3_light_tick_hook(uint64_t L) {
    if (light_tick && L >= 0x10000 && mem_readable(L, 0x1b0) && RD64(L + 8) >= 0x10000) {
        const uint64_t cp = level_counter_ptr();
        if (cp && in_extra_frame) {
            const uint32_t now = RD32(cp);
            if (!light_tick_hasE) { light_tick_cE = now; light_tick_hasE = 1; }
            if (light_tick_delta) {
                if (RD32(L + 0x1ac) + 1u < now + light_tick_delta) {
                    if (RDF(L + 0x1a8) != 1.0f) ++light_tick_n[1];
                    *(volatile float *)(uintptr_t)(L + 0x1a8) = 1.0f;
                }
                ++light_tick_n[0];
                return;
            }
        } else if (cp && light_tick_hasE) { /* the real frame of the same pass: how far its predicted step moved the counter */
            const uint32_t d = RD32(cp) - light_tick_cE;
            light_tick_delta = d <= 4 ? d : 0;
            light_tick_hasE = 0;
        }
    }
    ((PtrFn)GADDR(G_LIGHT_TICK))(L);
}
/* lbp3: F87DBG (LBP3_60FPS_F87DBG=1, diagnostics): the renderer's light lists per present stage. List A = sprite
 * lights 0x132da10 (16 x 0x40, count 0x132de10; cleared by 0x409720 in the world update); list B = timed point lights
 * 0x13a36a8 -> 20 x 0x40 (count 0x13a36b0; +0x34 age, +0x35 lifetime in renders; added by 0x482810, aged and expired by
 * 0x4830d0 at the end of every scene render, 0x42cb93 / 0x42cbcf). Stages: 0 extra start, 1 extra before #12, 2 extra
 * flip, 3 real after RenderPrep, 4 real flip, 5 single-present flip. */
static int f87_dbg;
static double f87_sum[6][3]; static unsigned f87_n[6];
static void f87_sample(int k) {
    if (!f87_dbg) return;
    const uint64_t lb = RD64(GADDR(0x13a36a8));
    unsigned live = 0;
    if (lb) for (int i = 0; i < 20; ++i) { const uint8_t age = RD8(lb + i * 0x40 + 0x34), life = RD8(lb + i * 0x40 + 0x35); if (age != 0xff && age < life) ++live; }
    f87_sum[k][0] += RD32(GADDR(0x132de10)); f87_sum[k][1] += RD32(GADDR(0x13a36b0)); f87_sum[k][2] += live; ++f87_n[k];
}
/* F87DBG: the scene's light gather 0x435f60(ctx) (calls 0x43ad53 / 0x43ad69): ctx+0x178 = lights the renderer
 * collected from things this frame (beside lists A and B). Counted per phase (0 other, 1 extra, 2 real). */
enum { F87_LIGHTS_CALL1 = 0x43ad53, F87_LIGHTS_CALL2 = 0x43ad69, G_F87_LIGHTS = 0x435f60 };
static double f87_ctx_sum[3]; static unsigned f87_ctx_n[3];
static double f88_burst_ms = 5000.0; /* LBP3_F88_BURST_MS */
static ABI void f87_lights_hook(uint64_t ctx) {
    const int ph = call_phase ? *call_phase : 0;
    if (ctx && ph < 3) { f87_ctx_sum[ph] += RD32(ctx + 0x178); ++f87_ctx_n[ph]; }
    static double last; static int burst;
    int dump = 0;
    if (f87_dbg >= 2 && ctx && ph >= 1 && ph <= 2) {
        const double t = now_ms();
        if (t - last > f88_burst_ms) { last = t; burst = 12; }
        if (burst > 0) { --burst; dump = 1; }
    }
    uint64_t arr = 0; uint32_t n = 0; float a8b[160]; uint32_t ab[160];
    const uint64_t cp = dump ? level_counter_ptr() : 0;
    if (dump) {
        arr = RD64(ctx + 0x170); n = RD32(ctx + 0x178); if (n > 160) n = 160;
        for (uint32_t i = 0; arr && i < n; ++i) { const uint64_t L = RD64(arr + 8ull * i); a8b[i] = L ? RDF(L + 0x1a8) : 0; ab[i] = L ? RD32(L + 0x1ac) : 0; }
    }
    ((PtrFn)GADDR(G_F87_LIGHTS))(ctx);
    if (dump) {
        printf("F88C %c counter %u%c", "OER"[ph], cp ? RD32(cp) : 0, 10);
        for (uint32_t i = 0; arr && i < n && mem_readable(arr + 8ull * i, 8); ++i) {
            const uint64_t L = RD64(arr + 8ull * i);
            if (!L || !mem_readable(L, 0x240)) continue;
            if (f87_dbg == 3 && ab[i] == 0) continue;
            printf("F88L %c %2u L %llx th %llx f10 %u f11 %u a0 %.3f a4 %.3f a8 %.3f->%.3f 1ac %u->%u 1fc %.3f 200 %.3f 208 %.3f 20c %.3f 204 %.3f col %.3f %.3f in %.3f%c", "OER"[ph], i,
                   (unsigned long long)L, (unsigned long long)RD64(L + 8), RD8(L + 0x10), RD8(L + 0x11), RDF(L + 0x1a0), RDF(L + 0x1a4), a8b[i], RDF(L + 0x1a8), ab[i], RD32(L + 0x1ac),
                   RDF(L + 0x1fc), RDF(L + 0x200), RDF(L + 0x208), RDF(L + 0x20c), RDF(L + 0x204), RDF(L + 0x190), RDF(L + 0x194), ((float (ABI *)(uint64_t))GADDR(0x1d49a0))(L), 10);
        }
    }
}
static void f87_log(void) {
    if (!f87_dbg) return;
    static const char *nm[6] = {"E0", "E12", "Ef", "R0", "Rf", "Sf"};
    printf("F87DBG lights (sprite A / timed B count / B live):");
    for (int k = 0; k < 6; ++k) if (f87_n[k]) printf(" %s %.2f/%.2f/%.2f", nm[k], f87_sum[k][0] / f87_n[k], f87_sum[k][1] / f87_n[k], f87_sum[k][2] / f87_n[k]);
    for (int k = 0; k < 3; ++k) if (f87_ctx_n[k]) printf(" ctx%c %.2f (%u)", "OER"[k], f87_ctx_sum[k] / f87_ctx_n[k], f87_ctx_n[k]);
    printf("%c", 10);
    memset(f87_sum, 0, sizeof(f87_sum)); memset(f87_n, 0, sizeof(f87_n)); memset(f87_ctx_sum, 0, sizeof(f87_ctx_sum)); memset(f87_ctx_n, 0, sizeof(f87_ctx_n));
}
static void calls_log(double passes) {
    if (!ncall_sites) return;
    printf("LBP3 calls per pass (other/extra/real):");
    for (unsigned i = 0; i < ncall_sites; ++i)
        printf(" %x=%.2f/%.2f/%.2f", call_sites[i], call_counts[i][0] / passes, call_counts[i][1] / passes,
               call_counts[i][2] / passes);
    printf("\n");
    for (unsigned i = 0; i < ncall_sites; ++i) for (int k = 0; k < 4; ++k) call_counts[i][k] = 0;
}
/* Replaces the call of the local input preview (0x254280(game, 1)) at the end of RenderPrep,
 * after the predicted step (0x25421b). The preview builds the local players' input display state
 * from the pads; run once per pass like on PS4 (the extra frame keeps the real frame's). */
static void trace_present(char kind, uint64_t game);
typedef void (ABI *PreviewFn)(uint64_t game, int render);
/* Camera of the last real frame as shown (recorded at its flip: frontend-driven cameras are set
 * by the pass's logic after RenderPrep), the one before it, and the halfway camera the extra
 * frame set before its RenderPrep. */
static Mat16 prev_camera, prev_projection, prev2_camera, prev2_projection, mid_set_camera;
static int prev_valid, prev2_valid, mid_camera_set;
static void peek(const char *tag); /* F57 diagnostics, defined at peek_off */
/* CAMB (F57, LBP3_60FPS_CAMB=0/1, default 0: EXPERIMENT WITHOUT EFFECT, see the ledger F57). The camera object at image 0x13a2a70 (the
 * gameplay camera, standard layout: +0x20 view*proj, +0xa0 camera-to-world, +0xe0 projection) keeps drawing the level
 * map's backdrop (house, cups, clouds, airship; VS 212a1cc50bafa4a2) while the render camera pointer *0x13a2a60 points at
 * the frontend camera (0x13a3500) that CAMFIX interpolates. It is stepped inside the scene draw (#12) of the real frame,
 * just before the backdrop is drawn (PEEK: unchanged until the scene call 0xba2f, new at the real flip; the extra frame's
 * own #12 moves it by ~0.01 %): the extra frame drew the previous real frame's camera, so the backdrop moved only into
 * real frames (entry glide: VP steps ~900 into real, ~3 into extra; idle drift share 0.8-0.9). Its next value is only
 * known inside the real #12, so the extra frame shows it continued half a step from the last two real frames' cameras
 * (camera_mid t = 1.5; a cut = shown as is), set through the game's setter 0x963d10 with *0x13a2a60 pointed at it for the
 * call; the block +0x20..+0x19f is restored bit-exactly after the extra pass. Only while the render camera is another one. */
enum { D_CAMERA_B = 0x13a2a70 };
static int camb; static Mat16 camb_prev, camb_prev_p, camb_prev2, camb_prev2_p; static uint32_t camb_pass, camb_pass2;
static unsigned char camb_saved[CAM_SAVE_END - CAM_SAVE_BEGIN]; static int camb_mod; static unsigned camb_set, camb_cut;
static int fc_reassert(void); /* FREECAM (R17b): 1 = the free camera owns this present's camera */
void lbp3_mouse_extra_shown(void); /* runtime_lbp3_mouse.c (F62d) */
static ABI void lbp3_after_predict_hook(uint64_t game, int render) {
    const uint64_t cam = RD64(GADDR(D_RENDER_CAMERA));
    peek(in_extra_frame ? "Ep" : "Rp");
    if (in_extra_frame) {
        bone_things_before_interp(); /* F50 */
        if (interp_now) objects_interpolate(RD64(GADDR(D_GAME)));
        lbp3_mouse_extra_shown(); /* F62d RING60 */
        bone_things_apply(); /* F50 */
        /* the predicted step moved the camera: halfway to where the real frame will show it */
        if (fc_reassert()) { /* FREECAM: no game-camera midpoint (it blended toward the game camera within the cut distance) */
        } else if (mid_camera_set && cam && memcmp(&mid_set_camera, (const void *)(uintptr_t)(cam + CAM_TO_WORLD), sizeof(Mat16))) {
            Mat16 now, proj, c, p;
            memcpy(&now, (const void *)(uintptr_t)(cam + CAM_TO_WORLD), sizeof(Mat16));
            memcpy(&proj, (const void *)(uintptr_t)(cam + CAM_PROJ), sizeof(Mat16));
            if (camera_mid(&prev_camera, &now, extra_t, &c)) {
                for (int i = 0; i < 16; ++i) p.m[i] = prev_projection.m[i] + (proj.m[i] - prev_projection.m[i]) * extra_t;
                ((SetCameraFn)GADDR(G_SET_CAMERA))(c, p);
            }
        }
        if (!skip_preview) ((PreviewFn)GADDR(G_INPUT_PREVIEW))(game, render);
        return;
    }
    ((PreviewFn)GADDR(G_INPUT_PREVIEW))(game, render);
    if (mode >= 3 && obj_lerp) objects_record(RD64(GADDR(D_GAME)));
    if (player_fix && mode >= 3 && obj_lerp && (pass_has_mid || pass_delay)) player_fix_real(RD64(GADDR(D_GAME)));

}
/* RenderPrep runs the game's local prediction (0x251340 -> 0x248a60: player input, world steps
 * in the render stage) GetNumPredictedFrames (0x35da40) times. LBP3_60FPS_PREDICT:
 * 2 = as the game, 1 = not in the extra frame, 0 = never (diagnostics). */
static int predict_mode = 2;
static unsigned predicted_seen[2];
typedef uint32_t (ABI *NumPredFn)(uint64_t input_manager);
static ABI uint32_t lbp3_num_predicted_hook(uint64_t input_manager) {
    const uint32_t n = ((NumPredFn)GADDR(G_NUM_PREDICTED))(input_manager);
    predicted_seen[in_extra_frame ? 1 : 0] += n;
    if (predict_mode == 0 || (predict_mode == 1 && in_extra_frame)) return 0;
    return n;
}
/* adaptive fallback state (main thread) */
/* F65 pass split (diagnostic, with the stats line): where a pass with an extra frame spends its time on the main
 * thread. A = real flip returned, B = RenderPrep hook entered, C = extra flip called, D = extra flip returned,
 * E = extra-frame work done (scene wait, restores), F = real RenderPrep returned, G = real flip called, H = it returned. */
static int memq = 1; static unsigned memq_fast, memq_slow; static double memq_slow_ms;
enum { PS_SIM, PS_XCPU, PS_XFLIP, PS_XTAIL, PS_RPREP, PS_RREST, PS_RFLIP, PS_N };
static double ps_t[8], ps_sum[PS_N], ps_max[PS_N], ps1_sum[3], ps1_max[3]; static unsigned ps_n, ps_have, ps1_n;
static void ps_add(int k, double v) { if (v < 0) v = 0; ps_sum[k] += v; if (v > ps_max[k]) ps_max[k] = v; }
/* LBP3_60FPS_PSAMPLE=<ms> (F65 diagnostic, off): in passes with an extra frame, sample the main thread once when the
 * real frame's "real to flip" part (F..G) has run <ms> ms: RIP + guest/exe return addresses found on its stack.
 * One PSAMPLE line each (first 400). */
static int ps_sample_ms, ps_started; static volatile int ps_win; static volatile double ps_win_t;
#ifdef _WIN32
static HANDLE ps_main_thread;
static uintptr_t ps_exe_lo, ps_exe_hi;
static DWORD WINAPI ps_sampler(LPVOID arg) {
    (void)arg;
    unsigned lines = 0; int done = 0;
    char buf[1024];
    for (;;) {
        Sleep(1);
        if (!ps_win) { done = 0; continue; }
        if (done || now_ms() - ps_win_t < ps_sample_ms) continue;
        done = 1;
        if (lines >= 400 || !ps_main_thread) continue;
        uint64_t stack[768]; size_t ns = 0; CONTEXT c; memset(&c, 0, sizeof(c)); c.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
        const double ts = now_ms();
        if (SuspendThread(ps_main_thread) == (DWORD)-1) continue;
        if (GetThreadContext(ps_main_thread, &c)) {
            MEMORY_BASIC_INFORMATION mi;
            if (VirtualQuery((void *)(uintptr_t)c.Rsp, &mi, sizeof(mi)) && mi.State == MEM_COMMIT) {
                const uintptr_t end = (uintptr_t)mi.BaseAddress + mi.RegionSize;
                for (uintptr_t a = (uintptr_t)c.Rsp; a + 8 <= end && ns < 768; a += 8) stack[ns++] = *(volatile uint64_t *)a;
            }
        }
        const int win = ps_win;
        ResumeThread(ps_main_thread);
        if (!win) continue;
        int n = snprintf(buf, sizeof(buf), "PSAMPLE %.1f +%.1f rip ", ts, ts - ps_win_t);
        const uint64_t rip = c.Rip;
        if (rip >= (uintptr_t)g && rip < (uintptr_t)g + 0xe00000) n += snprintf(buf + n, sizeof(buf) - n, "g+%llx", (unsigned long long)(rip - (uintptr_t)g));
        else if (rip >= ps_exe_lo && rip < ps_exe_hi) n += snprintf(buf + n, sizeof(buf) - n, "e+%llx", (unsigned long long)(rip - ps_exe_lo));
        else n += snprintf(buf + n, sizeof(buf) - n, "%llx", (unsigned long long)rip);
        n += snprintf(buf + n, sizeof(buf) - n, " |");
        int found = 0;
        for (size_t i = 0; i < ns && found < 24 && n < (int)sizeof(buf) - 40; ++i) {
            const uint64_t v = stack[i];
            if (v >= (uintptr_t)g + 0x1000 && v < (uintptr_t)g + 0xe00000) { n += snprintf(buf + n, sizeof(buf) - n, " g+%llx", (unsigned long long)(v - (uintptr_t)g)); ++found; }
            else if (v >= ps_exe_lo && v < ps_exe_hi) { n += snprintf(buf + n, sizeof(buf) - n, " e+%llx", (unsigned long long)(v - ps_exe_lo)); ++found; }
        }
        printf("%s%c", buf, 10);
        ++lines;
    }
    return 0;
}
static void ps_sampler_start(void) {
    ps_started = 1;
    if (ps_sample_ms <= 0 || ps_main_thread) return;
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &ps_main_thread, 0, FALSE, DUPLICATE_SAME_ACCESS);
    HMODULE m = GetModuleHandleA(NULL);
    const IMAGE_DOS_HEADER *d = (const IMAGE_DOS_HEADER *)m;
    const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)((const unsigned char *)m + d->e_lfanew);
    ps_exe_lo = (uintptr_t)m; ps_exe_hi = ps_exe_lo + nt->OptionalHeader.SizeOfImage;
    HANDLE h = CreateThread(NULL, 0, ps_sampler, NULL, 0, NULL);
    if (h) CloseHandle(h);
    printf("LBP3 60fps: PSAMPLE on (%d ms into the real frame's part before its flip; exe %llx)%c", ps_sample_ms, (unsigned long long)ps_exe_lo, 10);
}
#else
static void ps_sampler_start(void) { ps_started = 1; }
#endif
static double last_mid_ms; static unsigned st_hitches; /* ADAPT=2 (F30): extra-frame time of this pass, hitch passes not counted */
static int adapt = 3, pass_has_mid, skip_passes, late_in_row, skip_length = 30;
/* ADAPT=3 (F34): late flags of the last ADAPT_WINDOW passes with an extra frame, catch-ups, steps of this pass */
#define ADAPT_WINDOW 30
static uint32_t adapt_ring; static int adapt_pos, adapt_late_count, adapt_window_late = 6;
static double adapt_hitch_ms = 200.0; static int adapt_fallback_passes = 30, adapt_len, adapt_since_fb = 1 << 20;
static unsigned st_catchups, st_hitches3; static uint32_t pass_steps;
static double last_real_flip_ms, good_since_ms;
static float last_camera_step;   /* camera movement of the previous pass (units) */
/* lbp3: CUTREL (F90): relative camera-cut rule; LBP3_60FPS_CUTREL=1 camera, =2 also objects at their new state in that
 * extra frame; _CUTREL_UNITS / _CUTREL_DEG (minimum jump) and _CUTREL_RATIO (times the previous step) */
static int cut_rel = 1, cut_rel_pass; /* lbp3: F90 default on (Seth OK 2026-11-03) */ static float last_camera_turn, cut_rel_units = 150.0f, cut_rel_deg = 6.0f, cut_rel_ratio = 6.0f; static unsigned cut_rel_n;
/* lbp3: F90 round 2 CUTBLUR (LBP3_60FPS_CUTBLUR=1, default 0 for the A/B): at a camera cut the game calls ClearMotionBlur
 * (0x3fffe0: previous view*proj +0x160 = current +0x20) at only 2 of the 19 cuts of the Heroes cutscene. At the others the
 * cut pass is drawn with the old shot's view*proj as the motion-blur camera: the whole new shot is smeared along a jump of
 * thousands of units (Heroes 3.1 s: sharpness 51 % of the settled shot in both presents of that pass, ~90 % at most other
 * cuts). The same frame is smeared at 30 fps (one frame), at 60 the extra frame and the real frame (33 ms): Seth's "flash
 * between the shots". A cut (CUTREL's relative rule, or camera_mid's absolute 1000 u / 30 deg) without ClearMotionBlur gets
 * +0x160 = +0x20 for that pass (extra and real frame; the saved camera block too). Only the 64-byte matrix is written; the
 * next pass's camera update sets +0x160 itself. */
static int cut_blur = 1; static unsigned cut_blur_n; /* lbp3: default on (Seth OK) */
/* lbp3: F90 round 2 CUTHIDE (LBP3_60FPS_CUTHIDE=1, default 0 for the A/B): the first frame drawn at a new shot can show
 * the wrong set (Heroes cutscene 5.7 s / 8.0 s: the exterior city backdrop instead of the purple room; 17.1 s / 31.1 s: a
 * half-built shot): the game's visibility of the new shot is one render behind the camera. Same at 30 fps (one frame at the
 * same cuts), and the game's own frame. At 60 the extra frame is that first render: at a cut (the CUTBLUR rule, or a
 * ClearMotionBlur cut) it is still drawn (it brings the visibility up to the new camera for the real frame) but not shown;
 * the real frame keeps its flip for two vsyncs (as the G/I/J tests), so the old shot stays 16 ms longer. At some cuts the
 * real frame is wrong too (5.7 s, 8.0 s, 21.6 s: the set of the new shot appears one game step after the camera, as at 30 fps):
 * CUTHIDE=2 does not show the real frame of the cut pass either (the old shot stays 33 ms longer; nothing else changes). */
static int cut_hide = 2, cut_any_pass; /* lbp3: default 2 (Seth OK) */ static unsigned cut_hide_n;
/* lbp3: F117 FIRSTHIDE (LBP3_F117_FIRSTHIDE=0 off): the session's first 60 fps pass (end of the boot intro movie, skipped or
 * not) has no previous real frame. Its extra frames ran before the frontend update had set the Pod camera and the screen fade,
 * so they showed the render camera's start-up placement unfaded: a close-up of the Pod's cardboard for one present between the
 * movie and the black fade-in (Seth: 'cardboard flashes when skipping the starting animation'). At 30 fps that frame is never
 * drawn. Those extra frames are now drawn but not shown, like a camera cut's (CUTHIDE); the real frame is shown as before. */
static int f117_first_hide = 1, f117_hide_pass; static unsigned f117_first_n;

/* lbp3: B1-ANIM diagnostics (LBP3_B1ANIM_DBG=1): the CCollectBubble list (0x13a4fd0: array, count; drawn by CCollectBubble::DrawAll
 * 0x50ef10 from the scene draw 0x42fa2c, stepped by 0x50ac30) per present: CBUB lines with state +0x20, age +0x98 and the floats
 * the draw reads. */
enum { D_COLLECT_BUBBLES = 0x13a4fd0 };
static int b1_dbg; static const char *b1_dump_trig; /* LBP3_B1ANIM_DBG=2: a new collect bubble also writes the present dump trigger */
static void b1_dbg_present(char kind) {
    if (!b1_dbg) return;
    const uint64_t arr = RD64(GADDR(D_COLLECT_BUBBLES)); const uint32_t n = RD32(GADDR(D_COLLECT_BUBBLES) + 8);
    static uint64_t last_first;
    if (!n || !arr || n > 64) { last_first = 0; return; }
    if (b1_dbg >= 2 && b1_dump_trig && RD64(arr) != last_first) { FILE *tf = fopen(b1_dump_trig, "w"); if (tf) fclose(tf); printf("CBUB dump trigger%c", 10); }
    last_first = RD64(arr);
    for (uint32_t i = 0; i < n && i < 8; ++i) {
        const uint64_t b = RD64(arr + 8ull * i);
        if (!b || !mem_readable(b, 0x460)) continue;
        const float *f = (const float *)(uintptr_t)b;
        printf("CBUB %.1f %c p %u ph %d i %u b %llx st %d age %u f70 %.3f %.3f %.3f b8 %.3f c8 %.3f p430 %.2f %.2f %.2f %.3f p440 %.2f %.2f %.2f %.3f p420 %.2f %.2f %.2f\n", now_ms(), kind, moon_pass_no,
               call_phase ? *call_phase : -1, i, (unsigned long long)b, (int)RD32(b + 0x20), RD32(b + 0x98), f[0x70/4], f[0x74/4], f[0x78/4], f[0xb8/4], f[0xc8/4],
               f[0x430/4], f[0x434/4], f[0x438/4], f[0x43c/4], f[0x440/4], f[0x444/4], f[0x448/4], f[0x44c/4], f[0x420/4], f[0x424/4], f[0x428/4]);
    }
}
static float pl_val; /* PAGELOG (F70b) */
static void trace_present(char kind, uint64_t game) {
    if (!trace) return;
    const uint64_t cam = RD64(GADDR(D_RENDER_CAMERA));
    const float *p = cam ? (const float *)(uintptr_t)(cam + CAM_POS) : NULL;
    /* lbp3: F90 columns: render counter 0x1202b54, 30 Hz mirror, camera z axis (row 2), motion-blur camera cleared (+0x160 == +0x20) */
    const float *z = cam ? (const float *)(uintptr_t)(cam + CAM_TO_WORLD + 32) : NULL;
    const int clr = cam && !memcmp((const void *)(uintptr_t)(cam + CAM_PREV), (const void *)(uintptr_t)(cam + CAM_VIEWPROJ), sizeof(Mat16));
    fprintf(trace, "%.3f,%c,%u,%u,%.4f,%.4f,%.4f,%.3f,%u,%u,%.5f,%.5f,%.5f,%d\n", now_ms(), kind, game ? RD32(game + 0x3e0) : 0,
            sim_frame(game), p ? p[0] : 0.0f, p ? p[1] : 0.0f, p ? p[2] : 0.0f, (double)pl_val, RD32(GADDR(D_RENDER_COUNTER)),
            mirror ? *mirror : 0u, z ? z[0] : 0.0f, z ? z[1] : 0.0f, z ? z[2] : 0.0f, clr);
}

static void stats_tick(uint64_t game) {
    const double t = now_ms();
    if (!st.window_start) {
        st.window_start = t;
        st.sim_frame_start = sim_frame(game);
        st.sim_frame_valid = game != 0;
        return;
    }
    const double s = (t - st.window_start) / 1000.0;
    if (s < 5.0) return;
    const uint32_t frame = sim_frame(game);
    if (log_stats) {
        printf("LBP3 60fps: %.1f passes/s, %.1f synced steps/s, sim frame +%.1f/s, flips %.1f/s "
               "(%.1f extra, %.1f other paced %.1f ms avg), interpolated camera %u/%u (%u continued), objects %u, cuts %u, "
               "extra frame %.2f ms avg %.2f max (CPU before its flip %.2f avg %.2f max), late passes %u, "
               "fallbacks %u, single-present passes %u, hitches not counted %u, catch-ups %u\n",
               st.passes / s, st.steps / s, st.sim_frame_valid ? (frame - st.sim_frame_start) / s : 0.0,
               (st.main_flips + (extra_unshown ? 0 : st.mids) + st.other_flips) / s, (extra_unshown ? 0 : st.mids) / s, st.other_flips / s,
               st.paced ? st.paced_ms / st.paced : 0.0, st.interp_cam, st.mids, st.cam_ahead, st.interp_obj, st.cuts,
               st.mids ? st.mid_ms / st.mids : 0.0, st.mid_max_ms, st.mids ? st.mid_cpu_ms / st.mids : 0.0,
               st.mid_cpu_max_ms, st.late, st.fallbacks, st.skipped, st_hitches + st_hitches3, st_catchups);
        st_hitches = 0; st_hitches3 = 0; st_catchups = 0;
        if (ps_n) {
            static const char *nm[PS_N] = {"sim", "extra CPU", "extra flip", "extra tail", "real prep", "real to flip", "real flip"};
            printf("LBP3 60fps: pass split (F65, ms avg/max over %u passes with an extra frame):", ps_n);
            for (int k = 0; k < PS_N; ++k) printf("%s %s %.2f/%.1f", k ? "," : "", nm[k], ps_sum[k] / ps_n, ps_max[k]);
            printf("%c", 10);
            memset(ps_sum, 0, sizeof(ps_sum)); memset(ps_max, 0, sizeof(ps_max)); ps_n = 0;
        }
        if (vr_on) {
            printf("LBP3 60fps: F94: passes with 2/3/4/5/6 presents %u %u %u %u %u, single %u; rate %.0f; ups %u, downs %u, extras cut %u; GPU %.2f avg %.2f max ms, main thread %.2f per extra %.2f per pass, recording %.2f; frames late %u of %u (avg %.2f, max %.2f ms); delay journal %zu words, written %u, skipped %u; F120: up-lock %d passes at %.0f/s, downs after a hitch not locked %u, locks ended early %u%c",
                   vr_cnt[2], vr_cnt[3], vr_cnt[4], vr_cnt[5], vr_cnt[6], vr_singles, vr_q * 30.0, vr_ups, vr_downs, vr_aborts, vr_f_n ? vr_f_win / vr_f_n : 0.0, vr_f_max, vr_x, vr_b, vr_y,
                   vr_late_frames, vr_frames, vr_late_frames ? vr_late_sum / vr_late_frames : 0.0, vr_late_max, dj_n, dj_applied, dj_skipped,
                   vr_up_lock, vr_lock_q * 30.0, vr_free_downs, vr_releases, 10);
            vr_free_downs = vr_releases = 0;
            memset(vr_cnt, 0, sizeof(vr_cnt)); vr_aborts = vr_downs = vr_ups = vr_late_frames = vr_frames = vr_singles = 0; vr_late_sum = vr_late_max = vr_f_max = vr_f_win = vr_f_n = 0.0; dj_applied = dj_skipped = 0;
        }
        if (fr_on) { /* lbppc: FREERING / TEARDOWN */
            static unsigned tf_seen;
            const unsigned tf_now = tf_flushes;
            printf("LBP3 60fps: FREERING: %llu game frees in this window, at most %llu in one pass; TEARDOWN flushes %u (%u in all, %u inside a pass); "
                   "frontend script sets not restored (thing gone) %u; COMPBOUNDS: component words not blended beyond the object %u (%u at the next block's +0x50..+0x5f)%c",
                   (unsigned long long)(fr_seq - fr_win_start), (unsigned long long)fr_pass_max, tf_now - tf_seen, tf_now, tf_in_pass, fe_sets_dead,
                   comp_oob_words, comp_oob_array, 10);
            tf_seen = tf_now; fr_win_start = fr_seq; fr_pass_max = 0;
        }
        if (memq_fast || memq_slow) {
            printf("LBP3 60fps: MEMQ: readable checks %u from the guest map, %u by VirtualQuery (%.2f ms)%c", memq_fast, memq_slow, memq_slow_ms, 10);
            memq_fast = memq_slow = 0; memq_slow_ms = 0;
        }
        if (ps1_n) {
            printf("LBP3 60fps: pass split, single-present passes (%u): sim %.2f/%.1f, CPU to the flip %.2f/%.1f, flip %.2f/%.1f%c", ps1_n,
                   ps1_sum[0] / ps1_n, ps1_max[0], ps1_sum[1] / ps1_n, ps1_max[1], ps1_sum[2] / ps1_n, ps1_max[2], 10);
            memset(ps1_sum, 0, sizeof(ps1_sum)); memset(ps1_max, 0, sizeof(ps1_max)); ps1_n = 0;
        }
        if (cam_fix && (st.cam_fe_extra || st.cam_fe_real))
            printf("LBP3 60fps: frontend camera (Pod, menus, glides): real frames halfway %u, extra frames at the frontend camera %u\n",
                   st.cam_fe_real, st.cam_fe_extra);
        if (fe_obj && (fe_obj_mid || fe_obj_seen))
            printf("LBP3 60fps: FEOBJ: frontend world things %.1f per pass, halfway in the real frame %.1f per pass\n",
                   st.passes ? (double)fe_obj_seen / st.passes : 0.0, st.passes ? (double)fe_obj_mid / st.passes : 0.0);
        if (fe_obj && fe_set_mid)
            printf("LBP3 60fps: FEOBJ: script-placed things halfway in the real frame %.1f per pass\n",
                   st.passes ? (double)fe_set_mid / st.passes : 0.0);
        if (fe_obj && fe_anim && fe_anim_seen)
            printf("LBP3 60fps: FEANIM: frontend-world poses %.1f per pass, halfway in the real frame %.1f per pass\n",
                   st.passes ? (double)fe_anim_seen / st.passes : 0.0, st.passes ? (double)fe_anim_fixed / st.passes : 0.0);
        if (fe_anim && (fe_pose_diff[0] || fe_pose_diff[1])) printf("LBP3 60fps: FEANIM: blended pose entries at 0xbc16: still halfway %u, overwritten %u\n", fe_pose_diff[1], fe_pose_diff[0]);
        if (fe_rederived) printf("LBP3 60fps: FEANIM: re-derived %u%c", fe_rederived, 10);
        if (f97_derived_noted) { printf("LBP3 60fps: FEANIMN: frontend derives for extra frames %u%c", f97_derived_noted, 10); f97_derived_noted = 0; }
        if (fe_mesh_dead) { printf("LBP3 60fps: FEANIM: restores skipped, mesh no longer live (F59) %u:", fe_mesh_dead);
            for (int q = 1; q < 10; ++q) printf(" %u", fe_dead_why[q]);
            printf("%c", 10); memset(fe_dead_why, 0, sizeof(fe_dead_why)); }
        fe_mesh_dead = 0;
        if (fe_anim3_n) printf("LBP3 60fps: FEANIM3: frontend mesh animation times (and +0x38 arrays) at the half step %u (playing backwards %u)%c", fe_anim3_n, fe_anim3_rev_n, 10);
        fe_anim3_n = 0; fe_anim3_rev_n = 0;
        fe_rederived = 0;
        fe_pose_diff[0] = fe_pose_diff[1] = 0;
        fe_anim_fixed = fe_anim_seen = 0;
        if (moon_ui == 2 && moon_marker_seen)
            printf("LBP3 60fps: MOONUI=2: My Moon selection marker draws %u, re-placed for the halfway pivot %u\n", moon_marker_seen, moon_marker_fixed);
        if (moon_ui == 2 && moon_sc_blended)
            printf("LBP3 60fps: MOONSCALE: My Moon marker placement (spot direction, size) at the half step in %u real frames\n", moon_sc_blended);
        moon_sc_blended = 0;
        if (load60 && load60_flips)
            printf("LBP3 60fps: LOAD60: loading-screen flips %u at 60 Hz (in-game LOADGAME %u), 30 Hz animation ticks %u, fade steps scaled %u, LOADUI half-step draws %u%c", load60_flips, load_game_flips, load60_mirror, load_fade_n, load_ui_n, 10);
        load_fade_n = 0; load_ui_n = 0;
        load60_flips = load60_mirror = load_game_flips = 0;
        if (ui_prompt && prompt_draws)
            printf("LBP3 60fps: UIPROMPT: prompt draws (real) %u, at the half step %u (%u words), overwritten by the draw %u%c", prompt_draws, prompt_blended, prompt_words, prompt_kept, 10);
        prompt_draws = prompt_blended = prompt_words = prompt_kept = 0;
        moon_marker_seen = moon_marker_fixed = 0;
        if (moon_ui && moon_pivot_kept)
            printf("LBP3 60fps: MOONUI: My Moon pivot shown at its new state %.1f per pass\n", st.passes ? (double)moon_pivot_kept / st.passes : 0.0);
        fe_obj_mid = fe_obj_seen = fe_set_mid = moon_pivot_kept = 0;
        if (tv_swapped || tv_kept)
            printf("LBP3 60fps: TV videos: extra-frame plane binds %u from the finished buffer, %u kept\n", tv_swapped, tv_kept);
        tv_swapped = tv_kept = 0;
        if (hide_flip)
            printf("LBP3 60fps: test %c: %u extra flips hidden, frame counter %u\n", "??????GHIJKLMNOPQRSTUVWX"[test_mode], hidden_flips,
                   RD32(GADDR(D_RENDER_COUNTER)));
        hidden_flips = 0;
        if (mode >= 3 && obj_lerp && st.mids)
            printf("LBP3 60fps: objects interpolated %.0f per extra frame, %.1f cut (moved > %.0f or turned > 90 deg); "
                   "extra-frame start / shown step %.2f\n",
                   (double)obj_interpolated / st.mids, (double)obj_cut_count / st.mids, obj_cut,
                   obj_dist_shown > 0 ? obj_dist_extra / obj_dist_shown : 0.0);
        if (mode >= 3 && obj_lerp && st.mids)
            printf("LBP3 60fps: extra frame vs midpoint of the real frames around it: error %.3f of the step "
                   "(moving objects), %.3f (predicted movers: player, %u samples; 0.5 = held frame); prediction-compensated %.1f per extra frame\n",
                   mid_step_sum > 0 ? mid_err_sum / mid_step_sum : 0.0, mid_step_player > 0 ? mid_err_player / mid_step_player : 0.0,
                   mid_err_n, (double)obj_compensated / st.mids);
        mid_err_sum = mid_step_sum = mid_err_player = mid_step_player = 0;
        mid_err_n = obj_compensated = 0;
        obj_dist_extra = obj_dist_shown = 0;
        obj_interpolated = obj_cut_count = 0;
        if (st.passes)
            printf("LBP3 60fps: predicted frames per pass: real %.2f, extra %.2f (mode %d)\n",
                   (double)predicted_seen[0] / st.passes, (double)predicted_seen[1] / st.passes, predict_mode);
        predicted_seen[0] = predicted_seen[1] = 0;
        if (hold_clocks && st.mids)
            printf("LBP3 60fps: T held per extra frame: scene clocks %.2f, mesh times %.1f, layered things %.1f; LAYERFIX: %u depths between layers at t %.2f, LAYERCLAMP: %u unclamped steps left to the game\n",
                   (double)held_stats.scenes / st.mids, (double)held_stats.mesh / st.mids, (double)held_stats.layered / st.mids, layer_fixed, layer_t, layer_unclamped);
        if (reveal_on && st.mids)
            printf("LBP3 60fps: REVEAL: animated mesh times per extra frame halfway %.1f (%.1f stepping other than +0xc4), not stepping %.1f, rewritten before the restore %.1f\n",
                   (double)reveal_st.used / st.mids, (double)reveal_st.differs / st.mids, (double)reveal_st.fallback / st.mids, (double)reveal_st.rewritten / st.mids);
        if (reveal_delay && st.mids)
            printf("LBP3 60fps: REVEALDELAY: real frames' mesh times at the midpoint %.1f, not stepping %.1f, rewritten before the restore %.1f per pass; REVEALFINISH: stopped clips drawn on to their end %u%c",
                   (double)reveal_st.rused / st.mids, (double)reveal_st.rstopped / st.mids, (double)reveal_st.rrewritten / st.mids, fin_used, 10);
        if (reveal_fx && reveal_fx_n) printf("LBP3 60fps: REVEALFX: effect clip steps kept at the game's frame in real frames %.1f per pass%c", st.mids ? (double)reveal_fx_n / st.mids : 0.0, 10);
        reveal_fx_n = 0;
        if (b4b_clock && st.mids) { printf("LBP3 60fps: B4-BLINK CLOCK: material clocks set %.1f per pass%c", (double)b4b_clock_n / st.mids, 10); b4b_clock_n = 0; } /* lbp3: B4-BLINK */
        if (tex_frame && st.mids) printf("LBP3 60fps: F101 TEXFRAME: whole-frame clips' texture frames at the game's frame %.1f of %.1f per pass%c", (double)tex_frame_n / st.mids, (double)tex_frame_calls / st.mids, 10); /* lbp3: F101 */
        if (tex_frame && b4p_blend && st.mids && b4p_blend_n) printf("LBP3 60fps: B4-PULLEY BLEND: listed flipbook clips on the delayed time (not TEXFRAME) %.1f per pass%c", (double)b4p_blend_n / st.mids, 10); /* lbp3: B4-PULLEY */
        tex_frame_n = tex_frame_calls = 0; b4p_blend_n = 0;
        fin_used = 0;
        memset(&reveal_st, 0, sizeof(reveal_st));
        podfold_stats(); /* F49b */
        f104c_stats(); /* lbp3: F104 */
        if (pfx_on && st.mids)
            printf("LBP3 60fps: PARTICLES: per extra frame: steps held %.2f, systems %.1f, particles half a step on %.1f (not stepping %.1f), rewritten before the restore %u, bad systems %u, reached twice %u, overlapping records left %u\n",
                   (double)pfx_st.skipped / st.mids, (double)pfx_st.systems / st.mids, (double)pfx_st.moved / st.mids, (double)pfx_st.still / st.mids, pfx_st.rewritten, pfx_st.bad, pfx_st.dup, pfx_st.overlap);
        memset(&pfx_st, 0, sizeof(pfx_st));
        if (thing_rot && st.mids) printf("LBP3 60fps: THINGROT: delayed orientations put back after the extra #8 %.2f per extra frame\n", (double)thing_rot_fixed / st.mids);
        thing_rot_fixed = 0;
        if (bone_fix && st.mids) printf("LBP3 60fps: BONETHINGS: bone things placed from the last real frame %.2f per extra frame (owner-relative %.2f, on the objects scheme %.2f, stale sync placed (BONESTALE) %.2f, stale owner %.2f (half step on %.2f), after their owner %.2f, candidates %.2f, sync jumped %.2f, recorded per real frame %.1f)\n",
                                        (double)bone_st.applied / st.mids, (double)bone_st.rel / st.mids, (double)bone_st.scheme / st.mids, (double)bone_st.stale / st.mids, (double)bone_st.stale_owner / st.mids, (double)bone_half_n / st.mids, (double)bone_st.chained / st.mids, (double)bone_st.cand / st.mids, (double)bone_st.cut / st.mids, st.main_flips ? (double)bone_st.recorded / st.main_flips : 0.0);
        memset(&bone_st, 0, sizeof(bone_st));
        bone_half_n = 0;
        if (eye_blink_fix && st.mids) printf("LBP3 60fps: EYEBLINK: eye updates in the extra frame %.2f, bone things halfway %.2f (head-relative matrices %.2f), held %.2f, rebound %.2f, handles kept %.2f per extra frame, unlinked handles %llu%c",
                                             (double)eb_st.calls / st.mids, (double)eb_st.blended / st.mids, (double)eb_st.rel / st.mids, (double)eb_st.held / st.mids, (double)eb_st.rebound / st.mids,
                                             (double)eb_st.handles / st.mids, (unsigned long long)eb_st.broken, 10);
        memset(&eb_st, 0, sizeof(eb_st));
        layer_fixed = 0; layer_unclamped = 0;
        memset(&held_stats, 0, sizeof(held_stats));
        if (ui_hold && st.mids)
            printf("LBP3 60fps: V held per extra frame: Popit/UI flipbooks + HUD springs %.2f\n", (double)ui_held_scenes / st.mids);
        ui_held_scenes = 0;
        ui_anchor_stats();
        if (pose_track && st.mids) pose_stats_line();
        if (pose_track && st.mids) {
            printf("LBP3 60fps: PLAYERFIX=%d: player root in the extra frame vs midpoint by event (units avg/max, samples, since start):", player_fix);
            for (int k = 0; k < EV_N; ++k)
                if (ev_n[k]) printf(" %s %.3f/%.2f (%u)", ev_names[k], ev_err[k] / ev_n[k], ev_max[k], ev_n[k]);
            printf("\n");
        }
        if (mode >= 3 && obj_lerp && st.mids)
            printf("LBP3 60fps: PLAYERFIX: real frames halfway %.1f, extra frames at the predicted state %.1f (per pass), cut %u, "
                   "turned > 90 deg %u, overwritten before the restore %u (layer depth), ALTPRED extra frames %u; shown vs true path at display time %.4f u avg %.3f max; prediction vs next "
                   "sim step (predicted movers) %.3f u avg\n", st.passes ? (double)pfx.real_delayed / st.passes : 0.0,
                   st.passes ? (double)pfx.extra_held / st.passes : 0.0, pfx.cut, pfx.turned, pfx.overwritten, pfx.alt,
                   pfx.truth_n ? pfx.truth_err / pfx.truth_n : 0.0, pfx.truth_max, pfx.pred_vs_sim_n ? pfx.pred_vs_sim / pfx.pred_vs_sim_n : 0.0);
        memset(&pfx, 0, sizeof(pfx));
        if (sync_path && (spst.n_on || spst.entered))
            printf("LBP3 60fps: F89A SYNCPATH: passes on the sync path %u (entered %u, %u of them at a grab/creep, left %u); prediction vs sync path %.1f u avg on, "
                   "%.2f u avg off, %.1f max\n", spst.on_passes, spst.entered, spst.grab, spst.left, spst.n_on ? spst.err_on / spst.n_on : 0.0,
                   spst.n_off ? spst.err_off / spst.n_off : 0.0, spst.max_err);
        memset(&spst, 0, sizeof(spst));
        if (sync_join && (sj_entered || sj_passes)) /* lbp3: F99 */
            printf("LBP3 60fps: F99 SYNCJOIN: %u things joined the prediction while moving, %u thing-passes shown on their sync path (5 s)\n", sj_entered, sj_passes);
        sj_entered = sj_passes = 0;
        if (pose_delay && st.passes)
            printf("LBP3 60fps: POSEDELAY=%d: real frames blended %.2f per pass (not delayed %u, held: snap %u, no history %u, layout %u; "
                   "re-applied after a later update %u, changed before the scene draw %u, overwritten before the restore %u), extra frames "
                   "at the last real pose %.2f per pass; pose vs root phase |d| real %.4f avg %.3f max (pose %.3f root %.3f, %u), extra %.4f avg "
                   "%.3f max (pose %.3f root %.3f, %u); drawn vs scheme max %.4f u real (%u) %.4f u extra (%u); PASSDELAY single-present passes "
                   "delayed %u\n", pose_delay, (double)pdl.blended / st.passes, pdl.not_delayed, pdl.cut, pdl.no_history, pdl.layout,
                   pdl.reapplied, pdl.changed_before_scene, pdl.overwritten, (double)pdl.extra_delayed / st.passes,
                   pdl.phase_n[0] ? pdl.phase_d[0] / pdl.phase_n[0] : 0.0, pdl.phase_max[0], pdl.phase_n[0] ? pdl.phase_p[0] / pdl.phase_n[0] : 0.0,
                   pdl.phase_n[0] ? pdl.phase_r[0] / pdl.phase_n[0] : 0.0, pdl.phase_n[0],
                   pdl.phase_n[1] ? pdl.phase_d[1] / pdl.phase_n[1] : 0.0, pdl.phase_max[1], pdl.phase_n[1] ? pdl.phase_p[1] / pdl.phase_n[1] : 0.0,
                   pdl.phase_n[1] ? pdl.phase_r[1] / pdl.phase_n[1] : 0.0, pdl.phase_n[1],
                   pdl.scheme_max[0], pdl.scheme_n[0], pdl.scheme_max[1], pdl.scheme_n[1], pdl.pass_delayed);
        if (camb && (camb_set || camb_cut)) printf("LBP3 60fps: CAMB: backdrop camera (0x13a2a70) continued half a step in %u extra frames, cut %u%c", camb_set, camb_cut, 10);
        camb_set = camb_cut = 0;
        if (pose_mid && st.passes) printf("LBP3 60fps: POSEMID: standing creatures with the real frame halfway %.2f per pass, extra frames at the last real pose %.2f per pass, predicted movers skipped %.2f per pass%c", (double)pose_mid_blended / st.passes, (double)pose_mid_extra / st.passes, (double)pose_mid_skipped_pred / st.passes, 10);
        pose_mid_blended = pose_mid_extra = pose_mid_skipped_pred = 0;
        memset(&pdl, 0, sizeof(pdl));
        if (layer_delay && (ldl.err_n[0] || ldl.err_n[1] || ldl.set))
            printf("LBP3 60fps: LAYERDELAY: depth set halfway %u (no setter call %u, rewritten later in #8 %u), extra frames at the game's depth %u; z vs scheme real "
                   "%.4f u avg %.3f max (%u), extra %.4f u avg %.3f max (%u); real-frame z share in transit %.3f (%.0f, t %.2f); cost %.3f ms per pass (presents %.3f, setter %.3f ms for %.1f calls), layered things up to %u\n",
                   ldl.set, ldl.unset, ldl.rewritten, ldl.extra_set, ldl.err_n[0] ? ldl.err[0] / ldl.err_n[0] : 0.0, ldl.err_max[0], ldl.err_n[0],
                   ldl.err_n[1] ? ldl.err[1] / ldl.err_n[1] : 0.0, ldl.err_max[1], ldl.err_n[1], ldl.share_n ? ldl.share / ldl.share_n : 0.0,
                   ldl.share_n, fe_real_t, st.passes ? ld_cost_ms / st.passes : 0.0,
                   st.passes ? ld_present_ms / st.passes : 0.0, st.passes ? ld_set_ms / st.passes : 0.0, st.passes ? (double)ld_set_calls / st.passes : 0.0, ld_layered_max);
        memset(&ldl, 0, sizeof(ldl));
        ld_cost_ms = ld_present_ms = ld_set_ms = 0; ld_layered_max = ld_set_calls = 0;
        calls_log(st.passes ? st.passes : 1);
        f87_log();
        if (light_tick) { printf("LBP3 60fps: LIGHTTICK: %u light checks in extra frames, %u overrides expired as in the real frame%c", light_tick_n[0], light_tick_n[1], 10); light_tick_n[0] = light_tick_n[1] = 0; }
        fflush(stdout);
    }
    if (trace) fflush(trace);
    /* lbppc (merge M-R6): the slow-PC rule proposal (LBPPC_60FPS_SLOW_PC=1, gpu/shim/lbp3_frame_rate.cpp) judges these. */
    lbp3gpu_60fps_window(st.steps / s, (extra_unshown ? 0 : st.mids) / s);
    memset(&st, 0, sizeof(st));
    st.window_start = t;
    st.sim_frame_start = frame;
    st.sim_frame_valid = game != 0;
}

/* ---- the extra (midpoint) frame ---- */
static void frontend_call(unsigned slot) { /* o = 0x53a0a0(); if (o) o->vtable[slot](o) */
    const uint64_t o = ((GetFn)GADDR(G_FRONTEND))();
    if (o) ((PtrFn)(uintptr_t)RD64(RD64(o) + slot))(o);
}
/* Test H: what the flip 0x5caf0 advances, besides the GPU frame context (see the header). */
enum { D_FLIP_TIMES = 0x1202b20, FLIP_TIMES_SIZE = 0x18, D_FLIP_STAMP = 0x1202b48, D_FLIP_COUNTER_COPY = 0x1078988,
       D_FLIP_T0 = 0x1296390, D_FLIP_T1 = 0x1296398, D_FRAME_STATS = 0x120ac70, FRAME_STATS_SIZE = 0x110 };
typedef struct {
    uint32_t counter, counter_copy;
    uint64_t stamp, t0, t1, copy_holder;
    unsigned char times[FLIP_TIMES_SIZE], stats[FRAME_STATS_SIZE];
} FlipState;

static void flip_state_save(FlipState *f) {
    f->counter = RD32(GADDR(D_RENDER_COUNTER));
    f->copy_holder = RD64(GADDR(D_FLIP_COUNTER_COPY));
    f->counter_copy = f->copy_holder ? RD32(f->copy_holder + 0x14) : 0;
    f->stamp = RD64(GADDR(D_FLIP_STAMP));
    f->t0 = RD64(GADDR(D_FLIP_T0));
    f->t1 = RD64(GADDR(D_FLIP_T1));
    memcpy(f->times, g + D_FLIP_TIMES, FLIP_TIMES_SIZE);
    memcpy(f->stats, g + D_FRAME_STATS, FRAME_STATS_SIZE);
}
/* hide_flip bits (LBP3_60FPS_HIDEFLIP=<mask>, F55 experiment; test modes G..S = all): 1 counter, 2 its copy,
 * 4 flip stamp 0x1202b48, 8 t0/t1 0x1296390/98, 16 frame times 0x1202b20..37, 32 frame stats 0x120ac70. */
static void flip_state_restore(const FlipState *f) {
    if (hide_flip & 1) RD32(GADDR(D_RENDER_COUNTER)) = f->counter;
    if ((hide_flip & 2) && f->copy_holder && RD64(GADDR(D_FLIP_COUNTER_COPY)) == f->copy_holder) RD32(f->copy_holder + 0x14) = f->counter_copy;
    if (hide_flip & 4) RD64(GADDR(D_FLIP_STAMP)) = f->stamp;
    if (hide_flip & 8) { RD64(GADDR(D_FLIP_T0)) = f->t0; RD64(GADDR(D_FLIP_T1)) = f->t1; }
    if (hide_flip & 16) memcpy(g + D_FLIP_TIMES, f->times, FLIP_TIMES_SIZE);
    if (hide_flip & 32) memcpy(g + D_FRAME_STATS, f->stats, FRAME_STATS_SIZE);
    ++hidden_flips;
}
/* Every call of the extra pass, in order (index = bit of LBP3_60FPS_SKIP / extra_skip):
 * 0 RenderPrep, 1..16 the mid steps before the flip (MID_* + 1), 17 the flip, 18..20 the mid
 * steps after it (MID_* + 2). What each does: research R12_60fps.md 9.1. */
enum { EX_PREP = 0, EX_FLIP = 1 + MID_SCENE_WAIT, EX_COUNT = MID_COUNT + 2 };
static const struct { uint32_t addr, addr2; const char *what; } extra_calls[EX_COUNT] = {
    {G_RENDER_PREP, 0, "RenderPrep(game, alpha): render stage, render copies, predicted step (none in E..J)"},
    {G_UI_UPDATE, 0, "UI sub-managers of *0x119a588 update (logic)"},
    {G_FRONTEND, 0, "frontend 0x53a0a0()->vtbl[0x28] update (logic)"},
    {G_PLAYER_COLOURS, 0, "player colours (logic)"},
    {G_WORLD_DEFERRED, 0, "0x1a9680(world): drains the list at world+0x530"},
    {G_WEBCAM, 0, "WebCamJob"},
    {G_UI_SMOOTH, 0, "UI smoothing x += (t-x)*k (logic)"},
    {G_CULL, 0, "culling against the render camera into 0x130a8b8"},
    {G_THINGS_ONLINE, G_THINGS_OFFLINE, "thing render lists (0x254270() ? 0x2570f0 : 0x257070)"},
    {G_THINGS_EVERY_PASS, 0, "0x19d170(world) (logic)"},
    {G_FADE, 0, "fade / colour"},
    {G_CAMERA_CONSTANTS, 0, "camera shader constants into 0x132af00"},
    {G_SCENE, 0, "scene draw (in-world Bink TVs 0x4dc10 -> 0x4c810 under it, guarded)"},
    {G_DRAW_LISTS_RESET, 0, "resets the per-frame draw lists 0x12ec980"},
    {G_PLAYERS_RENDER, G_WORLD_RENDER_NOTE, "players render (+0x200 -> +0x27a0) + 0x40480(0x119a3f8, world)"},
    {G_FRONTEND, 0, "frontend 0x53a0a0()->vtbl[0x30] render (frontend/UI draw; Popit, HUD: unverified)"},
    {G_GENERATED_MESHES, 0, "generated meshes 0x15a0b0(1)"},
    {G_FLIP, 0, "flip 0x5caf0(1) (fade step 0x5cbc8 guarded; hidden in G..J)"},
    {G_SCENE_WAIT, 0, "0x468300 waits for the scene threads, resets the cull list"},
    {G_SCENE_COUNTERS, 0, "scene-thread counters"},
    {G_END_RENDER_STAGE, 0, "0x24aef0: camera prev <- cur, world back to the synced stage"}};
static unsigned extra_skip_mids(void) { /* extra_skip as a MID_* mask */
    unsigned m = 0;
    for (int id = 0; id < MID_COUNT; ++id)
        if (extra_skip & (1u << (id + 1 + (id >= MID_SCENE_WAIT)))) m |= 1u << id;
    return m;
}
static int extra_runs(int i) { /* does the extra pass run call i */
    if (extra_skip & (1u << i)) return 0;
    if (i == EX_PREP) return dbg_mid_prep;
    if (i == EX_FLIP) return dbg_mid_flip;
    return (mid_mask >> (i - 1 - (i > EX_FLIP))) & 1;
}
static void extra_skip_parse(const char *v) { /* "3,12,0x43a0": indices (decimal) or addresses (0x) */
    for (const char *q = v; *q;) {
        char *end;
        const int is_addr = q[0] == '0' && (q[1] == 'x' || q[1] == 'X');
        const unsigned long n = strtoul(q, &end, is_addr ? 16 : 10);
        if (end == q) { ++q; continue; }
        int hit = 0;
        for (int i = 0; i < EX_COUNT; ++i)
            if (is_addr ? (extra_calls[i].addr == n || (extra_calls[i].addr2 && extra_calls[i].addr2 == n))
                        : (unsigned long)i == n) {
                extra_skip |= 1u << i;
                hit = 1;
            }
        if (!hit) printf("LBP3 60fps: LBP3_60FPS_SKIP: %s %lx is not in the extra pass\n", is_addr ? "address" : "index", n);
        q = *end == ',' ? end + 1 : end;
    }
}
/* LBP3_60FPS_PROBE_CALL=<i>[-<j>]: the write probe (LBP3_60FPS_PROBE) brackets only the
 * extra-pass calls i..j (extra_calls indices) instead of the whole extra frame. */
static int probe_from = -1, probe_to = -1;
/* ---- T: clocks the extra frame's draw calls would advance (held: saved before, restored after) ---- */
/* Found with the write probe restricted to one extra-pass call (LBP3_60FPS_PROBE_CALL),
 * level 1 idle and with the Popit open; R12_60fps.md section 15.
 *  #8 (0x257070 -> 0x19d7e0, thing render lists):
 *   - 0x19dbaf call 0x32e280: spawns 0x2f07a0(creature, 1) per creature, the CPU animation update
 *     (animator [creature+0x4d8] 0x300290: blend/clip clocks, bone matrices, per-update counter
 *     creature+0x4e4). One animation step per draw: Sackboy animated twice per pass. T skips it in
 *     the extra frame (stub, hold_skip_calls): the extra frame draws the pose of the last real frame.
 *   - 0x19d920 loop over world+0xc0 (count +0xc8): per draw the depth of each layered thing moves
 *     a bounded step toward its target (thing+0x1a0, +0x160): saved/restored around the call.
 *  #12 (0x43a0, scene draw):
 *   - 0x1192acc renderer time += [0x1192ad0] (dt 1/30) per draw (0x9955f, under the frontend draw
 *     0x42d6e0): shader/UI animation clock.
 *   - 0x133ae50 += 1/30 (0x43b91d, frontend draw).
 *   - 0x119a200..0x119a20c: four texture phases += 0.03/0.04/.. mod 1 (0x36290).
 *     The three are moved back half their step before the call and restored after it: the extra
 *     frame draws them half a step ahead of the last real frame, the real frame as at 30 fps.
 *   - 0x15f460 (from 0x422f3a, 0x423836: 0x423030/0x4233f0 at 0x5a1b/0x5a10): per animated mesh
 *     instance time item+0xcc += rate item+0xc4 per draw (scenery and keyframed meshes: "level
 *     logic"): same half step, per call (lbp3_mesh_time_hook).
 *   - 0x40279 / 0x4033b call 0x2f07a0(creature, 0): creature animation of the world+0xa38 views
 *     (0x3fd10): skipped in the extra frame like #8's.
 *  #8's other path (0x2570f0 -> 0x19d530, taken when 0x254270() is set; seen with a 100% save in the
 *  Pod, 2026-10-30): a loop over [thing+0x4d0] calls 0x1c0460 -> 0x2f11c0 per entry at 0x19d573, the
 *  same animator 0x300290 per draw: everything animated twice per pass ("the game is sped up"; extra
 *  frame without call 8 at normal speed). Skipped in the extra frame like 0x19dbaf. */
static const struct { uint32_t site, target, ret; } hold_skip_calls[] = {
    {0x19dbaf, 0x32e280, 0}, {0x40279, 0x2f07a0, 0}, {0x4033b, 0x2f07a0, 0}, {0x19d573, 0x1c0460, 0}};
enum { TEX_FRAME_CALL = 0x274edf }; /* lbp3: F101 TEXFRAME: call 0x15f710 (item time getter) in the texture-parameter builder 0x274c50 */
enum { MESH_TIME_FN = 0x15f460, D_RENDER_TIME = 0x1192acc, D_RENDER_DT = 0x1192ad0, D_UI_TIME = 0x133ae50,
       C_UI_DT = 0xe8253c, D_TEX_PHASES = 0x119a200, C_TEX_PHASE_STEPS = 0xe4cc2c,
       WORLD_LAYERED = 0xc0, WORLD_LAYERED_COUNT = 0xc8, THING_LAYER_VEC = 0x160, THING_LAYER_Z = 0x1a0 };
static const uint32_t mesh_time_calls[] = {0x422f3a, 0x423836};
#define FLT(addr) (*(volatile float *)(uintptr_t)(addr))
typedef uint64_t (ABI *Fn4)(uint64_t a, uint64_t b, uint64_t c, uint64_t d);
/* F40 REVEAL (LBP3_60FPS_REVEAL=0/1): keyframed / animated meshes at 60 (Seth: the intro level's expanding
 * "reveal" things - the thought-bubble clouds that open onto the "A Game By"/XDEV credits, the clown's tongue -
 * only animated at 30).
 * Render item time item+0xcc is advanced once per draw by 0x15f460 (from #12 at 0x422f3a/0x423836): by +0xc4, or
 * sel*+0xc4 + (1-sel)*+0xc8 for meshes with a switch ([item+8]+0xa8), or not at all (0x469390). The new time is
 * CONSUMED after that call, later in the same frame (measured: a time set for the whole extra pass shows in that
 * frame; a time moved only during the call does not). T's hold moved the time back half a rate around the call and
 * put it back right after the call, so the extra frame always drew exactly what the last real frame drew: every
 * animated mesh stepped only into real frames (bisect: HOLDMASK=7 = the call left running in the extra frame makes
 * the bubble move on every present, at 2x).
 * REVEAL: in the extra frame the call runs from the game's time t(n) (what the last real frame drew) and computes
 * the step dt the next real call will take (the sim step of this pass already ran, so the switch state is the one
 * the real call sees: not a prediction); the time is then left at t(n) + (k/N)*dt (k/N = 1/2) for the rest of the
 * extra pass and put back to t(n) bit-exactly at its end (run_mid, where our value is still there): the game's state
 * is never changed and nothing advances twice. A second call for the same item in the same extra pass starts from
 * t(n) again. */
enum { MT_CAP = 16384 };
static struct { uint64_t item; uint32_t pass, mod_pass, mod_idx, rmod_pass, rmod_idx, stepped_rpass, fin_rpass; float before, after, fin_t, last_dt; } mt_tab[MT_CAP];
/* F69b REVEALFINISH (LBP3_60FPS_REVEALFINISH=0/1, default 1 with REVEALDELAY): the intro's "A Game By" circles are one-shot
 * clips (+0xc4 = 1.2 per pass) that the game stops one step short (9.6; finished clips of the same kind sit at 10.8) and holds
 * there for ~4 passes, then swaps in the finished circle (the clip at 10.8): a +23 % size pop in one present after a smooth growth
 * (also at 30 fps, but there every step is a jump). Display only: when a one-shot clip stops right after stepping, it is drawn
 * on to the end its kind reaches (the largest stopped time seen for that rate, at most one step on): the real frame at the
 * midpoint, then the end, until the game replaces it. The game's time is never changed (restored at 0xbc16 / the extra's end). */
static int reveal_finish = 1;
static struct { float rate, end; } fin_caps[32]; static int fin_ncaps;
static float fin_cap(float rate, float stopped_at) {
    for (int q = 0; q < fin_ncaps; ++q)
        if (fabsf(fin_caps[q].rate - rate) < 1e-4f) { if (stopped_at > fin_caps[q].end) fin_caps[q].end = stopped_at; return fin_caps[q].end; }
    if (fin_ncaps < 32) { fin_caps[fin_ncaps].rate = rate; fin_caps[fin_ncaps].end = stopped_at; ++fin_ncaps; }
    return stopped_at;
}
static struct { uint64_t item; float t0, orig, set; } mt_rmod[MT_CAP]; /* F69 REVEALDELAY: real-frame midpoints, restored at 0xbc16 */
static uint32_t mt_rmod_n, mt_real_pass = 1;
static struct { uint64_t item; float orig, set; } mt_mod[MT_CAP];
static uint32_t mt_mod_n, mt_extra_pass = 1;
static size_t mt_slot(uint64_t item) {
    size_t i = (size_t)((item >> 4) * 0x9e3779b97f4a7c15ull >> 50) & (MT_CAP - 1);
    for (unsigned probes = 0; probes < 64; ++probes, i = (i + 1) & (MT_CAP - 1))
        if (mt_tab[i].item == item || !mt_tab[i].item || (mt_tab[i].pass + 2 < obj_pass && mt_tab[i].mod_pass + 2 < mt_extra_pass && mt_tab[i].rmod_pass + 2 < mt_real_pass))
            return i;
    return (size_t)-1;
}
static int mem_readable(uint64_t a, size_t len);
/* LBP3_60FPS_PEEK=<image offset hex>[,<n floats>] (F57 diagnostics): prints the floats there at the extra frame's start
 * (Es), after its RenderPrep (Ep), at its flip (Ef), after the real RenderPrep (Rp), after the frontend update (F) and at the
 * real flip (Rf), for 6000 lines, from when the file _PEEK_TRIG exists (if set) */
static uint32_t peek_off; static int peek_n = 4, peek_init; static unsigned peek_lines;
static void peek(const char *tag) {
    if (!peek_init) { peek_init = 1; const char *v = getenv("LBP3_60FPS_PEEK"); if (v && *v) { peek_off = (uint32_t)strtoul(v, NULL, 16); const char *c = strchr(v, ','); if (c) peek_n = atoi(c + 1); if (peek_n < 1 || peek_n > 160) peek_n = 4; } }
    if (!peek_off || peek_lines >= 6000) return;
    { static int armed; static const char *trig; static unsigned polls;
      if (!armed) { if (!trig) trig = getenv("LBP3_60FPS_PEEK_TRIG"); if (!trig) armed = 1;
                    else if (++polls % 16 == 0 && GetFileAttributesA(trig) != INVALID_FILE_ATTRIBUTES) { DeleteFileA(trig); armed = 1; } }
      if (!armed) return; }
    ++peek_lines;
    printf("PEEK %s %.1f:", tag, now_ms());
    for (int i = 0; i < peek_n; ++i) printf(" %.4f", (double)*(volatile float *)(uintptr_t)(GADDR(peek_off) + 4u * (unsigned)i));
    printf("%c", 10);
}
/* F71 PARTICLES (LBP3_60FPS_PARTICLES=0/1): CPU particle systems (smoke, steam) at 60 (Seth: the smoke at the start of
 * Newton's Airship, the level after Needlepoint Peaks, animated at 30).
 * ParticleSystem objects sit on two lists (heads 0x132fc10 / 0x132fc18, next at +0x170). Per system: particle array +0x50
 * (records of 0x40: pos +0x00 (w kept), vel +0x10 (w = size), colour +0x20, +0x30 = (?, life, angle, angular rate)),
 * capacity +0x20, ring start +0x58, live count +0x5c, time accumulator +0x70 (float lane 0).
 *  - phase 0 (main loop 0xb136 -> 0x421700 -> 0x420b80 per system): accumulator += rate (+0x90) * 1/30;
 *  - render (#12 path, 0x42db56 -> 0x421950 -> 0x420c90 per system, BOTH frames): every live particle takes fixed steps of
 *    [0x132fc20] (1/30) while accumulator >= step and life > 0 (pos += vel*step, angle += rate*step, life -= step; dead ones
 *    compacted out), then the system callbacks +0x30/+0x38 per step (emission, fades);
 *  - draw (0x42f2af -> 0x4219b0 list 1, 0x4766a3/0x47bef7 -> 0x4219f0 list 2 -> 0x420f50 per system) from the array.
 * The extra frame ran the step first, so it drew the new state and the real frame drew it again (smoke region share into the
 * extra frame 0.85, everything else 0.5).
 * Fix: the step call is skipped in the extra frame (the real frame takes it, as with 60 fps off: same calls, same order in the
 * pass), and the extra frame draws every live particle half way through the motion the real frame's steps will give it
 * (pos += vel * k*step/2, angle += rate * k*step/2 with k = the steps 0x420c90 will take for it), put back bit-exactly after
 * the draw. Colours/sizes set by the per-step callbacks stay at the last real frame's (30 Hz).
 * The two list draws run on different scene threads at the same time: each site only touches its own list, with its own
 * save buffer (a shared buffer raced: records left half a step on). LBP3_60FPS_PFXDBG=1 logs records found changed at
 * the restore (PFXRW lines; 0 expected). */
enum { PFX_STEP_CALL = 0x42db56, PFX_STEP_FN = 0x421950, PFX_DRAW1_CALL = 0x42f2af, PFX_DRAW1_FN = 0x4219b0,
       PFX_DRAW2_CALL1 = 0x4766a3, PFX_DRAW2_CALL2 = 0x47bef7, PFX_DRAW2_FN = 0x4219f0,
       D_PFX_LIST1 = 0x132fc10, D_PFX_LIST2 = 0x132fc18, D_PFX_STEP = 0x132fc20, PFX_NEXT = 0x170 };
typedef struct { uint64_t rec; float pos[3], ang, set_pos[3], set_ang; int skip; } PfxSave;
/* one context per draw site: the two list draws can run on different threads */
typedef struct { PfxSave *save; size_t n, cap; uint64_t seen[1024]; unsigned seen_n; } PfxCtx;
static PfxCtx pfx_ctx[2];
typedef uint64_t (ABI *Fn0)(void);
static int mem_readable(uint64_t a, size_t len);
static void pfx_extrapolate_list(PfxCtx *c, uint64_t head_addr) {
    const float step = FLT(GADDR(D_PFX_STEP));
    if (!(step > 0.0f && step < 1.0f)) return;
    uint64_t sys = RD64(GADDR(head_addr));
    for (unsigned guard = 0; sys && guard < 4096; ++guard, sys = RD64(sys + PFX_NEXT)) {
        if (!mem_readable(sys, PFX_NEXT + 8)) { ++pfx_st.bad; return; }
        const uint64_t arr = RD64(sys + 0x50);
        const uint32_t cap = RD32(sys + 0x20), start = RD32(sys + 0x58), count = RD32(sys + 0x5c);
        if (!RD8(sys + 0x48) || !RD64(sys + 0x8)) continue; /* not drawn (0x420f50's own checks) */
        if (!arr || !cap || cap > 65536 || start >= cap || count > cap || !mem_readable(arr, (size_t)cap * 0x40)) { if (arr) ++pfx_st.bad; continue; }
        unsigned seen = 0;
        while (seen < c->seen_n && c->seen[seen] != arr) ++seen;
        if (seen < c->seen_n) { ++pfx_st.dup; continue; }
        if (c->seen_n < sizeof(c->seen) / sizeof(c->seen[0])) c->seen[c->seen_n++] = arr;
        else { ++pfx_st.bad; continue; }
        ++pfx_st.systems;
        const float acc = FLT(sys + 0x70);
        if (!(acc >= step) || acc > 1.0e4f) { pfx_st.still += count; continue; } /* no step this pass */
        for (uint32_t j = 0; j < count; ++j) {
            const uint64_t r = arr + (uint64_t)((start + j) % cap) * 0x40;
            float a = acc, life = FLT(r + 0x34);
            unsigned k = 0;
            while (step <= a && 0.0f < life && k < 1000) { a -= step; life -= step; ++k; } /* as 0x420c90 */
            if (!k) { ++pfx_st.still; continue; }
            const float h = extra_t * (float)k * step;
            if (c->n == c->cap) {
                const size_t nc = c->cap ? 2 * c->cap : 4096;
                PfxSave *ns = realloc(c->save, nc * sizeof(*ns));
                if (!ns) return;
                c->save = ns; c->cap = nc;
            }
            PfxSave *s = &c->save[c->n++];
            s->rec = r;
            s->skip = 0;
            for (int q = 0; q < 3; ++q) { s->pos[q] = FLT(r + 4 * q); s->set_pos[q] = s->pos[q] + FLT(r + 0x10 + 4 * q) * h; }
            s->ang = FLT(r + 0x38); s->set_ang = s->ang + FLT(r + 0x3c) * h;
        }
    }
}
static int pfx_cmp(const void *a, const void *b) {
    const uint64_t x = ((const PfxSave *)a)->rec, y = ((const PfxSave *)b)->rec;
    return x < y ? -1 : x > y;
}
/* writes the collected half-step values; records that overlap another collected record (two systems whose particle
 * arrays share memory: seen on Newton's Airship, a few per 5 s) are left as the game has them */
static void pfx_apply(PfxCtx *c) {
    if (c->n > 1) qsort(c->save, c->n, sizeof(*c->save), pfx_cmp);
    for (size_t i = 0; i + 1 < c->n; ++i)
        if (c->save[i + 1].rec - c->save[i].rec < 0x40) c->save[i].skip = c->save[i + 1].skip = 1;
    for (size_t i = 0; i < c->n; ++i) {
        const PfxSave *s = &c->save[i];
        if (s->skip) { ++pfx_st.overlap; continue; }
        for (int q = 0; q < 3; ++q) FLT(s->rec + 4 * q) = s->set_pos[q];
        FLT(s->rec + 0x38) = s->set_ang;
        ++pfx_st.moved;
    }
}
static void pfx_restore(PfxCtx *c) {
    for (size_t i = c->n; i-- > 0;) { /* last saved first */
        const PfxSave *s = &c->save[i];
        if (s->skip) continue;
        /* bit compare (a NaN particle must still be put back) */
        const int same = !memcmp((const void *)(uintptr_t)(s->rec + 0x38), &s->set_ang, 4) &&
                         !memcmp((const void *)(uintptr_t)s->rec, s->set_pos, 12);
        if (!same) {
            static unsigned dbg_lines; static int dbg = -1;
            if (dbg < 0) { const char *e = getenv("LBP3_60FPS_PFXDBG"); dbg = e && *e == '1'; }
            if (dbg && dbg_lines < 200) {
                ++dbg_lines;
                printf("PFXRW tid %lu %.1f rec %llx i %zu/%zu old %.3f %.3f %.3f %.3f set %.3f %.3f %.3f %.3f now %.3f %.3f %.3f %.3f life %.3f%c", (unsigned long)GetCurrentThreadId(), now_ms(),
                       (unsigned long long)s->rec, i, c->n, (double)s->pos[0], (double)s->pos[1], (double)s->pos[2], (double)s->ang,
                       (double)s->set_pos[0], (double)s->set_pos[1], (double)s->set_pos[2], (double)s->set_ang,
                       (double)FLT(s->rec), (double)FLT(s->rec + 4), (double)FLT(s->rec + 8), (double)FLT(s->rec + 0x38), (double)FLT(s->rec + 0x34), 10);
            }
            ++pfx_st.rewritten; continue;
        }
        for (int q = 0; q < 3; ++q) FLT(s->rec + 4 * q) = s->pos[q];
        FLT(s->rec + 0x38) = s->ang;
    }
    c->n = 0;
}
/* 0x42db56: the particle step (0x421950) runs only outside the extra frame */
static ABI uint64_t lbp3_pfx_step_hook(uint64_t a, uint64_t b, uint64_t c, uint64_t d) {
    (void)a; (void)b; (void)c; (void)d;
    if (pfx_on && in_extra_frame) { ++pfx_st.skipped; return 0; }
    return ((Fn0)GADDR(PFX_STEP_FN))();
}
static uint64_t pfx_draw(uint32_t fn, uint64_t list, PfxCtx *c) { /* each draw site draws only its own list */
    if (!(pfx_on && in_extra_frame)) return ((Fn0)GADDR(fn))();
    c->n = 0; c->seen_n = 0;
    pfx_extrapolate_list(c, list);
    pfx_apply(c);
    const uint64_t r = ((Fn0)GADDR(fn))();
    pfx_restore(c);
    return r;
}
static ABI uint64_t lbp3_pfx_draw1_hook(uint64_t a, uint64_t b, uint64_t c, uint64_t d) { (void)a; (void)b; (void)c; (void)d; return pfx_draw(PFX_DRAW1_FN, D_PFX_LIST1, &pfx_ctx[0]); }
static ABI uint64_t lbp3_pfx_draw2_hook(uint64_t a, uint64_t b, uint64_t c, uint64_t d) { (void)a; (void)b; (void)c; (void)d; return pfx_draw(PFX_DRAW2_FN, D_PFX_LIST2, &pfx_ctx[1]); }
/* lbp3: F49b PODFOLD (LBP3_60FPS_PODFOLD=0/1, _PODFOLDDBG=1/2). Every write of a PRenderMesh animation position
 * (mesh+0x28 AnimPos, +0x2c AnimPosOld, +0x30 AnimSpeed; script native Thing.SetAnimPos 0x8366a0 -> 0x3cb000 and ~150 other
 * writers) is followed by 0x1c0510(mesh) (wake the thing when the animation moves). The function entry is replaced by
 * lbp3_anim_wake_hook (same logic in C) which records the meshes so the extra frame can draw them at the half step. */
static uint32_t pose_pass; /* (defined below with = 1) */
static int podfold = 0, podfold_dbg = 0; static float podfold_t = 0.5f, podfold_max = 1000.0f;
enum { PF_MAX = 256, G_ANIM_WAKE = 0x1c0510, G_THING_WAKE = 0x1ac880 };
typedef struct { uint64_t mesh, vt, thing; float t_drawn, t_mid, t_new; uint32_t pass_drawn, pass_seen, wakes; int mod; } PfMesh;
static PfMesh pf[PF_MAX]; static int pf_n; static volatile long pf_lock;
static struct { unsigned wakes, mid, same, nodrawn, big, rewritten, dead, extras; } pf_st;
static int pf_valid(const PfMesh *e) { /* the mesh is still the thing's PRenderMesh (thing+0x38, as Thing.SetAnimPos reads it) */
    const uint64_t m = e->mesh;
    if (!mem_readable(m, 0x40) || RD64(m) != e->vt || RD64(m + 8) != e->thing) return 0;
    return e->thing && mem_readable(e->thing, 0x40) && RD64(e->thing + 0x38) == m;
}
static void pf_note(uint64_t m, int src) { /* record a mesh whose animation the sim moves (src 0 = 0x1c0510 wake, 1 = world pose step) */
    const float t = FLT(m + 0x28), old = FLT(m + 0x2c), sp = FLT(m + 0x30);
    while (_InterlockedExchange(&pf_lock, 1)) YieldProcessor();
    int k = 0;
    while (k < pf_n && pf[k].mesh != m) ++k;
    if (k == pf_n && pf_n < PF_MAX && mem_readable(m, 0x40)) {
        const uint64_t th = RD64(m + 8);
        if (th && mem_readable(th, 0x40) && RD64(th + 0x38) == m) {
            PfMesh *e = &pf[pf_n++]; memset(e, 0, sizeof(*e));
            e->mesh = m; e->vt = RD64(m); e->thing = th;
        } else k = -1;
    }
    if (k >= 0 && k < pf_n) { pf[k].pass_seen = pose_pass; ++pf[k].wakes; }
    ++pf_st.wakes;
    _InterlockedExchange(&pf_lock, 0);
    if (podfold_dbg && k >= 0) {
        static unsigned lines;
        if (lines++ < 20000) printf("PFWAKE pass %u src %d mesh %llx k %d t %.4f old %.4f speed %.4f +20 %llx%c", pose_pass, src, (unsigned long long)m, k, t, old, sp,
                                    (unsigned long long)RD64(m + 0x20), 10);
    }
}
static ABI void lbp3_anim_wake_hook(uint64_t m) {
    if (!RD64(m + 0x20)) return;
    const float t = FLT(m + 0x28), old = FLT(m + 0x2c), sp = FLT(m + 0x30);
    if ((podfold || podfold_dbg) && call_phase && (*call_phase == 0 || (podfold_dbg && *call_phase == 2))) pf_note(m, *call_phase ? 2 : 0); /* the fix: sim only (phase 0); frontend meshes are FEANIM3's (diagnostics also log phase 2 as src 2) */
    if (sp == 0.0f && t == old) return;
    const uint64_t th = RD64(m + 8);
    if (!th) return;
    const uint64_t w = RD64(th + 0x10);
    if (!w) return;
    ((Ptr2Fn)GADDR(G_THING_WAKE))(w, th);
}
/* lbp3: F49b round 3 PODFOLD2 (LBP3_60FPS_PODFOLD2=1, default off for the A/B): the Pod shell fold is a colour fade.
 * The Pod script ramps a member float by 0.05 per pass and passes it to the script native SetColour 0x7e6390(thing, float4),
 * which packs the float4 to a u32 at [thing+0x48]+0x24 (byte 0 B, 1 G, 2 R, 3 A; x*255 truncated, >1 = 255, <0 or NaN = 0).
 * The shell's vertex shader takes that alpha (VS constant tint.w) as the fold amount, so the fold moves in 13/255 steps once
 * per pass, written in the sim before the extra frame: the extra frame showed the new step and the real frame repeated it.
 * Fix: the native is replaced by the same packing in C (0x7e6390 entry); colours set in the sim (phase 0) are remembered
 * with the value they had before this pass. The extra frame draws each such colour at the per-channel half step (byte
 * rounding); after the extra pass the game's colour is put back bit-exactly (only where our value is still there). Only
 * the u32 colour field is touched (no pointers, no list nodes). Changes of more than PODFOLD2_MAX (default 64) in a channel
 * are cuts and are shown as they are. */
static int podfold2; static int pf2_max = 64;
typedef struct { uint64_t mesh; uint32_t old, cur, mid, pass; int mod; } Pf2Col;
static uint64_t pf2_prevm[64]; static int pf2_prevn;
static Pf2Col pf2[64]; static int pf2_n; static volatile long pf2_lock; static uint32_t pf2_gen = 1; /* ++ after every real frame: entries of this sim step */
static struct { unsigned sets, noted, mid, cut, rewritten, full, fresh, notpod; } pf2_st;
/* lbp3: F49b round 4: only in the Pod (the loaded level's id level+0x24 == 0, as the teleport's "Pod" key), so script
 * colour fades in story / moon / community levels stay the game's. LBP3_60FPS_PODFOLD2_ALL=1 = every level (round 3). */
static int pf2_all;
static int pf2_in_pod(void) {
    const uint64_t game = RD64(GADDR(D_GAME));
    if (!game || !mem_readable(game + 0x70, 8)) return 0;
    const uint64_t level = RD64(game + 0x70);
    return level && mem_readable(level + 0x20, 8) && RD32(level + 0x24) == 0;
}
static inline uint32_t pf2_chan(float x, int sh) {
    if (x > 1.0f) return 0xffu << sh;
    if (!(x >= 0.0f)) return 0; /* < 0 or NaN */
    return (uint32_t)(int)(x * 255.0f) << sh;
}
static ABI void lbp3_setcolour_hook(uint64_t thing, __m128 c) {
    if (!thing) return;
    const uint64_t mesh = RD64(thing + 0x48);
    if (!mesh) return;
    float f[4]; _mm_storeu_ps(f, c);
    const uint32_t col = pf2_chan(f[0], 16) | pf2_chan(f[1], 8) | pf2_chan(f[2], 0) | pf2_chan(f[3], 24);
    volatile uint32_t *dst = (volatile uint32_t *)(uintptr_t)(mesh + 0x24);
    const uint32_t old = *dst;
    *dst = col;
    if (!podfold2 || in_extra_frame || !call_phase || *call_phase != 0) return;
    if (!pf2_all && !pf2_in_pod()) { ++pf2_st.notpod; return; } /* F49b round 4: Pod only */
    ++pf2_st.sets;
    while (_InterlockedExchange(&pf2_lock, 1)) YieldProcessor();
    int k = 0;
    while (k < pf2_n && !(pf2[k].mesh == mesh && pf2[k].pass == pf2_gen)) ++k;
    if (k < pf2_n) pf2[k].cur = col; /* set again this pass: the first old value stays */
    else {
        int o = 0; /* drop entries of earlier passes */
        for (int i = 0; i < pf2_n; ++i) if (pf2[i].pass == pf2_gen && !pf2[i].mod) pf2[o++] = pf2[i];
        pf2_n = o;
        if (pf2_n < (int)(sizeof(pf2) / sizeof(pf2[0]))) { pf2[pf2_n].mesh = mesh; pf2[pf2_n].old = old; pf2[pf2_n].cur = col; pf2[pf2_n].pass = pf2_gen; pf2[pf2_n++].mod = 0; ++pf2_st.noted; }
        else ++pf2_st.full;
    }
    pf2_lock = 0;
}
static void pf2_extra_begin(void) {
    if (!podfold2) return;
    while (_InterlockedExchange(&pf2_lock, 1)) YieldProcessor();
    for (int k = 0; k < pf2_n; ++k) {
        Pf2Col *e = &pf2[k];
        e->mod = 0;
        if (e->pass != pf2_gen || e->old == e->cur) continue;
        int seen = 0;
        for (int i = 0; i < pf2_prevn && !seen; ++i) seen = pf2_prevm[i] == e->mesh;
        if (!seen || !mem_readable(e->mesh, 0x28)) { ++pf2_st.fresh; continue; }
        volatile uint32_t *dst = (volatile uint32_t *)(uintptr_t)(e->mesh + 0x24);
        if (*dst != e->cur) continue; /* not ours to blend */
        uint32_t mid = 0; int cut = 0;
        for (int sh = 0; sh < 32; sh += 8) {
            const int a = (int)((e->old >> sh) & 0xff), b = (int)((e->cur >> sh) & 0xff);
            if (abs(b - a) > pf2_max) cut = 1;
            mid |= (fps_n == 2 ? (uint32_t)((a + b + 1) >> 1) : (uint32_t)(a + (int)lrintf((float)(b - a) * extra_t))) << sh;
        }
        if (cut) { ++pf2_st.cut; continue; }
        e->mid = mid; *dst = mid; e->mod = 1; ++pf2_st.mid;
    }
    pf2_lock = 0;
}
static void pf2_pass_end(void) { /* after the real frame (0xbc16): later colour sets belong to the next sim step */
    if (!podfold2) return;
    while (_InterlockedExchange(&pf2_lock, 1)) YieldProcessor();
    pf2_prevn = 0;
    for (int k = 0; k < pf2_n; ++k) if (pf2[k].pass == pf2_gen) pf2_prevm[pf2_prevn++] = pf2[k].mesh;
    ++pf2_gen;
    pf2_lock = 0;
}
static void pf2_extra_end(void) {
    if (!podfold2) return;
    while (_InterlockedExchange(&pf2_lock, 1)) YieldProcessor();
    for (int k = 0; k < pf2_n; ++k) {
        Pf2Col *e = &pf2[k];
        if (!e->mod) continue;
        e->mod = 0;
        volatile uint32_t *dst = (volatile uint32_t *)(uintptr_t)(e->mesh + 0x24);
        if (*dst == e->mid) *dst = e->cur; else ++pf2_st.rewritten;
    }
    pf2_lock = 0;
}
/* lbp3: F49b round 3 experiment LBP3_F49B_HALF=<hex addr>[,dbg]: one float at the half step in the extra frame (restored after) */
static uint64_t pfh_addr; static int pfh_dbg, pfh_mod; static float pfh_drawn, pfh_new, pfh_mid; static uint32_t pfh_pass;
static uint64_t pfhb_addr; static int pfhb_mod; static unsigned char pfhb_drawn, pfhb_new, pfhb_mid; static uint32_t pfhb_pass;
#define BYT(addr) (*(volatile unsigned char *)(uintptr_t)(addr))
static void pfhb_extra_begin(void) {
    if (!pfhb_addr || !mem_readable(pfhb_addr & ~7ull, 8)) return;
    const unsigned char v = BYT(pfhb_addr);
    if (pfh_dbg) printf("PFHALFB E pass %u v %u drawn %u@%u%c", pose_pass, v, pfhb_drawn, pfhb_pass, 10);
    if (pfhb_pass + 1 == pose_pass && v != pfhb_drawn && abs((int)v - (int)pfhb_drawn) < 64) { pfhb_new = v; pfhb_mid = (unsigned char)(((int)pfhb_drawn + (int)v + 1) / 2); BYT(pfhb_addr) = pfhb_mid; pfhb_mod = 1; }
}
static void pfhb_extra_end(void) { if (pfhb_mod) { pfhb_mod = 0; if (BYT(pfhb_addr) == pfhb_mid) BYT(pfhb_addr) = pfhb_new; } }
static void pfhb_pass_end(void) { if (pfhb_addr && mem_readable(pfhb_addr & ~7ull, 8)) { pfhb_drawn = BYT(pfhb_addr); pfhb_pass = pose_pass; } }
static void pfh_extra_begin(void) {
    pfhb_extra_begin();
    if (!pfh_addr || !mem_readable(pfh_addr & ~7ull, 8)) return;
    const float v = FLT(pfh_addr);
    if (pfh_dbg) printf("PFHALF E pass %u v %.5f drawn %.5f@%u%c", pose_pass, v, pfh_drawn, pfh_pass, 10);
    if (pfh_pass + 1 == pose_pass && v != pfh_drawn && fabsf(v - pfh_drawn) < 0.5f) { pfh_new = v; pfh_mid = pfh_drawn + extra_t * (v - pfh_drawn); FLT(pfh_addr) = pfh_mid; pfh_mod = 1; }
}
static void pfh_extra_end(void) { pfhb_extra_end(); if (pfh_mod) { pfh_mod = 0; if (FLT(pfh_addr) == pfh_mid) FLT(pfh_addr) = pfh_new; } }
/* lbp3: F49b round 3 diagnostic LBP3_F49B_SCAN=<dir>: <dir>/scan "step n" at a pass end: all guest floats in (0,1) that are
 * multiples of step (1e-4), then over the next n passes keep those that moved by exactly -step or +step each pass (fold ramp) */
static char pfs_dir[260]; static uint64_t *pfs_list; static size_t pfs_n; static int pfs_left; static float pfs_step, *pfs_prev;
/* <dir>/bscan "lo_hex hi_hex step n": snapshot the committed guest bytes in [lo,hi) at this pass end; at the next pass end keep the
 * bytes that went down by exactly step (old >= step), then over n more passes those that keep going down by step or stay */
static unsigned char *pfb_snap; static uint64_t pfb_lo, pfb_hi; static int pfb_phase, pfb_left, pfb_step;
static uint64_t *pfb_list; static unsigned char *pfb_val, *pfb_cnt; static size_t pfb_n;
static void pfb_pass_end(void) {
    char fn[300]; snprintf(fn, sizeof(fn), "%s/bscan", pfs_dir);
    FILE *f = fopen(fn, "rb");
    if (f) {
        unsigned long long lo = 0, hi = 0; int st = 13, n = 4;
        if (fscanf(f, "%llx %llx %d %d", &lo, &hi, &st, &n) >= 2 && hi > lo && hi - lo <= (3ull << 30)) {
            free(pfb_snap); pfb_snap = (unsigned char *)malloc(hi - lo);
            if (pfb_snap) {
                memset(pfb_snap, 0, hi - lo); pfb_lo = lo; pfb_hi = hi; pfb_step = st; pfb_left = n; pfb_phase = 1;
                for (uintptr_t a = lo; a < hi;) {
                    MEMORY_BASIC_INFORMATION mbi; if (!VirtualQuery((void *)a, &mbi, sizeof(mbi))) break;
                    uintptr_t e = (uintptr_t)mbi.BaseAddress + mbi.RegionSize; if (e > hi) e = hi;
                    if (mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) && mbi.Protect) memcpy(pfb_snap + (a - lo), (void *)a, e - a);
                    a = e;
                }
                printf("PFBSCAN pass %u: snapshot %llx..%llx%c", pose_pass, lo, hi, 10);
            }
        }
        fclose(f); DeleteFileA(fn);
        return;
    }
    if (pfb_phase == 1) {
        if (!pfb_list) { pfb_list = (uint64_t *)malloc(8u << 22); pfb_val = (unsigned char *)malloc(1u << 22); pfb_cnt = (unsigned char *)malloc(1u << 22); }
        pfb_n = 0;
        for (uintptr_t a = pfb_lo; a < pfb_hi;) {
            MEMORY_BASIC_INFORMATION mbi; if (!VirtualQuery((void *)a, &mbi, sizeof(mbi))) break;
            uintptr_t e = (uintptr_t)mbi.BaseAddress + mbi.RegionSize; if (e > pfb_hi) e = pfb_hi;
            if (mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) && mbi.Protect) {
                const unsigned char *q = (const unsigned char *)a, *o = pfb_snap + (a - pfb_lo);
                for (size_t i = 0; i < e - a && pfb_n < (1u << 22); ++i)
                    if (q[i] != o[i] && abs(abs((int)o[i] - (int)q[i]) - pfb_step) <= 1) { pfb_list[pfb_n] = a + i; pfb_val[pfb_n] = q[i]; pfb_cnt[pfb_n++] = 1; }
            }
            a = e;
        }
        free(pfb_snap); pfb_snap = NULL; pfb_phase = 2;
        printf("PFBSCAN pass %u: %zu bytes stepped by %d%c", pose_pass, pfb_n, pfb_step, 10);
        return;
    }
    if (pfb_phase == 2) {
        size_t o = 0;
        for (size_t i = 0; i < pfb_n; ++i) {
            if (!mem_readable(pfb_list[i] & ~7ull, 8)) continue;
            const unsigned char v = *(volatile unsigned char *)(uintptr_t)pfb_list[i]; const int dv = (int)v - (int)pfb_val[i];
            if (dv == 0 || abs(abs(dv) - pfb_step) <= 1) { pfb_list[o] = pfb_list[i]; pfb_val[o] = v; pfb_cnt[o++] = pfb_cnt[i] + (dv != 0); }
        }
        pfb_n = o;
        size_t k2 = 0; for (size_t i = 0; i < pfb_n; ++i) k2 += pfb_cnt[i] >= 3;
        printf("PFBSCAN pass %u: %zu left, %zu stepped 3+ times%c", pose_pass, pfb_n, k2, 10);
        if (--pfb_left <= 0) {
            pfb_phase = 0;
            for (size_t i = 0, k = 0; i < pfb_n && k < 120; ++i) if (pfb_cnt[i] >= 3) { ++k; printf("PFBSCAN  %llx v %u steps %u%c", (unsigned long long)pfb_list[i], pfb_val[i], pfb_cnt[i], 10); }
        }
    }
}
static void pfs_pass_end(void) {
    if (!pfs_dir[0]) return;
    pfb_pass_end();
    char fn[300]; snprintf(fn, sizeof(fn), "%s/scan", pfs_dir);
    FILE *f = fopen(fn, "rb");
    if (f) {
        float st = 0.05f; int n = 3; if (fscanf(f, "%f %d", &st, &n) < 1) st = 0.05f; fclose(f); DeleteFileA(fn);
        if (!pfs_list) { pfs_list = (uint64_t *)malloc(sizeof(uint64_t) * (1u << 24)); pfs_prev = (float *)malloc(sizeof(float) * (1u << 24)); }
        pfs_n = 0; pfs_step = st; pfs_left = n;
        const double t0 = now_ms();
        for (uintptr_t a = 0x1000000000ull; a < 0x1200000000ull;) {
            MEMORY_BASIC_INFORMATION mbi;
            if (!VirtualQuery((void *)a, &mbi, sizeof(mbi))) break;
            const uintptr_t end = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
            if (mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) && (mbi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE | PAGE_READONLY | PAGE_WRITECOPY))) {
                const float *q = (const float *)mbi.BaseAddress; const size_t cnt = mbi.RegionSize / 4;
                for (size_t i = 0; i < cnt && pfs_n < (1u << 24); ++i) {
                    const float v = q[i];
                    if (!(v > 0.01f && v <= 1.0f)) continue;
                    const float k = v / st, r = k - (float)(int)(k + 0.5f);
                    if (fabsf(r) < 2e-3f) { pfs_prev[pfs_n] = v; pfs_list[pfs_n++] = (uint64_t)(uintptr_t)(q + i); }
                }
            }
            a = end;
        }
        printf("PFSCAN pass %u: %zu candidates (%.0f ms)%c", pose_pass, pfs_n, now_ms() - t0, 10);
        return;
    }
    if (pfs_left <= 0 || !pfs_n) return;
    size_t o = 0;
    for (size_t i = 0; i < pfs_n; ++i) {
        const uint64_t a = pfs_list[i] & 0xffffffffffull;
        if (!mem_readable(a & ~7ull, 8)) continue;
        const float v = FLT(a), dv = v - pfs_prev[i];
        const int ch = fabsf(fabsf(dv) - pfs_step) < 2e-3f;
        if (ch || dv == 0.0f) { pfs_list[o] = (a & 0xffffffffffull) | ((uint64_t)((pfs_list[i] >> 48) + ch) << 48); pfs_prev[o++] = v; }
    }
    pfs_n = o; --pfs_left;
    size_t nch = 0; for (size_t i = 0; i < pfs_n; ++i) nch += (pfs_list[i] >> 48) >= 2;
    printf("PFSCAN pass %u: %zu left, %zu stepped twice or more%c", pose_pass, pfs_n, nch, 10);
    if (pfs_left == 0) for (size_t i = 0, k = 0; i < pfs_n && k < 80; ++i) if ((pfs_list[i] >> 48) >= 2) { ++k; printf("PFSCAN  %llx %.5f steps %llu%c", (unsigned long long)(pfs_list[i] & 0xffffffffffull), pfs_prev[i], (unsigned long long)(pfs_list[i] >> 48), 10); }
}
static void pfh_pass_end(void) { pfhb_pass_end(); if (pfh_addr && mem_readable(pfh_addr & ~7ull, 8)) { pfh_drawn = FLT(pfh_addr); pfh_pass = pose_pass; } }
/* start of the extra pass: each recorded mesh whose AnimPos moved since the last real frame drew it shows the half step */
static void podfold_extra_begin(void) {
    if (!podfold && !podfold_dbg) return;
    ++pf_st.extras;
    for (int k = 0; k < pf_n; ++k) {
        PfMesh *e = &pf[k];
        e->mod = 0;
        if (!pf_valid(e)) continue;
        const float tn = FLT(e->mesh + 0x28);
        if (podfold_dbg >= 2) printf("PFE pass %u mesh %llx t %.4f old %.4f speed %.4f drawn %.4f@%u%c", pose_pass, (unsigned long long)e->mesh, tn,
                                     FLT(e->mesh + 0x2c), FLT(e->mesh + 0x30), e->t_drawn, e->pass_drawn, 10);
        if (!podfold) continue;
        if (e->pass_drawn + 1 != pose_pass) { ++pf_st.nodrawn; continue; }
        if (tn == e->t_drawn) { ++pf_st.same; continue; }
        if (fabsf(tn - e->t_drawn) > podfold_max) { ++pf_st.big; continue; }
        e->t_new = tn; e->t_mid = e->t_drawn + podfold_t * (tn - e->t_drawn);
        FLT(e->mesh + 0x28) = e->t_mid; e->mod = 1; ++pf_st.mid;
    }
}
static void podfold_stats(void) {
    if (podfold2 && (pf2_st.sets || pf2_st.notpod)) /* F49b round 3; round 4: + sets outside the Pod (left to the game) */
        printf("LBP3 60fps: PODFOLD2: per 5 s: sim colour sets %u (meshes noted %u), extra frames at the half colour %u, cuts %u, not set last step %u, rewritten %u, list full %u, outside the Pod (untouched) %u%c",
               pf2_st.sets, pf2_st.noted, pf2_st.mid, pf2_st.cut, pf2_st.fresh, pf2_st.rewritten, pf2_st.full, pf2_st.notpod, 10);
    memset(&pf2_st, 0, sizeof(pf2_st));
    if ((podfold || podfold_dbg) && pf_st.extras)
        printf("LBP3 60fps: PODFOLD: per 5 s: anim wakes in the sim %u, extra frames %u, meshes at the half step %u (unchanged %u, not drawn last pass %u, too big %u), rewritten %u, dropped %u, tracked %d%c",
               pf_st.wakes, pf_st.extras, pf_st.mid, pf_st.same, pf_st.nodrawn, pf_st.big, pf_st.rewritten, pf_st.dead, pf_n, 10);
    memset(&pf_st, 0, sizeof(pf_st));
}
static void podfold_extra_end(void) {
    for (int k = 0; k < pf_n; ++k) {
        PfMesh *e = &pf[k];
        if (!e->mod) continue;
        e->mod = 0;
        if (!pf_valid(e)) { ++pf_st.dead; continue; }
        if (FLT(e->mesh + 0x28) == e->t_mid) FLT(e->mesh + 0x28) = e->t_new; else ++pf_st.rewritten;
    }
}
/* 0xbc16 (after the real frame): what it drew; meshes not woken for 300 passes or no longer valid are dropped */
static void podfold_pass_end(void) {
    if (!podfold && !podfold_dbg) return;
    while (_InterlockedExchange(&pf_lock, 1)) YieldProcessor();
    int o = 0;
    for (int k = 0; k < pf_n; ++k) {
        PfMesh e = pf[k];
        if (!pf_valid(&e) || e.pass_seen + 300 < pose_pass) { ++pf_st.dead; continue; }
        e.t_drawn = FLT(e.mesh + 0x28); e.pass_drawn = pose_pass;
        pf[o++] = e;
    }
    pf_n = o;
    _InterlockedExchange(&pf_lock, 0);
}
/* lbp3: F49b PFBIS diagnostics (LBP3_60FPS_PFBIS=<dir>): which guest words drive a shape that changes only into
 * extra frames. Window per pass: A = right after the real RenderPrep (what the real frame copied) .. B = start of the next
 * extra pass. <dir>/rec "<passes> <idle 0/1>": snapshot all committed read/write guest memory at A, word-diff at B, for
 * <passes> passes; an idle record marks noise. After a non-idle record <dir>/cand.txt lists float words that changed in
 * >= 3 passes and never in the idle record. <dir>/apply "<lo> <hi> <t>": the extra frame shows candidates lo..hi-1 at
 * prev + t (cur - prev) (prev = value at A of the previous pass), restored after the extra pass if still ours. */
typedef struct { uint64_t a, m; uint32_t nf, ni; float v[32]; } PbWord; /* m: passes (bit) the word changed in */
static char pb_dir[400]; static int pb_rec_left, pb_rec_idle, pb_rec_i; static size_t pb_rec_lo, pb_rec_hi = (size_t)-1; /* snapshot part, bytes of the region list */
static struct PbReg { uintptr_t base; size_t size; unsigned char *copy; } *pb_reg; static int pb_nreg, pb_cap_reg;
static size_t pb_bulk; static unsigned char *pb_snap; static size_t pb_snap_cap; static int pb_have_a, pb_win; /* pb_win: 0 = A..B, 1 = A..after the frontend update, 2 = after the frontend update..B */
static PbWord *pb_w; static size_t pb_nw, pb_capw; static uint32_t *pb_hash; static size_t pb_hcap = 1u << 23;
static uint64_t *pb_cand; static size_t pb_ncand; static size_t pb_lo, pb_hi; static float pb_t = 0.5f;
static struct { uint64_t a; unsigned n; } pb_watch[16]; static int pb_nwatch, pb_watch_left;
static void pb_watch_log(char at) {
    if (pb_watch_left <= 0) return;
    for (int r = 0; r < pb_nwatch; ++r) {
        if (!runtime_memory_is_readable((uintptr_t)pb_watch[r].a, 4ull * pb_watch[r].n)) continue;
        printf("PFW %u %c %llx:", pose_pass, at, (unsigned long long)pb_watch[r].a);
        for (unsigned i = 0; i < pb_watch[r].n; ++i) printf(" %g", FLT(pb_watch[r].a + 4ull * i));
        printf("%c", 10);
    }
    if (at == 'B') --pb_watch_left;
}
static uint32_t *pb_prev, *pb_set, *pb_cur; static unsigned char *pb_mod, *pb_hasprev;
static int pb_fl(uint32_t u) {
    const uint32_t e = (u >> 23) & 0xff;
    if (e == 0 || e == 255) return u == 0;
    float f; memcpy(&f, &u, 4);
    return fabsf(f) < 1e6f && fabsf(f) > 1e-6f;
}
static PbWord *pb_find(uint64_t a, int add) {
    if (!pb_hash) { pb_hash = calloc(pb_hcap, 4); if (!pb_hash) return NULL; }
    size_t h = (size_t)((a >> 2) * 0x9E3779B97F4A7C15ull >> 41) & (pb_hcap - 1);
    for (;;) {
        const uint32_t k = pb_hash[h];
        if (!k) break;
        if (pb_w[k - 1].a == a) return &pb_w[k - 1];
        h = (h + 1) & (pb_hcap - 1);
    }
    if (!add || pb_nw + 1 >= pb_hcap / 2) return NULL;
    if (pb_nw == pb_capw) {
        pb_capw = pb_capw ? pb_capw * 2 : 65536;
        PbWord *n = realloc(pb_w, pb_capw * sizeof(PbWord));
        if (!n) return NULL;
        pb_w = n;
    }
    PbWord *w = &pb_w[pb_nw++];
    memset(w, 0, sizeof(*w));
    w->a = a;
    pb_hash[h] = (uint32_t)pb_nw;
    return w;
}
static int pb_cmp64(const void *x, const void *y) { const uint64_t a = *(const uint64_t *)x, b = *(const uint64_t *)y; return a < b ? -1 : a > b; }
static void pb_finish(void) {
    free(pb_snap); pb_snap = NULL; pb_snap_cap = 0; /* give the commit back */
    if (pb_rec_idle) { printf("PFBIS idle rec done: %zu words%c", pb_nw, 10); fflush(stdout); return; }
    char p[512];
    snprintf(p, sizeof(p), "%s/cand.txt", pb_dir);
    FILE *f = fopen(p, "w");
    if (!f) return;
    free(pb_cand);
    pb_cand = malloc(sizeof(uint64_t) * (pb_nw + 1));
    pb_ncand = 0;
    for (size_t i = 0; i < pb_nw; ++i) {
        PbWord *w = &pb_w[i];
        if (w->nf < 2 || w->ni) continue;
        int fl = 1;
        for (int k = 0; k < pb_rec_i && k < 32 && fl; ++k) { uint32_t u; memcpy(&u, &w->v[k], 4); if (u) fl = pb_fl(u); }
        if (fl) pb_cand[pb_ncand++] = w->a;
    }
    qsort(pb_cand, pb_ncand, 8, pb_cmp64); /* addresses ascending: an index range is a memory range */
    for (size_t i = 0; i < pb_ncand; ++i) {
        PbWord *w = pb_find(pb_cand[i], 0);
        fprintf(f, "%zu %llx %u %llx", i, (unsigned long long)pb_cand[i], w ? w->nf : 0, w ? (unsigned long long)w->m : 0ull);
        for (int k = 0; w && k < pb_rec_i && k < 32; ++k) fprintf(f, " %g", w->v[k]);
        fputc('\n', f);
    }
    fclose(f);
    free(pb_prev); pb_prev = calloc(pb_ncand + 1, 4);
    free(pb_set); pb_set = calloc(pb_ncand + 1, 4);
    free(pb_cur); pb_cur = calloc(pb_ncand + 1, 4);
    free(pb_mod); pb_mod = calloc(pb_ncand + 1, 1);
    free(pb_hasprev); pb_hasprev = calloc(pb_ncand + 1, 1);
    printf("PFBIS rec done: %zu words changed, %zu candidates -> %s%c", pb_nw, pb_ncand, p, 10);
    fflush(stdout);
}
static void pb_poll(void) {
    if (!pb_dir[0]) return;
    char p[512];
    FILE *f;
    snprintf(p, sizeof(p), "%s/rec", pb_dir);
    if ((f = fopen(p, "r"))) {
        int n = 30, idle = 0;
        unsigned long lo_mb = 0, hi_mb = 1ul << 30;
        pb_win = 0;
        if (fscanf(f, "%d %d %lu %lu %d", &n, &idle, &lo_mb, &hi_mb, &pb_win) < 1) n = 30;
        pb_rec_lo = (size_t)lo_mb << 20; pb_rec_hi = (size_t)hi_mb << 20;
        fclose(f);
        DeleteFileA(p);
        pb_rec_left = n; pb_rec_idle = idle; pb_rec_i = 0; pb_have_a = 0;
        printf("PFBIS rec %d passes idle %d at pass %u%c", n, idle, pose_pass, 10);
    }
    snprintf(p, sizeof(p), "%s/watch", pb_dir); /* lines "<hex addr> <words>" (<= 16 ranges, <= 64 words): PFW lines at A and B for <passes> (first line "n <passes>") */
    if ((f = fopen(p, "r"))) {
        unsigned long long a; unsigned n;
        pb_nwatch = 0; pb_watch_left = 60;
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            if (line[0] == 'n') { pb_watch_left = atoi(line + 1); continue; }
            if (sscanf(line, "%llx %u", &a, &n) == 2 && pb_nwatch < 16) { pb_watch[pb_nwatch].a = a; pb_watch[pb_nwatch].n = n > 64 ? 64 : n; ++pb_nwatch; }
        }
        fclose(f);
        DeleteFileA(p);
        printf("PFBIS watch %d ranges for %d passes%c", pb_nwatch, pb_watch_left, 10);
    }
    snprintf(p, sizeof(p), "%s/find", pb_dir); /* "<hex addr>": other guest addresses holding the same 64 bytes (aliases / copies) */
    if ((f = fopen(p, "r"))) {
        unsigned long long a = 0;
        const int ok = fscanf(f, "%llx", &a) == 1;
        fclose(f);
        DeleteFileA(p);
        if (ok && runtime_memory_is_readable((uintptr_t)a, 64)) {
            unsigned char pat[64]; memcpy(pat, (const void *)(uintptr_t)a, 64);
            MEMORY_BASIC_INFORMATION mbi; int hits = 0;
            for (uintptr_t q = 0x10000ull; q < 0x7ff000000000ull && VirtualQuery((void *)q, &mbi, sizeof(mbi)); q = (uintptr_t)mbi.BaseAddress + mbi.RegionSize) {
                if (mbi.State != MEM_COMMIT || !pb_rw(mbi.Protect)) continue;
                const unsigned char *b0 = (const unsigned char *)mbi.BaseAddress;
                for (size_t o = 0; o + 64 <= mbi.RegionSize && hits < 64; o += 16)
                    if (b0 + o != pat && !memcmp(b0 + o, pat, 64)) { printf("PFFIND %llx: copy at %llx (prot %lx)%c", a, (unsigned long long)(uintptr_t)(b0 + o), (unsigned long)mbi.Protect, 10); ++hits; }
            }
            printf("PFFIND %llx: %d hits%c", a, hits, 10);
            fflush(stdout);
        }
    }
    snprintf(p, sizeof(p), "%s/guard", pb_dir);
    if ((f = fopen(p, "r"))) { unsigned long long a = 0; int w = 0; if (fscanf(f, "%llx %d", &a, &w) >= 1) pg_pending = (uintptr_t)a; pg_want_write = w; pg_target = (uintptr_t)a; fclose(f); DeleteFileA(p); }
    snprintf(p, sizeof(p), "%s/dump", pb_dir); /* "<hex addr> <hex len>" -> dump_<addr>.bin (raw guest bytes) */
    if ((f = fopen(p, "r"))) {
        unsigned long long a = 0, n = 0;
        const int ok = fscanf(f, "%llx %llx", &a, &n) == 2;
        fclose(f);
        DeleteFileA(p);
        if (ok && n && n <= (64ull << 20) && runtime_memory_is_readable((uintptr_t)a, n)) {
            char q[512];
            snprintf(q, sizeof(q), "%s/dump_%llx.bin", pb_dir, a);
            FILE *o = fopen(q, "wb");
            if (o) { fwrite((const void *)(uintptr_t)a, 1, (size_t)n, o); fclose(o); }
            printf("PFBIS dump %llx %llx -> %s%c", a, n, q, 10);
        } else printf("PFBIS dump %llx %llx: not readable%c", a, n, 10);
    }
    snprintf(p, sizeof(p), "%s/apply", pb_dir);
    if ((f = fopen(p, "r"))) {
        unsigned long lo = 0, hi = 0;
        float t = 0.5f;
        if (fscanf(f, "%lu %lu %f", &lo, &hi, &t) < 2) lo = hi = 0;
        fclose(f);
        DeleteFileA(p);
        snprintf(p, sizeof(p), "%s/sel.txt", pb_dir); /* optional: the candidate list replaced by these addresses (hex, one per line) */
        if ((f = fopen(p, "r"))) {
            size_t n = 0, cap = 4096;
            uint64_t *l = malloc(cap * 8);
            unsigned long long x;
            while (l && fscanf(f, "%llx", &x) == 1) { if (n == cap) { cap *= 2; l = realloc(l, cap * 8); if (!l) break; } l[n++] = x; }
            fclose(f);
            DeleteFileA(p);
            if (l) {
                free(pb_cand); pb_cand = l; pb_ncand = n;
                free(pb_prev); pb_prev = calloc(n + 1, 4); free(pb_set); pb_set = calloc(n + 1, 4); free(pb_cur); pb_cur = calloc(n + 1, 4);
                free(pb_mod); pb_mod = calloc(n + 1, 1); free(pb_hasprev); pb_hasprev = calloc(n + 1, 1);
                printf("PFBIS sel: %zu addresses%c", n, 10);
            }
        }
        if (hi > pb_ncand) hi = pb_ncand;
        if (lo > hi) lo = hi;
        pb_lo = lo; pb_hi = hi; pb_t = t;
        if (pb_hasprev) memset(pb_hasprev, 0, pb_ncand);
        printf("PFBIS apply %zu..%zu t %.2f at pass %u%c", pb_lo, pb_hi, pb_t, pose_pass, 10);
    }
}
static int pb_rw(DWORD pr) { return (pr & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE | PAGE_READONLY | PAGE_EXECUTE_READ | PAGE_WRITECOPY)) && !(pr & (PAGE_GUARD | PAGE_NOACCESS)); } /* read-only too: GPU-tracked guest pages are write-protected until written */
static void pb_add_reg(uintptr_t b, size_t s) {
    if (pb_nreg == pb_cap_reg) { pb_cap_reg = pb_cap_reg ? pb_cap_reg * 2 : 4096; pb_reg = realloc(pb_reg, sizeof(*pb_reg) * pb_cap_reg); }
    pb_reg[pb_nreg].base = b; pb_reg[pb_nreg].size = s; ++pb_nreg;
}
static void pb_snap_now(void) {
    const double t0 = now_ms();
    pb_nreg = 0;
    size_t total = 0;
    MEMORY_BASIC_INFORMATION mbi;
    size_t cum = 0; /* cumulative offset over all read/write regions: only [pb_rec_lo, pb_rec_hi) is copied */
    pb_add_reg((uintptr_t)(g + 0x1060000), 0x3bb000); /* the image's data segment (always) */
    total += 0x3bb000;
    for (uintptr_t a = 0x1000000000ull; a < 0xfc00000000ull && VirtualQuery((void *)a, &mbi, sizeof(mbi)); a = (uintptr_t)mbi.BaseAddress + mbi.RegionSize) {
        if (mbi.State != MEM_COMMIT || !pb_rw(mbi.Protect)) continue;
        size_t b0 = cum, b1 = cum + mbi.RegionSize;
        cum = b1;
        if (b1 <= pb_rec_lo || b0 >= pb_rec_hi) continue;
        if (b0 < pb_rec_lo) b0 = pb_rec_lo;
        if (b1 > pb_rec_hi) b1 = pb_rec_hi;
        pb_add_reg((uintptr_t)mbi.BaseAddress + (b0 - (cum - mbi.RegionSize)), b1 - b0);
        total += b1 - b0;
    }
    if (total > pb_snap_cap) {
        free(pb_snap);
        pb_snap = malloc(total);
        pb_snap_cap = pb_snap ? total : 0;
        if (!pb_snap) { printf("PFBIS: no memory for %zu MB%c", total >> 20, 10); pb_rec_left = 0; return; }
    }
    size_t o = 0;
    for (int r = 0; r < pb_nreg; ++r) { pb_reg[r].copy = pb_snap + o; memcpy(pb_reg[r].copy, (const void *)pb_reg[r].base, pb_reg[r].size); o += pb_reg[r].size; }
    pb_have_a = 1;
    if (pb_rec_i == 0) printf("PFBIS snapshot %d regions %zu MB in %.0f ms%c", pb_nreg, total >> 20, now_ms() - t0, 10);
}
static void pb_point_a(void) { /* right after the real RenderPrep */
    if (!pb_dir[0]) return;
    pg_report();
    if (pg_pending) { pg_arm(pg_pending); pg_pending = 0; }
    pb_watch_log('A');
    for (size_t k = pb_lo; k < pb_hi; ++k) {
        const uint64_t a = pb_cand[k];
        if (mem_readable(a & ~7ull, 8)) { pb_prev[k] = *(volatile uint32_t *)(uintptr_t)a; pb_hasprev[k] = 1; } else pb_hasprev[k] = 0;
    }
    if (pb_rec_left > 0 && pb_win != 2) pb_snap_now();
}
static void pb_diff_now(void) {
    MEMORY_BASIC_INFORMATION mbi;
    const int slot = pb_rec_i < 32 ? pb_rec_i : 31;
    size_t nchg = 0;
    for (int r = 0; r < pb_nreg; ++r) {
        size_t off = 0;
        while (off < pb_reg[r].size) {
            const uintptr_t pa = pb_reg[r].base + off;
            if (!VirtualQuery((void *)pa, &mbi, sizeof(mbi))) break;
            size_t run = (uintptr_t)mbi.BaseAddress + mbi.RegionSize - pa;
            if (run > pb_reg[r].size - off) run = pb_reg[r].size - off;
            if (mbi.State != MEM_COMMIT || !pb_rw(mbi.Protect)) { off += run; continue; }
            for (size_t e = off + run; off < e; off += 4096) {
                const uint32_t *now = (const uint32_t *)(pb_reg[r].base + off), *old = (const uint32_t *)(pb_reg[r].copy + off);
                if (!memcmp(now, old, 4096)) continue;
                { int nc = 0; for (int i = 0; i < 1024; ++i) nc += now[i] != old[i];
                  if (nc > 384) { ++pb_bulk; continue; } } /* bulk-written page (vertex/command data): not recorded */
                for (int i = 0; i < 1024; ++i)
                    if (now[i] != old[i]) {
                        PbWord *w = pb_find((uint64_t)(uintptr_t)&now[i], 1);
                        if (!w) continue;
                        ++nchg;
                        if (pb_rec_idle) ++w->ni;
                        else { ++w->nf; w->m |= 1ull << slot; memcpy(&w->v[slot], &now[i], 4); }
                    }
            }
        }
    }
    printf("PFBIS pass %d: %zu words changed, %zu tracked, bulk pages %zu%c", pb_rec_i, nchg, pb_nw, pb_bulk, 10); pb_bulk = 0;
    ++pb_rec_i;
    pb_have_a = 0;
    if (--pb_rec_left == 0) pb_finish();
}
static void pb_point_b(void) { /* start of the extra pass */
    if (!pb_dir[0]) return;
    pb_watch_log('B');
    for (size_t k = pb_lo; k < pb_hi; ++k) {
        pb_mod[k] = 0;
        if (!pb_hasprev[k]) continue;
        volatile uint32_t *w = (volatile uint32_t *)(uintptr_t)pb_cand[k];
        const uint32_t cur = *w, pv = pb_prev[k];
        if (cur == pv || !pb_fl(cur) || !pb_fl(pv)) continue;
        { /* never half of a pointer: the aligned qword must not look like a guest heap / image pointer (then and now) */
            const uint64_t qa = pb_cand[k] & ~7ull, q = RD64(qa);
            const uint32_t hi = (uint32_t)(q >> 32);
            if ((hi >= 0x10 && hi < 0xfc) || (hi == 0 && (uint32_t)q >= 0x80000000u && (uint32_t)q < 0x82000000u)) continue;
        }
        float fc, fp;
        memcpy(&fc, &cur, 4); memcpy(&fp, &pv, 4);
        const float m = fp + pb_t * (fc - fp);
        uint32_t mu;
        memcpy(&mu, &m, 4);
        pb_cur[k] = cur; pb_set[k] = mu; *w = mu; pb_mod[k] = 1;
    }
    if (pb_rec_left > 0 && pb_have_a && pb_win != 1) pb_diff_now();
}
static void pb_point_a2(void) { /* after the frontend update (call 0xb8ca hook) */
    if (!pb_dir[0] || pb_rec_left <= 0) return;
    if (pb_win == 1 && pb_have_a) pb_diff_now();
    else if (pb_win == 2) pb_snap_now();
}
static void pb_extra_end(void) {
    for (size_t k = pb_lo; k < pb_hi; ++k)
        if (pb_mod[k]) {
            volatile uint32_t *w = (volatile uint32_t *)(uintptr_t)pb_cand[k];
            if (*w == pb_set[k]) *w = pb_cur[k];
            pb_mod[k] = 0;
        }
}
/* lbp3: F49b diagnostics (LBP3_60FPS_PODFOLDDBG=3): every PPos::SetWorld (0x1c1190 entry) that changes a matrix, with phase and caller */
static unsigned char *pf_setw_tramp; /* the 12 copied prologue bytes + jump to 0x1c119c */
static ABI void lbp3_setworld_hook(uint64_t ppos, const Mat16 *m, uint64_t a, uint64_t b) {
    if (podfold_dbg == 3 && ppos && m && mem_readable(ppos, 0x120)) {
        const uint64_t cur = RD64(ppos + 0x10);
        if ((cur == ppos + 0x20 || cur == ppos + 0xa0) && memcmp((const void *)(uintptr_t)(cur + 0x40), m, sizeof(Mat16))) {
            static unsigned lines;
            const float *o = (const float *)(uintptr_t)(cur + 0x40);
            if (lines++ < 60000)
                printf("PFSETW pass %u ph %d ppos %llx thing %llx ret %llx a %d b %d dpos %.3f %.3f %.3f row0 %.4f %.4f %.4f%c", pose_pass, call_phase ? *call_phase : -1,
                       (unsigned long long)ppos, (unsigned long long)RD64(ppos + 8), (unsigned long long)((uintptr_t)__builtin_return_address(0) - (uintptr_t)g),
                       (int)(a & 0xff), (int)b, m->m[12] - o[12], m->m[13] - o[13], m->m[14] - o[14], m->m[0], m->m[1], m->m[2], 10);
        }
    }
    ((void (ABI *)(uint64_t, const Mat16 *, uint64_t, uint64_t))(uintptr_t)pf_setw_tramp)(ppos, m, a, b);
}
/* lbp3: F49b round 3: the spu.prx deformation job 0x16c7960 (one call per mesh chunk per present; it reads its 0x70-byte
 * descriptor at [[ctx+0x2a60]+0x20] and its buffers through 0x1681ec0(out, 0, kind, index, wait); it puts the deformed
 * positions/normals to desc+0x10/+0x18 at its end). LBP3_F49B_JOBDBG=2: one PFJOB line per call with the descriptor and
 * a hash of each input buffer (at entry and after the job); LBP3_F49B_JOBDUMP=<file>: binary dump of the slot-2.0 blocks. */
static unsigned char *pf_job_tramp; static int pf_job_dbg, pf_job_on; static uint64_t pf_job_out_tag = ~0ull; static char pf_job_dump[260];
/* lbp3: F104 diagnostics (cloth twitch): LBP3_F104_JOBS=<i,j,..> hooks those spu.prx job functions (job table {fn, name} x 101 at
 * 0x16f42b0, filled by the prx relocation; same 12-byte prologue trampoline as F49b); while the file named by LBP3_F104_JOBS_ON
 * exists, one F104J line per call (pass, extra frame, thread, job, descriptor words). Read-only. */
#define F104J_MAX 12
static int f104j_n, f104j_idx[F104J_MAX]; static unsigned char *f104j_tramp[F104J_MAX]; static char f104j_on_file[260]; static volatile int f104j_on;
static volatile uint32_t f104j_chk_pass; static volatile LONG f104j_lines;
static int f104j_diag; /* LBP3_F104_JOBS set: the F104J lines / dumps (diagnostics) */
static void f104j_check_on(void) {
    if (!f104j_diag) { f104j_on = 0; return; }
    if (!f104j_on_file[0]) { f104j_on = 1; return; }
    if (f104j_chk_pass == pose_pass) return;
    f104j_chk_pass = pose_pass;
    const int was = f104j_on;
    f104j_on = GetFileAttributesA(f104j_on_file) != INVALID_FILE_ATTRIBUTES;
    if (was != f104j_on) printf("F104 diagnostics %s at pass %u%c", f104j_on ? "on" : "off", pose_pass, 10);
}
typedef struct { uint32_t off; uint32_t direct; uint64_t ptr; uint8_t kind, index; uint16_t tag; uint16_t x14; uint16_t pad; uint32_t size; uint32_t pad2; } PfBuf;
static uint64_t pf_fnv(const unsigned char *p, size_t n) { uint64_t h = 1469598103934665603ull; for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 1099511628211ull; } return h; }
static uint64_t pf_buf_addr(const PfBuf *b, uint64_t ls) { return b->direct ? b->ptr : ls + ((uint64_t)(b->off & 0x3fffffff) << 2); }
static const uint8_t pf_slots[][2] = {{1, 0}, {1, 1}, {1, 2}, {1, 3}, {1, 4}, {2, 0}, {3, 0}, {5, 0}, {1, 5}, {1, 6}};
#define PF_NSLOT (sizeof(pf_slots) / sizeof(pf_slots[0]))
/* F104: buffers of the job (kind.index as F49b's PFJOB) with hashes before/after; LBP3_F104_DUMP=<file>: their bytes (pre and post) for
 * the jobs listed in LBP3_F104_DUMPJOBS (default 3 = Verlet) while the on-file exists */
static int f104_cloth, f104_cloth_c, f104_cloth_x; /* (F104 CLOTHTICK, defined below) */
static char f104j_dump_file[260]; static int f104j_dump_mask = 1 << 3; static FILE *f104j_df; static SRWLOCK f104j_dlk = SRWLOCK_INIT;
typedef struct { int on; uint64_t ls, d[16]; PfBuf b[PF_NSLOT]; uint64_t h0[PF_NSLOT]; uint32_t mx; uint16_t cw; double t0; uint64_t hm[PF_NSLOT]; } F104JCall;
/* lbp3: F107: FPU state the hooked spu.prx jobs start with (MXCSR / x87 CW), counted per value for the F107 FPU stats line */
#define F107_NFPU 8
static volatile LONG f107_fpu_n[F107_NFPU]; static volatile uint32_t f107_fpu_v[F107_NFPU];
static void f107_fpu_note(uint32_t mx, uint16_t cw) {
    const uint32_t v = (mx & 0xffc0) | (uint32_t)cw << 16; /* status flags (bits 0-5) dropped */
    for (int i = 0; i < F107_NFPU; ++i) {
        if (f107_fpu_v[i] == v) { InterlockedIncrement(&f107_fpu_n[i]); return; }
        if (!f107_fpu_v[i] && InterlockedCompareExchange((volatile LONG *)&f107_fpu_v[i], (LONG)v, 0) == 0) { InterlockedIncrement(&f107_fpu_n[i]); return; }
    }
}

static void f104j_dump(int job, int phase, const F104JCall *c) {
    if (!f104j_dump_file[0] || job < 0 || job > 30 || !(f104j_dump_mask >> job & 1)) return;
    AcquireSRWLockExclusive(&f104j_dlk);
    if (!f104j_df) f104j_df = fopen(f104j_dump_file, "wb");
    for (size_t k = 0; f104j_df && k < PF_NSLOT; ++k) {
        const uint64_t a = pf_buf_addr(&c->b[k], c->ls); const uint32_t sz = c->b[k].size;
        if (!sz || sz > 0x40000 || !mem_readable(a & ~7ull, sz)) continue;
        if ((job == 3 && k > 2) || (job == 5 && k > 0)) continue; /* Verlet: C/A + (lbp3: F107) the 1.2 normals; Spring: its in-place slot */
        const uint32_t hd[8] = {pose_pass, (uint32_t)in_extra_frame, (uint32_t)extra_k | (uint32_t)f104_cloth << 8 | (uint32_t)f104_cloth_x << 9 | (uint32_t)f104_cloth_c << 10, (uint32_t)job, (uint32_t)phase, pf_slots[k][0], pf_slots[k][1], sz};
        fwrite(hd, sizeof(hd), 1, f104j_df); fwrite(&c->b[k].ptr, 8, 1, f104j_df); fwrite(c->d, sizeof(c->d), 1, f104j_df); fwrite((const void *)(uintptr_t)a, sz, 1, f104j_df);
    }
    if (f104j_df) fflush(f104j_df);
    ReleaseSRWLockExclusive(&f104j_dlk);
}
/* lbp3: F107 diagnostics: LBP3_F107_NOISESCAN=1 samples the guest wind noise (0x16cb720, leaf, xmm0-2 -> xmm0) once, from the first
 * hooked job call (spu.prx is executable by then) */
static void f107_noisescan(void) {
    static volatile LONG done; const char *v;
    if (done || !(v = getenv("LBP3_F107_NOISESCAN")) || *v != '1' || InterlockedExchange(&done, 1)) return;
    typedef float (ABI *NoiseFn)(float, float, float);
    const NoiseFn nf = (NoiseFn)(uintptr_t)SPUADDR(0x16cb720);
    const float y0 = 5289.0f, xs[3] = {-33705.0f, 100.0f, -3000.0f};
    for (int r = 0; r < 3; ++r) {
        char t[8000]; int n = snprintf(t, sizeof(t), "F107 NOISESCAN x from %.2f step 0.05 (y %.1f z 0):", xs[r], y0);
        for (int i = 0; i < 100; ++i) n += snprintf(t + n, sizeof(t) - n, " %.4f", nf(xs[r] + 0.05f * i, y0, 0.0f));
        printf("%s%c", t, 10);
    }
}
static void f104j_pre(int s, F104JCall *c) {
    f107_noisescan();
    f104j_check_on();
    c->on = f104j_on && f104j_lines < 600000;
    if (!c->on) return;
    c->t0 = now_ms(); /* lbp3: F107: job start (F104J t0) */
    const uint64_t ctx = ((uint64_t (ABI *)(void))SPUADDR(0x1680410))();
    c->ls = ((uint64_t (ABI *)(void))SPUADDR(0x1684440))();
    memcpy(c->d, (const void *)(uintptr_t)RD64(RD64(ctx + 0x2a60) + 0x20), sizeof(c->d));
    for (size_t k = 0; k < PF_NSLOT; ++k) {
        memset(&c->b[k], 0, sizeof(c->b[k]));
        ((void (ABI *)(void *, uint64_t, uint64_t, uint64_t, uint64_t))SPUADDR(0x1681ec0))(&c->b[k], 0, pf_slots[k][0], pf_slots[k][1], 0);
        const uint64_t a = pf_buf_addr(&c->b[k], c->ls);
        c->h0[k] = c->b[k].size && c->b[k].size < 0x40000 && mem_readable(a & ~7ull, c->b[k].size) ? pf_fnv((const unsigned char *)(uintptr_t)a, c->b[k].size) : 0;
        /* lbp3: F107: main-memory content at the effective address of a local-store buffer (what its DMA get reads) */
        c->hm[k] = !c->b[k].direct && c->b[k].ptr && c->b[k].size && c->b[k].size < 0x40000 && mem_readable(c->b[k].ptr & ~7ull, c->b[k].size) ? pf_fnv((const unsigned char *)(uintptr_t)c->b[k].ptr, c->b[k].size) : 0;
    }
    f104j_dump(f104j_idx[s], 0, c);
    { /* lbp3: F107 diagnostics: LBP3_F107_P3=N: every Nth Verlet call of a 24-vertex chunk, the floats of its local-store parameter block (buffer 3.0, 0x300 bytes) */
        static int p3 = -1; static volatile LONG p3n;
        if (p3 < 0) { const char *v = getenv("LBP3_F107_P3"); p3 = v ? atoi(v) : 0; }
        if (p3 > 0 && f104j_idx[s] == 3 && (c->d[0] & 0xffff) == 0x18 && InterlockedIncrement(&p3n) % p3 == 1) {
            for (size_t k = 0; k < PF_NSLOT; ++k) {
                if (pf_slots[k][0] != 3 || pf_slots[k][1] != 0 || !c->b[k].size) continue;
                const uint64_t a = pf_buf_addr(&c->b[k], c->ls);
                if (!mem_readable(a, 0x300)) continue;
                char t[12000]; int n = snprintf(t, sizeof(t), "F107P3 pass %u x %d key %llx:", pose_pass, in_extra_frame, (unsigned long long)c->d[10]);
                for (int i = 0; i < 0x300 / 4; ++i) n += snprintf(t + n, sizeof(t) - n, "%s%.9g", i % 4 ? "," : " | ", ((const float *)(uintptr_t)a)[i]);
                printf("%s%c", t, 10);
                if (c->b[k].ptr && mem_readable(c->b[k].ptr, 0x300)) { /* the same 0x300 bytes at the buffer's effective address (main memory) */
                    n = snprintf(t, sizeof(t), "F107P3M pass %u x %d ea %llx:", pose_pass, in_extra_frame, (unsigned long long)c->b[k].ptr);
                    for (int i = 0; i < 0x300 / 4; ++i) n += snprintf(t + n, sizeof(t) - n, "%s%.9g", i % 4 ? "," : " | ", ((const float *)(uintptr_t)c->b[k].ptr)[i]);
                    printf("%s%c", t, 10);
                }
            }
            { /* the buffer table around it: kind.index -> local-store offset / effective address / size */
                char t[2000]; int n = snprintf(t, sizeof(t), "F107P3BUF ls %llx:", (unsigned long long)c->ls);
                for (int kd = 0; kd < 8; ++kd)
                    for (int ix = 0; ix < 6; ++ix) {
                        PfBuf b; memset(&b, 0, sizeof(b));
                        ((void (ABI *)(void *, uint64_t, uint64_t, uint64_t, uint64_t))SPUADDR(0x1681ec0))(&b, 0, (uint64_t)kd, (uint64_t)ix, 0);
                        if (b.size) n += snprintf(t + n, sizeof(t) - n, " %d.%d %s off %x ea %llx sz %x", kd, ix, b.direct ? "D" : "", (b.off & 0x3fffffff) << 2, (unsigned long long)b.ptr, b.size);
                    }
                printf("%s%c", t, 10);
            }
        }
    }
}
static void f104j_post(int s, F104JCall *c, void *ret) {
    if (!c->on || InterlockedIncrement(&f104j_lines) > 600000) return;
    f104j_dump(f104j_idx[s], 1, c);
    char t[2600]; int n = snprintf(t, sizeof(t), "F104J pass %u x %d k %d tid %lu ms %.3f job %d mx %x cw %x t0 %.3f ret %llx d", pose_pass, in_extra_frame, extra_k,
                                  (unsigned long)GetCurrentThreadId(), now_ms(), f104j_idx[s], c->mx, c->cw, c->t0, (unsigned long long)((uintptr_t)ret - (uintptr_t)g)); /* lbp3: F107 mx/cw */
    for (int i = 0; i < 16; ++i) n += snprintf(t + n, sizeof(t) - n, " %llx", (unsigned long long)c->d[i]);
    for (size_t k = 0; k < PF_NSLOT; ++k) {
        if (!c->b[k].size) continue;
        const uint64_t a = pf_buf_addr(&c->b[k], c->ls);
        const uint64_t h1 = c->b[k].size < 0x40000 && mem_readable(a & ~7ull, c->b[k].size) ? pf_fnv((const unsigned char *)(uintptr_t)a, c->b[k].size) : 0;
        const uint64_t hm1 = !c->b[k].direct && c->b[k].ptr && c->b[k].size < 0x40000 && mem_readable(c->b[k].ptr & ~7ull, c->b[k].size) ? pf_fnv((const unsigned char *)(uintptr_t)c->b[k].ptr, c->b[k].size) : 0;
        n += snprintf(t + n, sizeof(t) - n, " | %d.%d %sea %llx sz %x h %08llx %08llx m %08llx %08llx", pf_slots[k][0], pf_slots[k][1], c->b[k].direct ? "D" : "",
                      (unsigned long long)c->b[k].ptr, c->b[k].size, (unsigned long long)(c->h0[k] & 0xffffffff), (unsigned long long)(h1 & 0xffffffff),
                      (unsigned long long)(c->hm[k] & 0xffffffff), (unsigned long long)(hm1 & 0xffffffff)); /* lbp3: F107: m = main memory at ea, entry / exit */
    }
    printf("%s%c", t, 10);
}
/* lbp3: F104 CLOTH (EXPERIMENTS, default OFF: LBP3_60FPS_F104CLOTH=1..4, LIVEFILE F104CLOTH= / F104CLOTHC= / F104CLOTHX= once hooked).
 * LBP3's soft bodies (Newton's coat tails, Sackboy's tie, flags) are stepped once per PRESENT by spu.prx jobs: SoftSkin 0x16c7960
 * writes this present's skinned/carried positions A into a ring slot S(p) (it also reads an earlier slot, buffer 1.3), Verlet (job 3,
 * 0x16cc280) computes x(p) = A + c (A - C) (+ forces, per-vertex pull) with C = slot S(p-2) (desc +0x68, local-store buffer 1.0),
 * then Spring (job 5) and Normals (job 6). At 60 fps / N presents per pass the soft bodies therefore take N steps per 30 Hz tick,
 * also while paused; measured paused at 60 (Newton's hem, tie ROI): 0.23-0.58 per present vs 0.13 at 30 fps (noise floor 0.05-0.10).
 * Tried here, none removed it (work/60FPS_FIXES.md F104): 1 = extra frames show A + the last real frame's deformation
 * (F104CLOTHC=2: real frames' C = the real result two real frames back), 2 = extra frames step from the last real result,
 * 3 = extra frames show A (C two real back), 4 = extra frames show A. Only job buffers of that present are written (ring slots,
 * local store), no guest objects. */
static int f104_cloth = 0, f104_cloth_c = 1, f104_cloth_x = 0; /* F104CLOTH: 0 off (default; hooks not installed), 1 hold, 2 SAMEPREV, 3 rigid + C two real back, 4 rigid; F104CLOTHX=1 extrapolate (mode 1) */ static unsigned f104c_real, f104c_c2, f104c_extra, f104c_nskip, f104c_miss, f104c_coll;
typedef struct { uint64_t k0, k1; uint32_t sz, r_pass, h_pass, e_pass, dead; uint64_t cur, e_cur[8]; int ne; uint32_t a2_pass; float *hist, *a_r, *a_r2, *e_out; uint64_t e_out_at; } F104Chunk;
#define F104C_N 1024
static F104Chunk f104c[F104C_N]; static SRWLOCK f104c_lk = SRWLOCK_INIT;
static F104Chunk *f104c_find(uint64_t k0, uint64_t k1, uint32_t sz, int add) {
    const uint32_t h = (uint32_t)((k0 * 0x9e3779b97f4a7c15ull ^ k1 * 0xc2b2ae3d27d4eb4full ^ sz) >> 40) & (F104C_N - 1);
    for (int i = 0; i < 32; ++i) {
        F104Chunk *e = &f104c[(h + i) & (F104C_N - 1)];
        if (e->k0 == k0 && e->k1 == k1 && e->sz == sz) return e;
    }
    if (!add) return NULL;
    for (int i = 0; i < 32; ++i) {
        F104Chunk *e = &f104c[(h + i) & (F104C_N - 1)];
        if (!e->k0 || (e->r_pass + 300 < pose_pass && e->e_pass + 300 < pose_pass)) {
            free(e->hist); free(e->a_r); free(e->a_r2); free(e->e_out); memset(e, 0, sizeof(*e));
            e->k0 = k0; e->k1 = k1; e->sz = sz; e->hist = malloc(sz); e->a_r = malloc(sz); e->a_r2 = malloc(sz); e->e_out = malloc(sz);
            if (!e->hist || !e->a_r || !e->a_r2 || !e->e_out) { free(e->hist); free(e->a_r); free(e->a_r2); free(e->e_out); memset(e, 0, sizeof(*e)); return NULL; }
            return e;
        }
    }
    return NULL;
}
/* Verlet entry: 1 when this call is an extra frame of a chunk we show from the last real deformation (*out, *a_e set) */
static int f104c_verlet_pre(F104Chunk **out, float **a_e) {
    *out = NULL; *a_e = NULL;
    if (!f104_cloth || !mode) return 0;
    const uint64_t ctx = ((uint64_t (ABI *)(void))SPUADDR(0x1680410))();
    const uint64_t ls = ((uint64_t (ABI *)(void))SPUADDR(0x1684440))();
    const uint64_t *d = (const uint64_t *)(uintptr_t)RD64(RD64(ctx + 0x2a60) + 0x20);
    const uint32_t n = (uint32_t)(d[0] & 0xffff), sz = n * 16;
    if (!n || (uint32_t)d[9] != 0 || !d[12] || !d[13]) return 0; /* +0x48 low dword 0: the A / C path of 0x16cc280 */
    PfBuf b0, b1; memset(&b0, 0, sizeof(b0)); memset(&b1, 0, sizeof(b1));
    ((void (ABI *)(void *, uint64_t, uint64_t, uint64_t, uint64_t))SPUADDR(0x1681ec0))(&b0, 0, 1, 0, 0);
    ((void (ABI *)(void *, uint64_t, uint64_t, uint64_t, uint64_t))SPUADDR(0x1681ec0))(&b1, 0, 1, 1, 0);
    if (b0.direct || !b1.direct || b0.ptr != d[13] || b1.ptr != d[12] || b0.size != sz || b1.size != sz || sz > 0x40000) { ++f104c_miss; return 0; }
    float *lsC = (float *)(uintptr_t)pf_buf_addr(&b0, ls), *S = (float *)(uintptr_t)d[12];
    int r = 0;
    AcquireSRWLockExclusive(&f104c_lk);
    F104Chunk *e = f104c_find(d[10], d[8], sz, 1);
    if (e && !e->dead) {
        if (!in_extra_frame) {
            if (e->r_pass == pose_pass) { e->dead = 1; ++f104c_coll; } /* two chunks with one key: left to the game */
            else {
                const int follows = e->r_pass + 1 == pose_pass && e->cur;
                if (follows && e->e_pass == pose_pass && (f104_cloth_c == 2 || f104_cloth == 3 || f104_cloth == 5) && e->h_pass + 1 == pose_pass) { memcpy(lsC, e->hist, sz); ++f104c_c2; }
                if (follows) { memcpy(e->hist, (const void *)(uintptr_t)e->cur, sz); e->h_pass = pose_pass; } /* the last real result */
                if (follows) { float *t = e->a_r2; e->a_r2 = e->a_r; e->a_r = t; e->a2_pass = e->r_pass; } /* A of the last real frame */
                memcpy(e->a_r, S, sz); /* this real frame's skinned A */
                e->cur = d[12]; e->r_pass = pose_pass; e->ne = 0;
                ++f104c_real;
            }
        } else {
            if (e->e_pass != pose_pass) e->ne = 0;
            e->e_pass = pose_pass;
            if (f104_cloth == 2 && e->r_pass + 1 == pose_pass && e->cur) { /* SAMEPREV: the extra frame steps from the last real result */
                const float *x = (const float *)(uintptr_t)e->cur;
                for (uint32_t i = 0; i < sz / 4; i += 4) { lsC[i] = x[i]; lsC[i + 1] = x[i + 1]; lsC[i + 2] = x[i + 2]; }
                ++f104c_extra;
            } else if ((f104_cloth == 1 || f104_cloth >= 3) && e->r_pass + 1 == pose_pass && e->cur) {
                float *a = malloc(sz);
                if (a) { memcpy(a, S, sz); *a_e = a; *out = e; r = 1; if (e->ne < 8) e->e_cur[e->ne++] = d[12]; }
            }
        }
    }
    ReleaseSRWLockExclusive(&f104c_lk);
    return r;
}
/* Verlet exit, extra frame: S(p) = A(this present) + (x - A)(last real frame) */
static void f104c_verlet_post(F104Chunk *e, float *a_e) {
    const uint64_t ctx = ((uint64_t (ABI *)(void))SPUADDR(0x1680410))();
    const uint64_t *d = (const uint64_t *)(uintptr_t)RD64(RD64(ctx + 0x2a60) + 0x20);
    AcquireSRWLockExclusive(&f104c_lk);
    if (e->r_pass + 1 == pose_pass && e->cur && (uint32_t)(d[0] & 0xffff) * 16 == e->sz) {
        float *S = (float *)(uintptr_t)d[12]; const float *x = (const float *)(uintptr_t)e->cur, *ar = e->a_r;
        /* F104CLOTHX: deformation extrapolated by t from the last two real frames (x(n-2) = hist, A(n-2) = a_r2) */
        const int ext = f104_cloth_x && e->h_pass == e->r_pass && e->a2_pass + 1 == e->r_pass;
        const float t = extra_t; const float *x2 = e->hist, *ar2 = e->a_r2;
        for (uint32_t i = 0; i < e->sz / 4; i += 4)
            for (int j = 0; j < 3; ++j) {
                const float o1 = x[i + j] - ar[i + j];
                S[i + j] = f104_cloth == 5 ? x[i + j] : f104_cloth >= 3 ? a_e[i + j] : a_e[i + j] + (ext ? o1 + t * (o1 - (x2[i + j] - ar2[i + j])) : o1);
            }
        memcpy(e->e_out, S, e->sz); e->e_out_at = d[12]; /* put back after this present's Spring */
        ++f104c_extra;
    }
    ReleaseSRWLockExclusive(&f104c_lk);
    free(a_e);
}
/* Spring (job 5) on an extra frame's slot we wrote: the job still runs (skipping it left the spu.prx scheduler waiting: HANG),
 * then the slot gets our positions back (xyz; w as Spring left it). Returns the chunk or NULL (entry), applied at exit. */
static F104Chunk *f104c_spring_pre(void) {
    if (!f104_cloth || !mode || !in_extra_frame) return NULL;
    PfBuf b0; memset(&b0, 0, sizeof(b0));
    ((void (ABI *)(void *, uint64_t, uint64_t, uint64_t, uint64_t))SPUADDR(0x1681ec0))(&b0, 0, 1, 0, 0);
    if (!b0.direct || !b0.ptr) return NULL;
    F104Chunk *hit = NULL;
    AcquireSRWLockExclusive(&f104c_lk);
    for (int i = 0; i < F104C_N && !hit; ++i) {
        F104Chunk *e = &f104c[i];
        if (e->k0 && !e->dead && e->e_pass == pose_pass && e->e_out_at == b0.ptr && b0.size == e->sz) hit = e;
    }
    ReleaseSRWLockExclusive(&f104c_lk);
    return hit;
}
static void f104c_spring_post(F104Chunk *e) {
    AcquireSRWLockExclusive(&f104c_lk);
    if (e->e_pass == pose_pass && e->e_out_at) {
        float *S = (float *)(uintptr_t)e->e_out_at; const float *o = e->e_out;
        for (uint32_t i = 0; i < e->sz / 4; i += 4) { S[i] = o[i]; S[i + 1] = o[i + 1]; S[i + 2] = o[i + 2]; }
        ++f104c_nskip;
    }
    ReleaseSRWLockExclusive(&f104c_lk);
}
/* lbp3: F107 experiments (diagnostic, default off): LBP3_F107_NONOISE=1 / LIVEFILE F107NONOISE=1 makes the cloth wind noise
 * function of spu.prx (0x16cb720, 3D hash-gradient noise sampled at the vertex position, used by Verlet) return 0
 * (vxorps xmm0,xmm0,xmm0; ret), written as one aligned 8-byte store; 0 puts the original bytes back. */
static const unsigned char f107_noise_orig[8] = {0xc5, 0xfa, 0x10, 0x1d, 0x60, 0x02, 0x02, 0x00};
static int f107_nonoise_cur;
static void f107_nonoise_set(int on) {
    if (!g || on == f107_nonoise_cur) return;
    volatile uint64_t *at = (volatile uint64_t *)(uintptr_t)SPUADDR(0x16cb720);
    uint64_t want, orig; memcpy(&orig, f107_noise_orig, 8);
    if (!mem_readable((uint64_t)(uintptr_t)at, 8) || (*at != orig && on)) { printf("LBP3 F107: noise function bytes differ, not patched%c", 10); return; }
    const unsigned char patch[8] = {0xc5, 0xf8, 0x57, 0xc0, 0xc3, 0x02, 0x02, 0x00};
    memcpy(&want, on ? patch : f107_noise_orig, 8);
    DWORD op; VirtualProtect((void *)at, 8, PAGE_EXECUTE_READWRITE, &op);
    __atomic_store_n(at, want, __ATOMIC_SEQ_CST);
    VirtualProtect((void *)at, 8, op, &op); FlushInstructionCache(GetCurrentProcess(), (void *)at, 8);
    f107_nonoise_cur = on; printf("LBP3 F107: cloth wind noise %s%c", on ? "OFF (returns 0)" : "on (original)", 10);
}
/* lbp3: F107 WINDNOISE: cloth wind noise kept continuous. Verlet (spu.prx job 3) pushes every cloth vertex with
 * WindStrength * (1 - |n.w|) * (0.5 + 0.5 noise(Wind * position + time * WindFrequency * dir)), noise = 0x16cb720, a 3D gradient
 * noise that adds 4096 and truncates (vcvttss2si) to find its lattice cell, i.e. it is only valid for inputs above -4096.
 * In The Legend of Bunkum the wind is (-1, 0.237, 0) and the cloth sits at x ~ 33600, so the x input is ~ -33700: the cell is
 * the wrong one, the fade weights leave [0,1] and the noise jumps by up to +-8 at every unit (sampled: -5.13 .. +6.68, smooth
 * +-0.36 above -4096). The tie / coat / flags then get a random kick each step and never settle (also paused).
 * F107WIND (LBP3_F107_WINDNOISE, LIVEFILE F107WIND=): 1 (default) = an input below -4096 is moved up by a multiple of 8192
 * (exact in float) into the noise's valid range, so the wind field is the game's own noise, continuous (one seam per 8192 units);
 * inputs above -4096 are unchanged (bit-identical). 0 = the game's original noise, 2 = no wind noise (diagnostic). */
static volatile int f107_wind = 1; static unsigned char *f107_noise_tramp; static volatile LONG f107_wind_calls, f107_wind_wrapped; static int f107_wind_count; /* LBP3_F107_WINDSTATS=1 */
static inline float f107_wrap(float v) {
    const float a = v + 4096.0f;
    if (!(a < 0.0f)) return v;
    if (f107_wind_count) ++f107_wind_wrapped; /* (racy statistics only with LBP3_F107_WINDSTATS=1) */
    return v + ceilf(-a * (1.0f / 8192.0f)) * 8192.0f;
}
ABI float f107_noise_c(float x, float y, float z);
ABI float f107_noise_c(float x, float y, float z) {
    typedef float (ABI *NoiseFn)(float, float, float);
    const int m = f107_wind;
    if (f107_wind_count) ++f107_wind_calls;
    if (m == 2) return 0.0f;
    if (m == 1) { x = f107_wrap(x); y = f107_wrap(y); z = f107_wrap(z); }
    return ((NoiseFn)(void *)f107_noise_tramp)(x, y, z);
}
/* entry from the patched guest function: the guest noise only clobbers xmm0-14 / rax rcx rdx rsi rdi r8-r10, so xmm15 and r11 are kept */
__asm__(".text\n.globl f107_noise_entry\nf107_noise_entry:\n"
        "    push %r11\n    sub $16, %rsp\n    movups %xmm15, (%rsp)\n"
        "    call f107_noise_c\n"
        "    movups (%rsp), %xmm15\n    add $16, %rsp\n    pop %r11\n    ret\n");
extern void f107_noise_entry(void);
static void f104c_stats(void) {
    { /* lbp3: F107 */
        char t[512]; int n = 0;
        for (int i = 0; i < F107_NFPU && f107_fpu_v[i]; ++i) { n += snprintf(t + n, sizeof(t) - n, " mxcsr %04x cw %04x: %ld", f107_fpu_v[i] & 0xffff, f107_fpu_v[i] >> 16, (long)InterlockedExchange(&f107_fpu_n[i], 0)); }
        if (n) printf("F107 FPU at hooked job entry:%s%c", t, 10);
        if (f107_noise_tramp && f107_wind_count) printf("F107 WIND mode %d: noise calls %ld, inputs moved into range %ld%c", f107_wind, (long)InterlockedExchange(&f107_wind_calls, 0), (long)InterlockedExchange(&f107_wind_wrapped, 0), 10);
    }
    if (f104_cloth && (f104c_real || f104c_extra))
        printf("F104 CLOTHTICK: per 5 s: %u real chunk steps (%u with C two real frames back), %u extra chunks shown from the last real deformation, %u Spring results put back, %u layout misses, %u key collisions%c",
               f104c_real, f104c_c2, f104c_extra, f104c_nskip, f104c_miss, f104c_coll, 10);
    f104c_real = f104c_c2 = f104c_extra = f104c_nskip = f104c_miss = 0;
}
typedef uint64_t (ABI *F104JFn)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
#define F104J_HOOK(s) static ABI uint64_t f104j_hook##s(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5) { \
    F104JCall c; F104Chunk *ce = NULL; float *ae = NULL; \
    __asm__ volatile("stmxcsr %0\n\tfnstcw %1" : "=m"(c.mx), "=m"(c.cw)); f107_fpu_note(c.mx, c.cw); /* lbp3: F107 */ \
    F104Chunk *sp = f104j_idx[s] == 5 ? f104c_spring_pre() : NULL; \
    const int cx = f104j_idx[s] == 3 && f104c_verlet_pre(&ce, &ae); \
    f104j_pre(s, &c); const uint64_t r = ((F104JFn)(uintptr_t)f104j_tramp[s])(a0, a1, a2, a3, a4, a5); \
    if (cx) f104c_verlet_post(ce, ae); \
    if (sp) f104c_spring_post(sp); \
    f104j_post(s, &c, __builtin_return_address(0)); return r; }
F104J_HOOK(0) F104J_HOOK(1) F104J_HOOK(2) F104J_HOOK(3) F104J_HOOK(4) F104J_HOOK(5)
F104J_HOOK(6) F104J_HOOK(7) F104J_HOOK(8) F104J_HOOK(9) F104J_HOOK(10) F104J_HOOK(11)
static void *const f104j_hooks[F104J_MAX] = {(void *)f104j_hook0, (void *)f104j_hook1, (void *)f104j_hook2, (void *)f104j_hook3, (void *)f104j_hook4,
    (void *)f104j_hook5, (void *)f104j_hook6, (void *)f104j_hook7, (void *)f104j_hook8, (void *)f104j_hook9, (void *)f104j_hook10, (void *)f104j_hook11};
static ABI uint64_t lbp3_skinjob_hook(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5) {
    typedef uint64_t (ABI *Fn6)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
    if (!pf_job_dbg) return ((Fn6)(uintptr_t)pf_job_tramp)(a0, a1, a2, a3, a4, a5);
    const uint64_t ctx = ((uint64_t (ABI *)(void))SPUADDR(0x1680410))();
    const uint64_t ls = ((uint64_t (ABI *)(void))SPUADDR(0x1684440))();
    const uint64_t dp = RD64(RD64(ctx + 0x2a60) + 0x20);
    uint64_t d[14]; memcpy(d, (const void *)(uintptr_t)dp, sizeof(d));
    PfBuf b[PF_NSLOT]; uint64_t h0[PF_NSLOT], h1[PF_NSLOT];
    for (size_t k = 0; k < PF_NSLOT; ++k) {
        memset(&b[k], 0, sizeof(b[k]));
        ((void (ABI *)(void *, uint64_t, uint64_t, uint64_t, uint64_t))SPUADDR(0x1681ec0))(&b[k], 0, pf_slots[k][0], pf_slots[k][1], 0);
        const uint64_t a = pf_buf_addr(&b[k], ls);
        h0[k] = pf_job_dbg >= 2 && b[k].size && b[k].size < 0x40000 && mem_readable(a & ~7ull, b[k].size) ? pf_fnv((const unsigned char *)(uintptr_t)a, b[k].size) : 0;
    }
    if (pf_job_dump[0]) { /* LBP3_F49B_JOBDUMP=<file>: while <file>.on exists, each distinct slot-2.0 block once per run (binary) */
        static SRWLOCK lk = SRWLOCK_INIT; static FILE *f; static uint32_t run_pass = ~0u, run_x, nseen, last_chk; static uint64_t seen[256];
        AcquireSRWLockExclusive(&lk);
        if (last_chk != pose_pass) { char t[300]; snprintf(t, sizeof(t), "%s.on", pf_job_dump); pf_job_on = GetFileAttributesA(t) != INVALID_FILE_ATTRIBUTES; last_chk = pose_pass; }
        if (pf_job_on) {
            if (!f) f = fopen(pf_job_dump, "wb");
            if (run_pass != pose_pass || run_x != (uint32_t)in_extra_frame) { run_pass = pose_pass; run_x = in_extra_frame; nseen = 0; }
            const uint64_t ea = b[5].ptr, a = pf_buf_addr(&b[5], ls); uint32_t i = 0;
            while (i < nseen && seen[i] != b[0].ptr) ++i;
            if (f && i == nseen && nseen < 256 && b[5].size && b[5].size <= 0x4000 && mem_readable(a & ~7ull, b[5].size)) {
                seen[nseen++] = b[0].ptr;
                const uint32_t hd[4] = {pose_pass, (uint32_t)in_extra_frame, b[5].size, (uint32_t)(d[0] >> 32)};
                fwrite(hd, sizeof(hd), 1, f); fwrite(&ea, 8, 1, f); fwrite(&b[0].ptr, 8, 1, f); fwrite(d, sizeof(d), 1, f); fwrite((const void *)(uintptr_t)a, b[5].size, 1, f); fflush(f);
            }
        }
        ReleaseSRWLockExclusive(&lk);
    }
    const uint64_t r = ((Fn6)(uintptr_t)pf_job_tramp)(a0, a1, a2, a3, a4, a5);
    if (pf_job_dump[0] && pf_job_on && (d[0] >> 48) == pf_job_out_tag) { /* LBP3_F49B_JOBOUT=<hex tag>: the outputs (desc+0x10, 16 bytes per vertex) of that mesh */
        static SRWLOCK lk2 = SRWLOCK_INIT; static FILE *fo;
        AcquireSRWLockExclusive(&lk2);
        if (!fo) { char t[300]; snprintf(t, sizeof(t), "%s.out", pf_job_dump); fo = fopen(t, "wb"); }
        const uint32_t nv = (uint32_t)(d[0] & 0xffff);
        if (fo && nv && mem_readable(d[2], (size_t)nv * 16)) {
            const uint32_t hd[4] = {pose_pass, (uint32_t)in_extra_frame, nv, 0};
            fwrite(hd, sizeof(hd), 1, fo); fwrite(&b[0].ptr, 8, 1, fo); fwrite(&d[2], 8, 1, fo); fwrite((const void *)(uintptr_t)d[2], (size_t)nv * 16, 1, fo); fflush(fo);
        }
        ReleaseSRWLockExclusive(&lk2);
    }
    if (pf_job_dbg < 2 || (pf_job_dump[0] && !pf_job_on) || (f104j_on_file[0] && !f104j_on)) return r; /* lbp3: F104: LBP3_F104_JOBS_ON gates PFJOB too */
    for (size_t k = 0; k < PF_NSLOT; ++k) {
        const uint64_t a = pf_buf_addr(&b[k], ls);
        h1[k] = b[k].size && b[k].size < 0x40000 && mem_readable(a & ~7ull, b[k].size) ? pf_fnv((const unsigned char *)(uintptr_t)a, b[k].size) : 0;
    }
    static volatile LONG lines;
    if (InterlockedIncrement(&lines) < 400000) {
        char s[2048]; int n = snprintf(s, sizeof(s), "PFJOB pass %u x %d tid %lu ls %llx d", pose_pass, in_extra_frame, (unsigned long)GetCurrentThreadId(), (unsigned long long)ls);
        for (int i = 0; i < 14; ++i) n += snprintf(s + n, sizeof(s) - n, " %llx", (unsigned long long)d[i]);
        for (size_t k = 0; k < PF_NSLOT; ++k)
            n += snprintf(s + n, sizeof(s) - n, " | %d.%d %s%llx ea %llx sz %x h %08llx %08llx", pf_slots[k][0], pf_slots[k][1], b[k].direct ? "D" : "", (unsigned long long)pf_buf_addr(&b[k], ls),
                          (unsigned long long)b[k].ptr, b[k].size, (unsigned long long)(h0[k] & 0xffffffff), (unsigned long long)(h1[k] & 0xffffffff));
        printf("%s%c", s, 10);
    }
    return r;
}
/* lbp3: F49b PFBIS guard (diagnostics, no hardware watch): <dir>/guard "<hex addr>" -> PAGE_GUARD on that page at the next point A;
 * the first access (any thread) is recorded (rip, data address, registers, rbp chain) and printed as PFGUARD at the next pass. */
static volatile uintptr_t pg_page; static volatile LONG pg_hit; static CONTEXT pg_ctx; static uintptr_t pg_addr, pg_rw; static DWORD pg_tid;
static uint64_t pg_chain[8];
static volatile DWORD pg_step_tid; static uintptr_t pg_arm_page; static volatile LONG pg_reads;
static int pgx_n, pgx_rw[32], pgx_ph[32], pgx_x[32]; static uint64_t pgx_rip[32], pgx_ret[32]; static uint32_t pgx_pass[32], pgx_cnt[32]; static long pgx_total;
static LONG CALLBACK pg_veh(EXCEPTION_POINTERS *e) {
    const DWORD code = e->ExceptionRecord->ExceptionCode;
    if (code == STATUS_SINGLE_STEP && pg_step_tid == GetCurrentThreadId()) { /* re-arm after a read */
        pg_step_tid = 0;
        e->ContextRecord->EFlags &= ~0x100u;
        if (pg_hit == 0 && pg_arm_page) {
            MEMORY_BASIC_INFORMATION mbi; DWORD old;
            if (VirtualQuery((void *)pg_arm_page, &mbi, sizeof(mbi)) && mbi.State == MEM_COMMIT) { VirtualProtect((void *)pg_arm_page, 4096, mbi.Protect | PAGE_GUARD, &old); pg_page = pg_arm_page; }
        }
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (code != STATUS_GUARD_PAGE_VIOLATION || !pg_page) return EXCEPTION_CONTINUE_SEARCH;
    const uintptr_t a = (uintptr_t)e->ExceptionRecord->ExceptionInformation[1];
    if ((a & ~0xfffull) != pg_page) return EXCEPTION_CONTINUE_SEARCH;
    const uintptr_t rw = (uintptr_t)e->ExceptionRecord->ExceptionInformation[0];
    pg_page = 0;
    if (pg_want_write == 2) { /* lbp3 F49b round 3: exact 4-byte target, every access logged (distinct rips), page re-armed after each */
        if (a >= pg_target && a < pg_target + 4) {
            const uint64_t rip = e->ContextRecord->Rip; int k = 0;
            while (k < pgx_n && pgx_rip[k] != rip) ++k;
            if (k == pgx_n && pgx_n < 32) { pgx_rip[pgx_n] = rip; pgx_rw[pgx_n] = (int)rw; pgx_ret[pgx_n] = runtime_memory_is_readable((uintptr_t)e->ContextRecord->Rbp + 8, 8) ? RD64(e->ContextRecord->Rbp + 8) : 0; pgx_pass[pgx_n] = pose_pass; pgx_ph[pgx_n] = call_phase ? *call_phase : -1; pgx_x[pgx_n] = in_extra_frame; pgx_cnt[pgx_n++] = 0; }
            if (k < 32) ++pgx_cnt[k];
        }
        if (!pg_step_tid && pgx_total++ < 2000000) { pg_step_tid = GetCurrentThreadId(); e->ContextRecord->EFlags |= 0x100u; }
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (pg_want_write && rw == 0) { /* a read: step over it, then guard again */
        InterlockedIncrement(&pg_reads);
        if (!pg_step_tid) { pg_step_tid = GetCurrentThreadId(); e->ContextRecord->EFlags |= 0x100u; }
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (!InterlockedCompareExchange(&pg_hit, 1, 0)) {
        pg_ctx = *e->ContextRecord; pg_addr = a; pg_rw = rw; pg_tid = GetCurrentThreadId();
        uint64_t fp = pg_ctx.Rbp;
        for (int q = 0; q < 8; ++q) { if (fp < 0x10000 || !runtime_memory_is_readable((uintptr_t)fp, 16)) { pg_chain[q] = 0; continue; } pg_chain[q] = RD64(fp + 8); fp = RD64(fp); }
    }
    return EXCEPTION_CONTINUE_EXECUTION; /* the guard is gone after this exception: the access is retried and succeeds */
}
static void pg_report(void) {
    if (pg_want_write == 2 && pgx_n) {
        static uint32_t last; if (pose_pass - last < 60) return; last = pose_pass;
        for (int k = 0; k < pgx_n; ++k)
            printf("PFGX %llx: rip guest %llx %s ret %llx first pass %u phase %d extra %d count %u%c", (unsigned long long)pg_target, (unsigned long long)(pgx_rip[k] - (uintptr_t)g),
                   pgx_rw[k] ? "write" : "read", (unsigned long long)(pgx_ret[k] - (uintptr_t)g), pgx_pass[k], pgx_ph[k], pgx_x[k], pgx_cnt[k], 10);
        fflush(stdout);
        return;
    }
    if (pg_hit != 1) return;
    pg_hit = 2;
    const uintptr_t gb = (uintptr_t)g;
    printf("PFGUARD %u reads %ld tid %lu %s %llx rip %llx (guest %llx) rax %llx rbx %llx rcx %llx rdx %llx rsi %llx rdi %llx rbp %llx rsp %llx r8 %llx r9 %llx r10 %llx r11 %llx r12 %llx r13 %llx r14 %llx r15 %llx chain",
           pose_pass, (long)pg_reads, (unsigned long)pg_tid, pg_rw ? "write" : "read", (unsigned long long)pg_addr, (unsigned long long)pg_ctx.Rip, (unsigned long long)(pg_ctx.Rip - gb),
           (unsigned long long)pg_ctx.Rax, (unsigned long long)pg_ctx.Rbx, (unsigned long long)pg_ctx.Rcx, (unsigned long long)pg_ctx.Rdx, (unsigned long long)pg_ctx.Rsi,
           (unsigned long long)pg_ctx.Rdi, (unsigned long long)pg_ctx.Rbp, (unsigned long long)pg_ctx.Rsp, (unsigned long long)pg_ctx.R8, (unsigned long long)pg_ctx.R9,
           (unsigned long long)pg_ctx.R10, (unsigned long long)pg_ctx.R11, (unsigned long long)pg_ctx.R12, (unsigned long long)pg_ctx.R13, (unsigned long long)pg_ctx.R14,
           (unsigned long long)pg_ctx.R15);
    for (int q = 0; q < 8; ++q) printf(" %llx", (unsigned long long)(pg_chain[q] - gb));
    printf("%c", 10);
    fflush(stdout);
}
static void pg_arm(uintptr_t a) {
    static int veh;
    if (!veh) { AddVectoredExceptionHandler(1, pg_veh); veh = 1; }
    MEMORY_BASIC_INFORMATION mbi;
    if (!VirtualQuery((void *)a, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) { printf("PFGUARD %llx: not committed%c", (unsigned long long)a, 10); return; }
    pg_hit = 0; pg_page = a & ~0xfffull; pg_arm_page = pg_page; pg_reads = 0;
    DWORD old;
    if (!VirtualProtect((void *)pg_page, 4096, mbi.Protect | PAGE_GUARD, &old)) { printf("PFGUARD %llx: protect failed%c", (unsigned long long)a, 10); pg_page = 0; }
    else printf("PFGUARD armed %llx (prot %lx) at pass %u%c", (unsigned long long)a, (unsigned long)mbi.Protect, pose_pass, 10);
}

static uint64_t few_world; static int few_test = -1, few_mod; static uint32_t few_saved; /* F57 LBP3_60FPS_FEWTEST=1: frontend world frame +1 in the extra frame (diagnostic) */
static void findv_print(char tag);
static void reveal_real_restore(void);
static void reveal_extra_begin(void) {
    if (mt_rmod_n) reveal_real_restore(); /* F69: 0xbc16 not reached since the last real frame (safety) */
    mt_mod_n = 0; ++mt_extra_pass;
    podfold_extra_begin(); /* F49b */
    pf2_extra_begin(); /* F49b round 3 PODFOLD2 */
    pfh_extra_begin();
    pb_point_b(); /* F49b PFBIS diagnostics */
    findv_print('E');
    peek("Es");
    if (few_test && few_world && mem_readable(few_world + 0x9f4, 4)) { few_saved = RD32(few_world + 0x9f4); *(volatile uint32_t *)(uintptr_t)(few_world + 0x9f4) = few_saved + 1; few_mod = 1; }
}
/* end of the extra pass: the game's times again (bit-exact), where nothing else rewrote them */
static void reveal_extra_end(void) {
    if (few_mod) { few_mod = 0; if (RD32(few_world + 0x9f4) == few_saved + 1) *(volatile uint32_t *)(uintptr_t)(few_world + 0x9f4) = few_saved; }
    for (uint32_t k = 0; k < mt_mod_n; ++k)
        if (FLT(mt_mod[k].item + 0xcc) == mt_mod[k].set) FLT(mt_mod[k].item + 0xcc) = mt_mod[k].orig;
        else ++reveal_st.rewritten;
    mt_mod_n = 0;
    podfold_extra_end(); /* F49b */
    pf2_extra_end(); /* F49b round 3 PODFOLD2 */
    pfh_extra_end();
    pb_extra_end();
}
/* F69 REVEALDELAY: end of the real render stage (0xbc16): the game's times again, bit-exact, where ours are still there */
/* lbp3: F90 diagnostic LBP3_F90_MESHLOG=<trigger file>: when it exists, MESHD lines (every REVEALDELAY real-frame mesh time) for 16 passes */
static int f90_meshlog_left; static unsigned f90_meshlog_poll;
static void f90_meshlog_tick(void) {
    static const char *trig = (const char *)1;
    if (trig == (const char *)1) { trig = getenv("LBP3_F90_MESHLOG"); if (trig && !*trig) trig = NULL; }
    if (f90_meshlog_left > 0) --f90_meshlog_left;
    else if (trig && ++f90_meshlog_poll % 8 == 0 && DeleteFileA(trig)) { f90_meshlog_left = 16; printf("F90: MESHLOG on at %.1f%c", now_ms(), 10); }
}
static void reveal_real_restore(void) {
    f90_meshlog_tick();
    for (uint32_t k = 0; k < mt_rmod_n; ++k)
        if (FLT(mt_rmod[k].item + 0xcc) == mt_rmod[k].set) FLT(mt_rmod[k].item + 0xcc) = mt_rmod[k].orig;
        else ++reveal_st.rrewritten;
    mt_rmod_n = 0; ++mt_real_pass;
}
static ABI uint64_t lbp3_mesh_time_inner(uint64_t item, uint64_t b, uint64_t c, uint64_t d);
static struct { uint64_t item; float t; uint32_t pass; } pf_mt[4096]; /* F49b PODFOLDDBG=4: item time left by the last real call */
static ABI uint64_t lbp3_mesh_time_hook(uint64_t item, uint64_t b, uint64_t c, uint64_t d) {
    const Fn4 fn = (Fn4)GADDR(MESH_TIME_FN);
    if (!item) return fn(item, b, c, d);
    if (podfold_dbg == 4) {
        const size_t h = (size_t)((item >> 4) * 0x9E3779B97F4A7C15ull >> 52);
        static unsigned lines;
        if (in_extra_frame) {
            if (pf_mt[h].item == item && pf_mt[h].t != FLT(item + 0xcc) && lines++ < 50000)
                printf("PFMT %u item %llx mesh %llx t %.4f last real %.4f@%u rate %.4f c8 %.4f%c", pose_pass, (unsigned long long)item, (unsigned long long)RD64(item + 8),
                       FLT(item + 0xcc), pf_mt[h].t, pf_mt[h].pass, FLT(item + 0xc4), FLT(item + 0xc8), 10);
        } else {
            const uint64_t r = lbp3_mesh_time_inner(item, b, c, d);
            pf_mt[h].item = item; pf_mt[h].t = FLT(item + 0xcc); pf_mt[h].pass = pose_pass;
            return r;
        }
    }
    return lbp3_mesh_time_inner(item, b, c, d);
}
/* lbp3: F101 TEXFRAME (LBP3_60FPS_TEXFRAME=0 off, default on): the render item's clip time (+0xcc, getter 0x15f460's twin 0x15f710) has one
 * caller, 0x274edf in the material texture-parameter builder 0x274c50: frame = floor(t), blend = t - frame, for animated (flipbook) textures.
 * REVEALDELAY (F69) leaves the clip time between two whole frames in the real frame (t0 + dt/N) and, at N > 2, in the extra frames
 * (F94 delay segment). A clip whose rate and times are whole frames never shows a blend other than 0 at 30 fps; textures made for
 * that (the Legend of Bunkum purple beam behind the machine, F101, every other real frame dark at 60 / irregular at N > 2;
 * the Heroes cutscene lift beam, F90) show a state the game never draws. Here, and only for this texture frame, such a clip gets the
 * game's whole frame (the value REVEALDELAY put aside: real frame mt_rmod.orig, extra frame mt_mod.orig), as REVEALFX did for the
 * whole item; the item's time, meshes and everything else keep REVEALDELAY. Read-only: the game's memory is not written here.
 * lbp3: B4-PULLEY BLEND (LBP3_B4PULLEY_BLEND=0 off = F101 for every whole-frame clip, default on): listed clips keep REVEALDELAY's time here.
 * The Manglewood pulley card (Seth's teleport slot 3, right: two wheels and the toothed belt) is one flat card (item box 49..499 x -100..800,
 * z 4.7) with a flipbook clip (item +0xb8 key 0x8a706, +0xc2 0x9, rate 1 frame per pass, frame/blend through this getter). With the game's
 * whole frame in every present of a pass (TEXFRAME) it turned only into the real frames (30 Hz at any rate, B3-MANGLE tp3). On REVEALDELAY's
 * time (the delay scheme: real frame t0 + dt/N, extras on the delay segment to t0 + dt) the shader blends the two neighbouring wheel frames
 * (5.3 deg apart) in every present: it turns every present at the 30 fps speed. Not a rule for all clips: the Bunkum / Heroes beams (F101,
 * keys 0x18405 / 0x2b348, c2 0x19) are flipbooks whose in-between blend is a state the game never draws, and nothing on the CPU tells a
 * smooth-motion flipbook from a flashing one. LBP3_B4PULLEY_KEYS=<hex>,<hex>.. replaces the list (LBP3_B4PULLEY_TFLOG=1 lists the clips TEXFRAME holds). */
/* lbp3: B4-BLINK CLOCK (LBP3_B4BLINK_CLOCK=0/1, default 1): the material clock. 0x275d7b puts the render counter 0x1202b54 (+1 per
 * present) into the frame word of the texture-parameter block {float blend; u32 frame} that 0x275db2 hands the builder 0x274c50; for
 * materials without a clip of their own the builder keeps it, and their shaders get time = fmod(frame / 30, 10) (PS constant +0x18 of
 * ps ae03d910: the Manglewood bell glints, pink bokeh lights, the lit sign and the neon arrows blink from it). With the extra presents the
 * counter ran presents/30 times the 30 fps pace (B4CB: t followed 0x1202b54, not the 30 Hz mirror, in every present). Here the block
 * gets the 30 Hz mirror (one tick per pass, as the counter at 30 fps): the real frame m, an extra frame m - 1 + extra_t (blend), i.e.
 * the half step at N = 2. Materials whose builder path sets its own frame (clips, F101) overwrite it as before. */
enum { TEXCLK_CALL = 0x275db2, G_TEX_PARAMS = 0x274c50 };
static unsigned char *texclk_stub;
static ABI void lbp3_texclock_hook(uint64_t mat, uint64_t out, uint64_t item) {
    if (b4b_clock && mirror && out >= 0x10000) {
        const uint32_t m = *mirror;
        const uint32_t frame = in_extra_frame ? m - 1u : m;
        *(volatile float *)(uintptr_t)out = in_extra_frame ? extra_t : 0.0f;
        *(volatile uint32_t *)(uintptr_t)(out + 4) = (RD32(out + 4) & 0x80000000u) | (frame & 0x7fffffffu);
        ++b4b_clock_n;
    }
    ((void (ABI *)(uint64_t, uint64_t, uint64_t))GADDR(G_TEX_PARAMS))(mat, out, item);
}
static void b4p_tf_log(uint64_t item, char kind, float game_t) { /* lbp3: B4-PULLEY diagnostics LBP3_B4PULLEY_TFLOG=1: each item TEXFRAME acts on, once */
    static int on = -1; static uint64_t seen[256]; static int ns;
    if (on < 0) { const char *e = getenv("LBP3_B4PULLEY_TFLOG"); on = e && *e == '1'; }
    if (!on) return;
    for (int k = 0; k < ns; ++k) if (seen[k] == item) return;
    if (ns < 256) seen[ns++] = item;
    const uint64_t mesh = RD64(item + 8);
    printf("TFK %c item %llx mesh %llx b8 %x b4 %x c2 %x rate %g t %.3f game %.3f c8 %.3f f10 %x bc %x box %08x %08x %08x %08x %08x %08x %08x %08x mesh0 %08x %08x%c", kind,
           (unsigned long long)item, (unsigned long long)mesh, RD32(item + 0xb8), RD32(item + 0xb4), RD16(item + 0xc2), (double)FLT(item + 0xc4), (double)FLT(item + 0xcc), (double)game_t,
           (double)FLT(item + 0xc8), RD8(item + 0x10), RD8(item + 0xbc), RD32(item + 0x20), RD32(item + 0x24), RD32(item + 0x28), RD32(item + 0x2c), RD32(item + 0x30), RD32(item + 0x34),
           RD32(item + 0x38), RD32(item + 0x3c), mesh && mem_readable(mesh, 8) ? RD32(mesh) : 0, mesh && mem_readable(mesh, 8) ? RD32(mesh + 4) : 0, 10);
}
static ABI float lbp3_tex_frame_hook(uint64_t item) {
    const float t = FLT(item + 0xcc);
    ++tex_frame_calls;
    if (!tex_frame) return t;
    if (b4p_blend) { const uint32_t key = RD32(item + 0xb8); /* lbp3: B4-PULLEY BLEND: listed smooth-motion flipbooks keep REVEALDELAY's time */
        for (int k = 0; k < b4p_nkeys; ++k) if (key == b4p_keys[k]) { ++b4p_blend_n; return t; } }
    const float rate = FLT(item + 0xc4);
    if (!(rate != 0.0f && rate == floorf(rate))) return t;
    const size_t i = mt_slot(item);
    if (i == (size_t)-1 || mt_tab[i].item != item) return t;
    if (!in_extra_frame) {
        const uint32_t k = mt_tab[i].rmod_idx;
        if (mt_tab[i].rmod_pass == mt_real_pass && k < mt_rmod_n && mt_rmod[k].item == item && mt_rmod[k].set == t && mt_rmod[k].orig != t &&
            mt_rmod[k].orig == floorf(mt_rmod[k].orig) && mt_rmod[k].t0 == floorf(mt_rmod[k].t0)) { ++tex_frame_n; b4p_tf_log(item, 'R', mt_rmod[k].orig); return mt_rmod[k].orig; }
    } else {
        const uint32_t k = mt_tab[i].mod_idx;
        if (mt_tab[i].mod_pass == mt_extra_pass && k < mt_mod_n && mt_mod[k].item == item && mt_mod[k].set == t && mt_mod[k].orig != t &&
            mt_mod[k].orig == floorf(mt_mod[k].orig) && mt_tab[i].last_dt == floorf(mt_tab[i].last_dt)) { ++tex_frame_n; b4p_tf_log(item, 'E', mt_mod[k].orig); return mt_mod[k].orig; }
    }
    return t;
}
/* lbp3: F97 REVEALFX=3 (default: listed key and the beam card's box -100,..,-10; 2 = listed key only; 1 = F90's rule for every whole-frame clip, 0 = off): only these clips keep the game's frame in the real frame. F90's rule held 48-172 clip steps
 * per pass at 30 Hz to stop one strobe (the Heroes cutscene's lift beam, clip 0x2b348: its keys are made for whole frames). LBP3_60FPS_REVEALFX_KEYS=<hex>,<hex>.. replaces the list. */
static uint32_t rfx_keys[32] = {0x2b348}; static int rfx_nkeys = 1;
static int rfx_key_held(uint32_t key) { for (int k = 0; k < rfx_nkeys; ++k) if (rfx_keys[k] == key) return 1; return 0; }
static ABI uint64_t lbp3_mesh_time_inner(uint64_t item, uint64_t b, uint64_t c, uint64_t d) {
    const Fn4 fn = (Fn4)GADDR(MESH_TIME_FN);
    { /* lbp3: F90 diagnostic LBP3_F90_RVGROUP=<groups>,<passes>: items whose address hash falls in the group of this pass keep the
       * game's time in the real frame (no REVEALDELAY midpoint); the group changes every <passes> real passes (RVG lines) */
        static int rvg_n = -1, rvg_pp = 4; static uint32_t rvg_last = 0xffffffffu, rvg_mod = 1, rvg_res = 0;
        if (rvg_n < 0) { const char *e = getenv("LBP3_F90_RVGROUP"); rvg_n = 0; if (e && *e) { rvg_n = atoi(e); const char *c = strchr(e, ','); if (c) rvg_pp = atoi(c + 1); if (rvg_pp < 1) rvg_pp = 1; if (c && (c = strchr(c + 1, ','))) { rvg_mod = (uint32_t)atoi(c + 1); const char *c2 = strchr(c + 1, ','); if (c2) rvg_res = (uint32_t)atoi(c2 + 1); if (!rvg_mod) rvg_mod = 1; } } }
        if (rvg_n > 0 && !in_extra_frame) {
            const uint32_t g = (mt_real_pass / (uint32_t)rvg_pp) % (uint32_t)rvg_n;
            if (mt_real_pass != rvg_last) { rvg_last = mt_real_pass; if (mt_real_pass % (uint32_t)rvg_pp == 0) printf("RVG %u group %u at %.1f%c", mt_real_pass, g, now_ms(), 10); }
            uint32_t h = (uint32_t)((item >> 6) * 2654435761u) >> 16;
            static int ord_lo = -1, ord_hi = 0; static uint32_t ord_pass, ord_k;
            if (ord_lo < 0) { const char *o = getenv("LBP3_F90_RVORD"); ord_lo = 0; ord_hi = 0; if (o && *o) { ord_lo = atoi(o); const char *c = strchr(o, ','); ord_hi = c ? atoi(c + 1) : 0; } }
            if (ord_hi > ord_lo) { /* stable key: call order in this real pass; candidates lo..hi-1 split into rvg_n ranges */
                if (ord_pass != mt_real_pass) { ord_pass = mt_real_pass; ord_k = 0; }
                const int o = (int)ord_k++;
                if (o < ord_lo || o >= ord_hi) return fn(item, b, c, d); /* outside the candidates: the game's time */
                h = (uint32_t)((o - ord_lo) * rvg_n / (ord_hi - ord_lo)); rvg_mod = 1; rvg_res = 0;
                if (f90_meshlog_left > 0 && h == g) printf("RVO %u ord %d item %llx mesh %llx t %.4f%c", g, o, (unsigned long long)item, (unsigned long long)RD64(item + 0x8), FLT(item + 0xcc), 10);
                static uint64_t dumped[64]; static int ndumped;
                if (f90_meshlog_left > 0 && getenv("LBP3_F90_RVDUMP")) {
                    int seen = 0; for (int q = 0; q < ndumped; ++q) seen |= dumped[q] == item;
                    if (!seen && ndumped < 64 && mem_readable(item, 0x100) && mem_readable(RD64(item + 8), 0x100)) {
                        dumped[ndumped++] = item;
                        const uint64_t m = RD64(item + 8);
                        printf("RVDUMP ord %d item %llx:", o, (unsigned long long)item);
                        for (int q = 0; q < 0x100; q += 4) printf(" %08x", RD32(item + q));
                        printf("%cRVDUMP ord %d mesh %llx:", 10, o, (unsigned long long)m);
                        for (int q = 0; q < 0x100; q += 4) printf(" %08x", RD32(m + q));
                        printf("%c", 10);
                    }
                }
            }
            static int only = -1; if (only < 0) { const char *o = getenv("LBP3_F90_RVGONLY"); only = o && *o == '1'; }
            const int in_g = h % rvg_mod == rvg_res && (h / rvg_mod) % (uint32_t)rvg_n == g;
            if (only ? !in_g : in_g) {
                if (f90_meshlog_left > 0) printf("RVGX %u item %llx mesh %llx t %.4f rate %.4f%c", g, (unsigned long long)item, (unsigned long long)RD64(item + 0x8), FLT(item + 0xcc), FLT(item + 0xc4), 10);
                return fn(item, b, c, d);
            }
        }
    }
    if (!in_extra_frame && reveal_delay && pass_has_mid && hold_clocks && (hold_mask & 8)) {
        /* F69 REVEALDELAY, real frame of a pass with an extra frame: the game's call advances the time t -> t + dt as at 30 fps;
         * this frame then draws t + fe_real_t * dt (the midpoint) and the game's t + dt is put back at 0xbc16; the next extra
         * frame draws t + dt itself (T's rule). Every present shows a time the game reaches, so a clip the game stops (the intro
         * level's "A Game By" circles stop at 9.6 of a 1.2-per-pass clip) never shows a time past its end (REVEAL=1 drew 10.2
         * there: the growth went on a half step beyond the final size, then the real frame snapped back). */
        const size_t i = mt_slot(item);
        float t = FLT(item + 0xcc);
        int k = -1;
        { /* lbp3: F97 diagnostics LBP3_60FPS_TJUMP=1: mesh times something other than this call moved since the last real frame (script / logic driven clips) */
            static int tj = -1; if (tj < 0) { const char *e = getenv("LBP3_60FPS_TJUMP"); tj = e && *e == '1'; }
            if (tj) {
                static struct { uint64_t item; float now; uint32_t pass; } tab[4096]; static unsigned lines;
                const uint32_t h = (uint32_t)((item >> 5) * 2654435761u) & 4095;
                if (tab[h].item == item && tab[h].pass + 1 == mt_real_pass && fabsf(t - tab[h].now) > 1e-3f && fabsf(t - tab[h].now - FLT(item + 0xc4)) > 1e-3f && lines < 60000) { ++lines; const uint64_t m = RD64(item + 8);
                    printf("TJUMP %u item %llx mesh %llx h %x c2 %x t %.4f last %.4f rate %.4f c8 %.4f flags %x bc %x%c", mt_real_pass, (unsigned long long)item, (unsigned long long)m, m && mem_readable(m, 4) ? RD32(m) : 0, RD16(item + 0xc2), t, tab[h].now, FLT(item + 0xc4), FLT(item + 0xc8), RD8(item + 0x10), RD8(item + 0xbc), 10); }
                tab[h].item = item; tab[h].pass = mt_real_pass; tab[h].now = t; /* until the call below updates it */
                const uint64_t r0 = 0; (void)r0;
            }
        }
        if (i != (size_t)-1 && mt_tab[i].item == item && mt_tab[i].rmod_pass == mt_real_pass) { /* second call this pass: the game's value first */
            k = (int)mt_tab[i].rmod_idx;
            if (FLT(item + 0xcc) == mt_rmod[k].set) t = mt_rmod[k].orig, FLT(item + 0xcc) = t;
            else k = -1;
        }
        const uint64_t r = fn(item, b, c, d);
        const float now = FLT(item + 0xcc), t0 = k >= 0 ? mt_rmod[k].t0 : t, dt = now - t0;
        if (reveal_dbg == 3 && obj_pass >= reveal_dbg_pass0 && obj_pass < reveal_dbg_pass0 + 60 && (fabsf(now - t - FLT(item + 0xc4)) > 1e-3f || t == 0.0f))
            printf("MESHR %u item %llx mesh %llx t %.4f -> %.4f rate %.4f c8 %.4f k %d%c", obj_pass, (unsigned long long)item,
                   (unsigned long long)RD64(item + 0x8), t, now, FLT(item + 0xc4), FLT(item + 0xc8), k, 10);
        if (!(dt > 0.0f) || !(dt < 1e6f) || i == (size_t)-1 || (k < 0 && mt_rmod_n >= MT_CAP)) { /* no step: as the game drew it */
            const float frate = FLT(item + 0xc4);
            const float end = reveal_finish && dt == 0.0f && now > 0.0f && now < 64.0f && frate > 0.0f ? fin_cap(frate, now) : now;
            if (reveal_finish && dt == 0.0f && now > 0.0f && now < 64.0f && i != (size_t)-1 && mt_tab[i].item == item && (k >= 0 || mt_rmod_n < MT_CAP)) {
                const float rate = frate;
                float draw = now;
                if (mt_tab[i].stepped_rpass + 1 == mt_real_pass && !(mt_tab[i].fin_t > 0.0f)) { /* stopped right after a step */
                    if (end > now + 1e-3f && end <= now + rate * 1.0001f) { mt_tab[i].fin_t = end; mt_tab[i].fin_rpass = mt_real_pass; draw = now + fe_real_t * (end - now); }
                } else if (mt_tab[i].fin_t > now) draw = mt_tab[i].fin_t;
                if (draw != now) {
                    if (k < 0) { k = (int)mt_rmod_n++; mt_rmod[k].item = item; mt_rmod[k].t0 = now; mt_tab[i].rmod_pass = mt_real_pass; mt_tab[i].rmod_idx = (uint32_t)k; }
                    mt_rmod[k].orig = now; mt_rmod[k].set = draw;
                    FLT(item + 0xcc) = draw;
                    ++fin_used;
                    return r;
                }
            }
            if (k >= 0) mt_rmod[k].orig = mt_rmod[k].set = now;
            ++reveal_st.rstopped;
            return r;
        }
        if (reveal_fx && !(RD16(item + 0xc2) & 0x3c0) && FLT(item + 0xc4) == floorf(FLT(item + 0xc4)) && t0 == floorf(t0) && now == floorf(now) && (reveal_fx == 1 || (rfx_key_held(RD32(item + 0xb8)) && (reveal_fx == 2 || (RD32(item + 0x20) == 0xc2c80000u && RD32(item + 0x28) == 0xc1200000u))))) {
            /* lbp3: F88b round 2 REVEALFX (LBP3_60FPS_REVEALFX=1): frame-locked effect clips (whole-frame rate and times, item
             * +0xc2 without the 0x3c0 pass bits that shadow-casting geometry has: glows, beams, light shafts) are keyed per frame for
             * 30 Hz; the in-between time shows poses the game never draws. The Heroes cutscene's lift beam (25-frame loop, rate 1)
             * lit its light shafts at t + 0.5 in every other real frame (a 15 Hz purple strobe). Such an item keeps the game's time in
             * the real frame (both presents of the pass show it, as at 30 fps). Clips with a fractional rate (the intro's reveal
             * circles, 1.2 per pass) and normal geometry keep REVEALDELAY. */
            if (k >= 0) mt_rmod[k].orig = mt_rmod[k].set = now;
            ++reveal_fx_n;
            { /* lbp3: F94 round 3 diagnostics LBP3_60FPS_RFXLOG=1: which clips REVEALFX holds */
                static int on = -1; if (on < 0) { const char *e = getenv("LBP3_60FPS_RFXLOG"); on = e && *e ? atoi(e) : 0; } /* lbp3: F101: 2 = one RFXK line per clip kind (key, box, c2, rate), not per stamp */
                if (on) {
                    static struct { uint32_t head; uint16_t c2; float rate; float c8; unsigned n; } tab[256]; static int tn; static unsigned calls;
                    const uint64_t mesh = RD64(item + 8);
                    /* lbp3: F97: item +0xb8 looks like the clip's resource id: the same value for a clip in every run, unlike the mesh's words */
                    const uint32_t head = RD32(item + 0xb8) ^ (RD32(item + 0x20) << 3) ^ (RD32(item + 0x28) >> 7) ^ (on == 2 ? (RD32(item + 0x24) << 11) ^ (RD32(item + 0x38) >> 3) : RD32(item + 0xb4) << 19); (void)mesh; const uint16_t c2 = RD16(item + 0xc2); const float rate = FLT(item + 0xc4), c8 = FLT(item + 0xc8);
                    { static uint32_t seen[512]; static int ns; int z = 0; while (z < ns && seen[z] != head) ++z; if (z == ns && ns < 512) { seen[ns++] = head; printf("RFXK %x b8 %x b4 %x box %08x %08x %08x %08x c2 %x rate %g t %.1f%c", head, RD32(item + 0xb8), RD32(item + 0xb4), RD32(item + 0x20), RD32(item + 0x24), RD32(item + 0x28), RD32(item + 0x38), c2, (double)rate, (double)FLT(item + 0xcc), 10); } }
                    int q = 0; while (q < tn && !(tab[q].head == head && tab[q].c2 == c2 && tab[q].rate == rate && tab[q].c8 == c8)) ++q;
                    if (q == tn && tn < 256) { tab[tn].head = head; tab[tn].c2 = c2; tab[tn].rate = rate; tab[tn].c8 = c8; ++tn; }
                    if (q < 256) ++tab[q].n;
                    if (++calls >= 30000) { calls = 0; printf("RFX"); for (int j = 0; j < tn; ++j) { printf(" %x/%x/%g/%g:%u", tab[j].head, tab[j].c2, (double)tab[j].rate, (double)tab[j].c8, tab[j].n); tab[j].n = 0; } printf("%c", 10); }
                }
            }
            return r;
        }
        static float rv_bias = -1e9f; if (rv_bias == -1e9f) { const char *e = getenv("LBP3_F90_REVEALBIAS"); rv_bias = e && *e ? (float)atof(e) : 0.0f; }
        const float set = t0 + (fe_real_t + rv_bias) * dt; /* N-frame: real at t0 + (1/N) dt, extras j at t0 + ((j+1)/N) dt */
        if (f90_meshlog_left > 0)
            printf("MESHD %u item %llx mesh %llx t0 %.4f now %.4f set %.4f rate %.4f c8 %.4f k %d%c", obj_pass, (unsigned long long)item,
                   (unsigned long long)RD64(item + 0x8), t0, now, set, FLT(item + 0xc4), FLT(item + 0xc8), k, 10);
        FLT(item + 0xcc) = set;
        if (mt_tab[i].item != item) { mt_tab[i].item = item; mt_tab[i].pass = 0; mt_tab[i].mod_pass = 0; }
        mt_tab[i].stepped_rpass = mt_real_pass; mt_tab[i].fin_t = 0.0f; /* F69b */
        mt_tab[i].last_dt = dt; /* lbp3: F94 */
        if (k < 0) {
            k = (int)mt_rmod_n++;
            mt_rmod[k].item = item; mt_rmod[k].t0 = t0;
            mt_tab[i].rmod_pass = mt_real_pass; mt_tab[i].rmod_idx = (uint32_t)k;
        }
        mt_rmod[k].orig = now; mt_rmod[k].set = set;
        ++reveal_st.rused;
        return r;
    }
    if (!in_extra_frame) {
        if (reveal_dbg == 3 && obj_pass >= reveal_dbg_pass0 && obj_pass < reveal_dbg_pass0 + 40 && fabsf(FLT(item + 0xc4) - 1.0f) > 1e-3f) {
            const float t0 = FLT(item + 0xcc);
            const uint64_t r0 = fn(item, b, c, d);
            printf("MESHR %u item %llx t %.4f -> %.4f flags10 %02x bc %02x%c", obj_pass, (unsigned long long)item, t0, FLT(item + 0xcc), RD8(item + 0x10), RD8(item + 0xbc), 10);
            return r0;
        }
        if (reveal_dbg != 2) return fn(item, b, c, d);
        const float t = FLT(item + 0xcc), rate = FLT(item + 0xc4);
        const uint64_t r = fn(item, b, c, d);
        const float after = FLT(item + 0xcc);
        const size_t i = mt_slot(item);
        if (i != (size_t)-1) {
            if (mt_tab[i].item == item && reveal_dbg_lines < 300000 && fabsf(after - t - rate) > 1e-4f && after != t) {
                ++reveal_dbg_lines; /* F40 diagnostics: mesh times not stepped by their rate */
                printf("MESHT %.1f item %llx mesh %llx t %.4f -> %.4f (last real %.4f -> %.4f) rate %.4f c8 %.4f\n", now_ms(),
                       (unsigned long long)item, (unsigned long long)RD64(item + 0x8), t, after, mt_tab[i].before, mt_tab[i].after, rate,
                       FLT(item + 0xc8));
            }
            mt_tab[i].item = item; mt_tab[i].pass = obj_pass; mt_tab[i].before = t; mt_tab[i].after = after;
        }
        return r;
    }
    if (!hold_clocks || !(hold_mask & 8)) return fn(item, b, c, d);
    if (reveal_on && !reveal_delay) {
        const size_t i = mt_slot(item);
        float t = FLT(item + 0xcc);
        int k = -1;
        if (i != (size_t)-1 && mt_tab[i].item == item && mt_tab[i].mod_pass == mt_extra_pass) { /* second call: from t(n) again */
            k = (int)mt_tab[i].mod_idx;
            if (FLT(item + 0xcc) == mt_mod[k].set) t = mt_mod[k].orig, FLT(item + 0xcc) = t;
            else k = -1;
        }
        const uint64_t r = fn(item, b, c, d);
        const float dt = FLT(item + 0xcc) - t;
        if (!(dt > 0.0f) || !(dt < 1e6f) || mt_mod_n >= MT_CAP || i == (size_t)-1) { /* no step (or odd): the game's time as is */
            FLT(item + 0xcc) = t;
            if (k >= 0) mt_mod[k].set = t;
            ++reveal_st.fallback;
            return r;
        }
        if (reveal_dbg == 3 && obj_pass >= reveal_dbg_pass0 && obj_pass < reveal_dbg_pass0 + 40)
            printf("MESHE %u item %llx mesh %llx t %.4f dt %.4f rate %.4f c8 %.4f%c", obj_pass, (unsigned long long)item,
                   (unsigned long long)RD64(item + 0x8), t, dt, FLT(item + 0xc4), FLT(item + 0xc8), 10);
        if (item == reveal_skip_item) { FLT(item + 0xcc) = t; if (k >= 0) mt_mod[k].set = t; ++reveal_st.fallback; return r; }
        const float set = t + (1.0f - reveal_back) * dt; /* N-frame: t + (k/N) * dt */
        FLT(item + 0xcc) = set;
        if (k < 0) {
            if (mt_tab[i].item != item) { mt_tab[i].item = item; mt_tab[i].pass = 0; }
            k = (int)mt_mod_n++;
            mt_mod[k].item = item; mt_mod[k].orig = t;
            mt_tab[i].mod_pass = mt_extra_pass; mt_tab[i].mod_idx = (uint32_t)k;
        }
        mt_mod[k].set = set;
        ++reveal_st.used;
        if (fabsf(dt - FLT(item + 0xc4)) > 1e-4f) ++reveal_st.differs;
        ++held_stats.mesh;
        return r;
    }
    const float t = FLT(item + 0xcc), rate = FLT(item + 0xc4);
    FLT(item + 0xcc) = t - (1.0f - extra_t) * rate;
    const uint64_t r = fn(item, b, c, d);
    FLT(item + 0xcc) = t;
    ++held_stats.mesh;
    if (delay_t < 1.0f && reveal_delay && mt_mod_n < MT_CAP) { /* lbp3: F94: REVEALDELAY's segment: t0 + delay_t * dt, the game's t + dt back at the end of this extra pass */
        const size_t i = mt_slot(item);
        if (i != (size_t)-1 && mt_tab[i].item == item && mt_tab[i].stepped_rpass + 1 == mt_real_pass && mt_tab[i].last_dt > 0.0f && mt_tab[i].mod_pass != mt_extra_pass) {
            const uint32_t k = mt_mod_n++;
            const float set = t - (1.0f - delay_t) * mt_tab[i].last_dt;
            mt_mod[k].item = item; mt_mod[k].orig = t; mt_mod[k].set = set;
            mt_tab[i].mod_pass = mt_extra_pass; mt_tab[i].mod_idx = k;
            FLT(item + 0xcc) = set;
            return r;
        }
    }
    if (reveal_finish && reveal_delay && mt_mod_n < MT_CAP) { /* F69b: a stopped one-shot clip drawn on to its end (see fin_cap) */
        const size_t i = mt_slot(item);
        if (i != (size_t)-1 && mt_tab[i].item == item && mt_tab[i].fin_t > t && mt_tab[i].mod_pass != mt_extra_pass) {
            const uint32_t k = mt_mod_n++;
            /* lbp3: F96: the last step on the same segment as the others (N = 2: delay_t = 1, the whole step); at N = 5 it went .2 into R, .8 into E1 */
            const float fin = mt_tab[i].fin_rpass + 1 == mt_real_pass ? t + delay_t * (mt_tab[i].fin_t - t) : mt_tab[i].fin_t;
            mt_mod[k].item = item; mt_mod[k].orig = t; mt_mod[k].set = fin;
            mt_tab[i].mod_pass = mt_extra_pass; mt_tab[i].mod_idx = k;
            FLT(item + 0xcc) = fin;
        }
    }
    return r;
}
/* ---- creatures drawn by the real frame (the animation update 0x2f07a0 is hooked at the job thunk
 * 0x32e269 and at 0x40279/0x4033b) and LBP3_60FPS_BONEDUMP=<file>,<seconds>[,<presents>]:
 * raw dump of each creature's structures at consecutive presents (diagnostics, R12 section 16) ---- */
enum { G_ANIM_UPDATE = 0x2f07a0, ANIM_THUNK_CALL = 0x32e269, MAX_CREATURES = 256 };
static uint64_t creature_list[MAX_CREATURES];
static unsigned ncreatures;
static volatile long creature_lock;
typedef void (ABI *AnimFn)(uint64_t creature, int arg);
static void creature_note(uint64_t c) {
    while (__atomic_exchange_n(&creature_lock, 1, __ATOMIC_ACQUIRE)) {}
    unsigned i = 0;
    while (i < ncreatures && creature_list[i] != c) ++i;
    if (i == ncreatures && ncreatures < MAX_CREATURES) creature_list[ncreatures++] = c;
    __atomic_store_n(&creature_lock, 0, __ATOMIC_RELEASE);
}
static FILE *bonedump;
static int mem_readable(uint64_t a, size_t len);
/* lbp3: F94 delay journal. The UI60-scheme systems (gooey nodes, animated states, tails, components, spring states, frontend things, ...) put the
 * new state back at 0xbc16 and forget the previous one; with N > 2 the extra frames of the next pass must still walk the segment. Each
 * restore notes exactly the float words it just put back (so only whitelisted fields), with the guard the system itself uses (object
 * vtable or current-buffer word). In extra k: a word that still holds the new value bit-exactly and whose guard holds gets
 * lerp(prev, new, delay_t); after that extra's scene wait it goes back where it still holds ours. Nothing of this runs when N = 2. */
typedef struct { float *p; float prev, now, set; uint64_t guard_at, guard; } DjWord;
static DjWord *dj; static size_t dj_n, dj_cap; static int dj_on;
static unsigned dj_applied, dj_skipped;
static inline void dj_word(float *p, float prev, float now, uint64_t guard_at, uint64_t guard) {
    if (prev == now || !isfinite(prev) || !isfinite(now)) return;
    if (dj_n == dj_cap) {
        const size_t nc = dj_cap ? dj_cap * 2 : 4096;
        DjWord *nd = realloc(dj, nc * sizeof(*nd));
        if (!nd) return;
        dj = nd; dj_cap = nc;
    }
    DjWord *e = &dj[dj_n++];
    e->p = p; e->prev = prev; e->now = now; e->set = now; e->guard_at = guard_at; e->guard = guard;
}
static inline void dj_mat(void *m, const Mat16 *prev, const Mat16 *now, uint64_t guard_at, uint64_t guard) {
    for (int k = 0; k < 16; ++k) dj_word((float *)m + k, prev->m[k], now->m[k], guard_at, guard);
}
static void dj_apply(float t) {
    uint64_t page = 0; int page_ok = 0;
    for (size_t i = 0; i < dj_n; ++i) {
        DjWord *e = &dj[i];
        e->set = e->now;
        const uint64_t a = (uint64_t)(uintptr_t)e->p, pg = a >> 12;
        if (pg != page) { page = pg; page_ok = mem_readable(pg << 12, 0x1000); }
        if (!page_ok || (e->guard_at && (!mem_readable(e->guard_at, 8) || RD64(e->guard_at) != e->guard)) || memcmp(e->p, &e->now, 4)) { ++dj_skipped; continue; }
        e->set = e->prev + (e->now - e->prev) * t;
        *e->p = e->set;
        ++dj_applied;
    }
}
static void dj_restore(void) {
    for (size_t i = 0; i < dj_n; ++i) {
        DjWord *e = &dj[i];
        if (!memcmp(&e->set, &e->now, 4)) continue;
        if (!memcmp(e->p, &e->set, 4)) *e->p = e->now;
        e->set = e->now;
    }
}
/* ---- X: creature poses extrapolated half a step in the extra frame ----
 * T holds the pose in the extra frame (the animation update is skipped there), while the root (PPos) goes
 * halfway toward the next real frame (U): limbs move at 30 Hz on a body that moves at 60. Each creature's pose
 * object (creature+0x2e0: +0x2 bone count, +0x28 parent indices int32, -1 = root, parents before children,
 * +0x30 local bone matrices, +0x40 model-space matrices = local * model[parent], row vectors) is noted by every
 * real frame's animation update (0x2f07a0, hooked at the job thunk 0x32e269 and the two world-view calls, phase 2
 * only) and taken at the start of the next extra frame (= what the real frame drew). In the extra frame of pass n the pose drawn is extrapolated from the real poses of
 * passes n-2 and n-1 to t = 1.5 (halfway between pose n-1, shown by the last real frame, and pose n, which the
 * next real frame will show): per bone nlerp of the local rotation, lerp of translation and row scales (bases
 * with non-perpendicular rows: 16 floats linearly), then the model-space matrices are rebuilt from the locals.
 * A creature is held (pose n-1) when any bone turned more than pose_max_deg in one step or moved more than
 * pose_max_move (animation switch, snap), when its model matrices do not match local * parent (other layout),
 * or without two consecutive real poses. The real arrays are saved before and restored bit-exactly after the
 * extra pass (before the real RenderPrep). LBP3_60FPS_POSE=0/1 A/B (X default 1),
 * LBP3_60FPS_POSE_T=<t> (extrapolation, default 1.5; 1 = held), LBP3_60FPS_POSE_TEST=1/2 (diagnostics:
 * extra frame draws every bone at the root, in the model array / in the local array; in the Pod 2 changes the
 * extra frames, 1 does not: the draw follows the local matrices). */
enum { POSE_OFF = 0x2e0, POSE_N = 0x2, POSE_PARENTS = 0x28, POSE_LOCAL = 0x30, POSE_MODEL = 0x40, POSE_MAX_BONES = 128,
       MAX_POSES = 256, CREATURE_THING = 0x290 };
typedef struct {
    uint64_t creature, local_ptr, model_ptr, parents_ptr, ppos;
    uint32_t n, newest, pass[2], applied_pass, seen_pass, conform, saved, pred_pass, announced;
    int outcome; float sw_deg, sw_move; int sw_bone; /* LAYERDBG: last extra frame's pose result (1 extrapolated, 2 switch, 3 history, 4 layout) */
    Mat16 *hist[2], *applied, *save_local, *save_model;
    /* POSEDELAY (F38): the real frames' own poses (locals/model as the game computed them, before any write) of the
     * last two passes, the arrays the real frame drew (blend) and the game's arrays saved for the 0xbc16 restore */
    Mat16 *dl[2], *dm[2], *dout_l, *dout_m, *dsave_l, *dsave_m;
    uint32_t dpass[2], dnew, dsaved, dsaved_pass;
    uint32_t mid_pass, root_pass; float root[3]; /* POSEMID (F57): last real pass blended on the delay scheme; root B position per real pass */
} PoseEntry;
static PoseEntry poses[MAX_POSES];
static unsigned nposes;
static volatile long pose_lock;
static int pose_interp;             /* X: extrapolate the poses in the extra frame */
static int pose_track;              /* T and later: creatures noted per real frame (pose history, root check) */
static int pose_test;               /* LBP3_60FPS_POSE_TEST */
static float pose_t = 1.5f, pose_max_deg = 60.0f, pose_max_move = 30.0f;
static int pose_delay_extra(PoseEntry *e, Mat16 *loc, Mat16 *mod); /* lbp3: F94 */
static int pose_root_dbg;           /* LBP3_60FPS_POSE_ROOTDBG=1: log creature roots off the midpoint */
static FILE *pose_log;              /* LBP3_60FPS_POSE_LOG=<file>: per-bone pose steps and midpoint errors (diagnostics) */
static uint32_t pose_pass = 1;      /* ++ at every RenderPrep (main loop pass) */
/* POSEDELAY (F38): pose_delay 1 = written after the animation batch of #8 (0x19dbaf), 2 = at the scene draw (0xba2f); state with pass_delay */
static struct {
    unsigned extrapolated, held_switch, held_history, held_layout, frames, records;
    double step_deg, step_n, offset_deg, offset_max_deg, offset_n;      /* real step per bone; applied vs held */
    double mid_held_deg, mid_ext_deg, mid_held_move, mid_ext_move, mid_n; /* vs the true midpoint (next real pose) */
    double root_err[2], root_step[2], root_abs[2], root_abs_max[2]; unsigned root_n[2], root_abs_n[2]; /* creature PPos: predicted (player) / not */
} pst;
static void pose_lock_take(void) { while (__atomic_exchange_n(&pose_lock, 1, __ATOMIC_ACQUIRE)) {} }
static void pose_lock_give(void) { __atomic_store_n(&pose_lock, 0, __ATOMIC_RELEASE); }
static void mat_mul_rows(const Mat16 *a, const Mat16 *b, Mat16 *out) { /* out = a * b (row vectors) */
    Mat16 r;
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            r.m[i * 4 + j] = a->m[i * 4] * b->m[j] + a->m[i * 4 + 1] * b->m[4 + j] + a->m[i * 4 + 2] * b->m[8 + j] +
                             a->m[i * 4 + 3] * b->m[12 + j];
    *out = r;
}
/* rotation angle between the bases of two matrices, degrees; -1 if either is not a rotation */
static float basis_angle_deg(const Mat16 *a, const Mat16 *b) {
    float ra[3][3], rb[3][3], sa[3], sb[3];
    if (!axes(a, ra, sa) || !axes(b, rb, sb)) return -1.0f;
    const Quat qa = quat_from_rows(ra), qb = quat_from_rows(rb);
    float d = fabsf(qa.x * qb.x + qa.y * qb.y + qa.z * qb.z + qa.w * qb.w) /
              (sqrtf(qa.x * qa.x + qa.y * qa.y + qa.z * qa.z + qa.w * qa.w) * sqrtf(qb.x * qb.x + qb.y * qb.y + qb.z * qb.z + qb.w * qb.w));
    if (d > 1.0f) d = 1.0f;
    return 2.0f * acosf(d) * 57.29578f;
}
static float pos_dist(const Mat16 *a, const Mat16 *b) {
    const float d[3] = {a->m[12] - b->m[12], a->m[13] - b->m[13], a->m[14] - b->m[14]};
    return len3(d);
}
static int pose_parents(const PoseEntry *e, int32_t *par) {
    memcpy(par, (const void *)(uintptr_t)e->parents_ptr, 4u * e->n);
    for (uint32_t i = 0; i < e->n; ++i) if (par[i] >= (int32_t)i) return 0; /* parents first */
    return 1;
}
/* model-space matrices from locals (row vectors: model = local * model[parent]) */
static void pose_build_model(uint32_t n, const int32_t *par, const Mat16 *local, Mat16 *model) {
    for (uint32_t i = 0; i < n; ++i) {
        if (par[i] < 0) model[i] = local[i];
        else mat_mul_rows(&local[i], &model[par[i]], &model[i]);
    }
}
static PoseEntry *pose_find(uint64_t c) {
    for (unsigned i = 0; i < nposes; ++i) if (poses[i].creature == c) return &poses[i];
    return NULL;
}
static void pose_free(PoseEntry *e) {
    free(e->hist[0]); free(e->hist[1]); free(e->applied); free(e->save_local); free(e->save_model);
    free(e->dl[0]); free(e->dl[1]); free(e->dm[0]); free(e->dm[1]); free(e->dout_l); free(e->dout_m); free(e->dsave_l); free(e->dsave_m);
    memset(e, 0, sizeof(*e));
}
/* after a real frame's animation update of creature c (any thread): remember that it was animated in this pass;
 * its pose is taken at the start of the next extra frame (what the real frame drew, after any later fix-ups) */
static void pose_note(uint64_t c) {
    const uint64_t P = c + POSE_OFF;
    const uint32_t n = RD8(P + POSE_N);
    const uint64_t lp = RD64(P + POSE_LOCAL), mp = RD64(P + POSE_MODEL), pp = RD64(P + POSE_PARENTS);
    if (!n || n > POSE_MAX_BONES || !lp || !mp || !pp) return;
    pose_lock_take();
    PoseEntry *e = pose_find(c);
    if (e && (e->n != n || e->local_ptr != lp || e->model_ptr != mp || e->parents_ptr != pp)) pose_free(e), e = NULL;
    if (!e) {
        for (unsigned i = 0; i < nposes; ++i) if (!poses[i].creature) { e = &poses[i]; break; }
        if (!e && nposes < MAX_POSES) e = &poses[nposes++];
        if (!e) { pose_lock_give(); return; }
        const size_t bytes = sizeof(Mat16) * n;
        e->creature = c; e->n = n; e->local_ptr = lp; e->model_ptr = mp; e->parents_ptr = pp;
        e->hist[0] = malloc(bytes); e->hist[1] = malloc(bytes); e->applied = malloc(bytes);
        e->save_local = malloc(bytes); e->save_model = malloc(bytes);
        e->dl[0] = malloc(bytes); e->dl[1] = malloc(bytes); e->dm[0] = malloc(bytes); e->dm[1] = malloc(bytes);
        e->dout_l = malloc(bytes); e->dout_m = malloc(bytes); e->dsave_l = malloc(bytes); e->dsave_m = malloc(bytes);
        if (!e->hist[0] || !e->hist[1] || !e->applied || !e->save_local || !e->save_model || !e->dl[0] || !e->dl[1] || !e->dm[0] ||
            !e->dm[1] || !e->dout_l || !e->dout_m || !e->dsave_l || !e->dsave_m) pose_free(e), e = NULL;
    }
    if (e) e->seen_pass = pose_pass;
    pose_lock_give();
}
/* start of the extra frame: the pose the last real frame drew becomes the newest history entry */
static void pose_snapshot(PoseEntry *e, const Mat16 *loc, const Mat16 *mod) {
    const uint32_t n = e->n, p = e->seen_pass; /* = pose_pass - 1 */
    if (e->pass[e->newest] == p) return;
    /* the extra frame of pass p drew `applied` between the poses of p-1 and p: against their true midpoint */
    if (e->applied_pass == p && e->pass[e->newest] + 1 == p) {
        const Mat16 *held = e->hist[e->newest];
        for (uint32_t i = 0; i < n; ++i) {
            Mat16 mid;
            if (!matrix_mid(&held[i], &loc[i], 0.5f, 1e9f, -1.0f, &mid)) continue;
            const float ah = basis_angle_deg(&held[i], &mid), ae = basis_angle_deg(&e->applied[i], &mid);
            if (ah < 0 || ae < 0) continue;
            pst.mid_held_deg += ah; pst.mid_ext_deg += ae;
            pst.mid_held_move += pos_dist(&held[i], &mid); pst.mid_ext_move += pos_dist(&e->applied[i], &mid);
            pst.mid_n += 1;
            if (pose_log) /* pass, creature, bone, turn p-2 -> p-1, turn p-1 -> p, held and drawn vs the midpoint (deg) */
                fprintf(pose_log, "%u %llx %u %.3f %.3f %.3f %.3f\n", p, (unsigned long long)e->creature, i,
                        e->pass[e->newest ^ 1] + 2 == p ? basis_angle_deg(&e->hist[e->newest ^ 1][i], &held[i]) : -1.0f,
                        basis_angle_deg(&held[i], &loc[i]), ah, ae);
        }
    }
    const uint32_t slot = e->newest ^ 1;
    memcpy(e->hist[slot], loc, sizeof(Mat16) * n);
    e->pass[slot] = p;
    e->newest = slot;
    /* layout check: model == local * model[parent] (else this creature is never extrapolated) */
    int32_t par[POSE_MAX_BONES];
    Mat16 model[POSE_MAX_BONES];
    float err = 1e9f;
    if (pose_parents(e, par)) {
        pose_build_model(n, par, loc, model);
        err = 0;
        for (uint32_t i = 0; i < n; ++i)
            for (int k = 0; k < 16; ++k) {
                const float d = fabsf(model[i].m[k] - mod[i].m[k]) / (1.0f + fabsf(mod[i].m[k]));
                if (d > err) err = d;
            }
    }
    e->conform = err < 1e-3f;
    ++pst.records;
}
/* extra frame, after its RenderPrep: draw each creature's pose extrapolated half a step (saved for the restore) */
static void pose_apply(int extrapolate) {
    pose_lock_take();
    ++pst.frames;
    for (unsigned k = 0; k < nposes; ++k) {
        PoseEntry *e = &poses[k];
        e->saved = 0;
        if (!e->creature) continue;
        if (e->seen_pass + 120 < pose_pass) { pose_free(e); continue; } /* stale: not animated for 4 s */
        const uint64_t P = e->creature + POSE_OFF;
        /* the creature may have been destroyed: the pose must still be its own */
        if (!mem_readable(P, 0x48) || RD8(P + POSE_N) != e->n || RD64(P + POSE_LOCAL) != e->local_ptr ||
            RD64(P + POSE_MODEL) != e->model_ptr || RD64(P + POSE_PARENTS) != e->parents_ptr) { pose_free(e); continue; }
        e->outcome = 0;
        if (e->seen_pass + 1 != pose_pass) continue; /* not animated by the last real frame */
        if (!e->ppos || (pose_pass & 31) == (k & 31)) { /* root PPos (root check), refreshed now and then */
            const uint64_t thing = RD64(e->creature + CREATURE_THING);
            e->ppos = thing && mem_readable(thing, 0x48) ? RD64(thing + 0x40) : 0;
            static unsigned announced;
            if (!e->announced && e->ppos && announced++ < 64) {
                e->announced = 1;
                const float *w = (const float *)(uintptr_t)(e->ppos + PPOS_WORLD_B + 48);
                printf("LBP3 60fps: X: creature %llx (%u bones) at %.0f %.0f %.0f\n", (unsigned long long)e->creature, e->n, w[0], w[1], w[2]);
            }
        }
        if (!extrapolate) continue;
        {   /* still alive: its thing's PPos is in this pass's world list (objects_interpolate just visited it), so
             * the pose arrays are not memory a destroyed creature (death, respawn, removed sackbot) left behind */
            const uint64_t thing = RD64(e->creature + CREATURE_THING);
            const PrevPos *pp = e->ppos ? prev_find(e->ppos) : NULL;
            if (!thing || !mem_readable(thing, 0x48) || RD64(thing + 0x40) != e->ppos || !pp || pp->mid_pass != obj_pass) {
                e->ppos = 0;
                ++pst.held_history;
                continue;
            }
        }
        const uint32_t n = e->n;
        Mat16 *loc = (Mat16 *)(uintptr_t)e->local_ptr, *mod = (Mat16 *)(uintptr_t)e->model_ptr;
        if (pose_mid && e->mid_pass && e->mid_pass + 1 == pose_pass) { /* POSEMID: the last real frame drew this pose halfway */
            pose_snapshot(e, loc, mod);
            e->outcome = 5;
            ++pose_mid_extra;
            if (delay_t < 1.0f) pose_delay_extra(e, loc, mod);
            continue;
        }
        if (pose_delay) { /* POSEDELAY: the root is shown at the last real frame's state (PLAYERFIX), so the pose is too:
                           * the arrays already hold the last real frame's own pose (restored at 0xbc16), nothing to write */
            const PrevPos *pp = prev_find(e->ppos);
            if (pp && pp->delayed_pass == obj_pass && pp->pred_pass + PFX_STICKY > obj_pass) {
                pose_snapshot(e, loc, mod);
                e->outcome = 5;
                ++pdl.extra_delayed;
                if (delay_t < 1.0f) pose_delay_extra(e, loc, mod);
                continue;
            }
        }
        pose_snapshot(e, loc, mod);
        const Mat16 *b = e->hist[e->newest], *a = e->hist[e->newest ^ 1];
        int32_t par[POSE_MAX_BONES];
        if (!e->conform || !pose_parents(e, par)) { ++pst.held_layout; e->outcome = 4; continue; }
        Mat16 out[POSE_MAX_BONES], model[POSE_MAX_BONES];
        if (pose_test) {
            memcpy(e->save_local, loc, sizeof(Mat16) * n);
            memcpy(e->save_model, mod, sizeof(Mat16) * n);
            e->saved = 1;
            for (uint32_t i = 1; i < n; ++i) {
                if (pose_test == 1) mod[i] = mod[0];
                else { loc[i] = loc[0]; for (int j = 12; j < 15; ++j) loc[i].m[j] = 0; }
            }
            ++pst.extrapolated;
            continue;
        }
        if (e->pass[e->newest ^ 1] + 1 != e->pass[e->newest]) { ++pst.held_history; e->outcome = 3; continue; }
        int ok = 1;
        double step = 0;
        for (uint32_t i = 0; i < n && ok; ++i) {
            const float ang = basis_angle_deg(&a[i], &b[i]);
            if (ang > pose_max_deg || pos_dist(&a[i], &b[i]) > pose_max_move) { ok = 0; e->sw_deg = ang; e->sw_move = pos_dist(&a[i], &b[i]); e->sw_bone = (int)i; break; }
            if (ang > 0) step += ang;
            if (!matrix_mid(&a[i], &b[i], 1.0f + (pose_t - 1.0f) * extra_t * 2.0f, 1e9f, -1.0f, &out[i])) ok = 0;
        }
        if (!ok) { ++pst.held_switch; e->outcome = 2; continue; }
        pst.step_deg += step; pst.step_n += n;
        memcpy(e->save_local, loc, sizeof(Mat16) * n);
        memcpy(e->save_model, mod, sizeof(Mat16) * n);
        e->saved = 1;
        pose_build_model(n, par, out, model);
        for (uint32_t i = 0; i < n; ++i) {
            const float ang = basis_angle_deg(&b[i], &out[i]);
            if (ang >= 0) { pst.offset_deg += ang; pst.offset_n += 1; if (ang > pst.offset_max_deg) pst.offset_max_deg = ang; }
        }
        memcpy(loc, out, sizeof(Mat16) * n);
        memcpy(mod, model, sizeof(Mat16) * n);
        memcpy(e->applied, out, sizeof(Mat16) * n);
        e->applied_pass = pose_pass;
        e->outcome = 1;
        ++pst.extrapolated;
    }
    pose_lock_give();
}
static void pose_restore(void) {
    pose_lock_take();
    for (unsigned k = 0; k < nposes; ++k) {
        PoseEntry *e = &poses[k];
        if (!e->creature || !e->saved) continue;
        memcpy((void *)(uintptr_t)e->local_ptr, e->save_local, sizeof(Mat16) * e->n);
        memcpy((void *)(uintptr_t)e->model_ptr, e->save_model, sizeof(Mat16) * e->n);
        e->saved = 0;
    }
    pose_lock_give();
}
/* ---- POSEDELAY (F38): the delayed player's pose on the root's delay scheme (PLAYERFIX, F32) ----
 * PLAYERFIX shows the predicted player's root half a step late (real frame lerp(P(n-1), P(n), fe_real_t), next extra
 * frame P(n)), but X drew his pose at Pi(n) in the real frame and extrapolated to Pi(n+1/2) in the extra frame: limbs half
 * a step ahead of the body in both frames (feet float on landing, dip on take-off, slide on stop/start) and an
 * alternating extrapolation error (work\proposals\sackboy_timing_audit.md, sackboy_measurements.md). Now, for every
 * creature whose root PLAYERFIX delayed in this real frame:
 *  - real frame, after the animation batch of #8 (0x19dbaf -> 0x32e280, all SackboyAnimFibre jobs waited; POSEDELAY=2: at
 *    the scene draw call 0xba2f instead): the game's arrays are recorded (dl/dm of this pass), saved (dsave) and replaced
 *    by lerp(pose of the last real frame, this one, fe_real_t) per bone local (matrix_mid: nlerp + scale lerp, skewed
 *    bases linearly), the model-space array rebuilt from the blended locals (model = local * model[parent]);
 *  - 0xbc16 (lbp3_end_stage_hook, after the scene threads are done): the game's arrays back, bit-exact, unless something
 *    rewrote them meanwhile (counted);
 *  - a 0x2f07a0 call of the same creature later in the real frame (0x40279/0x4033b inside #12) first sees the game's
 *    arrays again and its result is blended and written the same way (lbp3_anim_hook);
 *  - extra frame: nothing written (pose_apply skips the X extrapolation): the arrays hold the last real frame's pose.
 * Held at the game's pose (as at 30 fps) without the last pass's pose, on a layout mismatch, or when a bone turned more
 * than pdl_max_deg / moved more than pdl_max_move in one step (snap). Other creatures (sackbots) keep X.
 * LBP3_60FPS_POSEDELAY=0/1/2 (default 1 in mode 23 with PLAYERFIX), _POSEDELAY_MAXDEG (150), _POSEDELAY_MAXMOVE (60),
 * _POSEDELAY_TEST=1 (Step 0 of the audit: the delayed creatures' locals collapsed to the root at the write point in the real
 * frame; the image must change if the draw follows what is written there). */
/* only for creatures the game animated in this pass (seen_pass == pose_pass): no mem_readable (VirtualQuery costs about
 * 0.1 ms per call in this process, F38 note) */
static int pose_entry_live(const PoseEntry *e) {
    const uint64_t P = e->creature + POSE_OFF;
    return e->seen_pass == pose_pass && RD8(P + POSE_N) == e->n && RD64(P + POSE_LOCAL) == e->local_ptr &&
           RD64(P + POSE_MODEL) == e->model_ptr && RD64(P + POSE_PARENTS) == e->parents_ptr;
}
/* record the game's arrays as this pass's pose (overwrites an earlier record of the same pass) */
static void pose_delay_record(PoseEntry *e, const Mat16 *loc, const Mat16 *mod) {
    if (e->dpass[e->dnew] != pose_pass) e->dnew ^= 1;
    memcpy(e->dl[e->dnew], loc, sizeof(Mat16) * e->n);
    memcpy(e->dm[e->dnew], mod, sizeof(Mat16) * e->n);
    e->dpass[e->dnew] = pose_pass;
}
/* blend the last real pose and this pass's (both recorded) into the live arrays; 1 = written (saved in dsave) */
static int pose_delay_blend(PoseEntry *e, Mat16 *loc, Mat16 *mod) {
    const uint32_t n = e->n, nw = e->dnew, od = nw ^ 1;
    if (e->dpass[od] + 1 != e->dpass[nw]) { ++pdl.no_history; return 0; }
    int32_t par[POSE_MAX_BONES];
    Mat16 out[POSE_MAX_BONES], model[POSE_MAX_BONES];
    if (!pose_parents(e, par)) { ++pdl.layout; return 0; }
    { /* layout: the game's model array is local * model[parent] (else this creature's arrays mean something else) */
        pose_build_model(n, par, e->dl[nw], model);
        for (uint32_t i = 0; i < n; ++i)
            for (int k = 0; k < 16; ++k)
                if (fabsf(model[i].m[k] - e->dm[nw][i].m[k]) / (1.0f + fabsf(e->dm[nw][i].m[k])) > 1e-3f) { ++pdl.layout; return 0; }
    }
    const Mat16 *a = e->dl[od], *b = e->dl[nw];
    if (pose_delay_test) {
        for (uint32_t i = 0; i < n; ++i) { out[i] = b[0]; if (i) for (int j = 12; j < 15; ++j) out[i].m[j] = 0; }
    } else {
        for (uint32_t i = 0; i < n; ++i) {
            const float ang = basis_angle_deg(&a[i], &b[i]);
            if (ang > pdl_max_deg || pos_dist(&a[i], &b[i]) > pdl_max_move) { ++pdl.cut; return 0; }
            if (!matrix_mid(&a[i], &b[i], fe_real_t, 1e9f, -1.0f, &out[i])) { ++pdl.cut; return 0; }
        }
    }
    pose_build_model(n, par, out, model);
    if (!e->dsaved) { memcpy(e->dsave_l, loc, sizeof(Mat16) * n); memcpy(e->dsave_m, mod, sizeof(Mat16) * n); }
    memcpy(loc, out, sizeof(Mat16) * n);
    memcpy(mod, model, sizeof(Mat16) * n);
    memcpy(e->dout_l, out, sizeof(Mat16) * n);
    memcpy(e->dout_m, model, sizeof(Mat16) * n);
    e->dsaved = 1;
    e->dsaved_pass = pose_pass;
    return 1;
}
/* lbp3: F94: extra frame, a creature on the delay scheme: the segment of the last real frame at delay_t (the arrays hold the new pose; pose_restore puts them back) */
static int pose_delay_extra(PoseEntry *e, Mat16 *loc, Mat16 *mod) {
    const uint32_t n = e->n, nw = e->dnew, od = nw ^ 1;
    if (e->dpass[nw] + 1 != pose_pass || e->dpass[od] + 1 != e->dpass[nw]) return 0;
    int32_t par[POSE_MAX_BONES];
    Mat16 out[POSE_MAX_BONES], model[POSE_MAX_BONES];
    if (!pose_parents(e, par)) return 0;
    const Mat16 *a = e->dl[od], *b = e->dl[nw];
    for (uint32_t i = 0; i < n; ++i) {
        if (basis_angle_deg(&a[i], &b[i]) > pdl_max_deg || pos_dist(&a[i], &b[i]) > pdl_max_move) return 0;
        if (!matrix_mid(&a[i], &b[i], delay_t, 1e9f, -1.0f, &out[i])) return 0;
    }
    pose_build_model(n, par, out, model);
    memcpy(e->save_local, loc, sizeof(Mat16) * n);
    memcpy(e->save_model, mod, sizeof(Mat16) * n);
    e->saved = 1;
    memcpy(loc, out, sizeof(Mat16) * n);
    memcpy(mod, model, sizeof(Mat16) * n);
    return 1;
}
/* the creature's root PPos was shown halfway by PLAYERFIX in this real frame */
static int pose_root_delayed_now(PoseEntry *e) {
    const uint64_t thing = RD64(e->creature + CREATURE_THING);
    e->ppos = thing ? RD64(thing + 0x40) : 0; /* the thing of a creature animated in this pass */
    const PrevPos *pp = e->ppos ? prev_find(e->ppos) : NULL;
    return pp && pp->pass == obj_pass && pp->delayed_pass == obj_pass;
}
/* real frame, main thread, after the animation batch (POSEDELAY=1) or before the scene draw (2) */
static void pose_delay_real(void) {
    pose_lock_take();
    for (unsigned k = 0; k < nposes; ++k) {
        PoseEntry *e = &poses[k];
        if (!e->creature || e->seen_pass != pose_pass || e->dsaved || !pose_entry_live(e)) continue;
        Mat16 *loc = (Mat16 *)(uintptr_t)e->local_ptr, *mod = (Mat16 *)(uintptr_t)e->model_ptr;
        pose_delay_record(e, loc, mod);
        if (!pose_root_delayed_now(e)) {
            ++pdl.not_delayed;
            if (pose_mid && e->ppos) { /* POSEMID: a standing undelayed creature on the delay scheme */
                const float *w = (const float *)(uintptr_t)(e->ppos + PPOS_WORLD_B + 48);
                const float d[3] = {w[0] - e->root[0], w[1] - e->root[1], w[2] - e->root[2]};
                const float mv = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
                /* F58: never a predicted mover on PLAYERFIX (the player inside its sticky window: POSEDELAY's business);
                 * hysteresis: enter at <= MAXMOVE, stay on the scheme up to 2 x MAXMOVE */
                const PrevPos *pp = prev_find(e->ppos);
                const int predicted = pp && pp->pred_pass && pp->pred_pass + PFX_STICKY > obj_pass;
                const int was_mid = e->mid_pass && e->mid_pass + 1 == pose_pass;
                const int stand = !predicted && e->root_pass + 1 == pose_pass && (mv <= pose_mid_move || (was_mid && mv <= 2.0f * pose_mid_move));
                e->root[0] = w[0]; e->root[1] = w[1]; e->root[2] = w[2]; e->root_pass = pose_pass;
                if (stand && pose_delay_blend(e, loc, mod)) { e->mid_pass = pose_pass; ++pose_mid_blended; }
                else if (predicted) ++pose_mid_skipped_pred;
            }
            continue;
        }
        /* F58: the delayed creature's own blend (POSEDELAY), lost in F57's POSEMID edit (7bbb256): without it the real
         * frame drew pose n and the extra frame held pose n too, i.e. Sackboy's whole pose at 30 */
        if (pose_delay_blend(e, loc, mod)) ++pdl.blended;
    }
    pose_lock_give();
}
/* POSEDELAY=1: before the scene draw the arrays must still be the blend (else something rewrote them after #8) */
static void pose_delay_check_scene(void) {
    pose_lock_take();
    for (unsigned k = 0; k < nposes; ++k) {
        const PoseEntry *e = &poses[k];
        if (!e->creature || !e->dsaved || e->dsaved_pass != pose_pass) continue;
        if (memcmp((const void *)(uintptr_t)e->local_ptr, e->dout_l, sizeof(Mat16) * e->n) ||
            memcmp((const void *)(uintptr_t)e->model_ptr, e->dout_m, sizeof(Mat16) * e->n)) ++pdl.changed_before_scene;
    }
    pose_lock_give();
}
/* 0xbc16: the game's own arrays again (the next animation update blends from them) */
static void pose_delay_restore(void) {
    pose_lock_take();
    for (unsigned k = 0; k < nposes; ++k) {
        PoseEntry *e = &poses[k];
        if (!e->creature || !e->dsaved) continue;
        e->dsaved = 0;
        if (!pose_entry_live(e)) continue;
        Mat16 *loc = (Mat16 *)(uintptr_t)e->local_ptr, *mod = (Mat16 *)(uintptr_t)e->model_ptr;
        if (memcmp(loc, e->dout_l, sizeof(Mat16) * e->n) || memcmp(mod, e->dout_m, sizeof(Mat16) * e->n)) { ++pdl.overwritten; continue; }
        memcpy(loc, e->dsave_l, sizeof(Mat16) * e->n);
        memcpy(mod, e->dsave_m, sizeof(Mat16) * e->n);
    }
    pose_lock_give();
}
/* lbp3_anim_hook, real frame, around a later 0x2f07a0 of a creature already blended in this pass (inside #12) */
static int pose_delay_before_anim(uint64_t c) {
    int r = 0;
    pose_lock_take();
    PoseEntry *e = pose_find(c);
    if (e && e->dsaved && e->dsaved_pass == pose_pass && pose_entry_live(e)) {
        memcpy((void *)(uintptr_t)e->local_ptr, e->dsave_l, sizeof(Mat16) * e->n);
        memcpy((void *)(uintptr_t)e->model_ptr, e->dsave_m, sizeof(Mat16) * e->n);
        e->dsaved = 0;
        r = 1;
    }
    pose_lock_give();
    return r;
}
static void pose_delay_after_anim(uint64_t c) {
    pose_lock_take();
    PoseEntry *e = pose_find(c);
    if (e && pose_entry_live(e)) {
        Mat16 *loc = (Mat16 *)(uintptr_t)e->local_ptr, *mod = (Mat16 *)(uintptr_t)e->model_ptr;
        pose_delay_record(e, loc, mod);
        if (pose_delay_blend(e, loc, mod)) ++pdl.reapplied;
    }
    pose_lock_give();
}
/* per present, just before its flip (what the draw used): each delayed creature's pose phase on its last real segment
 * (model-space bone positions projected onto dm[old] -> dm[new]) against its root's phase (PPos B x/y on m_prev -> m);
 * both should be fe_real_t in the real frame and 1 in the extra frame. Also the drawn arrays against the scheme's. */
static void pose_delay_present(char kind) {
    if (!pose_delay) return;
    const int x = kind == 'M';
    pose_lock_take();
    for (unsigned k = 0; k < nposes; ++k) {
        PoseEntry *e = &poses[k];
        if (!e->creature || !e->ppos) continue;
        const uint32_t nw = e->dnew, od = nw ^ 1;
        if (x ? !(e->outcome == 5 && e->dpass[nw] + 1 == pose_pass) : !(e->dsaved && e->dsaved_pass == pose_pass)) continue;
        if (e->dpass[od] + 1 != e->dpass[nw]) continue;
        const PrevPos *pp = prev_find(e->ppos);
        if (!pp || pp->pass != obj_pass || !pp->p2_ok || (x && pp->mid_pass != obj_pass)) continue; /* listed in this pass */
        const Mat16 *mod = (const Mat16 *)(uintptr_t)e->model_ptr, *a = e->dm[od], *b = e->dm[nw];
        const Mat16 *want = x ? b : e->dout_m;
        double num = 0, den = 0, worst = 0;
        for (uint32_t i = 0; i < e->n; ++i)
            for (int j = 12; j < 15; ++j) {
                const double d = b[i].m[j] - a[i].m[j];
                num += (mod[i].m[j] - a[i].m[j]) * d; den += d * d;
                const double w = fabs(mod[i].m[j] - want[i].m[j]);
                if (w > worst) worst = w;
            }
        if (worst > pdl.scheme_max[x]) pdl.scheme_max[x] = worst;
        ++pdl.scheme_n[x];
        const float *B = (const float *)(uintptr_t)(e->ppos + PPOS_WORLD_B + 48);
        const double rx = pp->m.m[12] - pp->m_prev.m[12], ry = pp->m.m[13] - pp->m_prev.m[13], rden = rx * rx + ry * ry;
        if (den < 9.0 * e->n || rden < 9.0) continue; /* pose or root moved less than ~3 u: no phase */
        const double fp = num / den, fr = ((B[0] - pp->m_prev.m[12]) * rx + (B[1] - pp->m_prev.m[13]) * ry) / rden;
        const double d = fabs(fp - fr);
        pdl.phase_d[x] += d; pdl.phase_p[x] += fp; pdl.phase_r[x] += fr; ++pdl.phase_n[x];
        if (d > pdl.phase_max[x]) pdl.phase_max[x] = d;
        static unsigned dbg_lines;
        if (pose_root_dbg && d > 0.2 && dbg_lines++ < 60)
            printf("LBP3 60fps: POSEDELAY phase %c pass %u pose %.3f root %.3f | B %.2f %.2f %.2f | m_prev %.2f %.2f %.2f | m %.2f %.2f %.2f | A %.2f %.2f\n",
                   kind, pose_pass, fp, fr, B[0], B[1], B[2], pp->m_prev.m[12], pp->m_prev.m[13], pp->m_prev.m[14], pp->m.m[12], pp->m.m[13],
                   pp->m.m[14], RDF(e->ppos + PPOS_WORLD_A + 48), RDF(e->ppos + PPOS_WORLD_A + 52));
    }
    pose_lock_give();
}
/* objects_record (real frame, before it records the new shown matrices): each creature's root (its thing's PPos)
 * in the last extra frame against the midpoint of the two real frames around it; predicted creatures (the real
 * frame's B about a step from the sync state A: the local player) vs the others (sackbots, other characters) */
static void pose_root_check(void) {
    for (unsigned k = 0; k < nposes; ++k) {
        const PoseEntry *pe = &poses[k];
        if (!pe->creature || !pe->ppos) continue;
        const PrevPos *e = prev_find(pe->ppos);
        if (!e || e->pass + 1 != obj_pass || e->mid_pass + 1 != obj_pass) continue;
        const float *now = (const float *)(uintptr_t)(pe->ppos + PPOS_WORLD_B + 48);
        const float d[3] = {now[0] - e->m.m[12], now[1] - e->m.m[13], now[2] - e->m.m[14]};
        const float l = len3(d);
        if (l > obj_cut) continue;
        float err[3];
        const int delayed = e->delayed_pass + 1 == obj_pass; /* PLAYERFIX: the extra frame should show e->m */
        for (int j = 0; j < 3; ++j) err[j] = e->mid.m[12 + j] - (delayed ? e->m.m[12 + j] : 0.5f * (e->m.m[12 + j] + now[j]));
        const float *sync = (const float *)(uintptr_t)(pe->ppos + PPOS_WORLD_A + 48);
        const float pd[3] = {now[0] - sync[0], now[1] - sync[1], now[2] - sync[2]};
        /* predicted creature (the local player): predicted in the last 2 s; others: sackbots, other characters */
        if (len3(pd) > 0.5f * l && l > 0.5f) poses[k].pred_pass = pose_pass;
        const int w = poses[k].pred_pass && poses[k].pred_pass + 60 > pose_pass ? 0 : 1;
        /* absolute error (units) over every sample, also nearly standing creatures */
        pst.root_abs[w] += len3(err); ++pst.root_abs_n[w];
        if (!w && e->p2_ok) { /* the predicted player: classify the speed change around this extra frame (x along the level,
                               * y up, z layer depth; v1 = step before the extra frame's segment, v2 = its step) */
            const float v1[3] = {e->m.m[12] - e->m_prev.m[12], e->m.m[13] - e->m_prev.m[13], e->m.m[14] - e->m_prev.m[14]};
            const float v2[3] = {d[0], d[1], d[2]};
            const float dv[3] = {v2[0] - v1[0], v2[1] - v1[1], v2[2] - v1[2]};
            int ev = EV_STEADY;
            if (fabsf(v1[2]) > 15.0f || fabsf(v2[2]) > 15.0f) ev = EV_LAYER;
            else if (v1[1] < -3.0f && v2[1] > 0.5f * v1[1] && v2[1] < 3.0f) ev = EV_LAND;
            else if (v2[1] > 3.0f && v1[1] < 0.5f * v2[1]) ev = EV_JUMP;
            else if (v1[0] * v2[0] < 0.0f && fabsf(v1[0]) > 1.0f && fabsf(v2[0]) > 1.0f) ev = EV_TURN;
            else if (fabsf(v1[0]) > 3.0f && fabsf(v2[0]) < 0.6f * fabsf(v1[0])) ev = EV_STOP;
            else if (fabsf(v2[0]) > 3.0f && fabsf(v1[0]) < 0.6f * fabsf(v2[0])) ev = EV_START;
            else if (len3(dv) > 2.0f) ev = EV_OTHER;
            if (player_fix && !delayed && pass_has_mid && len3(pd) > 0.0f) ev = EV_ENTRY;
            ev_err[ev] += len3(err); ++ev_n[ev];
            if (len3(err) > ev_max[ev]) ev_max[ev] = len3(err);
        }
        if (len3(err) > pst.root_abs_max[w]) pst.root_abs_max[w] = len3(err);
        static unsigned dbg_lines;
        if (pose_root_dbg && (len3(err) > 0.6f * l + 0.05f || (!w && len3(err) > 5.0f)) && dbg_lines++ < 200)
            printf("LBP3 60fps: X root %llx %s step %.3f err %.3f | last %.2f %.2f %.2f | extra %.2f %.2f %.2f | now %.2f %.2f %.2f | "
                   "sync %.2f %.2f %.2f | extra pre %.2f %.2f %.2f (pass %u/%u)%s\n", (unsigned long long)pe->creature, w ? "other" : "pred",
                   l, len3(err), e->m.m[12], e->m.m[13], e->m.m[14], e->mid.m[12], e->mid.m[13], e->mid.m[14], now[0], now[1], now[2],
                   sync[0], sync[1], sync[2], e->pre.m[12], e->pre.m[13], e->pre.m[14], e->pre_pass, obj_pass,
                   delayed ? " delayed" : e->delayed_pass ? " not delayed (last real frame)" : "");
        if (!(l > 0.5f)) continue;
        pst.root_err[w] += len3(err); pst.root_step[w] += l; ++pst.root_n[w];
    }
}
static void f89_dbg_present(char kind); static FILE *f89_dbg; /* lbp3: F89DBG */
/* LBP3_60FPS_LAYERDBG=<file> (diagnostics, F33): per present (M = extra, R = real, just before its flip = what the scene
 * draw used) for each predicted creature (the player): PPos B/A, its layered-depth entry (world+0xc0: +0x198 PPos, +0x1a0
 * smoothed z, +0x1a8 flags), creature world matrices, pose model-space centroid/root, that centroid in world space and on
 * screen, and the pose result of the extra frame */
static FILE *layer_dbg;
static void layer_dbg_present(char kind) {
    if (!layer_dbg) return;
    const uint64_t game = RD64(GADDR(D_GAME));
    const uint64_t w = game ? world_of(game) : 0;
    const uint64_t cam = RD64(GADDR(D_RENDER_CAMERA));
    if (!w || !cam) return;
    const uint32_t ln = RD32(w + WORLD_LAYERED_COUNT);
    const uint64_t larr = RD64(w + WORLD_LAYERED);
    for (unsigned k = 0; k < nposes; ++k) {
        const PoseEntry *e = &poses[k];
        if (!e->creature || !e->ppos || !mem_readable(e->ppos, 0x120)) continue;
        if (!(e->pred_pass && e->pred_pass + 60 > pose_pass)) continue;
        const float *B = (const float *)(uintptr_t)(e->ppos + PPOS_WORLD_B), *A = (const float *)(uintptr_t)(e->ppos + PPOS_WORLD_A);
        float lz = 0; unsigned lflags = 0; int inlist = 0;
        if (larr && ln < 100000)
            for (uint32_t i = 0; i < ln; ++i) {
                const uint64_t t = RD64(larr + 8ull * i);
                if (t && RD64(t + 0x198) == e->ppos) { inlist = 1; lz = FLT(t + THING_LAYER_Z); lflags = RD8(t + 0x1a8); break; }
            }
        float c[3] = {0, 0, 0}, ymax = -1e9f;
        const Mat16 *mod = (const Mat16 *)(uintptr_t)e->model_ptr, *loc = (const Mat16 *)(uintptr_t)e->local_ptr;
        for (uint32_t i = 0; i < e->n; ++i) { for (int j = 0; j < 3; ++j) c[j] += mod[i].m[12 + j] / (float)e->n; if (mod[i].m[13] > ymax) ymax = mod[i].m[13]; }
        float cw[3], h[4];
        for (int j = 0; j < 3; ++j) cw[j] = c[0] * B[j] + c[1] * B[4 + j] + c[2] * B[8 + j] + B[12 + j];
        const float *vp = (const float *)(uintptr_t)(cam + CAM_VIEWPROJ);
        for (int j = 0; j < 4; ++j) h[j] = cw[0] * vp[j] + cw[1] * vp[4 + j] + cw[2] * vp[8 + j] + vp[12 + j];
        const float *cw40 = (const float *)(uintptr_t)(e->creature + 0x40 + 48);
        fprintf(layer_dbg, "%c %u %.1f %llx B %.2f %.2f %.2f A %.2f %.2f %.2f L %d %.2f %02x cr %.2f %.2f %.2f pc %.2f %.2f %.2f ym %.2f r0 %.2f %.2f %.2f "
                "cw %.2f %.2f %.2f scr %.5f %.5f %.4f po %d %.1f %.1f %d\n", kind, pose_pass, now_ms(), (unsigned long long)e->creature,
                B[12], B[13], B[14], A[12], A[13], A[14], inlist, lz, lflags, cw40[0], cw40[1], cw40[2], c[0], c[1], c[2], ymax,
                loc[0].m[12], loc[0].m[13], loc[0].m[14], cw[0], cw[1], cw[2], h[3] ? h[0] / h[3] : 0.0f, h[3] ? h[1] / h[3] : 0.0f, h[3],
                kind == 'M' ? e->outcome : -1, e->sw_deg, e->sw_move, e->sw_bone);
    }
    static unsigned flushes;
    if (++flushes % 16 == 0) fflush(layer_dbg);
}
/* LBP3_60FPS_SACKDBG=<file> (diagnostics, default off): binary record per present of the local player's creature
 * (players game+0x3c0 stride 0x13f0, +0x13e0 thing; creature found as a pose entry whose creature+0x290 is that thing),
 * written just before its flip (= what the scene draw used): kind 'M' extra / 'R' real after an extra / 'S' single
 * present (60 fps off or fallback), pass, ms, PPos B/A, render camera view*proj and cam-to-world, layered z, X outcome,
 * bones (parents, locals, model), raw creature 0x800 bytes and animator [c+0x4d8] 0x800 bytes (anim clocks).
 * Layout: "SKDB" u32 kind u32 pass f64 ms u64 thing u64 creature f32 B[16] A[16] vp[16] c2w[16] f32 lz i32 outcome
 * u32 n i32 par[n] f32 loc[n*16] mod[n*16] u8 creature[0x800] u8 anim[0x800]. Analysis: work\tools\sackdive.py. */
static FILE *sack_dbg;
static void sack_dbg_present(char kind) {
    if (!sack_dbg) return;
    const uint64_t game = RD64(GADDR(D_GAME));
    if (!game) return;
    /* the local player: the creature whose render copy B was off its sync state A (predicted) in this run;
     * sticky (B == A while standing) */
    static uint64_t sack_creature;
    static unsigned misses;
    pose_lock_take();
    const PoseEntry *e = NULL;
    for (unsigned k = 0; k < nposes; ++k) {
        const PoseEntry *q = &poses[k];
        if (!q->creature || !mem_readable(q->creature, 0x800)) continue;
        const uint64_t t = RD64(q->creature + CREATURE_THING);
        if (!t || !mem_readable(t, 0x48)) continue;
        const uint64_t pp = RD64(t + 0x40);
        if (!pp || !mem_readable(pp, 0x120)) continue;
        if (q->creature == sack_creature) { e = q; break; }
        const float *B = (const float *)(uintptr_t)(pp + PPOS_WORLD_B + 48), *A = (const float *)(uintptr_t)(pp + PPOS_WORLD_A + 48);
        const float d[3] = {B[0] - A[0], B[1] - A[1], B[2] - A[2]};
        if (len3(d) > 0.5f && len3(d) < 200.0f && !e) e = q;
    }
    if (e && e->creature != sack_creature) {
        printf("LBP3 60fps: SACKDBG: player creature %llx (%u bones) at %.1f\n", (unsigned long long)e->creature, e->n, now_ms());
        sack_creature = e->creature;
    }
    if (!e) { pose_lock_give(); if (misses++ == 600) printf("LBP3 60fps: SACKDBG: no predicted creature yet (%u poses)\n", nposes); return; }
    const uint64_t thing = RD64(e->creature + CREATURE_THING), ppos = RD64(thing + 0x40);
    const uint64_t c = e->creature, cam = RD64(GADDR(D_RENDER_CAMERA));
    const uint32_t magic = 0x42444b53u, k32 = (uint32_t)kind, pass = pose_pass, n = e->n;
    const double ms = now_ms();
    static const float zero[64];
    fwrite(&magic, 4, 1, sack_dbg); fwrite(&k32, 4, 1, sack_dbg); fwrite(&pass, 4, 1, sack_dbg); fwrite(&ms, 8, 1, sack_dbg);
    fwrite(&thing, 8, 1, sack_dbg); fwrite(&c, 8, 1, sack_dbg);
    fwrite((const void *)(uintptr_t)(ppos + PPOS_WORLD_B), 64, 1, sack_dbg);
    fwrite((const void *)(uintptr_t)(ppos + PPOS_WORLD_A), 64, 1, sack_dbg);
    fwrite(cam ? (const void *)(uintptr_t)(cam + CAM_VIEWPROJ) : (const void *)zero, 64, 1, sack_dbg);
    fwrite(cam ? (const void *)(uintptr_t)(cam + CAM_TO_WORLD) : (const void *)zero, 64, 1, sack_dbg);
    float lz = 0;
    const uint64_t w = world_of(game);
    const uint32_t ln = w ? RD32(w + WORLD_LAYERED_COUNT) : 0;
    const uint64_t larr = w ? RD64(w + WORLD_LAYERED) : 0;
    if (larr && ln < 100000)
        for (uint32_t i = 0; i < ln; ++i) { const uint64_t t = RD64(larr + 8ull * i); if (t && RD64(t + 0x198) == ppos) { lz = FLT(t + THING_LAYER_Z); break; } }
    const int32_t outcome = kind == 'M' ? e->outcome : -1;
    fwrite(&lz, 4, 1, sack_dbg); fwrite(&outcome, 4, 1, sack_dbg); fwrite(&n, 4, 1, sack_dbg);
    fwrite((const void *)(uintptr_t)e->parents_ptr, 4, n, sack_dbg);
    fwrite((const void *)(uintptr_t)e->local_ptr, 64, n, sack_dbg);
    fwrite((const void *)(uintptr_t)e->model_ptr, 64, n, sack_dbg);
    fwrite((const void *)(uintptr_t)c, 0x800, 1, sack_dbg);
    const uint64_t anim = RD64(c + 0x4d8);
    static const unsigned char zeros[0x800];
    fwrite(anim && mem_readable(anim, 0x800) ? (const void *)(uintptr_t)anim : (const void *)zeros, 0x800, 1, sack_dbg);
    pose_lock_give();
    static unsigned recs;
    if (++recs % 32 == 0) fflush(sack_dbg); /* runs end by a kill */
}
/* ---- Video recording (R16c): what this present draws, for the input log (gpu/shim/lbp3_record_input.cpp) ----
 * Called just before every flip of the hooked paths; the snapshot id rides with the flip kind to the presented
 * frame. Players: game+0x3c0 array (stride 0x13f0, count +0x3c8), +0x13e0 thing, thing+0x40 PPos, render copy B
 * (world +0xe0, row 3 = position: what the scene draw used, after PLAYERFIX/objects interpolation); layer depth from
 * the world's layered list; screen spot with the render camera's view*proj (+0x20, row vectors).
 * LBP3_REC_PLAYERDUMP=<file> (diagnostics): player 1's block (0x13f0 bytes) per real present, for finding state flags. */
static unsigned rec_popit_calls, rec_popit_last; /* Popit draw hook calls per pass (heuristic) */
static uint32_t rec_fe_last; static int rec_fe_now;
static int rec_snapshot(char kind) {
    if (!lbp3_record_inputs_wanted()) return 0;
    Lbp3GameState st;
    memset(&st, 0, sizeof(st));
    st.kind = kind;
    st.loading = kind == 'O';
    if (kind != 'E') { /* once per pass: did the frontend world step, Popit draws */
        rec_fe_now = fe_step_n != rec_fe_last; rec_fe_last = fe_step_n;
        rec_popit_last = rec_popit_calls; rec_popit_calls = 0;
    }
    st.frontend = rec_fe_now;
    st.popit = -1; st.paused = -1;
    const uint64_t game = RD64(GADDR(D_GAME));
    const uint64_t cam = RD64(GADDR(D_RENDER_CAMERA));
    if (!game || !mem_readable(game + 0x3c0, 16)) return lbp3_record_game_state(&st);
    st.sim_frame = sim_frame(game);
    const uint64_t players = RD64(game + 0x3c0);
    const uint32_t np = RD32(game + 0x3c8);
    const uint64_t w = world_of(game);
    const uint32_t ln = w ? RD32(w + WORLD_LAYERED_COUNT) : 0;
    const uint64_t larr = w ? RD64(w + WORLD_LAYERED) : 0;
    const float *vp = cam && mem_readable(cam + CAM_VIEWPROJ, 64) ? (const float *)(uintptr_t)(cam + CAM_VIEWPROJ) : NULL;
    static unsigned why_logged;
    st.popit = 0;
    for (uint32_t k = 0; k < np && k < 4; ++k) {
        if (!mem_readable(players + 0x13f0ull * k + 0xb08, 4)) break;
        /* player+0xb08: UI state word (R16c, found by LBP3_REC_PLAYERDUMP): 0x1 playing, 0x80 Popit open,
         * 0x400 Popit closing, 0x4000 pause menu */
        const uint32_t ui = RD32(players + 0x13f0ull * k + 0xb08);
        st.p[k].ui = ui;
        if (ui & 0x480) st.popit = 1;
        if (ui & 0x4000) st.paused = 1;
        /* Sackboy: the player's creature is not linked from the player block (searched: block, its pointers, the creatures);
         * like SACKDBG, the local player's creature is the pose entry whose render copy B was off its sync state A
         * (predicted), sticky while he stands still. One local player: player 1. Several: only player 1 (the first). */
        if (k != 0) continue;
        static uint64_t sack_creature;
        uint64_t pp = 0;
        pose_lock_take();
        uint64_t found = 0, found_pp = 0;
        for (unsigned e = 0; e < nposes; ++e) {
            const uint64_t c = poses[e].creature;
            if (!c || !mem_readable(c, 0x298)) continue;
            const uint64_t ct = RD64(c + CREATURE_THING);
            if (!ct || !mem_readable(ct, 0x48)) continue;
            const uint64_t q = RD64(ct + 0x40);
            if (!q || !mem_readable(q, 0x120)) continue;
            if (c == sack_creature) { found = c; found_pp = q; break; }
            const float *b = (const float *)(uintptr_t)(q + PPOS_WORLD_B + 48), *a = (const float *)(uintptr_t)(q + PPOS_WORLD_A + 48);
            const float d[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
            if (!found && len3(d) > 0.5f && len3(d) < 200.0f) { found = c; found_pp = q; }
        }
        pose_lock_give();
        if (found && found != sack_creature) {
            if (why_logged++ < 8) printf("Recording: player 1 creature %llx\n", (unsigned long long)found);
            sack_creature = found;
        }
        pp = found_pp;
        if (!pp || !mem_readable(pp + PPOS_WORLD_B, 64)) continue;
        const float *B = (const float *)(uintptr_t)(pp + PPOS_WORLD_B + 48);
        if (!(isfinite(B[0]) && isfinite(B[1]) && isfinite(B[2]))) continue;
        st.p[k].valid = 1;
        st.p[k].x = B[0]; st.p[k].y = B[1]; st.p[k].z = B[2];
        st.p[k].layer = NAN;
        if (larr && ln < 100000 && mem_readable(larr, 8ull * ln))
            for (uint32_t i = 0; i < ln; ++i) {
                const uint64_t lt = RD64(larr + 8ull * i);
                if (lt && mem_readable(lt + 0x198, 0x10) && RD64(lt + 0x198) == pp) { st.p[k].layer = FLT(lt + THING_LAYER_Z); break; }
            }
        if (vp) {
            float c[4];
            for (int j = 0; j < 4; ++j) c[j] = B[0] * vp[j] + B[1] * vp[4 + j] + B[2] * vp[8 + j] + vp[12 + j];
            if (c[3] > 1e-6f) {
                st.p[k].u = 0.5f + 0.5f * c[0] / c[3];
                st.p[k].v = 0.5f - 0.5f * c[1] / c[3];
                st.p[k].onscreen = st.p[k].u >= 0 && st.p[k].u <= 1 && st.p[k].v >= 0 && st.p[k].v <= 1;
            } else {
                st.p[k].u = st.p[k].v = NAN;
            }
        }
    }
    { /* LBP3_REC_PLAYERDUMP diagnostics */
        static FILE *dump; static int checked;
        if (!checked) { checked = 1; const char *path = getenv("LBP3_REC_PLAYERDUMP"); if (path && *path) dump = fopen(path, "wb"); }
        if (dump && kind != 'E' && np && mem_readable(players, 0x13f0)) {
            const double ms = now_ms();
            const uint32_t pc = rec_popit_last;
            fwrite(&ms, 8, 1, dump); fwrite(&pc, 4, 1, dump); fwrite(&st.sim_frame, 4, 1, dump);
            fwrite((const void *)(uintptr_t)players, 0x13f0, 1, dump);
            fwrite((const void *)(uintptr_t)game, 0x400, 1, dump);
        }
    }
    return lbp3_record_game_state(&st);
}
static int rec_mark(int kind) { return kind | rec_snapshot((char)kind) << 8; }
static void pose_stats_line(void) {
    if (!pose_interp && !pst.root_n[0] && !pst.root_n[1]) return;
    const double f = pst.frames ? pst.frames : 1;
    printf("LBP3 60fps: X poses per extra frame: extrapolated %.1f, held %.2f (switch) %.2f (no history) %.2f (layout); "
           "bone turn per real step %.2f deg, extra frame vs held pose %.2f deg avg %.1f max; vs true midpoint: held %.2f deg %.3f u, "
           "extrapolated %.2f deg %.3f u (%.0f bones)\n",
           pst.extrapolated / f, pst.held_switch / f, pst.held_history / f, pst.held_layout / f,
           pst.step_n ? pst.step_deg / pst.step_n : 0.0, pst.offset_n ? pst.offset_deg / pst.offset_n : 0.0, pst.offset_max_deg,
           pst.mid_n ? pst.mid_held_deg / pst.mid_n : 0.0, pst.mid_n ? pst.mid_held_move / pst.mid_n : 0.0,
           pst.mid_n ? pst.mid_ext_deg / pst.mid_n : 0.0, pst.mid_n ? pst.mid_ext_move / pst.mid_n : 0.0, pst.mid_n);
    unsigned creatures = 0;
    for (unsigned k = 0; k < nposes; ++k) if (poses[k].creature && poses[k].seen_pass + 30 >= pose_pass) ++creatures;
    printf("LBP3 60fps: creature roots in the extra frame vs midpoint: predicted (player) %.3f of the step (%u samples, step %.1f u), "
           "not predicted (sackbots, others) %.3f (%u samples, step %.1f u); all samples off the midpoint: predicted %.3f u avg %.2f max, "
           "others %.3f u avg %.2f max (%u); %u creatures animated\n",
           pst.root_step[0] > 0 ? pst.root_err[0] / pst.root_step[0] : 0.0, pst.root_n[0], pst.root_n[0] ? pst.root_step[0] / pst.root_n[0] : 0.0,
           pst.root_step[1] > 0 ? pst.root_err[1] / pst.root_step[1] : 0.0, pst.root_n[1], pst.root_n[1] ? pst.root_step[1] / pst.root_n[1] : 0.0,
           pst.root_abs_n[0] ? pst.root_abs[0] / pst.root_abs_n[0] : 0.0, pst.root_abs_max[0],
           pst.root_abs_n[1] ? pst.root_abs[1] / pst.root_abs_n[1] : 0.0, pst.root_abs_max[1], pst.root_abs_n[1], creatures);
    memset(&pst, 0, sizeof(pst));
}
static ABI void lbp3_anim_hook(uint64_t creature, int arg) {
    /* POSEDELAY: a later update of a creature already blended in this real frame sees the game's arrays */
    const int redo = pose_delay && creature && !in_extra_frame && call_phase && *call_phase == 2 && pose_delay_before_anim(creature);
    ((AnimFn)GADDR(G_ANIM_UPDATE))(creature, arg);
    if (redo) pose_delay_after_anim(creature);
    if (!in_extra_frame && creature) {
        if (bonedump) creature_note(creature);
        if ((pose_interp || pose_delay) && call_phase && *call_phase == 2) pose_note(creature);
    }
}
static FILE *bonedump;
static double bonedump_at;
static int bonedump_left;
/* F65 MEMQ (LBP3_60FPS_MEMQ=0 off): guest addresses are checked in the guest VMA table first. VirtualQuery sizes the
 * region by walking its pages: on the level map (FEANIM, ~100 frontend poses) mem_readable took ~20 ms per real frame,
 * so every pass with an extra frame missed a vblank and the map fell back to 30. */
static int mem_readable(uint64_t a, size_t len) {
    if (a < 0x10000 || (a & 7)) return 0;
    if (memq && runtime_memory_is_readable((uintptr_t)a, len)) { ++memq_fast; return 1; }
#ifdef _WIN32
    const double t0 = log_stats ? now_ms() : 0.0;
    ++memq_slow;
    MEMORY_BASIC_INFORMATION mbi;
    const SIZE_T got = VirtualQuery((const void *)(uintptr_t)a, &mbi, sizeof(mbi));
    if (log_stats) memq_slow_ms += now_ms() - t0;
    if (!got) return 0;
    if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) || !mbi.Protect) return 0;
    return a + len <= (uint64_t)(uintptr_t)mbi.BaseAddress + mbi.RegionSize;
#else
    (void)len;
    return 0;
#endif
}
static void dump_region(uint64_t a, uint32_t len) {
    if (!mem_readable(a, len)) return;
    fwrite(&a, 8, 1, bonedump);
    fwrite(&len, 4, 1, bonedump);
    fwrite((const void *)(uintptr_t)a, len, 1, bonedump);
}
static void dump_pointees(uint64_t base, uint32_t len) {
    for (uint32_t o = 0; o + 8 <= len; o += 8) {
        const uint64_t p = RD64(base + o);
        if (p >= (uint64_t)(uintptr_t)g && p < (uint64_t)(uintptr_t)g + 0x2000000) continue; /* the image */
        dump_region(p, 0x1000);
    }
}
static void bone_dump(char kind) {
    if (!bonedump || bonedump_left <= 0 || now_ms() < bonedump_at) return;
    --bonedump_left;
    const uint64_t zero = 0;
    const uint32_t head = (uint32_t)kind | (ncreatures < 8 ? ncreatures : 8) << 8;
    fwrite(&zero, 8, 1, bonedump);
    fwrite(&head, 4, 1, bonedump);
    const uint64_t game = RD64(GADDR(D_GAME));
    if (game && mem_readable(game + 0x3c0, 16)) { /* players: +0x3c0 array (stride 0x13f0), +0x3c8 count; +0x13e0 thing */
        const uint64_t players = RD64(game + 0x3c0);
        const uint32_t np = RD32(game + 0x3c8);
        for (uint32_t k = 0; k < np && k < 4; ++k) {
            if (!mem_readable(players + 0x13f0ull * k + 0x13e0, 8)) break;
            const uint64_t t = RD64(players + 0x13f0ull * k + 0x13e0);
            fwrite(&zero, 8, 1, bonedump);
            const uint32_t ph = 'P';
            fwrite(&ph, 4, 1, bonedump);
            fwrite(&t, 8, 1, bonedump);
        }
    }
    for (unsigned i = 0; i < ncreatures && i < 8; ++i) {
        const uint64_t c = creature_list[i];
        fwrite(&zero, 8, 1, bonedump);
        const uint32_t ch = 'C';
        fwrite(&ch, 4, 1, bonedump);
        fwrite(&c, 8, 1, bonedump);
        dump_region(c, 0x800);
        if (!mem_readable(c, 0x800)) continue;
        const uint64_t thing = RD64(c + 0x290), anim = RD64(c + 0x4d8);
        dump_region(thing, 0x200);
        if (mem_readable(thing, 0x200)) { dump_region(RD64(thing + 0x40), 0x140); dump_region(RD64(thing + 0x48), 0x1e0); }
        dump_region(anim, 0x800);
        dump_pointees(c, 0x800);
        if (mem_readable(anim, 0x800)) dump_pointees(anim, 0x800);
    }
    fflush(bonedump);
}
static struct { uint64_t thing; unsigned char vec[16]; float z; } *layered;
static size_t layered_n, layered_cap;
/* LAYERFIX (F33): #8's layer-depth smoothing (0x19d920, per layered thing: z moves at most 35 u per call toward its
 * target, then PPos 0x1c1190 writes the render matrix with that z) runs once per present and overwrites the
 * interpolated B, so a thing moving between layers (Sackboy in the picnic basket, the Pod) showed the same z in
 * the extra frame and the next real frame: 35 u steps at 30 Hz. #8 in the extra frame already computes the
 * depth the next real frame will show (s_new; T restores 0x1a0 afterwards, so the real frame computes it again
 * from the same s_old): the extra frame draws lerp(s_old, s_new, layer_t) instead, through the same setter
 * with the game's own frame argument. Nothing to restore: the next RenderPrep re-copies A -> B, and the smoothed
 * state +0x1a0/+0x160 is restored by the T hold. LBP3_60FPS_LAYERFIX=0/1 (default 1 in mode 23). */
static int layer_fix;
static float layer_t = 0.5f; /* N-frame: k/N for extra k (F94: set per extra frame) */
static unsigned layer_fixed;
enum { G_PPOS_SET_WORLD_L = 0x1c1190, G_PPOS_FRAME = 0x24b040, LAYER_PPOS = 0x198, LAYER_FLAGS = 0x1a8 };
enum { ANIM_BATCH_CALL = 0x19dbaf, SCENE_CALL = 0xba2f, LAYER_SET_CALL = 0x19da2f, THINGS_RENDER_OFF_CALL = 0xba15,
       THINGS_RENDER_ON_CALL = 0xba0e }; /* F38 */
typedef void (ABI *LayerSetFn)(uint64_t ppos, const Mat16 *m, uint64_t a, uint64_t b);
typedef uint32_t (ABI *U32Fn)(void);
static float held_render_time, held_ui_time, held_phases[4];
static int layer_delay; /* LAYERDELAY (F38), see lbp3_layer_set_hook */
static int ld_extra_handled(uint64_t pp);
/* F46 diagnostics LBP3_60FPS_ROTDBG=<s>: from <s> s, in 40 extra frames, before/after each extra call, count the PPos whose B rows 0-2
 * (orientation) / row 3 (position) differ from what objects_interpolate set (e->mid); ROTDBG lines for the first 40 extra frames */
static int rot_dbg; static double rot_dbg_from;
static void rot_dbg_check(int i, int after) {
    if (!rot_dbg || !in_extra_frame) return;
    static unsigned frames; static uint32_t last_pass;
    if (now_ms() < rot_dbg_from) return;
    if (obj_pass != last_pass) { last_pass = obj_pass; ++frames; }
    if (frames > 40) return;
    const uint64_t game = RD64(GADDR(D_GAME)); const uint64_t world = game ? world_of(game) : 0;
    if (!world || world != obj_world) return;
    uint32_t n; const uint64_t arr = world_ppos(world, &n);
    if (!arr || n > 1000000) return;
    unsigned rot[2] = {0, 0}, pos[2] = {0, 0}; uint64_t ex = 0;
    for (uint32_t k = 0; k < n; ++k) {
        const uint64_t p = RD64(arr + 8ull * k);
        if (!p) continue;
        const PrevPos *e = prev_find(p);
        if (!e || e->mid_pass != obj_pass) continue;
        const int d = e->delayed_pass == obj_pass;
        const Mat16 *B = (const Mat16 *)(uintptr_t)(p + PPOS_WORLD_B);
        if (memcmp(B->m, e->mid.m, 48)) { ++rot[d]; if (d && !ex) ex = p; }
        if (memcmp(&B->m[12], &e->mid.m[12], 12)) ++pos[d];
    }
    if (rot[0] || rot[1] || pos[0] || pos[1])
        printf("ROTDBG pass %u call %d %s: rows0-2 differ delayed %u other %u; position differ delayed %u other %u (e.g. %llx)\n", obj_pass, i,
               after ? "after" : "before", rot[1], rot[0], pos[1], pos[0], (unsigned long long)ex);
}
/* THINGROT (F46): #8 (extra call 8, 0x257070 -> 0x19d7e0) rewrites the orientation (rows 0-2) of some PLAYERFIX-delayed
 * physics things (the level-1 ice cubes) with their current sync orientation in the extra frame, after objects_interpolate
 * set them to the last real frame's predicted state e->m: the extra frame drew the rotation half a step AHEAD of the next
 * real frame (share ~1.4, back-steps on every present) - the cubes' spin looked 30 fps / jittery. After the extra #8 the
 * orientation rows of such things are put back to e->mid (= e->m, the delay scheme); row 3 (position, the layer depth
 * LAYERFIX/LAYERDELAY write) stays. Real frames are not touched (the next RenderPrep re-copies A -> B).
 * LBP3_60FPS_THINGROT=0/1 (default 1 with PLAYERFIX). */
/* (thing_rot, thing_rot_fixed declared with the PLAYERFIX statistics) */
static void thing_rot_after_things(void) {
    const uint64_t game = RD64(GADDR(D_GAME)); const uint64_t world = game ? world_of(game) : 0;
    if (!world || world != obj_world) return;
    uint32_t n; const uint64_t arr = world_ppos(world, &n);
    if (!arr || n > 1000000) return;
    for (uint32_t k = 0; k < n; ++k) {
        const uint64_t p = RD64(arr + 8ull * k);
        if (!p) continue;
        const PrevPos *e = prev_find(p);
        if (!e || e->mid_pass != obj_pass || e->delayed_pass != obj_pass || e->pred_pass + PFX_STICKY <= obj_pass) continue;
        Mat16 *B = (Mat16 *)(uintptr_t)(p + PPOS_WORLD_B);
        if (RD64(p + 0x10) != p + 0xa0 || !memcmp(B->m, e->mid.m, 48)) continue;
        memcpy(B->m, e->mid.m, 48);
        ++thing_rot_fixed;
    }
}
/* lbp3: B4-BLINK PHASE (LBP3_B4BLINK_PHASE=0/1, default 1): 0x36290 steps phase 0 by [0xe4cc2c] and phases 1-3 by
 * [0xe4cc34], [0xe4cc38], [0xe4cc3c] (the modulus 1.0 sits at 0xe4cc30). The hold read 0xe4cc2c + 4k: phase 1 went back
 * half of 1.0 (half a cycle off in every extra frame) and phases 2/3 by their neighbour's step. 0 = the old offsets. */
static int b4b_phase = 1;
static unsigned tex_step_off(int k) { return b4b_phase ? (k ? 4u + 4u * (unsigned)k : 0u) : 4u * (unsigned)k; }
static void held_before(int i) {
    rot_dbg_check(i, 0);
    if (!hold_clocks) return;
    if (i == 1 + MID_THINGS && (hold_mask & 2)) {
        layered_n = 0;
        const uint64_t w = world_of(RD64(GADDR(D_GAME)));
        const uint32_t n = w ? RD32(w + WORLD_LAYERED_COUNT) : 0;
        const uint64_t arr = w ? RD64(w + WORLD_LAYERED) : 0;
        if (!arr || n > 1000000) return;
        if (n > layered_cap) { layered_cap = n + 256; layered = realloc(layered, layered_cap * sizeof(*layered)); }
        if (!layered) { layered_cap = 0; return; }
        for (uint32_t k = 0; k < n; ++k) {
            const uint64_t t = RD64(arr + 8ull * k);
            if (!t) continue;
            layered[layered_n].thing = t;
            memcpy(layered[layered_n].vec, (const void *)(uintptr_t)(t + THING_LAYER_VEC), 16);
            layered[layered_n].z = FLT(t + THING_LAYER_Z);
            ++layered_n;
        }
    } else if (i == 1 + MID_SCENE && (hold_mask & 4)) {
        held_render_time = FLT(GADDR(D_RENDER_TIME));
        held_ui_time = FLT(GADDR(D_UI_TIME));
        FLT(GADDR(D_RENDER_TIME)) = held_render_time - (1.0f - extra_t) * FLT(GADDR(D_RENDER_DT));
        FLT(GADDR(D_UI_TIME)) = held_ui_time - (1.0f - extra_t) * FLT(GADDR(C_UI_DT));
        for (int k = 0; k < 4; ++k) {
            held_phases[k] = FLT(GADDR(D_TEX_PHASES) + 4 * k);
            FLT(GADDR(D_TEX_PHASES) + 4 * k) = held_phases[k] - (1.0f - extra_t) * FLT(GADDR(C_TEX_PHASE_STEPS) + tex_step_off(k));
        }
    }
}
static void held_after(int i) {
    rot_dbg_check(i, 1);
    if (thing_rot && in_extra_frame && i == 1 + MID_THINGS) thing_rot_after_things();
    if (!hold_clocks) return;
    if (i == 1 + MID_THINGS && (hold_mask & 2)) {
        if (layer_fix && in_extra_frame && layered_n) {
            const uint32_t frame = ((U32Fn)GADDR(G_PPOS_FRAME))() + 1; /* as 0x19d90e */
            for (size_t k = 0; k < layered_n; ++k) {
                const uint64_t t = layered[k].thing;
                const float s_old = layered[k].z, s_new = FLT(t + THING_LAYER_Z);
                if (s_new == s_old || s_old == -1.0f || (RD8(t + LAYER_FLAGS) & 0x10)) continue; /* unchanged, first set, not smoothed */
                const uint64_t pp = RD64(t + LAYER_PPOS);
                /* lbp3: F96: above 2 presents per pass the test looks at the real frame's step (sync z, A at pp + 0x60). s_new is clamped to the extra's own
                 * interpolated target, so with 100 u left: t .2 unclamped +20, t .4 clamped 35 x .4 = +14: a back-step inside the pass */
                float full_step = 0.0f;
                if (fps_n > 2 && layer_clamp && pp) {
                    full_step = FLT(pp + 0x60 + 56) - s_old;
                    if (fabsf(full_step) < layer_clamp_lim) { ++layer_unclamped; continue; }
                } else if (layer_clamp && fabsf(s_new - s_old) < layer_clamp_lim) { ++layer_unclamped; continue; } /* F57 LAYERCLAMP (comment at layer_clamp) */
                if (!pp) continue;
                if (layer_delay && ld_extra_handled(pp)) continue; /* LAYERDELAY wrote the delayed player's depth (lbp3_layer_set_hook) */
                const uint64_t cur = RD64(pp + 0x10);
                if (cur != pp + 0x20 && cur != pp + 0xa0) continue;
                Mat16 m;
                memcpy(&m, (const void *)(uintptr_t)(cur + 0x40), sizeof(Mat16));
                if (m.m[14] != s_new) continue; /* not the matrix 0x19d920 just set */
                m.m[14] = fps_n > 2 && layer_clamp ? s_old + copysignf(layer_clamp_lim / 0.999f, full_step) * layer_t : s_old + (s_new - s_old) * layer_t;
                ((LayerSetFn)GADDR(G_PPOS_SET_WORLD_L))(pp, &m, 0, frame);
                ++layer_fixed;
            }
        }
        for (size_t k = 0; k < layered_n; ++k) {
            memcpy((void *)(uintptr_t)(layered[k].thing + THING_LAYER_VEC), layered[k].vec, 16);
            FLT(layered[k].thing + THING_LAYER_Z) = layered[k].z;
        }
        held_stats.layered += (unsigned)layered_n;
        layered_n = 0;
    } else if (i == 1 + MID_SCENE && (hold_mask & 4)) {
        FLT(GADDR(D_RENDER_TIME)) = held_render_time;
        FLT(GADDR(D_UI_TIME)) = held_ui_time;
        for (int k = 0; k < 4; ++k) FLT(GADDR(D_TEX_PHASES) + 4 * k) = held_phases[k];
        ++held_stats.scenes;
    }
}
/* ---- LAYERDELAY (F38): the delayed player's layer depth on the same delay as his x/y ----
 * #8's smoothing (0x19d920 loop, setter call 0x19da2f) takes as target the z of the PPos current buffer, which in the real
 * frame is PLAYERFIX's delayed B, and the extra frame halved an already-converged step (LAYERFIX): z led x/y by half a
 * step in transit and stepped 1/4 / 3/4 in the approach. Now, for every layered thing (world+0xc0) whose PPos PLAYERFIX
 * delayed in this real frame:
 *  - before the real #8 (main-loop calls 0xba15/0xba0e): B z = the undelayed predicted z, so the game computes its own
 *    30 fps depth Zg(n) exactly;
 *  - the setter call: Zg(n) recorded, the matrix written with z = lerp(Zg(n-1), Zg(n), fe_real_t) (the rest of #8 and the
 *    things attached through the setter see that); no setter call (target reached, first set): z = the same lerp of the
 *    targets, or PLAYERFIX's own halfway z without history;
 *  - after #8: PLAYERFIX's restore record takes the written B as shown and Zg(n) as the game's z (0xbc16 = 30 fps state);
 *  - extra frame: the setter writes Zg(n) (the depth the last real frame's game state drew), not LAYERFIX's lerp.
 * LBP3_60FPS_LAYERDELAY=0/1 (default 1 in mode 23 with PLAYERFIX and LAYERFIX's requirements). */
static int layer_delay;
enum { LD_MAX = 256, LD_OLD_MAX = 64, LD_HIST = 1024 };
/* THINGLAYER (F46): LBP3_60FPS_THINGLAYER=0/1 (default 1 with LAYERDELAY). Delayed layered things that are not the
 * player (the level-1 ice cubes falling forward between layers) have their layered depth +0x1a0 moved with the sim, so
 * #8's smoothing loop never calls the setter for them (target == smoothed z): LAYERDELAY's no-setter path then lerped
 * from +0x1a0 (= the new depth already) and the real frame drew Zg(n) itself, the extra frame Zg(n) again (30 fps steps).
 * With THINGLAYER the no-setter path lerps from the previous real frame's game depth (history) instead, and up to
 * LD_MAX (not 64) layered things are tracked, in a hashed history (LD_HIST slots). */
static int thing_layer;
typedef struct { uint64_t pp; float s_before, z_undelayed, z_mid, z_game, z_written; int pfx, set_called, smoothed; } LdCur;
static LdCur ld_cur[LD_MAX];
static int ld_ncur, ld_active;
typedef struct { uint64_t pp; float zg[2]; uint32_t zp[2]; uint32_t nw; } LdHist;
static LdHist ld_hist[LD_HIST];
static const unsigned ld_nhist = LD_HIST; /* slots (pp == 0: empty) */
static size_t ld_hslot(uint64_t pp) { return (size_t)((pp >> 4) * 0x9e3779b97f4a7c15ull >> 52) & (LD_HIST - 1); }
static LdHist *ld_hist_find(uint64_t pp, int create) {
    size_t h = ld_hslot(pp), reuse = LD_HIST;
    for (unsigned k = 0; k < LD_HIST; ++k, h = (h + 1) & (LD_HIST - 1)) {
        if (ld_hist[h].pp == pp) return &ld_hist[h];
        if (!ld_hist[h].pp) { if (reuse == LD_HIST) reuse = h; break; }
        if (reuse == LD_HIST && ld_hist[h].zp[ld_hist[h].nw] + 2 < pose_pass) reuse = h; /* stale (not seen for 2 passes) */
    }
    if (!create || reuse == LD_HIST) return NULL;
    memset(&ld_hist[reuse], 0, sizeof(LdHist));
    ld_hist[reuse].pp = pp;
    return &ld_hist[reuse];
}
static int ld_extra_handled(uint64_t pp) { /* extra frame: the setter hook writes Zg(n) for this PPos */
    const LdHist *h = ld_hist_find(pp, 0);
    const PrevPos *e = h ? prev_find(pp) : NULL;
    return h && h->zp[h->nw] + 1 == pose_pass && e && e->delayed_pass == obj_pass && e->pred_pass + PFX_STICKY > obj_pass;
}
static void ld_hist_push(LdHist *h, float z) {
    if (h->zp[h->nw] != pose_pass) h->nw ^= 1;
    h->zg[h->nw] = z; h->zp[h->nw] = pose_pass;
}
/* the shown depth for this real frame given the game's Zg(n) */
static float ld_real_z(const LdCur *c, float zg) {
    if (c->smoothed && (!thing_layer || c->set_called)) return c->s_before + (zg - c->s_before) * fe_real_t; /* +0x1a0 before #8 = the depth the last pass drew */
    const LdHist *h = ld_hist_find(c->pp, 0);
    if (h && h->zp[h->nw] + 1 == pose_pass) return h->zg[h->nw] + (zg - h->zg[h->nw]) * fe_real_t;
    return c->z_mid;
}
static void lbp3_layer_set_body(uint64_t pp, const Mat16 *m, uint64_t a, uint64_t frame);
static ABI void lbp3_layer_set_hook(uint64_t pp, const Mat16 *m, uint64_t a, uint64_t frame) {
    const double t0 = now_ms();
    lbp3_layer_set_body(pp, m, a, frame);
    ld_set_ms += now_ms() - t0; ++ld_set_calls;
}
static void lbp3_layer_set_body(uint64_t pp, const Mat16 *m, uint64_t a, uint64_t frame) {
    const LayerSetFn set = (LayerSetFn)GADDR(G_PPOS_SET_WORLD_L);
    if (layer_delay && m) {
        if (ld_active && !in_extra_frame) {
            for (int k = 0; k < ld_ncur; ++k)
                if (ld_cur[k].pp == pp) {
                    Mat16 mm = *m;
                    ld_cur[k].set_called = 1;
                    ld_cur[k].z_game = m->m[14];
                    mm.m[14] = ld_real_z(&ld_cur[k], m->m[14]);
                    ld_cur[k].z_written = mm.m[14];
                    if (pose_root_dbg >= 2) printf("LBP3 60fps: LDDBG set real pass %u pp %llx game %.2f written %.2f\n", pose_pass,
                                                   (unsigned long long)pp, m->m[14], mm.m[14]);
                    ++ldl.set;
                    set(pp, &mm, a, frame);
                    return;
                }
        } else if (in_extra_frame) {
            const LdHist *h = ld_hist_find(pp, 0);
            if (ld_extra_handled(pp)) {
                Mat16 mm = *m;
                mm.m[14] = h->zg[h->nw];
                if (delay_t < 1.0f && h->zp[h->nw ^ 1] + 1 == h->zp[h->nw]) mm.m[14] = h->zg[h->nw ^ 1] + (h->zg[h->nw] - h->zg[h->nw ^ 1]) * delay_t; /* lbp3: F94 */
                ++ldl.extra_set;
                if (pose_root_dbg >= 2) printf("LBP3 60fps: LDDBG set extra pass %u pp %llx game %.2f written %.2f\n", pose_pass,
                                               (unsigned long long)pp, m->m[14], mm.m[14]);
                set(pp, &mm, a, frame);
                return;
            }
        }
    }
    set(pp, m, a, frame);
}
enum { LD_HASH = 1024 };
static int16_t ld_hash[LD_HASH]; /* PLAYERFIX record index + 1 by PPos (open addressing), rebuilt per real #8 */
static size_t ld_slot(uint64_t pp) { return (size_t)((pp >> 4) * 0x9e3779b97f4a7c15ull >> 54) & (LD_HASH - 1); }
static void layer_delay_before(uint64_t game) {
    ld_ncur = 0;
    const uint64_t w = world_of(game);
    const uint32_t n = w ? RD32(w + WORLD_LAYERED_COUNT) : 0;
    const uint64_t arr = w ? RD64(w + WORLD_LAYERED) : 0;
    if (!arr || n > 1000000) return;
    if (n > ld_layered_max) ld_layered_max = n;
    memset(ld_hash, 0, sizeof(ld_hash));
    for (unsigned i = 0; i < pfx_n; ++i) {
        size_t h = ld_slot(pfx_mod[i].p);
        while (ld_hash[h]) h = (h + 1) & (LD_HASH - 1);
        ld_hash[h] = (int16_t)(i + 1);
    }
    for (uint32_t k = 0; k < n && ld_ncur < (thing_layer ? LD_MAX : LD_OLD_MAX); ++k) {
        const uint64_t t = RD64(arr + 8ull * k);
        const uint64_t pp = t ? RD64(t + LAYER_PPOS) : 0;
        if (!pp) continue;
        unsigned i = pfx_n;
        for (size_t h = ld_slot(pp); ld_hash[h]; h = (h + 1) & (LD_HASH - 1))
            if (pfx_mod[ld_hash[h] - 1].p == pp) { i = (unsigned)ld_hash[h] - 1; break; }
        Mat16 *B = (Mat16 *)(uintptr_t)(pp + PPOS_WORLD_B);
        if (i == pfx_n) { /* delayed but standing still in x/y (PLAYERFIX wrote nothing): a layer move alone; record it */
            const PrevPos *e = prev_find(pp);
            if (!e || e->pass != obj_pass || e->delayed_pass != obj_pass || pfx_n >= PFX_MAX) continue;
            pfx_mod[pfx_n].p = pp; pfx_mod[pfx_n].real = *B; pfx_mod[pfx_n].shown = *B;
            i = pfx_n++;
        }
        if (pose_root_dbg >= 2 && FLT(t + THING_LAYER_Z) != pfx_mod[i].real.m[14]) {
            static unsigned lines;
            if (lines++ < 400)
                printf("LBP3 60fps: LDDBG before pass %u pp %llx cur+%llx B==shown %d Bz %.2f shown %.2f real %.2f s %.2f flags %02x\n", pose_pass,
                       (unsigned long long)pp, (unsigned long long)(RD64(pp + 0x10) - pp), !memcmp(B, &pfx_mod[i].shown, sizeof(Mat16)),
                       B->m[14], pfx_mod[i].shown.m[14], pfx_mod[i].real.m[14], FLT(t + THING_LAYER_Z), RD8(t + LAYER_FLAGS));
        }
        if (RD64(pp + 0x10) != pp + 0xa0) continue; /* the current buffer must be B */
        if (memcmp(B, &pfx_mod[i].shown, sizeof(Mat16))) continue; /* not PLAYERFIX's matrix any more */
        LdCur *c = &ld_cur[ld_ncur++];
        c->pp = pp; c->pfx = (int)i; c->set_called = 0;
        c->s_before = FLT(t + THING_LAYER_Z);
        c->smoothed = c->s_before != -1.0f && !(RD8(t + LAYER_FLAGS) & 0x10);
        c->z_undelayed = pfx_mod[i].real.m[14];
        c->z_mid = pfx_mod[i].shown.m[14];
        B->m[14] = c->z_undelayed;
    }
}
static void layer_delay_after(void) {
    for (int k = 0; k < ld_ncur; ++k) {
        LdCur *c = &ld_cur[k];
        Mat16 *B = (Mat16 *)(uintptr_t)(c->pp + PPOS_WORLD_B);
        float zg;
        if (c->set_called) {
            zg = c->z_game;
            if (B->m[14] != c->z_written) { ++ldl.rewritten; continue; } /* rewritten later in #8 (a bone thing): the game's */
        } else { /* no setter call: the game's depth is the target itself */
            zg = c->z_undelayed;
            if (B->m[14] != c->z_undelayed) { ++ldl.rewritten; continue; }
            B->m[14] = ld_real_z(c, zg);
            ++ldl.unset;
        }
        ld_hist_push(ld_hist_find(c->pp, 1), zg);
        pfx_mod[c->pfx].shown = *B;
        pfx_mod[c->pfx].real.m[14] = zg;
    }
}
/* per present before its flip: each tracked depth against the scheme (real: lerp(Zg(n-1), Zg(n), t), extra: Zg(n)) */
static void layer_delay_present_body(char kind);
static void layer_delay_present(char kind) {
    if (!layer_delay) return;
    const double t0 = now_ms();
    layer_delay_present_body(kind);
    ld_present_ms += now_ms() - t0;
}
static void layer_delay_present_body(char kind) {
    const int x = kind == 'M';
    for (unsigned i = 0; i < ld_nhist; ++i) {
        const LdHist *h = &ld_hist[i];
        const uint32_t nw = h->nw, od = nw ^ 1;
        if (h->zp[nw] + 1 < pose_pass) continue;
        const PrevPos *e = prev_find(h->pp); /* in the world's PPos list this pass (no mem_readable: see pose_entry_live) */
        if (!e || e->pass != obj_pass || (x && e->mid_pass != obj_pass)) continue;
        const float z = FLT(h->pp + PPOS_WORLD_B + 0x38);
        float want;
        if (x) {
            if (h->zp[nw] + 1 != pose_pass || e->delayed_pass != obj_pass) continue;
            want = h->zg[nw];
        } else {
            if (h->zp[nw] != pose_pass || h->zp[od] + 1 != pose_pass) continue;
            want = h->zg[od] + (h->zg[nw] - h->zg[od]) * fe_real_t;
            const float dz = h->zg[nw] - h->zg[od];
            if (fabsf(dz) > 1.0f) { ldl.share += (z - h->zg[od]) / dz; ldl.share_n += 1; }
        }
        const double err = fabs(z - want);
        ldl.err[x] += err; ++ldl.err_n[x];
        if (err > ldl.err_max[x]) ldl.err_max[x] = err;
    }
}
/* #8 in the real frame (main-loop calls 0xba15 / 0xba0e) */
static void things_render_real(uint64_t game, uint32_t fn) {
    const int ld = layer_delay && !in_extra_frame;
    double t0 = 0;
    if (ld) { t0 = now_ms(); layer_delay_before(game); ld_active = 1; ld_cost_ms += now_ms() - t0; }
    ((PtrFn)GADDR(fn))(game);
    if (ld) { t0 = now_ms(); ld_active = 0; layer_delay_after(); ld_cost_ms += now_ms() - t0; }
}
static ABI void lbp3_things_render_off_hook(uint64_t game) { things_render_real(game, G_THINGS_OFFLINE); }
static ABI void lbp3_things_render_on_hook(uint64_t game) { things_render_real(game, G_THINGS_ONLINE); }
/* POSEDELAY: #8's animation batch (0x19dbaf -> 0x32e280(list), real-frame path of its hold stub) */
typedef void (ABI *BatchFn)(uint64_t list);
static ABI void lbp3_anim_batch_hook(uint64_t list) {
    ((BatchFn)GADDR(0x32e280))(list);
    if (pose_delay == 1 && !in_extra_frame) pose_delay_real();
}
/* POSEDELAY: the main loop's scene draw (0xba2f; the extra frame calls 0x43a0 itself) */
static int fc_scene(void);
static volatile uint8_t fc_hide_now;
static volatile uint8_t fc_hide_all;
/* PAGELOG (F70b diagnostics, LBP3_60FPS_PAGELOG=1, needs _TRACE): the Popit page layout word that moved most in the
 * last pass is sampled when the real scene / extra pass draws and written as an 8th trace column per present. */
static int page_log; static uint64_t pl_state, pl_vt; static int pl_w; static uint32_t pl_still;
static void page_log_sample(void) {
    if (!page_log || !pl_state || RD64(pl_state - 0x280) != pl_vt) return;
    pl_val = ((const float *)(uintptr_t)pl_state)[pl_w];
}
static int pe_ncarry; static void page_ease_extra(int on); /* PAGEEASE (F70) */
enum { HP_MAX = 64 };
static uint32_t hp_site[HP_MAX]; static volatile uint32_t hp_cnt[HP_MAX]; static int hp_n;
static void hide_probe_report(void);
static ABI void lbp3_scene_hook(void) {
    const int hide = fc_scene(); /* FREECAM (R17): re-apply; 1 = hide the UI in this draw */
    if (pose_delay == 2) pose_delay_real();
    else if (pose_delay == 1) pose_delay_check_scene();
    peek("S");
    fc_hide_now = (uint8_t)hide;
    page_log_sample();
    ((VoidFn)GADDR(G_SCENE))();
    fc_hide_now = fc_hide_all;
}
/* ---- V: Popit/UI animation state the extra frame's scene draw (#12) advances ----
 * Found with the write probe around extra-pass calls 1..16, level 1, Popit opening and open idle
 * (LBP3_60FPS_PROBE_TRIGGER, all threads; R12_60fps.md section 17). The UI is updated while it is
 * drawn: 0x42deb0 (frame render under the scene draw) -> RenderAdditionalUIItems 0x4050 -> per player
 * 0x6e6580(player+0x40: the Popit's gooey) -> 0x6f6870/0x6f69a0 -> 0x6825f0 -> widget tree
 * 0x654010/0x6539d0 -> widget draw 0x6bbe..:
 *  - flipbook frame counter widget+0xc0: `inc edx` at 0x6bc8c7 (r15 = widget; animated icons, cursor)
 *    and `dec ecx` at 0x6bc92a (the other branch), once per draw: animated widgets ran at 2x.
 *    The extra frame runs with both instructions replaced by a 2-byte nop (66 90): it draws the
 *    frame the last real frame drew; restored right after the extra pass.
 *  - RenderPostCompUI 0x3ef0 -> 0x519380: 47 HUD/prompt springs at 0x13a8200 (stride 0x38) plus the
 *    scalars 0x13a8c48..0x13a8c6b (with a per-draw counter +0xa64 and timer +0xa68), Verlet steps without dt (x += (t-x)*k1 + (x-x_prev)*k2) once per
 *    draw ("Close Popit" prompt pop/bounce): saved before #12 and restored after it.
 * Not held (output of a held clock or of the interpolated camera, rewritten by every draw): the
 * shader-constant copies (0x272960), draw lists (0x502b50), keyframed-mesh outputs (0x15e9e3). */
enum { UI_FLIP_INC = 0x6bc8c7, UI_FLIP_DEC = 0x6bc92a, D_UI_SPRINGS = 0x13a8200, UI_SPRINGS_SIZE = 0xa6c };
static unsigned char ui_springs[UI_SPRINGS_SIZE];

static void ui_flipbook_patch(int hold) { /* main thread; the widget draw runs there only */
    static const unsigned char nop2[2] = {0x66, 0x90}, inc_edx[2] = {0xff, 0xc2}, dec_ecx[2] = {0xff, 0xc9};
    static int writable;
    if (!writable) { /* the loader leaves the text segment read/execute after install: one page (both sites) RWX */
#ifdef _WIN32
        DWORD old;
        writable = VirtualProtect(g + (UI_FLIP_INC & ~0xfffu), 0x1000, PAGE_EXECUTE_READWRITE, &old) ? 1 : -1;
#else
        writable = mprotect(g + (UI_FLIP_INC & ~0xfffu), 0x1000, PROT_READ | PROT_WRITE | PROT_EXEC) ? -1 : 1;
#endif
        if (writable < 0) printf("LBP3 60fps: V: flipbook sites not writable, not held\n");
    }
    if (writable < 0) return;
    memcpy(g + UI_FLIP_INC, hold ? nop2 : inc_edx, 2);
    memcpy(g + UI_FLIP_DEC, hold ? nop2 : dec_ecx, 2);
}
static void ui_hold_before(int i) {
    if (ui_hold && i == 1 + MID_SCENE) memcpy(ui_springs, g + D_UI_SPRINGS, UI_SPRINGS_SIZE);
}
static void ui_hold_after(int i) {
    if (ui_hold && i == 1 + MID_SCENE) { memcpy(g + D_UI_SPRINGS, ui_springs, UI_SPRINGS_SIZE); ++ui_held_scenes; }
}
static void probe_at(int i, int after) {
    if (!after && i == probe_from) lbp3_probe_before_mid();
    if (after && i == probe_to) lbp3_probe_after_mid();
}

/* LBP3_60FPS_SMOOTHPROBE=<report file> (F41 diagnostics, default off): which memory does the extra frame's RenderPrep
 * change only when the game's render smoothing has state to lose (first extra frame after >= 30 single-present passes,
 * e.g. after toggling 60 fps off and on)? Stage 0: steady 60 fps extra frame -> pages changed (S). Stage 1: first extra
 * frame after a 30 fps period -> pages changed (F); candidates = F - S. Stage 2: next such frame -> word diff of the
 * candidate pages around the extra RenderPrep (before / after as hex and float). */
static FILE *sp_out; static double sp_from; static int sp_force; static int sp_stage; static unsigned sp_single, sp_steady;
typedef struct { uint64_t a, h; } SpPage;
static SpPage *sp_s, *sp_c; static size_t sp_ns, sp_nc;
static SpPage *sp_pre; static size_t sp_npre, sp_cap;
static unsigned char *sp_copy;
static uint64_t sp_hash(const uint64_t *p) {
    uint64_t a = 0, b = 0;
    for (int i = 0; i < 512; i += 2) { a = (a ^ p[i]) * 0x9e3779b97f4a7c15ull; b = (b ^ p[i + 1]) * 0xc2b2ae3d27d4eb4full; }
    return a ^ (b << 1);
}
static size_t sp_hash_all(SpPage **out, size_t *cap) {
    size_t n = 0;
    for (uint64_t a = 0x1000000000ull; a < 0xfc00000000ull;) {
        MEMORY_BASIC_INFORMATION m;
        if (!VirtualQuery((void *)(uintptr_t)a, &m, sizeof(m))) break;
        const uint64_t s0 = (uint64_t)(uintptr_t)m.BaseAddress, e = s0 + m.RegionSize;
        if (m.State == MEM_COMMIT && m.Type != MEM_IMAGE && !(m.Protect & (PAGE_GUARD | PAGE_NOACCESS)) &&
            (m.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_EXECUTE_READWRITE | PAGE_WRITECOPY)))
            for (uint64_t p = s0; p < e; p += 4096) {
                if (n == *cap) { *cap = *cap ? *cap * 2 : (1 << 20); *out = realloc(*out, *cap * sizeof(SpPage)); }
                (*out)[n].a = p; (*out)[n].h = sp_hash((const uint64_t *)(uintptr_t)p); ++n;
            }
        a = e > a ? e : a + 4096;
    }
    return n;
}
static int sp_cmp(const void *x, const void *y) { const uint64_t a = ((const SpPage *)x)->a, b = ((const SpPage *)y)->a; return a < b ? -1 : a > b; }
static SpPage *sp_find(SpPage *v, size_t n, uint64_t a) { SpPage k = {a, 0}; return n ? bsearch(&k, v, n, sizeof(SpPage), sp_cmp) : NULL; }
static int sp_active;
static void smooth_probe_before(void) {
    sp_active = 0;
    if (!sp_out || sp_stage > 2) return;
    const unsigned single = sp_single; sp_single = 0;
    if (now_ms() < sp_from) return;
    if (sp_stage == 0) { if (++sp_steady < 30) return; }
    else if (single < 10) return;
    sp_active = 1;
    const double t0 = now_ms();
    if (sp_stage < 2) sp_npre = sp_hash_all(&sp_pre, &sp_cap);
    else {
        free(sp_copy); sp_copy = malloc(sp_nc * 4096 + 1);
        for (size_t i = 0; i < sp_nc; ++i) memcpy(sp_copy + i * 4096, (const void *)(uintptr_t)sp_c[i].a, 4096);
    }
    fprintf(sp_out, "stage %d before: %zu pages, %.0f ms, single passes before %u\n", sp_stage, sp_stage < 2 ? sp_npre : sp_nc, now_ms() - t0, single);
}
static void smooth_probe_after(void) {
    if (!sp_active) return;
    sp_active = 0;
    if (sp_stage < 2) {
        size_t n = 0, chg = 0;
        SpPage *post = NULL; size_t pcap = 0; const size_t npost = sp_hash_all(&post, &pcap); /* region-wise (VirtualQuery per page is ~0.1 ms) */
        for (size_t j = 0; j < npost; ++j) {
            const SpPage *pre = sp_find(sp_pre, sp_npre, post[j].a);
            if (!pre || pre->h == post[j].h) continue;
            SpPage rec = *pre;
            ++chg;
            if (sp_stage == 0) { sp_s = realloc(sp_s, (n + 1) * sizeof(SpPage)); sp_s[n++] = rec; }
            else if (!sp_find(sp_s, sp_ns, rec.a)) { sp_c = realloc(sp_c, (n + 1) * sizeof(SpPage)); sp_c[n++] = rec; }
        }
        free(post);
        if (sp_stage == 0) sp_ns = n; else sp_nc = n;
        fprintf(sp_out, "stage %d after: %zu pages changed, kept %zu\n", sp_stage, chg, n);
        if (sp_stage == 1) for (size_t i = 0; i < sp_nc; ++i) fprintf(sp_out, "cand %llx\n", (unsigned long long)sp_c[i].a);
    } else {
        unsigned lines = 0;
        for (size_t i = 0; i < sp_nc && lines < 3000000; ++i)
            for (int w = 0; w < 1024 && lines < 3000000; ++w) {
                uint32_t b, a; memcpy(&b, sp_copy + i * 4096 + 4 * w, 4); a = RD32(sp_c[i].a + 4 * w);
                if (a == b) continue;
                float fb, fa; memcpy(&fb, &b, 4); memcpy(&fa, &a, 4);
                fprintf(sp_out, "W %llx %08x %08x %.4f %.4f\n", (unsigned long long)(sp_c[i].a + 4 * w), b, a, fb, fa); ++lines;
            }
        fprintf(sp_out, "stage 2 done: %u words\n", lines);
    }
    fflush(sp_out);
    ++sp_stage;
    sp_force = 40; /* 40 single-present passes (30 fps: the game's smoothing state builds up again) before the next stage */
}

/* SMOOTHFIX (F41, LBP3_60FPS_SMOOTHFIX=0/1): RenderPrep stamps every call (inc [0x1061a04] at 0x251908) and its
 * predicted world step passes that stamp to the body updates (0x19d130 at 0x2540f9 / 0x2541b2, 0x17d000 at 0x254149).
 * The game eases the render copy of predicted physics bodies out of a misprediction (30 fps at rest: A - 17.9 u; landings
 * eased out over ~1 s) only when the stamps of consecutive updates are consecutive. With the extra frame's RenderPrep the
 * stamp advanced twice per pass, so the easing restarted from zero every pass (rest A - 2.7 u, landings snap up 84 + 84 u).
 * The body updates now get the stamp minus the number of extra RenderPreps so far: consecutive, as at 30 fps. The global
 * stamp is left alone (holding it back crashed: other users need it unique per RenderPrep). */
enum { BODY_UPD_CALL1 = 0x2540f9, BODY_UPD_CALL2 = 0x2541b2, BODY_ONE_CALL = 0x254149, G_BODY_UPD = 0x19d130, G_BODY_ONE = 0x17d000,
       D_PREP_STAMP = 0x1061a04 };
static int smooth_fix;
static uint32_t sm_extra_preps; static unsigned sm_calls;
typedef void (ABI *BodyUpdFn)(uint64_t w, uint64_t l, uint64_t stamp, uint64_t c, uint64_t r8, uint64_t r9, __m128 f);
typedef void (ABI *BodyOneFn)(uint64_t b, uint64_t stamp, uint64_t d, uint64_t c, uint64_t r8, uint64_t r9, __m128 f);
static uint64_t sm_stamp(uint64_t stamp) {
    if (!smooth_fix || in_extra_frame) return stamp;
    ++sm_calls;
    return (uint64_t)(uint32_t)((uint32_t)stamp - sm_extra_preps);
}
static ABI void lbp3_body_upd_hook(uint64_t w, uint64_t l, uint64_t stamp, uint64_t c, uint64_t r8, uint64_t r9, __m128 f) {
    ((BodyUpdFn)GADDR(G_BODY_UPD))(w, l, sm_stamp(stamp), c, r8, r9, f);
}
static void oj_body_log(uint64_t b, uint32_t stamp, int after);
static ABI void lbp3_body_one_hook(uint64_t b, uint64_t stamp, uint64_t d, uint64_t c, uint64_t r8, uint64_t r9, __m128 f) {
    oj_body_log(b, (uint32_t)stamp, 0);
    ((BodyOneFn)GADDR(G_BODY_ONE))(b, sm_stamp(stamp), d, c, r8, r9, f);
    oj_body_log(b, (uint32_t)stamp, 1);
}
/* F52b OFFJUMP_BODY=<from s>,<to s> (with OFFJUMP): every 0x17d000 body update in the window, before (b) and after (a):
 * body, PPos (thing+0x40), A/B translation, state (+0x140) pos +0x10, +0x20, angle +0x30, +0x40, body +0x148..+0x150. */
static void oj_body_log(uint64_t b, uint32_t stamp, int after) {
    static int init; static double from, to;
    if (!init) { init = 1; const char *v = getenv("LBP3_OFFJUMP_BODY"); if (v && *v && oj_t0 > 0) { from = oj_t0 + atof(v) * 1000.0; const char *c = strchr(v, 0x2c); to = c ? oj_t0 + atof(c + 1) * 1000.0 : from + 3000.0; } }
    if (!oj_log || !to) return;
    const double t = now_ms();
    if (t < from || t > to || (b >> 36) != 1) return;
    const uint64_t th = RD64(b + 8), pp = (th >> 36) == 1 ? RD64(th + 0x40) : 0, stt = RD64(b + 0x140);
    fprintf(oj_log, "BD%c %u %u b %llx pp %llx", after ? 'a' : 'b', oj_n, stamp, (unsigned long long)b, (unsigned long long)pp);
    if ((pp >> 36) == 1) fprintf(oj_log, " A %.2f %.2f B %.2f %.2f a0 %.3f %.3f b0 %.3f %.3f", RDF(pp + 0x90), RDF(pp + 0x94), RDF(pp + 0x110), RDF(pp + 0x114), RDF(pp + 0x60), RDF(pp + 0x64), RDF(pp + 0xe0), RDF(pp + 0xe4));
    if ((stt >> 36) == 1) { fprintf(oj_log, " st"); for (int k = 0x10; k < 0x50; k += 4) fprintf(oj_log, " %.4g", RDF(stt + k)); }
    fprintf(oj_log, " bo %.4g %u %.4g %.4g %.4g %.4g %.4g\n", RDF(b + 0x148), RD32(b + 0x14c), RDF(b + 0x150), RDF(b + 0x160), RDF(b + 0x164), RDF(b + 0x170), RDF(b + 0x174));
}
/* lbp3: B3-MANGLE diagnostics (LIVEFILE "B3HOLD=<hex>": an image offset, or an absolute address above the image, whose 32-bit word is
 * saved at the extra frame's start and put back at its end; "B3HOLDCLR=1" empties the list): which per-present counter drives an effect */
static uint64_t b3m_hold_a[64]; static uint32_t b3m_hold_v[64]; static unsigned b3m_hold_n;
static void b3m_hold_begin(void) { for (unsigned i = 0; i < b3m_hold_n; ++i) b3m_hold_v[i] = *(volatile uint32_t *)(uintptr_t)b3m_hold_a[i]; }
static void b3m_hold_end(void) { for (unsigned i = 0; i < b3m_hold_n; ++i) *(volatile uint32_t *)(uintptr_t)b3m_hold_a[i] = b3m_hold_v[i]; }
/* lbp3: B4-BLINK diagnostics (LIVEFILE "B4SCAN=<n>[,<abs start hex>,<len hex>]"): snapshots of the image data (or the given range) at the
 * next n presents (after their scene draw), then every 32-bit word that stepped by the same nonzero amount at every present: integers by
 * 1..4, floats by 1e-4..2 (per-present clocks). Logged as B4SCAN lines. */
static unsigned b4s_want, b4s_have; static uint64_t b4s_a, b4s_len; static uint32_t *b4s_buf; static char b4s_kind[64];
static void b4b_scan_present(char kind) {
    if (!b4s_want) return;
    if (!b4s_buf) {
        if (!b4s_a) { b4s_a = GADDR(0x1060000); b4s_len = 0x141a4b8 - 0x1060000; }
        b4s_len &= ~3ull; b4s_buf = malloc(b4s_len * b4s_want); b4s_have = 0;
        if (!b4s_buf || !mem_readable(b4s_a, b4s_len)) { printf("LBP3 60fps: B4SCAN: range not readable%c", 10); free(b4s_buf); b4s_buf = NULL; b4s_want = 0; return; }
    }
    memcpy((char *)b4s_buf + b4s_len * b4s_have, (const void *)(uintptr_t)b4s_a, b4s_len);
    b4s_kind[b4s_have] = kind;
    if (++b4s_have < b4s_want) return;
    const size_t nw = b4s_len / 4; unsigned hits = 0;
    b4s_kind[b4s_have] = 0;
    printf("LBP3 60fps: B4SCAN %u presents %s range %llx+%llx%c", b4s_have, b4s_kind, (unsigned long long)b4s_a, (unsigned long long)b4s_len, 10);
    for (size_t w = 0; w < nw && hits < 300; ++w) {
        const uint32_t *c = b4s_buf + w;
        const uint32_t di = c[nw] - c[0];
        int ok_i = di >= 1 && di <= 4;
        for (unsigned k = 2; ok_i && k < b4s_have; ++k) ok_i = c[nw * k] - c[nw * (k - 1)] == di;
        float f0, f1; memcpy(&f0, &c[0], 4); memcpy(&f1, &c[nw], 4);
        const float df = f1 - f0;
        int ok_f = !ok_i && isfinite(f0) && fabsf(df) >= 1e-4f && fabsf(df) <= 2.0f && fabsf(f0) < 1e7f;
        for (unsigned k = 2; ok_f && k < b4s_have; ++k) {
            float a, b; memcpy(&a, &c[nw * (k - 1)], 4); memcpy(&b, &c[nw * k], 4);
            ok_f = fabsf((b - a) - df) <= 1e-3f * fabsf(df) + 2e-6f * fabsf(b);
        }
        if (!ok_i && !ok_f) continue;
        ++hits;
        const uint64_t a = b4s_a + 4 * w, off = a - GADDR(0);
        if (ok_i) printf("B4SCAN %llx (img %llx) int step %u: %u .. %u%c", (unsigned long long)a, (unsigned long long)off, di, c[0], c[nw * (b4s_have - 1)], 10);
        else { float fl; memcpy(&fl, &c[nw * (b4s_have - 1)], 4); printf("B4SCAN %llx (img %llx) float step %.6g: %.6g .. %.6g%c", (unsigned long long)a, (unsigned long long)off, df, f0, fl, 10); }
    }
    printf("LBP3 60fps: B4SCAN done, %u words%c", hits, 10);
    free(b4s_buf); b4s_buf = NULL; b4s_want = 0; b4s_a = 0;
}
/* lbp3: B4-BLINK diagnostics (LIVEFILE "B4HEAP=<n>"): the same per-present stepping test over the guest's mapped memory
 * (committed read-write regions in 0x1000000000..0x1100000000 below 1 GB each): a full copy at the first present, candidates (words that
 * stepped by an int 1..4 or a float 1e-4..2) at the second, the candidates checked at the next n-2 presents. B4HEAP lines. */
static unsigned b4h_want, b4h_have; static char b4h_kind[64];
static struct { uint64_t a; size_t len; uint32_t *copy; } b4h_reg[64]; static unsigned b4h_nreg;
static struct { uint64_t a; uint32_t last, step; uint8_t isf, ok; } *b4h_c; static size_t b4h_nc, b4h_capc;
static void b4h_free(void) { for (unsigned i = 0; i < b4h_nreg; ++i) free(b4h_reg[i].copy); b4h_nreg = 0; free(b4h_c); b4h_c = NULL; b4h_nc = b4h_capc = 0; }
static int b4h_stepf(uint32_t x0, uint32_t x1, uint32_t *step) {
    float f0, f1; memcpy(&f0, &x0, 4); memcpy(&f1, &x1, 4);
    const float d = f1 - f0;
    if (!isfinite(f0) || !isfinite(f1) || fabsf(f0) > 1e6f || fabsf(d) < 1e-4f || fabsf(d) > 2.0f) return 0;
    memcpy(step, &d, 4); return 1;
}
static void b4b_heap_present(char kind) {
    if (!b4h_want) return;
#ifdef _WIN32
    if (b4h_have == 0) {
        b4h_free(); size_t total = 0;
        for (uint64_t a = 0x1000000000ull; a < 0x1100000000ull && b4h_nreg < 64;) {
            MEMORY_BASIC_INFORMATION mbi;
            if (!VirtualQuery((void *)(uintptr_t)a, &mbi, sizeof(mbi))) break;
            const uint64_t base = (uint64_t)(uintptr_t)mbi.BaseAddress, end = base + mbi.RegionSize;
            if (mbi.State == MEM_COMMIT && (mbi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) && !(mbi.Protect & PAGE_GUARD) &&
                mbi.RegionSize < (1ull << 30) && total + mbi.RegionSize < (3ull << 30)) {
                uint32_t *c = malloc(mbi.RegionSize);
                if (c) { memcpy(c, (const void *)(uintptr_t)base, mbi.RegionSize); b4h_reg[b4h_nreg].a = base; b4h_reg[b4h_nreg].len = mbi.RegionSize; b4h_reg[b4h_nreg].copy = c; ++b4h_nreg; total += mbi.RegionSize; }
            }
            a = end > a ? end : a + 0x1000;
        }
        printf("LBP3 60fps: B4HEAP: %u regions, %llu MB copied%c", b4h_nreg, (unsigned long long)(total >> 20), 10);
    } else if (b4h_have == 1) {
        for (unsigned r = 0; r < b4h_nreg; ++r) {
            const uint32_t *o = b4h_reg[r].copy, *n = (const uint32_t *)(uintptr_t)b4h_reg[r].a; const size_t nw = b4h_reg[r].len / 4;
            for (size_t w = 0; w < nw; ++w) {
                const uint32_t x0 = o[w], x1 = n[w]; if (x0 == x1) continue;
                uint32_t st; uint8_t isf;
                if (x1 - x0 >= 1u && x1 - x0 <= 4u) { st = x1 - x0; isf = 0; } else if (b4h_stepf(x0, x1, &st)) isf = 1; else continue;
                if (b4h_nc == b4h_capc) { b4h_capc = b4h_capc ? b4h_capc * 2 : 65536; void *q = realloc(b4h_c, b4h_capc * sizeof(*b4h_c)); if (!q) break; b4h_c = q; }
                b4h_c[b4h_nc].a = b4h_reg[r].a + 4 * w; b4h_c[b4h_nc].last = x1; b4h_c[b4h_nc].step = st; b4h_c[b4h_nc].isf = isf; b4h_c[b4h_nc].ok = 1; ++b4h_nc;
            }
            free(b4h_reg[r].copy); b4h_reg[r].copy = NULL;
        }
        b4h_nreg = 0;
        printf("LBP3 60fps: B4HEAP: %zu candidates after 2 presents%c", b4h_nc, 10);
    } else {
        for (size_t i = 0; i < b4h_nc; ++i) {
            if (!b4h_c[i].ok) continue;
            const uint32_t x = *(volatile uint32_t *)(uintptr_t)b4h_c[i].a;
            if (!b4h_c[i].isf) b4h_c[i].ok = x - b4h_c[i].last == b4h_c[i].step;
            else { float f0, f1, st; memcpy(&f0, &b4h_c[i].last, 4); memcpy(&f1, &x, 4); memcpy(&st, &b4h_c[i].step, 4);
                   b4h_c[i].ok = isfinite(f1) && fabsf((f1 - f0) - st) <= 1e-3f * fabsf(st) + 2e-6f * fabsf(f1); }
            b4h_c[i].last = x;
        }
    }
#endif
    b4h_kind[b4h_have] = kind;
    if (++b4h_have < b4h_want) return;
    b4h_kind[b4h_have] = 0; unsigned hits = 0;
    printf("LBP3 60fps: B4HEAP %u presents %s%c", b4h_have, b4h_kind, 10);
    for (size_t i = 0; i < b4h_nc && hits < 3000; ++i) { /* floats one per line; ints only the first of each (step, value) */
        if (!b4h_c[i].ok) continue;
        if (b4h_c[i].isf) { ++hits; float f, st; memcpy(&f, &b4h_c[i].last, 4); memcpy(&st, &b4h_c[i].step, 4); printf("B4HEAP %llx float step %.6g now %.6g%c", (unsigned long long)b4h_c[i].a, st, f, 10); continue; }
        unsigned same = 0; size_t first = i;
        for (size_t j = 0; j < b4h_nc; ++j) if (b4h_c[j].ok && !b4h_c[j].isf && b4h_c[j].step == b4h_c[i].step && b4h_c[j].last == b4h_c[i].last) { if (!same) first = j; ++same; }
        if (first != i) continue;
        ++hits; printf("B4HEAP %llx int step %u now %u (%u words)%c", (unsigned long long)b4h_c[i].a, b4h_c[i].step, b4h_c[i].last, same, 10);
    }
    printf("LBP3 60fps: B4HEAP done, %u words%c", hits, 10);
    b4h_free(); b4h_want = 0; b4h_have = 0;
}
/* lbp3: B4-BLINK diagnostics (LIVEFILE "B4CB=<n>[,<abs addr hex>]"): at the next n presents, the time constant (+0x18) of the blinking
 * material's PS constant block (pattern 1,1,0,0,1,1,t,-0,22 at 64-byte alignment in the constant ring 0x10caa00000 / 0x10d5e00000, 16 MB each)
 * next to the per-present counters (image words from B4SCAN, and the word at the given address): which counter t is made from. B4CB lines. */
static unsigned b4c_want; static uint64_t b4c_extra;
static void b4b_cb_present(char kind) {
    if (!b4c_want) return;
    --b4c_want;
    static const uint64_t rings[2] = {0x10caa00000ull, 0x10d5e00000ull};
    float ts[8]; unsigned nt = 0;
    for (int r = 0; r < 2; ++r) {
        if (!mem_readable(rings[r], 16u << 20)) continue;
        for (uint64_t a = rings[r]; a < rings[r] + (16u << 20) && nt < 8; a += 64) {
            const volatile uint32_t *w = (const volatile uint32_t *)(uintptr_t)a;
            if (w[0] != 0x3f800000u || w[1] != 0x3f800000u || w[2] || w[3] || w[4] != 0x3f800000u || w[5] != 0x3f800000u || w[7] != 0x80000000u || w[8] != 0x41b00000u) continue;
            float t; uint32_t x = w[6]; memcpy(&t, &x, 4);
            int dup = 0; for (unsigned k = 0; k < nt; ++k) if (ts[k] == t) dup = 1;
            if (!dup) ts[nt++] = t;
        }
    }
    static const uint32_t ctr[] = {0x1061a04, 0x10628e4, 0x1192ad4, 0x1202b54, 0x120ac7c, 0x120ac80, 0x12a4544, 0x12ecf98, 0x132a910, 0x132fcd8, 0x133aad4, 0x133aadc};
    printf("B4CB %c %.1f t", kind, now_ms());
    for (unsigned k = 0; k < nt; ++k) printf(" %.5f", (double)ts[k]);
    printf(" |");
    for (unsigned k = 0; k < sizeof(ctr) / sizeof(ctr[0]); ++k) printf(" %x=%u", ctr[k], RD32(GADDR(ctr[k])));
    if (b4c_extra && mem_readable(b4c_extra, 4)) printf(" x=%u", *(volatile uint32_t *)(uintptr_t)b4c_extra);
    printf(" mirror=%u%c", mirror ? *mirror : 0u, 10);
}
static void f94_delay_apply(void);
static void f94_delay_restore(void);
/* lbp3: B5-CULL SCENELIST (LBP3_B5CULL_SCENELIST=0 off, default on with B3-MANGLE CULL): B3's CULL left the visible list
 * 0x130a8b8 empty in the extra frames. That also dropped the things the scene draw issues from it: the burning-material
 * paint (vs a0199dbc, depth EQUAL over its depth-only prepass; drawn under the frame render 0x42d6e0) was drawn only in
 * the real frames, so a burning block showed as a sky-coloured box in every extra present (CHK5: 46 of 60 at Auto).
 * Measured (B5_CULL.md): the culling itself writes nothing but the list; the prize-bubble icon is stepped by a reader of
 * the list in the scene draw (#12) OUTSIDE its direct reader calls (list shown in all of #12: 2x; list shown only inside
 * the calls below: 1x, block drawn). So the extra frame culls again (a fresh list: the old one is stale after the next
 * sim step), the list reads as empty for the whole extra pass, and the scene draw's direct reader calls see it:
 * 0x579d -> 0x1944b0 (visible-thing messages), 0x5a83 / 0x5aa8 -> 0x42d6e0 (frame render: additional / post-comp UI items,
 * script UI pass 0x1948e0, the burning paint), 0x5b0d -> 0x6ec980 and 0x5b16 -> 0x37a10 (world views -> 0x402f80),
 * 0x5b52 -> 0x58f290 (frontend path to 0x42d6e0). Real frames are not touched. */
typedef ABI uint64_t (*B5SFn)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
static const struct { uint32_t site, target; } b5_sites[] = {
    {0x579d, 0x1944b0}, {0x5a83, 0x42d6e0}, {0x5aa8, 0x42d6e0}, {0x5b0d, 0x6ec980}, {0x5b16, 0x37a10}, {0x5b52, 0x58f290}};
enum { B5_NSITES = sizeof(b5_sites) / sizeof(b5_sites[0]) };
static uint64_t b5_tgt[B5_NSITES]; /* what each site called before (the game's function, or a stub already there: FREECAM) */
static unsigned long b5_shown;
static uint64_t b5_call(int k, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f) {
    const B5SFn fn = (B5SFn)(uintptr_t)b5_tgt[k];
    if (!in_extra_frame || !b5_n) return fn(a, b, c, d, e, f);
    volatile uint32_t *cnt = (volatile uint32_t *)(uintptr_t)GADDR(0x130a8c0);
    const uint32_t was = *cnt;
    *cnt = b5_n;
    ++b5_shown;
    const uint64_t r = fn(a, b, c, d, e, f);
    *cnt = was;
    return r;
}
#define B5S(k) static ABI uint64_t b5_site_##k(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f) { return b5_call(k, a, b, c, d, e, f); }
B5S(0) B5S(1) B5S(2) B5S(3) B5S(4) B5S(5)
#undef B5S
static void *const b5_site_fns[B5_NSITES] = {(void *)b5_site_0, (void *)b5_site_1, (void *)b5_site_2,
                                             (void *)b5_site_3, (void *)b5_site_4, (void *)b5_site_5};
static void b5_gate(int i, int after) { /* around every extra-pass call (CALL); #7 is the culling */
    if (!b5_scene) return;
    volatile uint32_t *cnt = (volatile uint32_t *)(uintptr_t)GADDR(0x130a8c0);
    if (i == 7) { if (after) b5_n = *cnt; return; }
    if (i > 7 && i <= 16 && !after) *cnt = 0;
}
static void run_mid(uint64_t game, float alpha, int objects, double t_start) {
    const unsigned m = mid_mask & ~extra_skip_mids();
    /* CALL(i, id, ...): extra-pass call i (extra_calls index) = mid step id; the probe window and
     * the held clocks (T) bracket it even when it does not run. */
#define CALL(i, id, ...) do { b5_gate(i, 0); probe_at(i, 0); held_before(i); ui_hold_before(i); if (m & (1u << (id))) { __VA_ARGS__; } b5_gate(i, 1); \
                             ui_hold_after(i); held_after(i); probe_at(i, 1); } while (0)
    reveal_extra_begin(); /* F40: animated mesh times halfway (restored below) */
    b3m_hold_begin(); /* lbp3: B3-MANGLE diagnostics */
    wobble_set(1); /* F55: no new sketch-wobble offset in the extra frame */
    probe_at(EX_PREP, 0);
    held_before(EX_PREP);
    smooth_probe_before();
    if (objects) RD8(GADDR(D_PAL)) = 1; /* RenderPrep: job 0x16 (PBodyUpdate) with frac alpha-1 */
    const int prep = dbg_mid_prep && !(extra_skip & 1u) ? ((PrepFn)GADDR(G_RENDER_PREP))(game, objects ? 0.5f : alpha)
                                  : (int)RD32(game + 0x3e4);
    if (objects) RD8(GADDR(D_PAL)) = 0;
    *(volatile uint32_t *)(uintptr_t)(game + 0x3e4) = (uint32_t)prep;
    if (dbg_mid_prep && !(extra_skip & 1u)) ++sm_extra_preps; /* SMOOTHFIX: RenderPreps that advanced the stamp outside the real frame */
    held_after(EX_PREP);
    probe_at(EX_PREP, 1);
    if (pose_track) pose_apply(pose_interp); /* X: poses half a step ahead (restored below) */
    if (delay_t < 1.0f) f94_delay_apply(); /* lbp3: F94: delay-scheme state on its segment (restored below) */
    fc_reassert(); /* FREECAM (R17b): whatever the extra RenderPrep wrote */
    CALL(1, MID_UI_UPDATE, ((VoidFn)GADDR(G_UI_UPDATE))());
    CALL(2, MID_FRONTEND_UPDATE, frontend_call(0x28));
    CALL(3, MID_PLAYER_COLOURS, ((PtrFn)GADDR(G_PLAYER_COLOURS))(GADDR(D_PLAYER_COLOURS)));
    CALL(4, MID_WORLD_DEFERRED, ((PtrFn)GADDR(G_WORLD_DEFERRED))(game));
    CALL(5, MID_WEBCAM, ((VoidFn)GADDR(G_WEBCAM))());
    CALL(6, MID_UI_SMOOTH, ((PtrFn)GADDR(G_UI_SMOOTH))(RD64(RD64(GADDR(D_UI_MANAGER)))));
    fc_reassert();
    CALL(7, MID_CULL, ((PtrFn)GADDR(G_CULL))(world_of(game)));
    CALL(8, MID_THINGS,
         if (((BoolFn)GADDR(G_IS_ONLINE))() & 0xff) ((PtrFn)GADDR(G_THINGS_ONLINE))(game);
         else ((PtrFn)GADDR(G_THINGS_OFFLINE))(game));
    CALL(9, MID_THINGS_EVERY_PASS, ((PtrFn)GADDR(G_THINGS_EVERY_PASS))(game));
    /* lbp3: F96 FADETICK: #10 0x266300 steps the dim overlay x += (target - x) * k in [game+0x68] on every call (0x266420), the dark flash behind a Home menu move:
     * about 450 ms at 30, 220 at 60, 90 at 150/s. Above 60 fixed it runs only in presents that advance the 60 pace counter, so it keeps the 60 fixed pace at any rate. */
    if (fps_n > 2 && f96_fade_tick && !f96_tick_new) ++f96_fade_skipped;
    else CALL(10, MID_FADE, ((PtrFn)GADDR(G_FADE))(game));
    fc_reassert();
    CALL(11, MID_CAMERA_CONSTANTS, ((VoidFn)GADDR(G_CAMERA_CONSTANTS))());
    fc_reassert();
    f87_sample(1);
    CALL(12, MID_SCENE, ((VoidFn)GADDR(G_SCENE))());
    CALL(13, MID_DRAW_LISTS_RESET, ((PtrFn)GADDR(G_DRAW_LISTS_RESET))(GADDR(D_DRAW_LISTS)));
    CALL(14, MID_PLAYERS_RENDER,
         const uint64_t w = world_of(game);
         ((PtrFn)GADDR(G_PLAYERS_RENDER))(w);
         if (w) ((Ptr2Fn)GADDR(G_WORLD_RENDER_NOTE))(GADDR(D_WORLD_RENDER_NOTE), w));
    CALL(15, MID_FRONTEND_RENDER, frontend_call(0x30));
    CALL(16, MID_GENERATED_MESHES, ((IntFn)GADDR(G_GENERATED_MESHES))(1));
    const double cpu = now_ms() - t_start;
    st.mid_cpu_ms += cpu;
    if (cpu > st.mid_cpu_max_ms) st.mid_cpu_max_ms = cpu;
    trace_present('M', game);
    b1_dbg_present('M');
    bone_dump('M');
    layer_dbg_present('M');
    f89_dbg_present('M');
    sack_dbg_present('M');
    pose_delay_present('M');
    layer_delay_present('M');
    obj_log_present('M');
    eye_dbg_present('M');
    const int do_flip = dbg_mid_flip && !(extra_skip & (1u << EX_FLIP));
    const int hide_cut = ((cut_hide && cut_any_pass) || f117_hide_pass) && !extra_unshown; /* lbp3: F90 round 2 CUTHIDE; F117 FIRSTHIDE */
    if (f117_hide_pass && !extra_unshown && ++f117_first_n <= 20) printf("LBP3 60fps: F117 FIRSTHIDE: first 60 fps pass (no previous real frame) at %.1f: extra frame drawn, not shown%c", now_ms(), 10);
    if (hide_cut && !f117_hide_pass && ++cut_hide_n <= 200) printf("LBP3 60fps: CUTHIDE: camera cut at %.1f: extra frame drawn, not shown%c", now_ms(), 10);
    if (extra_unshown || hide_cut) lbp3gpu_discard_next_flip(do_flip); /* G, I, J: submitted, never presented */
    else flip_rate_extra();
    FlipState fs;
    probe_at(EX_FLIP, 0);
    held_before(EX_FLIP);
    if (hide_flip) flip_state_save(&fs); /* G..S: the game does not see this flip */
    if (do_flip) { b4b_scan_present('E'); b4b_heap_present('E'); b4b_cb_present('E'); } /* lbp3: B4-BLINK diagnostics */
    if (do_flip) lbp3gpu_mark_next_flip(rec_mark('E')); /* present dumps print the kind (F50); R16c recording state */
    if (do_flip) peek("Ef");
    f87_sample(2);
    ps_t[2] = now_ms();
    if (do_flip) ((FlipFn)GADDR(G_FLIP))(1);
    ps_t[3] = now_ms();
    if (hide_flip) flip_state_restore(&fs);
    held_after(EX_FLIP);
    probe_at(EX_FLIP, 1);
    if (extra_unshown || hide_cut) lbp3gpu_discard_next_flip(0);
    last_flip_ms = now_ms();
    CALL(18, MID_SCENE_WAIT, ((PtrFn)GADDR(G_SCENE_WAIT))(world_of(game)));
    CALL(19, MID_SCENE_COUNTERS, ((VoidFn)GADDR(G_SCENE_COUNTERS))());
    /* as after every real flip (0xbc16): RenderPrep entered the world's render stage
     * (0x1ab990(world,1,0)); leave it before the real frame enters it again. The camera bytes
     * this copies are restored by the caller. */
    CALL(20, MID_END_RENDER_STAGE, ((PtrFn)GADDR(G_END_RENDER_STAGE))(game));
    if (delay_t < 1.0f) f94_delay_restore(); /* lbp3: F94 */
    if (pose_track) pose_restore(); /* the real frame and the game see the real poses again */
    smooth_probe_after(); /* after the whole extra frame (jobs of its RenderPrep may finish late) */
    b3m_hold_end(); /* lbp3: B3-MANGLE diagnostics */
    b5_n = 0; /* lbp3: B5-CULL: never reused by a later extra frame */
    reveal_extra_end();
    wobble_set(0);
#undef CALL
}

/* Replaces the call at 0xb89c. alpha is 0 (NTSC); the PAL path never reaches here with the
 * flag set unless someone pokes 0x120ac62, then the original runs alone. */
static void cam_watch_arm(void);
/* CAMFIX (LBP3_60FPS_CAMFIX=0/1, default 1 with camera interpolation). Frontend-driven cameras
 * (Pod: Sackboy grabbing the controller, Pod computer, menus, level entry/exit glides) are not set by
 * the camera update before RenderPrep but by the frontend update (0x53a0a0()->vtable[0x28], main loop
 * 0xb8c0, after RenderPrep: 0x53ef9d .. 0x3d13a4 writes the render camera in place). The extra frame,
 * drawn before that update, does not know the pass's new camera; it continued the last two real
 * cameras half a step (t = 1.5), which is uneven on eased glides (steps 5/15, 10/20 units: 30 fps
 * look). Instead the real frame now shows the frontend camera halfway between what the extra frame
 * showed and the new frontend camera F(n) (set after the frontend update, hook on the call at 0xb8ca),
 * and the extra frame of the next pass shows F(n) itself: evenly spaced half steps, the frontend
 * camera half a step (16.7 ms) late. The block is restored to F(n) bit-exactly after the scene
 * threads finished (hook on the call of 0x24aef0 at 0xbc16), so the game logic only sees its own
 * camera. */
static int cam_fix;
static int fe_mod, fe_next, fe_before_valid, extra_camera_valid;
static unsigned char fe_saved[CAM_SAVE_END - CAM_SAVE_BEGIN];
static Mat16 fe_s_cam, fe_s_proj; static int fe_s_ok; /* lbp3: F96: the camera and projection of the last real frame, S(n-1) */
static Mat16 fe_camera, fe_before_camera, fe_before_projection, extra_camera, extra_projection, fe_from_camera, fe_from_projection;
static int f102_dbg; /* lbp3: F102: LBP3_60FPS_F102DBG=1: F102P lines (Popit plane per draw) */
static uint32_t f102_gauge_pass; /* lbp3: F102 CLOSEHOLD: last pass the power-up wheel gauge (vtable 0x1088850, +0xaa) was drawn */
static int f102_comp = 1; /* lbp3: F102 COMPCOPY (LBP3_60FPS_F102COMP=0 off): wheel item / gauge copies of animated node values blended with their nodes */
static int ui_probe; /* LBP3_60FPS_UIPROBE=1/3 (diagnostics, see lbp3_popit_draw_hook / fe_before_note) */
static void fe_before_note(void) { /* the camera after the real RenderPrep, before the frontend update */
    const uint64_t cam = RD64(GADDR(D_RENDER_CAMERA));
    if (ui_probe == 3) lbp3_probe_before_mid(); /* UIPROBE=3: real RenderPrep .. after the frontend update (0xb8ca) */
    fe_before_valid = 0;
    if (!cam_fix || !cam || !pass_has_mid) return;
    memcpy(&fe_before_camera, (const void *)(uintptr_t)(cam + CAM_TO_WORLD), sizeof(Mat16));
    memcpy(&fe_before_projection, (const void *)(uintptr_t)(cam + CAM_PROJ), sizeof(Mat16));
    fe_before_valid = 1;
    fe_window = fe_obj != 0;
    ui_node_window = ui60;
    ui_script_begin(); /* lbppc: UISWAY */
    if (node_dbg && page_dbg_left > 0) printf("UIWIN open %.1f p%u\n", now_ms(), pose_pass); /* lbp3: F112 diagnostics */
    ui_nnodes = 0;
    ui_nanims = 0;
    ui_ntails = 0;
    if (!ui_comps_mod) ui_ncomps = 0;
    if (!ui_sps_mod) ui_nsps = 0;
    ui_hash_begin(); /* F30: empty the dedupe tables; keep records that survive */
    fe_nsets = 0;
    if (!fe_poses_mod) fe_nposes = 0;
    fe_pose_window = fe_anim && !fe_poses_mod; /* FEANIM (F39) */
    if (fe_pose_window) fe_nderived = 0;
}
enum { AFTER_FRONTEND_CALL = 0xb8ca, END_STAGE_CALL = 0xbc16 };
/* FEOBJ, script-placed things: the frontend scripts also place things directly (script native
 * 0x80c3f0 -> call 0x7e5fe0(thing, Matrix) at 0x80c481 -> PPos 0x1c1190(thing+0x40, &m, 0, 0), which
 * sets the world matrix and propagates it to the attached things). In the Pod that moves the scenery
 * outside the Pod and the Pod-computer globe (not in any world's PPos list). Recorded during the
 * frontend update (previous and new matrix); the real frame gets 0x1c1190(halfway), restored with
 * 0x1c1190(new) at 0xbc16. */
enum { SCRIPT_SETPOS_CALL = 0x80c481, G_SCRIPT_SETPOS = 0x7e5fe0, G_PPOS_SET_WORLD = 0x1c1190 };
typedef struct { uint64_t ppos; Mat16 prev, now; } FeSet;
static FeSet fe_sets[64];
static int fe_nsets, fe_window, fe_sets_mod;
static float fe_real_t;
static unsigned fe_set_mid;
typedef void (ABI *PposSetFn)(uint64_t ppos, const Mat16 *m, uint64_t a, uint64_t b);
typedef void (ABI *ScriptSetFn)(uint64_t thing, Mat16 m);
/* LBP3_60FPS_REVEALDBG=1: log every script placement, 2: mesh times not stepped by their rate (F40 diagnostics) */
static ABI void lbp3_script_setpos_hook(uint64_t thing, Mat16 m) {
    if (reveal_dbg == 1 && reveal_dbg_lines < 200000 && thing) {
        ++reveal_dbg_lines;
        printf("SETPOS %.1f ph %d win %d thing %llx pp %llx s %.4f %.4f %.4f p %.2f %.2f %.2f\n", now_ms(), call_phase ? *call_phase : -1, fe_window,
               (unsigned long long)thing, (unsigned long long)RD64(thing + 0x40), len3(&m.m[0]), len3(&m.m[4]), len3(&m.m[8]), m.m[12], m.m[13], m.m[14]);
    }
    if (fe_window && thing && RD64(thing + 0x40)) {
        const uint64_t pp = RD64(thing + 0x40), cur = RD64(pp + 0x10);
        if (cur == pp + 0x20 || cur == pp + 0xa0) {
            int k = 0;
            while (k < fe_nsets && fe_sets[k].ppos != pp) ++k;
            if (k == fe_nsets && fe_nsets < 64) {
                fe_sets[k].ppos = pp;
                memcpy(&fe_sets[k].prev, (const void *)(uintptr_t)(cur + 0x40), sizeof(Mat16));
                ++fe_nsets;
            }
        }
    }
    ((ScriptSetFn)GADDR(G_SCRIPT_SETPOS))(thing, m);
}
static void fe_sets_mid(int interpolate) {
    fe_window = 0;
    fe_sets_mod = 0;
    if (!interpolate) { fe_nsets = 0; return; }
    int out = 0;
    for (int k = 0; k < fe_nsets; ++k) {
        FeSet *e = &fe_sets[k];
        const uint64_t cur = RD64(e->ppos + 0x10);
        if (cur != e->ppos + 0x20 && cur != e->ppos + 0xa0) continue;
        memcpy(&e->now, (const void *)(uintptr_t)(cur + 0x40), sizeof(Mat16));
        Mat16 mid;
        if (!memcmp(&e->prev, &e->now, sizeof(Mat16)) || !matrix_mid(&e->prev, &e->now, fe_real_t, obj_cut * 20.0f, 0.7071f, &mid)) continue;
        if (fe_obj_skip_n) { /* LBP3_60FPS_FEOBJSKIP (F42 bisect) */
            int sk = 0;
            for (int j = 0; j < fe_obj_skip_n && !sk; ++j) sk = fe_obj_skip[j] == e->ppos;
            if (sk) continue;
        }
        { const float *b = e->now.m; const float sc = sqrtf(b[0] * b[0] + b[1] * b[1] + b[2] * b[2]);
          if (fabsf(b[12]) < 1.0f && fabsf(b[13]) < 1.0f && fabsf(b[14]) < 1.0f && fabsf(sc - 5.5f) < 0.01f && moon_ui != 1) {
              moon_pv_armed = 1; moon_pv_pp = e->ppos; moon_pv_new = e->now; moon_pv_mid = mid; } }
        if (moon_ui == 1) { /* MOONUI (F42): the My Moon pivot (script-placed, at the origin, uniform scale 5.5) is the anchor of the
                        * green selection marker, which is drawn relative to it with an offset the logic computes for the new
                        * pivot state: blending the pivot turned the marker half a step back in real frames only. */
            const float *b = e->now.m;
            const float sc = sqrtf(b[0] * b[0] + b[1] * b[1] + b[2] * b[2]);
            if (fabsf(b[12]) < 1.0f && fabsf(b[13]) < 1.0f && fabsf(b[14]) < 1.0f && fabsf(sc - 5.5f) < 0.01f) { ++moon_pivot_kept; continue; }
        }
        if (fe_obj_log && fe_obj_log_lines < 200000) {
            ++fe_obj_log_lines;
            printf("FESETLOG %.1f p %llx scale %.3f pos %.2f %.2f %.2f move %.3f turn %.3f\n", now_ms(), (unsigned long long)e->ppos,
                   sqrtf(e->now.m[0] * e->now.m[0] + e->now.m[1] * e->now.m[1] + e->now.m[2] * e->now.m[2]), e->now.m[12], e->now.m[13],
                   e->now.m[14], pos_dist(&e->prev, &e->now), basis_angle_deg(&e->prev, &e->now));
        }
        ((PposSetFn)GADDR(G_PPOS_SET_WORLD))(e->ppos, &mid, 0, 0);
        fe_sets[out++] = *e;
        ++fe_set_mid;
    }
    fe_nsets = out;
    fe_sets_mod = out > 0;
}
static FeSet fe_sets_x[64]; static int fe_nsets_x, fe_sets_x_mod; /* lbp3: F94: for the extra frames of the next pass */
static unsigned fe_sets_dead; /* lbppc: script-set frontend things gone by 0xbc16 (not restored) */
static void fe_sets_restore(void) {
    for (int k = 0; k < fe_nsets; ++k) {
        /* lbppc: TEARDOWN (with LBP3_60FPS_TEARDOWN_FLUSH): the setter writes the matrix and walks the thing's attachments; between the
         * window and here run #4 (deferred deletes), #6, #9 and the scene draw, and a level load frees the frontend world inside a pass
         * (F59). Only a PPos whose thing still points back at it and whose current-buffer word is its own (F96's rule for the extras). */
        const uint64_t pp = fe_sets[k].ppos;
        if (tf_on) {
            const uint64_t th = mem_readable(pp, 0xe0) ? RD64(pp + 8) : 0, cur = th ? RD64(pp + 0x10) : 0;
            if (!th || (th & 7) || !mem_readable(th + 0x40, 8) || RD64(th + 0x40) != pp || (cur != pp + 0x20 && cur != pp + 0xa0)) { ++fe_sets_dead; continue; }
        }
        ((PposSetFn)GADDR(G_PPOS_SET_WORLD))(pp, &fe_sets[k].now, 0, 0);
    }
    if (dj_on) { fe_nsets_x = fe_nsets; memcpy(fe_sets_x, fe_sets, sizeof(FeSet) * (size_t)fe_nsets); }
    fe_nsets = 0;
    fe_sets_mod = 0;
}
/* FEOBJ (LBP3_60FPS_FEOBJ=0/1, default with CAMFIX): the frontend has its own PWorld (Pod,
 * menus: the Pod-computer globe, the 3D menu items, the scenery outside the Pod) and steps it inside
 * the frontend update (0x584ba6 -> 0x19ddd0(world): sim step + its draw lists), i.e. after RenderPrep
 * like the frontend camera. Its things were drawn by the extra frame and the next real frame at the
 * same state (the image moved on every second present while the camera moved evenly). Same scheme
 * as CAMFIX: after the frontend update every PPos world matrix of that world is set halfway between
 * its previous state (the one the extra frame showed) and its new state, the real frame draws that,
 * and the new state is restored bit-exactly at 0xbc16; the extra frame of the next pass shows it. */
enum { FE_WORLD_STEP_CALL = 0x584ba6, G_FE_WORLD_STEP = 0x19ddd0 };
static int fe_obj;
/* Where the real frame shows frontend state between the previous (S(n-1)) and new (S(n)) state. With one
 * extra frame per pass: 1/N with N = 2 presents per pass (the extra frame then shows S(n), t = 2/N). For N
 * presents the real frame would show t = 1/N and the extra frames t = 2/N .. N/N of the same segment
 * (those would then also need the previous state; today the extra frame shows S(n) unchanged). */
static float fe_real_t = 0.5f;
static uint64_t fe_world;
typedef struct { uint64_t p, cur; Mat16 m; } FeEntry;
static FeEntry *fe_prev, *fe_saved_obj; static Mat16 *fe_saved_mid, *fe_saved_prev; /* F59: what the real frame got (F94: and the state before) */
static size_t fe_prev_n, fe_prev_cap, fe_saved_n, fe_saved_cap;
static uint64_t fe_prev_world;
static unsigned fe_obj_mid, fe_obj_seen, fe_set_mid;
static int fe_nsets, fe_window, fe_sets_mod;
static float fe_real_t;
static int fe_anim_dbg; static unsigned fe_anim_dbg_lines; /* LBP3_60FPS_FEANIMDBG (F39 diagnostics) */
static float ui_screen(uint64_t cam, const float *p, int axis);
static ABI void lbp3_fe_world_step_hook(uint64_t world) {
    if (cam_dbg) {
        static unsigned logged;
        if (logged++ < 40) printf("FEWORLD %.1f world %llx ppos %u phase %d\n", now_ms(), (unsigned long long)world,
                                  world ? RD32(world + WORLD_PPOS_COUNT) : 0, call_phase ? *call_phase : -1);
    }
    fe_world = world; few_world = world; ++fe_step_n;
    { if (few_test < 0) { const char *v = getenv("LBP3_60FPS_FEWTEST"); few_test = v ? atoi(v) : 0; } }
    { /* LBP3_60FPS_FEWDIFF=<n> (F57 diagnostics): words of the frontend PWorld (first 0x4000 bytes) the step changes, n passes */
        static int left = -1; static uint8_t before[0x4000];
        if (left < 0) { const char *v = getenv("LBP3_60FPS_FEWDIFF"); left = v ? atoi(v) : 0; }
        if (left > 0 && world && mem_readable(world, sizeof(before))) {
            memcpy(before, (const void *)(uintptr_t)world, sizeof(before));
            ((PtrFn)GADDR(G_FE_WORLD_STEP))(world);
            --left;
            printf("FEWDIFF %.1f world %llx:", now_ms(), (unsigned long long)world);
            int shown = 0;
            for (unsigned o = 0; o < sizeof(before) && shown < 60; o += 4) {
                uint32_t a, b; memcpy(&a, before + o, 4); memcpy(&b, (const void *)(uintptr_t)(world + o), 4);
                if (a == b) continue;
                float fa, fb; memcpy(&fa, &a, 4); memcpy(&fb, &b, 4);
                printf(" +%x %08x->%08x (%g->%g)", o, a, b, fa, fb); ++shown;
            }
            printf("%c", 10);
            return;
        }
    }
    ((PtrFn)GADDR(G_FE_WORLD_STEP))(world);
}
static int fe_cmp(const void *a, const void *b) {
    const uint64_t x = ((const FeEntry *)a)->p, y = ((const FeEntry *)b)->p;
    return x < y ? -1 : x > y;
}
static void fe_objects_mid(int interpolate) {
    const uint64_t w = fe_world;
    fe_world = 0;
    if (!w) return;
    uint32_t n;
    const uint64_t arr = world_ppos(w, &n);
    if (!arr || n > 200000) return;
    if (w != fe_prev_world) { fe_prev_n = 0; fe_prev_world = w; }
    FeEntry *now = malloc((n ? n : 1) * sizeof(FeEntry));
    if (!now) return;
    size_t m = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const uint64_t p = RD64(arr + 8ull * i);
        if (!p) continue;
        const uint64_t cur = RD64(p + 0x10); /* current buffer: A (+0x20) or B (+0xa0); world matrix at +0x40 */
        if (cur != p + 0x20 && cur != p + 0xa0) continue;
        now[m].p = p; now[m].cur = cur;
        memcpy(&now[m].m, (const void *)(uintptr_t)(cur + 0x40), sizeof(Mat16));
        ++m;
    }
    qsort(now, m, sizeof(FeEntry), fe_cmp);
    fe_obj_seen += (unsigned)m;
    { /* LBP3_60FPS_FEOBJDUMP=<s>,<ref hex> (F42 diagnostics): once, every frontend PPos and where it holds ref / ref's thing */
        static int dumped, init; static char trig[260]; static uint64_t ref;
        if (!init) { init = 1; const char *v = getenv("LBP3_60FPS_FEOBJDUMP"); const char *c = v ? strchr(v, ',') : NULL;
                     if (v && c && c - v < 259) { memcpy(trig, v, (size_t)(c - v)); trig[c - v] = 0; ref = strtoull(c + 1, NULL, 16); } else dumped = 1; }
        FILE *tf = !dumped ? fopen(trig, "rb") : NULL;
        if (tf) fclose(tf);
        if (tf) {
            dumped = 1;
            const uint64_t rth = ref ? RD64(ref + 8) : 0;
            for (size_t i = 0; i < m; ++i) {
                const float *b = now[i].m.m;
                printf("FEDUMP p %llx thing %llx cur %llx scale %.3f c0 %.3f %.3f %.3f pos %.2f %.2f %.2f refs", (unsigned long long)now[i].p,
                       (unsigned long long)RD64(now[i].p + 8), (unsigned long long)(now[i].cur - now[i].p),
                       sqrtf(b[0] * b[0] + b[1] * b[1] + b[2] * b[2]), b[0], b[1], b[2], b[12], b[13], b[14]);
                for (int o = 0; o < 0x200; o += 8) {
                    const uint64_t q = RD64(now[i].p + o);
                    if (ref && (q == ref || q == rth)) printf(" +%x=%s", o, q == ref ? "ppos" : "thing");
                }
                const uint64_t th = RD64(now[i].p + 8);
                if (th && th > 0x100000) for (int o = 0; o < 0x400; o += 8) {
                    const uint64_t q = RD64(th + o);
                    if (ref && (q == ref || q == rth)) printf(" thing+%x=%s", o, q == ref ? "ppos" : "thing");
                }
                printf("\n");
            }
        }
    }
    if (fe_anim_dbg && ((fe_anim_dbg == 2 && page_dbg_left > 0) || (fe_anim_dbg != 2 && (pose_pass % 30) == 0)) && fe_anim_dbg_lines < 20000) { /* FEANIMDBG: every frontend PPos with its screen spot (=2: every pass while the PAGEDBG trigger window is open) */
        const uint64_t cam = RD64(GADDR(D_RENDER_CAMERA));
        for (size_t i = 0; i < m; ++i) {
            const FeEntry *e = fe_prev_n ? bsearch(&now[i], fe_prev, fe_prev_n, sizeof(FeEntry), fe_cmp) : NULL;
            const float *t = &now[i].m.m[12];
            const float d = e ? sqrtf((t[0] - e->m.m[12]) * (t[0] - e->m.m[12]) + (t[1] - e->m.m[13]) * (t[1] - e->m.m[13]) + (t[2] - e->m.m[14]) * (t[2] - e->m.m[14])) : -1;
            ++fe_anim_dbg_lines;
            Mat16 dm; int mok = -1, scr = 0;
            for (int k = 0; k < fe_nsets; ++k) scr |= fe_sets[k].ppos == now[i].p;
            if (e) mok = matrix_mid(&e->m, &now[i].m, fe_real_t, obj_cut, 0.7071f, &dm);
            printf("FEANIMX mid %d scripted %d\n", mok, scr);
            printf("FEANIM %u ppos %llx cur %s pos %.1f %.1f %.1f moved %.3f same %d screen %.0f %.0f\n", pose_pass, (unsigned long long)now[i].p,
                   now[i].cur == now[i].p + 0x20 ? "A" : "B", t[0], t[1], t[2], d, e ? !memcmp(&e->m, &now[i].m, sizeof(Mat16)) : -1,
                   cam ? ui_screen(cam, t, 0) : 0, cam ? ui_screen(cam, t, 1) : 0);
        }
    }
    if (interpolate) {
        for (size_t i = 0; i < m; ++i) {
            const FeEntry *e = fe_prev_n ? bsearch(&now[i], fe_prev, fe_prev_n, sizeof(FeEntry), fe_cmp) : NULL;
            int scripted = fe_nderived && fe_is_derived(now[i].p); /* FEANIM 'i': derived from a blended pose (restored by the re-derive) */
            for (int k = 0; k < fe_nsets && !scripted; ++k) scripted = fe_sets[k].ppos == now[i].p;
            if (scripted) continue;
            Mat16 mid;
            if (fe_obj == 2) { /* diagnostics: every thing moved up 200 units in the real frame */
                mid = now[i].m;
                mid.m[13] += 200.0f;
            } else {
                if (!e || !memcmp(&e->m, &now[i].m, sizeof(Mat16))) continue;
                if (fe_obj_skip_n) { /* LBP3_60FPS_FEOBJSKIP (F42 bisect): PPos left at the new state */
                    int sk = 0;
                    for (int k = 0; k < fe_obj_skip_n && !sk; ++k) sk = fe_obj_skip[k] == now[i].p;
                    if (sk) continue;
                }
                if (!matrix_mid(&e->m, &now[i].m, fe_real_t, obj_cut, 0.7071f, &mid)) continue;
                if (fe_obj_log && fe_obj_log_lines < 200000) { /* LBP3_60FPS_FEOBJLOG=1 (F42): every blended frontend PPos */
                    ++fe_obj_log_lines;
                    const uint64_t th = RD64(now[i].p + 8);
                    const uint64_t vt = th ? RD64(th) : 0;
                    const float *a = e->m.m, *b = now[i].m.m;
                    printf("FEOBJLOG %.1f p %llx thing %llx vt %llx scale %.3f pos %.2f %.2f %.2f move %.3f turn %.3f\n", now_ms(),
                           (unsigned long long)now[i].p, (unsigned long long)th,
                           (unsigned long long)(vt >= (uint64_t)(uintptr_t)g ? vt - (uint64_t)(uintptr_t)g : vt),
                           sqrtf(b[0] * b[0] + b[1] * b[1] + b[2] * b[2]), b[12], b[13], b[14], pos_dist(&e->m, &now[i].m),
                           basis_angle_deg(&e->m, &now[i].m));
                    (void)a;
                }
            }
            if (fe_saved_n == fe_saved_cap) {
                fe_saved_cap = fe_saved_cap ? fe_saved_cap * 2 : 256;
                fe_saved_obj = realloc(fe_saved_obj, fe_saved_cap * sizeof(FeEntry));
                fe_saved_mid = realloc(fe_saved_mid, fe_saved_cap * sizeof(Mat16));
                /* lbp3: playtest 2 (INT2): always, not only with dj_on: F119 turns the variable rate (dj_on) on live, and a session
                 * that grew these arrays at 60 fixed had no fe_saved_prev (write to NULL+0x30 at the first 60 -> 75 change). */
                fe_saved_prev = realloc(fe_saved_prev, fe_saved_cap * sizeof(Mat16));
            }
            fe_saved_prev[fe_saved_n] = e ? e->m : now[i].m; /* also when dj_on is off: it may turn on before the restore (6330) */
            fe_saved_mid[fe_saved_n] = mid;
            fe_saved_obj[fe_saved_n++] = now[i];
            memcpy((void *)(uintptr_t)(now[i].cur + 0x40), &mid, sizeof(Mat16));
            ++fe_obj_mid;
        }
    }
    free(fe_prev);
    fe_prev = now; fe_prev_n = m; fe_prev_cap = m;
}
/* FEANIM (F39, LBP3_60FPS_FEANIM=1, default off: UNSURE, did not change the measured shares). Seth: "the Pod globe/planet: everything spins at 60 but
 * its animations on it play at 30". The animated things of the frontend world (the train running round the Pod-computer
 * globe, the swinging lamp, the props on the planet) are skeletal meshes: the frontend world step (0x19ddd0 -> 0x19fbe5 ->
 * 0x1c0xxx, per animated mesh) advances their animation and writes the pose (call 0x2e1cd0(pose = [mesh+0x90], ...) at
 * 0x1c0261 -> 0x2e2b42 -> bones 0x2db333/0x2db341), then derives the PPos world matrices from it (0x1bfd70). FEOBJ lerps the
 * PPos, but the draw skins with the pose arrays (locals +0x30, model +0x40 of the pose object, as the creature pose at
 * creature+0x2e0), which held the new pose in the real frame and the extra frame alike: these animations moved only into
 * real frames (write probe real RenderPrep .. after the frontend update, UIPROBE=3, planet view; F39 in 60FPS_FIXES.md).
 * Same scheme as FEOBJ: the call at 0x1c0261 is hooked; during the frontend update each pose's arrays are kept before its
 * first step (= what the extra frame drew). After the frontend update every stepped pose shows lerp(previous, new,
 * fe_real_t) per bone matrix (nlerp of rotation, lerp of scale/position; a bone that jumps > 300 u or turns > 90 deg shows
 * the new matrix); the new arrays are restored at 0xbc16 where the midpoint is still there. The extra frame of the next
 * pass shows the new pose. */
enum { FE_POSE_CALL = 0x1c0261, G_FE_POSE_STEP = 0x2e1cd0, FE_POSE_MAX = 128, FE_POSE_BONES = 512 };
typedef uint64_t (ABI *FePoseFn)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
typedef struct { uint64_t pose, local, model, mesh, third, mesh_vt, mesh_q1; uint32_t n; Mat16 *prev_l, *prev_m, *new_l, *new_m, *mid_l, *mid_m, *prev_s, *new_s, *mid_s; int blended; float t_prev, t_new, t_mid; int t_mod; } FePose;
/* F56 FEANIM3 (LBP3_60FPS_FEANIM3=0/1/2): the frontend mesh's animation time (mesh+0x28, read by its draw: the Prologue hex on the
 * planet unfolds by it) at lerp(previous pass, new, fe_real_t) in the real frame, restored at 0xbc16; 2 also blends the pose's +0x38 array. */
static FePose fe_poses[FE_POSE_MAX];
static int fe_nposes, fe_pose_window; /* (declared above) */
static int fe_pose_valid(const FePose *e) {
    return mem_readable(e->pose, 0x48) && RD8(e->pose + POSE_N) == e->n && RD64(e->pose + POSE_LOCAL) == e->local &&
           RD64(e->pose + POSE_MODEL) == e->model;
}
static int fe_pose_blend(FePose *r);
static ABI uint64_t lbp3_fe_pose_hook(uint64_t pose, uint64_t b, uint64_t c, uint64_t d, uint64_t e5, uint64_t f) {
    if (fe_anim_dbg == 2 && page_dbg_left > 0 && pose && mem_readable(pose, 0x48))
        printf("FEPHOOK pass %u window %d extra %d pose %llx mesh %llx n %u local %llx model %llx%c", pose_pass, fe_pose_window, in_extra_frame,
               (unsigned long long)pose, (unsigned long long)b, RD8(pose + POSE_N), (unsigned long long)RD64(pose + POSE_LOCAL),
               (unsigned long long)RD64(pose + POSE_MODEL), 10);
    if ((podfold || podfold_dbg) && !fe_pose_window && call_phase && *call_phase == 0 && b) pf_note(b, 1); /* F49b: game-world animated mesh */
    if (fe_pose_window && !in_extra_frame && pose && mem_readable(pose, 0x48)) {
        const uint32_t n = RD8(pose + POSE_N);
        const uint64_t lp = RD64(pose + POSE_LOCAL), mp = RD64(pose + POSE_MODEL);
        int k = 0;
        while (k < fe_nposes && fe_poses[k].pose != pose) ++k;
        if (k == fe_nposes && fe_nposes < FE_POSE_MAX && n && n <= FE_POSE_BONES && lp && mp && lp != mp &&
            mem_readable(lp, sizeof(Mat16) * n) && mem_readable(mp, sizeof(Mat16) * n)) {
            FePose *r = &fe_poses[k];
            const size_t bytes = sizeof(Mat16) * n;
            if (r->n < n || !r->prev_l) { /* buffers sized for the largest pose seen in this slot */
                free(r->prev_l);
                r->prev_l = malloc(bytes * 9);
                if (!r->prev_l) { r->n = 0; goto call; }
            }
            r->prev_m = r->prev_l + n; r->new_l = r->prev_l + 2 * n; r->new_m = r->prev_l + 3 * n; r->mid_l = r->prev_l + 4 * n;
            r->mid_m = r->prev_l + 5 * n;
            r->prev_s = r->prev_l + 6 * n; r->new_s = r->prev_l + 7 * n; r->mid_s = r->prev_l + 8 * n;
            r->t_mod = 0; r->t_prev = (b && mem_readable(b + 0x28, 4)) ? FLT(b + 0x28) : 0.0f;
            { const uint64_t sp = RD64(pose + 0x38);
              r->third = fe_anim3 == 2 && sp && sp != lp && sp != mp && mem_readable(sp, bytes) ? sp : 0;
              if (r->third) memcpy(r->prev_s, (const void *)(uintptr_t)sp, bytes); }
            r->pose = pose; r->local = lp; r->model = mp; r->n = n; r->blended = 0; r->mesh = b; r->mesh_vt = b && mem_readable(b, 0x10) ? RD64(b) : 0; r->mesh_q1 = b && mem_readable(b, 0x10) ? RD64(b + 8) : 0;
            memcpy(r->prev_l, (const void *)(uintptr_t)lp, bytes);
            memcpy(r->prev_m, (const void *)(uintptr_t)mp, bytes);
            ++fe_nposes;
        }
    }
call:;
    const int rec = fe_pose_window && fe_anim_imm && fe_nposes && fe_poses[fe_nposes - 1].pose == pose && !fe_poses[fe_nposes - 1].blended;
    const float tdbg0 = (fe_anim_dbg == 2 && b && mem_readable(b + 0x28, 8)) ? FLT(b + 0x28) : 0.0f;
    const uint64_t ret = ((FePoseFn)GADDR(G_FE_POSE_STEP))(pose, b, c, d, e5, f);
    if (fe_anim_dbg == 2 && page_dbg_left > 0 && b && mem_readable(b + 0x28, 8))
        printf("FEPSTEP pass %u pose %llx mesh %llx t %.4f -> %.4f +2c %.4f args %llx %llx %llx %llx%c", pose_pass, (unsigned long long)pose,
               (unsigned long long)b, tdbg0, FLT(b + 0x28), FLT(b + 0x2c), (unsigned long long)c, (unsigned long long)d, (unsigned long long)e5,
               (unsigned long long)f, 10);
    if (rec) fe_pose_blend(&fe_poses[fe_nposes - 1]); /* 'i': before 0x1bfd70 and the rest of the frontend world step */
    return ret;
}
/* FEANIM 'l': blend right after 0x1bfd70(mesh) derived the PPos from the new pose (call at 0x1c0275), i.e. before the rest
 * of the frontend world step reads the pose; FEOBJ then lerps those PPos itself. */
enum { FE_DERIVE_CALL = 0x1c0275, G_FE_DERIVE = 0x1bfd70 };
enum { FE_DERIVED_MAX = 512 };
static uint64_t fe_derived[FE_DERIVED_MAX]; /* 'i': frontend-world PPos the derive wrote from a blended pose (FEOBJ leaves them alone) */
static Mat16 fe_derived_prev[FE_DERIVED_MAX]; /* lbp3: F97 FEANIMN: each one's matrix before this pass's derives = what the last extra frame showed */
static int fe_nderived;
static int fe_is_derived(uint64_t p) { for (int k = 0; k < fe_nderived; ++k) if (fe_derived[k] == p) return 1; return 0; }
static ABI void lbp3_fe_derive_hook(uint64_t mesh) {
    if (fe_anim_imm && fe_pose_window && !in_extra_frame && fe_world && fe_nposes && fe_poses[fe_nposes - 1].mesh == mesh && fe_poses[fe_nposes - 1].blended) {
        uint32_t n;
        const uint64_t arr = world_ppos(fe_world, &n);
        static Mat16 *snap; static uint32_t snap_cap;
        if (arr && n <= 200000 && (n <= snap_cap || (snap = realloc(snap, (snap_cap = n + 64) * sizeof(Mat16))))) {
            for (uint32_t i = 0; i < n; ++i) {
                const uint64_t p = RD64(arr + 8ull * i), cur = p ? RD64(p + 0x10) : 0;
                if (p && (cur == p + 0x20 || cur == p + 0xa0)) memcpy(&snap[i], (const void *)(uintptr_t)(cur + 0x40), sizeof(Mat16));
            }
            ((PtrFn)GADDR(G_FE_DERIVE))(mesh);
            for (uint32_t i = 0; i < n && fe_nderived < FE_DERIVED_MAX; ++i) {
                const uint64_t p = RD64(arr + 8ull * i), cur = p ? RD64(p + 0x10) : 0;
                if (p && (cur == p + 0x20 || cur == p + 0xa0) && memcmp(&snap[i], (const void *)(uintptr_t)(cur + 0x40), sizeof(Mat16)) && !fe_is_derived(p))
                { fe_derived_prev[fe_nderived] = snap[i]; fe_derived[fe_nderived++] = p; }
            }
            return;
        }
    }
    ((PtrFn)GADDR(G_FE_DERIVE))(mesh);
    if (fe_anim_late && fe_pose_window && !in_extra_frame && fe_nposes && fe_poses[fe_nposes - 1].mesh == mesh && !fe_poses[fe_nposes - 1].blended)
        fe_pose_blend(&fe_poses[fe_nposes - 1]);
}
static void fe_pose_lerp(const Mat16 *a, const Mat16 *b, Mat16 *out, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i)
        if (!memcmp(&a[i], &b[i], sizeof(Mat16)) || !matrix_mid(&a[i], &b[i], fe_real_t, obj_cut, 0.7071f, &out[i])) out[i] = b[i];
}
static void fe_pose_scan(const FePose *r) { /* FEANIM 's' (diagnostics): copies of a blended bone matrix near the pose heap */
#ifdef _WIN32
    const Mat16 *want = &r->mid_l[r->n > 1 ? 1 : 0];
    int nh = 0;
    MEMORY_BASIC_INFORMATION mbi;
    const uintptr_t base = (uintptr_t)(r->local & ~0xfffffffull);
    for (uintptr_t a = base - 0x40000000ull; a < base + 0x80000000ull && VirtualQuery((void *)a, &mbi, sizeof(mbi)); a = (uintptr_t)mbi.BaseAddress + mbi.RegionSize) {
        if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) || !(mbi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)))
            continue;
        const uint32_t *f = (const uint32_t *)mbi.BaseAddress, w0 = ((const uint32_t *)want)[12];
        const size_t n = mbi.RegionSize / 4;
        for (size_t i = 12; i + 4 <= n && nh < 40; ++i)
            if (f[i] == w0 && !memcmp(&f[i - 12], want, 48)) {
                const uint64_t at = (uint64_t)(uintptr_t)&f[i - 12];
                printf("FESCAN pose %llx local %llx model %llx n %u: copy of local[1] (first 48 B) at %llx (local+%lld)\n", (unsigned long long)r->pose,
                       (unsigned long long)r->local, (unsigned long long)r->model, r->n, (unsigned long long)at, (long long)(at - r->local));
                ++nh;
            }
    }
    printf("FESCAN: %d hits\n", nh);
    fflush(stdout);
#else
    (void)r;
#endif
}
/* F56: last drawn (new) animation time per frontend mesh, from the previous pass (the Prologue hex's time is set by the
 * logic before its pose step, so the value seen before the step is already the new one). */
enum { FE_MT_MAX = 64 };
static struct { uint64_t mesh; float t; uint32_t pass; } fe_mt[FE_MT_MAX];
static float *fe_mt_slot(uint64_t mesh, uint32_t **pass) {
    int k, freek = -1;
    for (k = 0; k < FE_MT_MAX; ++k) { if (fe_mt[k].mesh == mesh) break; if (freek < 0 && (!fe_mt[k].mesh || fe_mt[k].pass + 4 < pose_pass)) freek = k; }
    if (k == FE_MT_MAX) { if (freek < 0) return NULL; k = freek; fe_mt[k].mesh = mesh; fe_mt[k].pass = 0; fe_mt[k].t = 0.0f; }
    *pass = &fe_mt[k].pass;
    return &fe_mt[k].t;
}
static int fe_pose_blend(FePose *r) { /* the pose's arrays to lerp(prev, new, fe_real_t); 1 = blended (restore at 0xbc16) */
    ++fe_anim_seen;
    if (!fe_pose_valid(r)) return 0;
    const size_t bytes = sizeof(Mat16) * r->n;
    memcpy(r->new_l, (const void *)(uintptr_t)r->local, bytes);
    memcpy(r->new_m, (const void *)(uintptr_t)r->model, bytes);
    if (!memcmp(r->new_l, r->prev_l, bytes) && !memcmp(r->new_m, r->prev_m, bytes)) return 0; /* not animated this pass */
    fe_pose_lerp(r->prev_l, r->new_l, r->mid_l, r->n);
    fe_pose_lerp(r->prev_m, r->new_m, r->mid_m, r->n);
    if (r->third && RD64(r->pose + 0x38) == r->third) {
        memcpy(r->new_s, (const void *)(uintptr_t)r->third, bytes);
        fe_pose_lerp(r->prev_s, r->new_s, r->mid_s, r->n);
        if (fe_anim_test) for (uint32_t i = 0; i < r->n; ++i) r->mid_s[i].m[13] += 500.0f;
        memcpy((void *)(uintptr_t)r->third, r->mid_s, bytes);
        ++fe_anim3_n;
    } else r->third = 0;
    if (fe_anim3 && r->mesh && mem_readable(r->mesh + 0x28, 4)) { /* F56: the mesh's animation time (+0x28) at the half step */
        const float tn = FLT(r->mesh + 0x28);
        uint32_t *lp_pass = NULL; float *lt = fe_mt_slot(r->mesh, &lp_pass);
        if (lt && *lp_pass + 1 == pose_pass) r->t_prev = *lt; /* the previous pass's drawn time */
        if (lt) { *lt = tn; *lp_pass = pose_pass; }
        /* F63 FEANIM3REV (experiment, LBP3_60FPS_FEANIM3REV=1 on; no effect on the area back-out): an animation played backwards (the area hex folding back when
         * leaving an area: time falling per pass) is blended too; small steps only, so a loop wrap is still shown as is */
        if (lt && ((tn > r->t_prev && tn - r->t_prev < 1.0f) || (fe_anim3_rev && tn < r->t_prev && r->t_prev - tn < 0.25f))) {
            if (tn < r->t_prev) ++fe_anim3_rev_n;
            r->t_new = tn; r->t_mid = r->t_prev + fe_real_t * (tn - r->t_prev);
            FLT(r->mesh + 0x28) = r->t_mid; r->t_mod = 1; ++fe_anim3_n;
        }
    }
    if (fe_anim_test) { /* diagnostics: the real frame's poses 500 units up (does the draw follow these arrays?) */
        for (uint32_t i = 0; i < r->n; ++i) { r->mid_m[i].m[13] += 500.0f; r->mid_l[i].m[13] += 500.0f; }
    }
    memcpy((void *)(uintptr_t)r->local, r->mid_l, bytes);
    memcpy((void *)(uintptr_t)r->model, r->mid_m, bytes);
    r->blended = 1;
    if (fe_anim_dbg && (pose_pass % 30) == 0 && fe_anim_dbg_lines < 20000) { /* FEANIMDBG: the pose object's words */
        ++fe_anim_dbg_lines;
        printf("FEPOSE %u pose %llx mesh %llx n %u local %llx model %llx:", pose_pass, (unsigned long long)r->pose, (unsigned long long)r->mesh, r->n,
               (unsigned long long)r->local, (unsigned long long)r->model);
        for (int w = 0; w < 24; ++w) printf(" %llx", (unsigned long long)RD64(r->pose + 8ull * w));
        printf(" | l1t %.2f %.2f %.2f\n", r->new_l[r->n > 1].m[12], r->new_l[r->n > 1].m[13], r->new_l[r->n > 1].m[14]);
    }
    fe_poses_mod = 1;
    ++fe_anim_fixed;
    return 1;
}
static void fe_poses_mid(int interpolate) {
    fe_pose_window = 0;
    if (fe_anim_scan && now_ms() > fe_anim_scan_at && fe_nposes && fe_poses[0].blended) {
        fe_anim_scan = 0;
        for (int k = 0; k < fe_nposes; ++k) if (fe_poses[k].blended) fe_pose_scan(&fe_poses[k]);
    }
    if (fe_anim_imm || fe_anim_late) { /* already blended inside the frontend world step */
        if (!fe_poses_mod) fe_nposes = 0;
        return;
    }
    fe_poses_mod = 0;
    if (!interpolate) { fe_nposes = 0; return; }
    for (int k = 0; k < fe_nposes; ++k) {
        fe_poses[k].blended = 0;
        fe_pose_blend(&fe_poses[k]);
    }
    if (!fe_poses_mod) fe_nposes = 0;
}
static unsigned fe_pose_diff[2]; /* blended local entries at 0xbc16: [0] overwritten meanwhile, [1] still the midpoint */
/* F59: is the recorded frontend mesh still the live object? A level load can free the Pod's frontend world after its step
 * in the same pass; re-deriving (0x1bfd70) a freed mesh walked garbage bone handles (fault at 0x17b8e0, rdi = floats).
 * The guest allocator links freed blocks through offset 0, so the first two words must be unchanged; every bone handle of the
 * mesh (+0x48, 0x18-byte weak handles, count +0x50) must be empty or point at a thing whose PPos (+0x40) is staged. */
static int fe_mesh_live(const FePose *r) {
    const uint64_t m = r->mesh;
    if (!m) return fe_dead_why[1]++, 0;
    if (!mem_readable(m, 0x100)) return fe_dead_why[7]++, 0;
    if (RD64(m) != r->mesh_vt || RD64(m + 8) != r->mesh_q1) return fe_dead_why[8]++, 0;
    if (RD64(m + 0x90) != r->pose) return fe_dead_why[9]++, 0;
    const uint32_t nb = RD32(m + 0x50);
    const uint64_t hs = RD64(m + 0x48);
    /* (cheap range checks per handle: a VirtualQuery each cost the 60 fps pass budget) */
#define FE_HEAP_PTR(x) ((x) >= 0x1000000000ull && (x) < 0xfc00000000ull && !((x) & 7))
    if (nb > 4096 || (nb && !FE_HEAP_PTR(hs))) return fe_dead_why[3]++, 0;
    for (uint32_t i = 0; i < nb; ++i) {
        const uint64_t t = RD64(hs + 0x18ull * i);
        if (!t) continue;
        if (!FE_HEAP_PTR(t)) return fe_dead_why[4]++, 0;
        const uint64_t pp = RD64(t + 0x40);
        if (!pp) continue;
        if (!FE_HEAP_PTR(pp)) return fe_dead_why[5]++, 0;
        const uint64_t cur = RD64(pp + 0x10);
        if (cur != pp + 0x20 && cur != pp + 0xa0) return fe_dead_why[6]++, 0;
        if (RD64(pp + 8) != t) return fe_dead_why[2]++, 0; /* the PPos's thing (0x1c2100 follows pp+0x8 -> +0xb0) */
        const uint64_t tb = RD64(t + 0xb0);
        if (tb && !FE_HEAP_PTR(tb)) return fe_dead_why[2]++, 0;
    }
#undef FE_HEAP_PTR
    return 1;
}
static int fe_nposes_x; static uint8_t fe_pose_x[FE_POSE_MAX], fe_pose_xm[FE_POSE_MAX]; /* lbp3: F94: bit 0 arrays, bit 1 time; xm: written in this extra */
static void fe_poses_restore(void) { /* 0xbc16: the game's new poses again, where the midpoint is still there */
    int fe_rederived_this = 0; /* lbp3: F97 */
    if (dj_on) { fe_nposes_x = fe_nposes; memset(fe_pose_x, 0, sizeof(fe_pose_x)); }
    for (int k = 0; k < fe_nposes; ++k) {
        FePose *r = &fe_poses[k];
        if ((r->t_mod || r->blended) && !fe_mesh_live(r)) { r->t_mod = 0; r->blended = 0; ++fe_mesh_dead; continue; } /* freed: leave it */
        if (dj_on) fe_pose_x[k] = (uint8_t)((r->blended ? 1 : 0) | (r->t_mod ? 2 : 0));
        if (r->t_mod && r->mesh && mem_readable(r->mesh + 0x28, 4) && FLT(r->mesh + 0x28) == r->t_mid) FLT(r->mesh + 0x28) = r->t_new; /* F56 */
        r->t_mod = 0;
        if (!r->blended || !fe_pose_valid(r)) continue;
        for (uint32_t i = 0; i < r->n; ++i) {
            Mat16 *l = (Mat16 *)(uintptr_t)(r->local + sizeof(Mat16) * i), *m = (Mat16 *)(uintptr_t)(r->model + sizeof(Mat16) * i);
            if (memcmp(&r->mid_l[i], &r->new_l[i], sizeof(Mat16))) ++fe_pose_diff[!memcmp(l, &r->mid_l[i], sizeof(Mat16))];
            if (!memcmp(l, &r->mid_l[i], sizeof(Mat16))) *l = r->new_l[i];
            if (!memcmp(m, &r->mid_m[i], sizeof(Mat16))) *m = r->new_m[i];
            if (r->third) { Mat16 *t3 = (Mat16 *)(uintptr_t)(r->third + sizeof(Mat16) * i); if (!memcmp(t3, &r->mid_s[i], sizeof(Mat16))) *t3 = r->new_s[i]; }
        }
        r->blended = 0;
        if (fe_anim_rederive && r->mesh && mem_readable(r->mesh, 0x100) && RD64(r->mesh + 0x90) == r->pose) {
            ((PtrFn)GADDR(0x1bfd70))(r->mesh); /* 'r': PPos / attached things from the restored new pose */
            ++fe_rederived; fe_rederived_this = 1;
        }
    }
    /* lbp3: F97 FEANIMN: the PPos a derive wrote (train, props on the globe: what is actually drawn) go through the delay journal like FEOBJ's own: FEOBJ skips
     * them, so for N > 2 they sat at the new state from the first extra frame on, with all of a pass's motion in one present while the pose arrays walked unseen.
     * Matrix words only, guarded by the current-buffer word; every extra frame walks prev -> new at delay_t. N = 2: dj_on = 0, nothing happens. */
    if (dj_on && f97_feanimn == 1 && fe_rederived_this) for (int k = 0; k < fe_nderived; ++k) {
        const uint64_t p = fe_derived[k];
        if (!mem_readable(p, 0x20)) continue;
        const uint64_t cur = RD64(p + 0x10);
        if ((cur != p + 0x20 && cur != p + 0xa0) || !mem_readable(cur + 0x40, sizeof(Mat16))) continue;
        Mat16 now, mid;
        memcpy(&now, (const void *)(uintptr_t)(cur + 0x40), sizeof(Mat16));
        if (!matrix_mid(&fe_derived_prev[k], &now, 0.5f, obj_cut, 0.7071f, &mid)) continue; /* a jump: shown as is */
        dj_mat((void *)(uintptr_t)(cur + 0x40), &fe_derived_prev[k], &now, p + 0x10, cur);
        ++f97_derived_noted;
    }
    fe_nposes = 0;
    fe_poses_mod = 0;
}
/* lbp3: F94: frontend poses and script-placed things at delay_t in an extra frame of the next pass; the records stay untouched until the
 * next frontend window opens (after the real RenderPrep), the same liveness checks as the restore */
static int f96_fe_derive = 0; static unsigned f96_fe_derived; /* lbp3: F96 FEDERIVE (LBP3_60FPS_FEDERIVE=1 on); off in the combined build: F97 FEANIMN derives the same things with a liveness check */
static void f94_fe_poses_apply(void) {
    const float keep = fe_real_t;
    fe_real_t = delay_t;
    for (int k = 0; k < fe_nposes_x; ++k) {
        FePose *r = &fe_poses[k];
        fe_pose_xm[k] = 0;
        if (!fe_pose_x[k] || !fe_mesh_live(r)) { fe_pose_x[k] = 0; continue; }
        if ((fe_pose_x[k] & 1) && fe_pose_valid(r)) {
            const size_t bytes = sizeof(Mat16) * r->n;
            if (!memcmp((const void *)(uintptr_t)r->local, r->new_l, bytes) && !memcmp((const void *)(uintptr_t)r->model, r->new_m, bytes)) {
                fe_pose_lerp(r->prev_l, r->new_l, r->mid_l, r->n);
                fe_pose_lerp(r->prev_m, r->new_m, r->mid_m, r->n);
                memcpy((void *)(uintptr_t)r->local, r->mid_l, bytes);
                memcpy((void *)(uintptr_t)r->model, r->mid_m, bytes);
                fe_pose_xm[k] |= 1;
                if (r->third && RD64(r->pose + 0x38) == r->third && !memcmp((const void *)(uintptr_t)r->third, r->new_s, bytes)) {
                    fe_pose_lerp(r->prev_s, r->new_s, r->mid_s, r->n);
                    memcpy((void *)(uintptr_t)r->third, r->mid_s, bytes);
                    fe_pose_xm[k] |= 4;
                }
                /* lbp3: F96 FEDERIVE: things placed from this pose (lamp, train, ...) follow it per extra: fe_poses_restore had derived them at S(n), so they
                 * took r in R, the rest into E1, then held: a 30 Hz step at N > 2 */
                if (f96_fe_derive) { ((PtrFn)GADDR(G_FE_DERIVE))(r->mesh); fe_pose_xm[k] |= 8; ++f96_fe_derived; }
            }
        }
        if ((fe_pose_x[k] & 2) && mem_readable(r->mesh + 0x28, 4) && FLT(r->mesh + 0x28) == r->t_new) {
            r->t_mid = r->t_prev + delay_t * (r->t_new - r->t_prev);
            FLT(r->mesh + 0x28) = r->t_mid;
            fe_pose_xm[k] |= 2;
        }
        /* lbp3: F97 FEANIMN=2 (default): what is drawn (PPos, attached things) comes from the pose through the derive; without it the extra frames showed the new state,
         * all of a pass's animation in the present after the real frame. Same call, same liveness checks as the re-derive at 0xbc16; undone in f94_fe_poses_restore. */
        if (f97_feanimn == 2 && (fe_pose_xm[k] & 1) && RD64(r->mesh + 0x90) == r->pose) { ((PtrFn)GADDR(0x1bfd70))(r->mesh); fe_pose_xm[k] |= 8; ++f97_derived_noted; }
    }
    fe_real_t = keep;
}
static void f94_fe_poses_restore(void) {
    for (int k = 0; k < fe_nposes_x; ++k) {
        FePose *r = &fe_poses[k];
        if (!fe_pose_xm[k]) continue;
        if (fe_mesh_live(r) && fe_pose_valid(r)) {
            const size_t bytes = sizeof(Mat16) * r->n;
            if ((fe_pose_xm[k] & 1) && !memcmp((const void *)(uintptr_t)r->local, r->mid_l, bytes)) memcpy((void *)(uintptr_t)r->local, r->new_l, bytes);
            if ((fe_pose_xm[k] & 1) && !memcmp((const void *)(uintptr_t)r->model, r->mid_m, bytes)) memcpy((void *)(uintptr_t)r->model, r->new_m, bytes);
            if ((fe_pose_xm[k] & 4) && !memcmp((const void *)(uintptr_t)r->third, r->mid_s, bytes)) memcpy((void *)(uintptr_t)r->third, r->new_s, bytes);
            if ((fe_pose_xm[k] & 2) && FLT(r->mesh + 0x28) == r->t_mid) FLT(r->mesh + 0x28) = r->t_new;
            if ((fe_pose_xm[k] & 8) && RD64(r->mesh + 0x90) == r->pose) ((PtrFn)GADDR(0x1bfd70))(r->mesh); /* lbp3: F97: the new state again */
        }
        fe_pose_xm[k] = 0;
    }
}
/* lbp3: F96: F59's rule for the extras' setter calls: records live from 0xbc16 of one pass to the extras of the next, across phase 0, and a free leaves +0x10
 * and +0x60 of a block intact. Apply only on a PPos whose thing still points back at it; restore only what was applied and still holds the mid value. */
static Mat16 fe_sets_x_mid[64]; static uint8_t fe_sets_x_on[64]; static unsigned fe_sets_x_dead;
static void f94_fe_sets_apply(void) {
    fe_sets_x_mod = 0;
    for (int k = 0; k < fe_nsets_x; ++k) {
        const FeSet *e = &fe_sets_x[k];
        fe_sets_x_on[k] = 0;
        if (!mem_readable(e->ppos, 0xe0)) continue;
        { const uint64_t th = RD64(e->ppos + 8);
          if (!th || (th & 7) || !mem_readable(th + 0x40, 8) || RD64(th + 0x40) != e->ppos) { ++fe_sets_x_dead; continue; } }
        const uint64_t cur = RD64(e->ppos + 0x10);
        if ((cur != e->ppos + 0x20 && cur != e->ppos + 0xa0) || memcmp((const void *)(uintptr_t)(cur + 0x40), &e->now, sizeof(Mat16))) continue;
        Mat16 mid;
        if (!matrix_mid(&e->prev, &e->now, delay_t, obj_cut * 20.0f, 0.7071f, &mid)) continue;
        ((PposSetFn)GADDR(G_PPOS_SET_WORLD))(e->ppos, &mid, 0, 0);
        fe_sets_x_mid[k] = mid; fe_sets_x_on[k] = 1;
        fe_sets_x_mod = 1;
    }
}
static void f94_fe_sets_restore(void) {
    if (!fe_sets_x_mod) return;
    fe_sets_x_mod = 0;
    for (int k = 0; k < fe_nsets_x; ++k) {
        const FeSet *e = &fe_sets_x[k];
        if (!fe_sets_x_on[k] || !mem_readable(e->ppos, 0xe0)) continue;
        fe_sets_x_on[k] = 0;
        const uint64_t cur = RD64(e->ppos + 0x10);
        if ((cur == e->ppos + 0x20 || cur == e->ppos + 0xa0) && !memcmp((const void *)(uintptr_t)(cur + 0x40), &fe_sets_x_mid[k], sizeof(Mat16))) ((PposSetFn)GADDR(G_PPOS_SET_WORLD))(e->ppos, &e->now, 0, 0);
    }
}
/* lbp3: F115 BADGE (LBP3_F115_BADGE=0 off, default on with UI60): the Pod computer > Play > Adventure "Loading..." badge zoomed
 * at 30 Hz. The badge is the object 0x13ab970 (D_PLAYER_COLOURS; the "player colours" logic call is its step): 0x548dd0 steps two
 * Verlet springs once per pass, at main-loop call 0xb8ca after the real RenderPrep: +0x60 (cur) / +0x64 (prev) = ring and picture
 * zoom, +0x54 / +0x58 = text arc zoom (targets +0x5c / +0x50). Its draw 0x549aa0(0x13ab970, k, 1) (main loop 0x3f67) builds the
 * modelViewProj from them (scale = [+0x60]^2 * k * 0.5..; 0x54aaca: [+0x54]). The extra frames (step not run, MID_LOGIC) drew the
 * last real frame's state: R(n) = E(n+1), pairs (F114's 45-degree matrix was the boot loading screen's badge, LOADUI). Delay
 * scheme as F112 SUBMENU, whitelist +0x54 / +0x60 only (never the prev words +0x58 / +0x64, which the next step reads): right after
 * the step the real frame draws lerp(before, after, fe_real_t); at 0xbc16 the step's own values go back where ours are still there;
 * the next pass's extras draw them (N = 2) or lerp(before, after, delay_t) (N > 2, put back after that extra). A change of 4 or more
 * (a reset) is shown as is. Only in a pass that drew an extra frame, so a 30 fps pass draws the game's values. */
static int f115_badge = 1, f115_dbg;
static int b1_bubble; /* lbp3: B6-COLLECT BLEND (defined with lbp3_cb_draw_hook) */
static int f115_have, f115_real_mod, f115_extra_mod; static uint32_t f115_pass;
static float f115_from[2], f115_to[2], f115_shown[2], f115_xshown[2];
static unsigned f115_n_real, f115_n_extra, f115_n_cut, f115_n_over;
static const uint32_t f115_off[2] = {0x54, 0x60};
static float f115_rd(int i) { float v; memcpy(&v, g + D_PLAYER_COLOURS + f115_off[i], 4); return v; }
static void f115_wr(int i, float v) { memcpy(g + D_PLAYER_COLOURS + f115_off[i], &v, 4); }
static void f115_after_step(const float b[2]) { /* real frame, right after 0x548dd0 */
    f115_have = 0;
    const float n[2] = {f115_rd(0), f115_rd(1)};
    if (n[0] == b[0] && n[1] == b[1]) return;
    for (int i = 0; i < 2; ++i) if (!isfinite(n[i]) || !isfinite(b[i]) || fabsf(n[i] - b[i]) >= 4.0f) { ++f115_n_cut; return; }
    if (!pass_has_mid) return;
    for (int i = 0; i < 2; ++i) { f115_from[i] = b[i]; f115_to[i] = n[i]; f115_shown[i] = b[i] + (n[i] - b[i]) * fe_real_t; f115_wr(i, f115_shown[i]); }
    f115_have = 1; f115_real_mod = 1; f115_pass = pose_pass; ++f115_n_real;
    if (f115_dbg) printf("F115B %.1f p %u real t %.3f B %.4f -> %.4f shown %.4f A %.4f -> %.4f shown %.4f%c", now_ms(), pose_pass, fe_real_t, b[1], n[1], f115_shown[1], b[0], n[0], f115_shown[0], 10);
}
static void f115_real_restore(void) { /* 0xbc16: after the real frame's draw */
    if (!f115_real_mod) return;
    f115_real_mod = 0;
    for (int i = 0; i < 2; ++i) { if (f115_rd(i) == f115_shown[i]) f115_wr(i, f115_to[i]); else ++f115_n_over; }
}
static void f115_extra_apply(void) { /* N > 2: an extra frame of the next pass, on the segment at delay_t */
    if (!f115_have || f115_pass + 1 != pose_pass) return;
    for (int i = 0; i < 2; ++i) if (f115_rd(i) != f115_to[i]) return;
    for (int i = 0; i < 2; ++i) { f115_xshown[i] = f115_from[i] + (f115_to[i] - f115_from[i]) * delay_t; f115_wr(i, f115_xshown[i]); }
    f115_extra_mod = 1; ++f115_n_extra;
    if (f115_dbg) printf("F115B %.1f p %u extra t %.3f B shown %.4f%c", now_ms(), pose_pass, delay_t, f115_xshown[1], 10);
}
static void f115_extra_restore(void) {
    if (!f115_extra_mod) return;
    f115_extra_mod = 0;
    for (int i = 0; i < 2; ++i) if (f115_rd(i) == f115_xshown[i]) f115_wr(i, f115_to[i]);
}
static void f94_cursor_apply(void); static void f94_cursor_restore(void);
static void f94_delay_apply(void) {
    f94_cursor_apply();
    f94_fe_sets_apply();
    f94_fe_poses_apply();
    dj_apply(delay_t);
    if (f115_badge) f115_extra_apply(); /* lbp3: F115 BADGE */
}
static void f94_delay_restore(void) {
    if (f115_badge) f115_extra_restore(); /* lbp3: F115 BADGE */
    f94_cursor_restore();
    dj_restore();
    f94_fe_poses_restore();
    f94_fe_sets_restore();
}
static void fe_objects_restore(void) {
    for (size_t i = 0; i < fe_saved_n; ++i)
    { /* F59: only where our midpoint is still there (a level load may free the frontend world within the pass) */
        const uint64_t c = fe_saved_obj[i].cur + 0x40;
        if (RD64(fe_saved_obj[i].p + 0x10) == fe_saved_obj[i].cur && !memcmp((const void *)(uintptr_t)c, &fe_saved_mid[i], sizeof(Mat16)))
        {
            memcpy((void *)(uintptr_t)c, &fe_saved_obj[i].m, sizeof(Mat16));
            if (dj_on) dj_mat((void *)(uintptr_t)c, &fe_saved_prev[i], &fe_saved_obj[i].m, fe_saved_obj[i].p + 0x10, fe_saved_obj[i].cur);
        }
    }
    fe_saved_n = 0;
}
/* ---- FREECAM (R17, research\R17_freecam.md): a free camera drawn instead of the game's ----
 * F7 / F1 > Display > Free camera (gpu/shim/lbp3_freecam.cpp: settings, mouse). Every present the render camera
 * block (*0x13a2a60 +0x20..+0x19f) gets the free camera through the game's setter 0x963d10 (view, view*proj,
 * inverse follow), so culling (#7 0x1a8c70 reads +0xd0), the camera constants (#11) and the scene draw (#12)
 * use it; +0x160 (previous view*proj: motion blur) = the free camera of the previous present.
 *  - extra frame: in lbp3_render_prep_hook after the interpolated game camera, before run_mid; the block is put
 *    back bit-exactly after the extra pass as before (the game never sees the free camera);
 *  - real frame: at the end of lbp3_after_frontend_hook (0xb8ca, after the frontend cameras, before culling),
 *    re-applied at the scene draw (0xba2f) if anything rewrote it; the game's bytes come back at 0xbc16
 *    (fe_saved / fe_mod, the CAMFIX mechanism); the main flip keeps the game's camera for the next extra frame.
 *  - pause: the sim step call 0xb2aa (0x254450) is skipped while the free camera is on with "Pause the game";
 *  - hide UI: the scene draw's UI callbacks (0x42d6e0(0x4050 RenderAdditionalUIItems, 0x3ef0 RenderPostCompUI)
 *    at 0x5a83/0x5aa8) get a `ret` stub, the frontend UI render (0xbada getter -> vtbl[0x30]) is skipped, and
 *    so is extra-pass call #15.
 *  - input: runtime_pad.c gives the game neutral keyboard (and gamepad, if it flies the camera) input. */
#include <SDL3/SDL.h>
extern volatile int runtime_freecam_capture;
int runtime_pad_freecam_read(float axes[6], uint32_t *buttons);
enum { FC_SIM_STEP_CALL = 0xb2aa, G_SIM_STEP = 0x254450, FC_UI_CALL1 = 0x5a83, FC_UI_CALL2 = 0x5aa8, G_FRAME_UI = 0x42d6e0,
       G_ADD_UI = 0x4050, G_POST_UI = 0x3ef0, FC_FRONTEND_RENDER_CALL = 0xbada };
enum { FC_BTN_L1 = 0x400, FC_BTN_R1 = 0x800, FC_BTN_TRIANGLE = 0x1000 };
static struct {
    int hooks, on, pause, hide_ui, real_mod, extra_mod, last_vp_valid, r_was, tri_was;
    unsigned reset_seen, n_extra, n_real, n_reapply, n_reapply_extra, n_skipped_steps;
    int lock; /* "Lock camera": pose held, input goes to the game */
    float pos[3], yaw, pitch, fwd_sign, right_sign, up_sign, yaw_sign, game_fov;
    Mat16 cur_c2w, cur_proj, last_vp, game_c2w, game_proj;
    double last_ms, log_ms;
    uint64_t ret_stub;
} fc;
static void fc_cross(const float *a, const float *b, float *o) {
    o[0] = a[1] * b[2] - a[2] * b[1]; o[1] = a[2] * b[0] - a[0] * b[2]; o[2] = a[0] * b[1] - a[1] * b[0];
}
static void fc_norm(float *v) { const float l = len3(v); if (l > 1e-12f) { v[0] /= l; v[1] /= l; v[2] /= l; } }
static float fc_dot(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
/* rows r0..r2 of the free camera's camera-to-world (same handedness and axis signs as the game's) */
static void fc_axes(float yaw, float pitch, float *r0, float *r1, float *r2, float *fwd) {
    static const float up[3] = {0, 1, 0};
    fwd[0] = cosf(pitch) * sinf(yaw); fwd[1] = sinf(pitch); fwd[2] = cosf(pitch) * cosf(yaw);
    for (int i = 0; i < 3; ++i) r2[i] = fc.fwd_sign * fwd[i];
    fc_cross(up, r2, r0); fc_norm(r0);
    for (int i = 0; i < 3; ++i) r0[i] *= fc.right_sign;
    fc_cross(r2, r0, r1); fc_norm(r1);
    for (int i = 0; i < 3; ++i) r1[i] *= fc.up_sign;
}
static void fc_init(const Mat16 *c, const Mat16 *vp, const Mat16 *proj) { /* start at the game's camera */
    const float *r0 = &c->m[0], *r1 = &c->m[4], *r2 = &c->m[8], *p = &c->m[12];
    float q[3] = {p[0] + r2[0] * 100.0f, p[1] + r2[1] * 100.0f, p[2] + r2[2] * 100.0f}, f[3], a0[3], a1[3], a2[3], fw[3];
    const float w = q[0] * vp->m[3] + q[1] * vp->m[7] + q[2] * vp->m[11] + vp->m[15];
    fc.fwd_sign = w > 0 ? 1.0f : -1.0f; /* +r2 or -r2 is where the camera looks */
    for (int i = 0; i < 3; ++i) f[i] = fc.fwd_sign * r2[i];
    fc_norm(f);
    fc.yaw = atan2f(f[0], f[2]);
    fc.pitch = asinf(fmaxf(-0.99f, fminf(0.99f, f[1])));
    fc.right_sign = fc.up_sign = 1.0f;
    fc_axes(fc.yaw, fc.pitch, a0, a1, a2, fw);
    fc.right_sign = fc_dot(a0, r0) >= 0 ? 1.0f : -1.0f;
    fc_axes(fc.yaw, fc.pitch, a0, a1, a2, fw);
    fc.up_sign = fc_dot(a1, r1) >= 0 ? 1.0f : -1.0f;
    /* turning right moves the forward vector toward the screen's right (r0, mirrored if the projection is) */
    float right[3], dfdy[3] = {cosf(fc.yaw), 0, -sinf(fc.yaw)};
    for (int i = 0; i < 3; ++i) right[i] = r0[i] * (proj->m[0] < 0 ? -1.0f : 1.0f);
    fc.yaw_sign = fc_dot(dfdy, right) >= 0 ? 1.0f : -1.0f;
    memcpy(fc.pos, p, sizeof(fc.pos));
    fc.last_vp_valid = 0; /* a cut: no motion blur / vectors from the game camera to here */
    printf("FREECAM init pos %.1f %.1f %.1f yaw %.1f pitch %.1f signs fwd %.0f right %.0f up %.0f yaw %.0f proj00 %.3f proj11 %.3f r0 %.2f %.2f %.2f r1 %.2f %.2f %.2f%c",
           p[0], p[1], p[2], fc.yaw * 57.2958f, fc.pitch * 57.2958f, fc.fwd_sign, fc.right_sign, fc.up_sign, fc.yaw_sign, proj->m[0], proj->m[5],
           r0[0], r0[1], r0[2], r1[0], r1[1], r1[2], 10);
}
static float fc_dead(float v) { return fabsf(v) < 0.15f ? 0.0f : (v - (v > 0 ? 0.15f : -0.15f)) / 0.85f; }
/* One present: poll the settings/input, move the camera, write it. 0 = free camera off (nothing written). */
static int fc_present(uint64_t cam) {
    Lbp3FreecamInput in;
    memset(&in, 0, sizeof(in));
    lbp3gpu_freecam_poll(&in);
    fc.pause = in.active && in.pause;
    fc.hide_ui = in.hide_ui; /* F70: Hide HUD / UI (F6) works with or without the free camera */
    { static int all = -1; if (all < 0) { const char *e = getenv("LBP3_HIDEUI_ALL"); all = e && *e == '1'; } /* F70 diagnostics: gooey draws skipped everywhere */
      if (all) fc_hide_all = (uint8_t)fc.hide_ui; }
    fc.lock = in.active && in.lock;
    runtime_freecam_capture = in.active && !in.lock ? 1 | (in.pad ? 2 : 0) : 0; /* locked: the game gets the input */
    const double now = now_ms();
    { static double hp_ms; if (hp_n && now - hp_ms > 5000.0) { hp_ms = now; hide_probe_report(); } }
    if (!in.active || !cam) {
        if (fc.on) printf("FREECAM off: extra %u real %u reapplied %u / extra %u sim steps skipped %u%c", fc.n_extra, fc.n_real, fc.n_reapply, fc.n_reapply_extra,
                          fc.n_skipped_steps, 10);
        fc.on = 0;
        fc.last_vp_valid = 0;
        return 0;
    }
    Mat16 game_c, game_p, game_vp;
    memcpy(&game_c, (const void *)(uintptr_t)(cam + CAM_TO_WORLD), sizeof(Mat16));
    memcpy(&game_p, (const void *)(uintptr_t)(cam + CAM_PROJ), sizeof(Mat16));
    memcpy(&game_vp, (const void *)(uintptr_t)(cam + CAM_VIEWPROJ), sizeof(Mat16));
    const float p11 = fabsf(game_p.m[5]);
    if (p11 > 1e-6f) fc.game_fov = 2.0f * atanf(1.0f / p11) * 57.2958f;
    const bool *k = SDL_WasInit(SDL_INIT_VIDEO) ? SDL_GetKeyboardState(NULL) : NULL;
    float axes[6] = {0}; uint32_t buttons = 0;
    if (fc.lock) { k = NULL; in.mouse_dx = in.mouse_dy = 0; } /* locked: no free-camera input at all */
    const int pad = in.pad && !in.menu && !fc.lock && runtime_pad_freecam_read(axes, &buttons);
    const int r_now = k && !in.menu && k[SDL_SCANCODE_R], tri_now = pad && (buttons & FC_BTN_TRIANGLE);
    const int reset = in.reset != fc.reset_seen || (r_now && !fc.r_was) || (tri_now && !fc.tri_was);
    fc.reset_seen = in.reset; fc.r_was = r_now; fc.tri_was = tri_now;
    if (!fc.on || reset) {
        if (!fc.on) { printf("FREECAM on%c", 10); fc.n_extra = fc.n_real = fc.n_reapply = fc.n_reapply_extra = fc.n_skipped_steps = 0; }
        fc_init(&game_c, &game_vp, &game_p);
        fc.on = 1;
        fc.last_ms = now;
    }
    float dt = (float)((now - fc.last_ms) / 1000.0);
    fc.last_ms = now;
    if (!(dt > 0)) dt = 0;
    if (dt > 0.1f) dt = 0.1f;
    float mv[3] = {0, 0, 0}, look_x = 0, look_y = 0, mult = 1.0f; /* mv: right, up, forward */
    if (k && !in.menu) {
        mv[2] += (k[SDL_SCANCODE_W] ? 1.0f : 0.0f) - (k[SDL_SCANCODE_S] ? 1.0f : 0.0f);
        mv[0] += (k[SDL_SCANCODE_D] ? 1.0f : 0.0f) - (k[SDL_SCANCODE_A] ? 1.0f : 0.0f);
        mv[1] += (k[SDL_SCANCODE_E] || k[SDL_SCANCODE_SPACE] ? 1.0f : 0.0f) - (k[SDL_SCANCODE_Q] || k[SDL_SCANCODE_C] ? 1.0f : 0.0f);
        look_x += (k[SDL_SCANCODE_RIGHT] ? 1.0f : 0.0f) - (k[SDL_SCANCODE_LEFT] ? 1.0f : 0.0f);
        look_y += (k[SDL_SCANCODE_UP] ? 1.0f : 0.0f) - (k[SDL_SCANCODE_DOWN] ? 1.0f : 0.0f);
        if (k[SDL_SCANCODE_LSHIFT] || k[SDL_SCANCODE_RSHIFT]) mult *= 4.0f;
        if (k[SDL_SCANCODE_LCTRL] || k[SDL_SCANCODE_RCTRL]) mult *= 0.25f;
    }
    if (pad) {
        mv[0] += fc_dead(axes[0]); mv[2] -= fc_dead(axes[1]);
        mv[1] += axes[5] - axes[4];
        look_x += fc_dead(axes[2]); look_y -= fc_dead(axes[3]);
        if (buttons & FC_BTN_R1) mult *= 4.0f;
        if (buttons & FC_BTN_L1) mult *= 0.25f;
    }
    const float look = in.look > 0 ? in.look : 1.0f;
    const float rate = 2.4f * look; /* radians per second at full stick / arrow key */
    fc.yaw += fc.yaw_sign * (look_x * rate * dt + in.mouse_dx * 0.0025f * look);
    fc.pitch += look_y * rate * dt - in.mouse_dy * 0.0025f * look;
    fc.pitch = fmaxf(-1.54f, fminf(1.54f, fc.pitch));
    float r0[3], r1[3], r2[3], fwd[3], right[3];
    fc_axes(fc.yaw, fc.pitch, r0, r1, r2, fwd);
    for (int i = 0; i < 3; ++i) right[i] = r0[i] * (game_p.m[0] < 0 ? -1.0f : 1.0f);
    const float step = in.speed * mult * dt;
    for (int i = 0; i < 3; ++i) fc.pos[i] += (fwd[i] * mv[2] + right[i] * mv[0]) * step;
    fc.pos[1] += mv[1] * step;
    Mat16 c = game_c;
    for (int i = 0; i < 3; ++i) { c.m[i] = r0[i]; c.m[4 + i] = r1[i]; c.m[8 + i] = r2[i]; c.m[12 + i] = fc.pos[i]; }
    c.m[3] = c.m[7] = c.m[11] = 0.0f; c.m[15] = 1.0f;
    Mat16 pr = game_p;
    if (in.fov >= 10.0f && p11 > 1e-6f) {
        const float s = (1.0f / tanf(in.fov * 0.5f / 57.2958f)) / p11;
        pr.m[0] *= s; pr.m[1] *= s; pr.m[4] *= s; pr.m[5] *= s;
    }
    fc.cur_c2w = c; fc.cur_proj = pr;
    ((SetCameraFn)GADDR(G_SET_CAMERA))(c, pr);
    Mat16 vp;
    memcpy(&vp, (const void *)(uintptr_t)(cam + CAM_VIEWPROJ), sizeof(Mat16));
    memcpy((void *)(uintptr_t)(cam + CAM_PREV), fc.last_vp_valid ? &fc.last_vp : &vp, sizeof(Mat16));
    fc.last_vp = vp; fc.last_vp_valid = 1;
    lbp3gpu_freecam_info(fc.game_fov, fc.pos[0], fc.pos[1], fc.pos[2]);
    if (now - fc.log_ms > 5000.0) {
        fc.log_ms = now;
        printf("FREECAM pos %.1f %.1f %.1f yaw %.1f pitch %.1f fov %.1f (game %.1f) extra %u real %u reapplied %u / extra %u pause %d steps skipped %u hide %d lock %d%c",
               fc.pos[0], fc.pos[1], fc.pos[2], fc.yaw * 57.2958f, fc.pitch * 57.2958f, in.fov >= 10.0f ? in.fov : fc.game_fov, fc.game_fov, fc.n_extra,
               fc.n_real, fc.n_reapply, fc.n_reapply_extra, fc.pause, fc.n_skipped_steps, fc.hide_ui, fc.lock, 10);
    }
    return 1;
}
/* real frame, after the frontend update: the game's block saved for 0xbc16 (CAMFIX's fe_saved), then the free camera */
static void fc_real(uint64_t cam) {
    if (!fc.hooks || !cam) return;
    Mat16 c, p;
    memcpy(&c, (const void *)(uintptr_t)(cam + CAM_TO_WORLD), sizeof(Mat16));
    memcpy(&p, (const void *)(uintptr_t)(cam + CAM_PROJ), sizeof(Mat16));
    const int saved = !fe_mod;
    unsigned char block[CAM_SAVE_END - CAM_SAVE_BEGIN];
    memcpy(block, (const void *)(uintptr_t)(cam + CAM_SAVE_BEGIN), sizeof(block));
    if (!fc_present(cam)) return;
    if (saved) { memcpy(fe_saved, block, sizeof(fe_saved)); fe_mod = 1; }
    fc.game_c2w = c; fc.game_proj = p; fc.real_mod = 1;
    ++fc.n_real;
}
/* real frame, scene draw: put the free camera back if something rewrote the block after fc_real */
static int fc_scene(void) {
    if (!fc.real_mod) return fc.hide_ui; /* F70: hide UI without the free camera */
    const uint64_t cam = RD64(GADDR(D_RENDER_CAMERA));
    if (!cam || (!memcmp((const void *)(uintptr_t)(cam + CAM_TO_WORLD), &fc.cur_c2w, sizeof(Mat16)) &&
                 !memcmp((const void *)(uintptr_t)(cam + CAM_PROJ), &fc.cur_proj, sizeof(Mat16)))) return fc.hide_ui;
    Mat16 prev;
    memcpy(&prev, (const void *)(uintptr_t)(cam + CAM_PREV), sizeof(Mat16));
    ((SetCameraFn)GADDR(G_SET_CAMERA))(fc.cur_c2w, fc.cur_proj);
    memcpy((void *)(uintptr_t)(cam + CAM_PREV), &prev, sizeof(Mat16));
    ++fc.n_reapply;
    return fc.hide_ui;
}
/* extra pass: put the free camera back if anything in the pass rewrote the block (prev VP kept); 1 = free camera active */
static int fc_reassert(void) {
    if (!fc.extra_mod) return 0;
    const uint64_t cam = RD64(GADDR(D_RENDER_CAMERA));
    if (!cam) return 1;
    if (memcmp((const void *)(uintptr_t)(cam + CAM_TO_WORLD), &fc.cur_c2w, sizeof(Mat16)) ||
        memcmp((const void *)(uintptr_t)(cam + CAM_PROJ), &fc.cur_proj, sizeof(Mat16))) {
        Mat16 prev;
        memcpy(&prev, (const void *)(uintptr_t)(cam + CAM_PREV), sizeof(Mat16));
        ((SetCameraFn)GADDR(G_SET_CAMERA))(fc.cur_c2w, fc.cur_proj);
        memcpy((void *)(uintptr_t)(cam + CAM_PREV), &prev, sizeof(Mat16));
        ++fc.n_reapply_extra;
    }
    return 1;
}
/* hide UI: every direct call of the gooey tree draw 0x654010 (menus, prompts, frontend panels) goes through a guard stub
 * that returns at once while fc_hide_now is set (only around the scene draw and the extra pass: never the logic) */
static const struct { uint32_t site, target; } fc_gooey_sites[] = { /* call or tail jmp (rel32) */
    {0x57d646, 0x654010}, {0x585def, 0x654010}, {0x682616, 0x654010}, {0x6829b3, 0x654010}, {0x6f6989, 0x654010}, {0x945bb0, 0x654010},
    {0x508cdb, 0x6538e0}, {0x510ef0, 0x6538e0}, {0x514037, 0x6538e0}, {0x53dfc1, 0x6538e0}, {0x53e1f5, 0x6538e0},
    {0x55f9ce, 0x6538e0}, {0x68290c, 0x6538e0}, {0x945b7f, 0x6538e0},
    /* F70: the frame render's script UI pass (0x42deb0 -> 0x1948e0 -> thing scripts -> draw natives such as 0x83d210): in-world
     * prompts ("Use Pod Computer" in the Pod), found with LBP3_HIDEUI_PROBE (return chain 0x83d25b 0x3da954 0x194d11 0x42f9a3) */
    {0x42f99e, 0x1948e0}};
void lbp3_mouse_before_sim(unsigned char *image, uint64_t game); /* runtime_lbp3_mouse.c (R18) */
/* ---- lbp3: F86 TELEPORT: move player 1's Sackboy for testing ----
 * Keys, slots (<data>/teleport.json), LBP3_TELEPORT* and the F1 rows: gpu/shim/lbp3_teleport.cpp. Here (main game thread,
 * before every sim step 0xb2aa, i.e. between two logic steps): report player 1 and carry out at most one request.
 *  - Player 1: the loaded level's PWorld +0x120 list (count +0x128) of PYellowHead parts (what 0x2471f0(game, id) walks):
 *    yh+0x8 thing, yh+0x10 player id (lowest = the first local player); thing+0x40 PPos, thing+0xb0 PBody. These parts have
 *    no vtable (their first word varies with the character / costume, F86b), so ownership is checked instead: the thing's
 *    own PYellowHead accessor (part bit 6 of thing +0x18, inline slot or table, as the game's code) must return this yh, the
 *    PPos / PBody part bits (4 / 0) must be set and each part's +0x8 must be the thing; the PPos current buffer and PBody
 *    state pointers must point into the part. All checked before anything is read further or written (never raw bytes of
 *    list / handle nodes, F59).
 *  - The move goes through the game's own SetPosition path 0x1c1190(ppos, world, 0, 0) (what the script native 0x7e5fe0
 *    calls): it writes the current (sync) world matrix and the render copy B, recomputes the local matrix, refreshes the
 *    shape and moves the body's centre of mass (0x17b8e0). Only the translation changes (z kept unless the request has
 *    one). Then, whitelisted, in both PBody states (+0x20 sync, +0xb0 render): linear velocity (+0x10, x y) and angular
 *    velocity (+0x30) = 0, so the physics does not fling him. With a new z, the layer smoothing's shown depth (layered
 *    thing +0x1a0, LAYERFIX) is set to it so it does not glide there.
 *  - 60 fps: a jump further than OBJCUT (300 u) is a cut for objects_interpolate / PLAYERFIX / BONEREL (as a respawn);
 *    nothing else holds his old position. The game camera follows by itself.
 *  - Never while paused (player +0xb08 & 0x4000), in the Popit (0x480), in Pod computer / menu states (0x24), loading or
 *    without a loaded level (requests then fail with a message).
 * LBP3_TELEPORT_DEBUG=1: the yellowheads, their PPos and PBody states every 2 s (diagnostics). */
enum { TP_WORLD_YH = 0x120, TP_WORLD_YH_COUNT = 0x128, TP_YH_THING = 0x8, TP_YH_ID = 0x10, TP_THING_PPOS = 0x40,
       TP_THING_BODY = 0xb0, TP_BODY_STATE_A = 0x20, TP_BODY_STATE_B = 0xb0, TP_BODY_STATE_CUR = 0x140, TP_STATE_VEL = 0x10,
       TP_STATE_ANGVEL = 0x30, TP_PART_BODY = 0, TP_PART_POS = 4, TP_PART_YH = 6, TP_PART_CREATURE = 13, TP_PART_23 = 23 }; /* toolkit Part enum: bits of thing +0x18 */
typedef struct { uint64_t thing, pp, body, yh; uint32_t id; } TpPlayer;
static struct {
    int checked, debug;
    uint64_t check_pp; float check_to[3]; double check_at; /* "1 s later" check of the last teleport */
    unsigned done, refused;
    const char *why; /* the last lookup failure (LBP3_TELEPORT_DEBUG) */
    double trace_until; /* LBP3_TELEPORT_DEBUG: per-step trace for 4 s after a teleport */
    int debug2, guard_on; /* LBP3_TELEPORT_DEBUG=2: TPSTATE / TPGUARD probes */
} tp;
/* a part of the thing: readable and owned (part +0x8 = its thing) */
static int tp_part(uint64_t part, uint64_t thing, size_t len) {
    return part && mem_readable(part, len) && RD64(part + 8) == thing;
}
/* a part of the thing the way the game's inline accessors read it (0x3b8f4 / 0x3dddf / 0x3ca2ae): present = bit <part> of
 * +0x18; the inline slot +0x58 + ((+0x20 >> shift) & 0x18) when bit <flag> of +0x28 is set, else the table [+0x50] + 8 * part.
 * Only the parts whose (shift, flag) were read from the game's code: PYellowHead 6 (3, 3), PCreature 13 (13, 8),
 * part 23 (23, 13). 0 = none */
static uint64_t tp_thing_part(uint64_t t, int part) {
    int shift, flag;
    if (part == TP_PART_YH) { shift = 3; flag = 3; }
    else if (part == TP_PART_CREATURE) { shift = 13; flag = 8; }
    else if (part == TP_PART_23) { shift = 23; flag = 13; }
    else return 0;
    if (!(RD64(t + 0x18) >> part & 1)) return 0;
    uint64_t slot;
    if (RD32(t + 0x28) >> flag & 1) {
        slot = t + 0x58 + ((RD64(t + 0x20) >> shift) & 0x18);
    } else {
        const uint64_t table = RD64(t + 0x50);
        if (!table || !mem_readable(table + 8ull * part, 8)) return 0;
        slot = table + 8ull * part;
    }
    return RD64(slot);
}
/* player 1's thing / PPos / PBody in the loaded level, validated; 0 = none */
static int tp_player(uint64_t game, TpPlayer *out) {
    memset(out, 0, sizeof(*out));
    const uint64_t w = world_of(game);
    tp.why = "no loaded level";
    if (!w || !mem_readable(w + TP_WORLD_YH, 16)) return 0;
    const uint64_t arr = RD64(w + TP_WORLD_YH);
    const uint32_t n = RD32(w + TP_WORLD_YH_COUNT);
    tp.why = "no yellowheads";
    if (!arr || !n || n > 64 || !mem_readable(arr, 8ull * n)) return 0;
    uint64_t best = 0, thing = 0; uint32_t best_id = ~0u;
    for (uint32_t i = 0; i < n; ++i) {
        const uint64_t yh = RD64(arr + 8ull * i);
        if (!yh || !mem_readable(yh, 0x18)) continue;
        const uint64_t t = RD64(yh + TP_YH_THING);
        if (!t || !mem_readable(t, 0xb8) || tp_thing_part(t, TP_PART_YH) != yh) continue; /* the thing's own PYellowHead */
        const uint32_t id = RD32(yh + TP_YH_ID);
        if (id < best_id) { best_id = id; best = yh; thing = t; }
    }
    tp.why = "no yellowhead owned by its thing";
    if (!best) return 0;
    const uint64_t pp = RD64(thing + TP_THING_PPOS), body = RD64(thing + TP_THING_BODY);
    tp.why = "PPos part / owner";
    if (!(RD64(thing + 0x18) >> TP_PART_POS & 1) || !tp_part(pp, thing, 0x130)) return 0;
    const uint64_t cur = RD64(pp + 0x10);
    tp.why = "PPos buffer";
    if (cur != pp + 0x20 && cur != pp + 0xa0) return 0;
    tp.why = "";
    out->thing = thing; out->pp = pp; out->id = best_id; out->yh = best;
    if ((RD64(thing + 0x18) >> TP_PART_BODY & 1) && tp_part(body, thing, 0x1b0)) {
        const uint64_t s = RD64(body + TP_BODY_STATE_CUR);
        if (s == body + TP_BODY_STATE_A || s == body + TP_BODY_STATE_B) out->body = body;
    }
    return 1;
}
/* lbp3: F99 SYNCJOIN: the PPos of every yellowhead (local player) thing in the loaded level, checked as tp_player does */
static unsigned players_ppos(uint64_t game, uint64_t *out, unsigned max) {
    const uint64_t w = game ? world_of(game) : 0;
    if (!w || !mem_readable(w + TP_WORLD_YH, 16)) return 0;
    const uint64_t arr = RD64(w + TP_WORLD_YH);
    const uint32_t n = RD32(w + TP_WORLD_YH_COUNT);
    if (!arr || !n || n > 64 || !mem_readable(arr, 8ull * n)) return 0;
    unsigned k = 0;
    for (uint32_t i = 0; i < n && k < max; ++i) {
        const uint64_t yh = RD64(arr + 8ull * i);
        if (!yh || !mem_readable(yh, 0x18)) continue;
        const uint64_t t = RD64(yh + TP_YH_THING);
        if (!t || !mem_readable(t, 0xb8) || tp_thing_part(t, TP_PART_YH) != yh) continue;
        const uint64_t pp = RD64(t + TP_THING_PPOS);
        if (pp && tp_part(pp, t, 0x160)) out[k++] = pp;
    }
    return k;
}
/* lbp3: F89DBG (diagnostics, LBP3_60FPS_F89DBG=<file>, default off): per present (M extra, R real, S single, just before
 * its flip = what the scene draw used) player 1's PPos (F86 lookup): shown B and sync A translation, the current buffer, the
 * PLAYERFIX flags (d delayed this pass, p predicted sticky, m interpolated in the extra frame), the creature root +0x40, the
 * players[0] state word +0xb08, the render camera position and the screen position of B. Works with 60 fps off too. */
static void f89_dbg_present(char kind) {
    static int opened;
    if (!opened) { opened = 1; const char *v = getenv("LBP3_60FPS_F89DBG"); if (!f89_dbg && v && *v) f89_dbg = fopen(v, "w"); }
    if (!f89_dbg) return;
    const uint64_t game = RD64(GADDR(D_GAME));
    if (!game) return;
    TpPlayer pl;
    if (!tp_player(game, &pl)) return;
    const uint64_t cam = RD64(GADDR(D_RENDER_CAMERA));
    const float *B = (const float *)(uintptr_t)(pl.pp + PPOS_WORLD_B), *A = (const float *)(uintptr_t)(pl.pp + PPOS_WORLD_A);
    const PrevPos *e = prev_find(pl.pp);
    float h[4] = {0, 0, 0, 0}, c[3] = {0, 0, 0};
    if (cam) { const float *vp = (const float *)(uintptr_t)(cam + CAM_VIEWPROJ);
               for (int j = 0; j < 4; ++j) h[j] = B[12] * vp[j] + B[13] * vp[4 + j] + B[14] * vp[8 + j] + vp[12 + j];
               memcpy(c, (const void *)(uintptr_t)(cam + CAM_TO_WORLD + 48), sizeof(c)); }
    const uint64_t cr = tp_thing_part(pl.thing, TP_PART_CREATURE);
    float r[3] = {0, 0, 0}; uint32_t st = 0;
    if (cr && mem_readable(cr, 0x80)) memcpy(r, (const void *)(uintptr_t)(cr + 0x40 + 48), sizeof(r));
    { const uint64_t pls = RD64(game + 0x3c0); if (pls && mem_readable(pls + 0xb08, 4)) st = RD32(pls + 0xb08); }
    fprintf(f89_dbg, "%c %u %.1f B %.2f %.2f %.2f A %.2f %.2f %.2f c+%llx f %c%c%c cr %.2f %.2f %.2f st %08x cam %.2f %.2f %.2f scr %.5f %.5f\n",
            kind, obj_pass, now_ms(), B[12], B[13], B[14], A[12], A[13], A[14], (unsigned long long)(RD64(pl.pp + 0x10) - pl.pp),
            e && e->delayed_pass == obj_pass ? 'd' : '-', e && e->pred_pass && e->pred_pass + PFX_STICKY > obj_pass ? 'p' : '-',
            e && e->mid_pass == obj_pass ? 'm' : '-', r[0], r[1], r[2], st, c[0], c[1], c[2],
            h[3] ? h[0] / h[3] : 0.0f, h[3] ? h[1] / h[3] : 0.0f);
    static unsigned flushes;
    if (++flushes % 16 == 0) fflush(f89_dbg);
}
/* game+0x398: the current level's name as the pause menu shows it, UTF-16 -> UTF-8 (Emre's Discord status); "" if none */
static void lbp3_level_name(uint64_t game, char *name, size_t size) {
    name[0] = 0;
    const uint64_t text = mem_readable(game + 0x398, 8) ? RD64(game + 0x398) : 0;
    /* mem_readable takes 8-byte aligned addresses: the name's whole area (up to 120 characters) at once. */
    if (!text || (text & 1) || !mem_readable(text & ~7ull, 256)) return;
    size_t n = 0;
    const uint64_t end = (text & ~7ull) + 256 - 2;
    for (uint64_t at = text; n + 4 < size && at < end; at += 2) {
        uint32_t c = *(volatile uint16_t *)(uintptr_t)at;
        if (!c) break;
        if (c >= 0xd800 && c < 0xdc00 && at + 2 < end) { /* a surrogate pair */
            const uint32_t low = *(volatile uint16_t *)(uintptr_t)(at + 2);
            if (low >= 0xdc00 && low < 0xe000) { c = 0x10000 + ((c - 0xd800) << 10) + (low - 0xdc00); at += 2; }
        }
        if (c < 0x20 || (c >= 0xd800 && c < 0xe000) || (c >= 0xe000 && c < 0xf900) || c >= 0xfff0) {
            n = 0; /* control, unpaired surrogate, private use, specials: not a name (a stale pointer) */
            break;
        }
        if (c < 0x80) name[n++] = (char)c;
        else if (c < 0x800) { name[n++] = (char)(0xc0 | c >> 6); name[n++] = (char)(0x80 | (c & 0x3f)); }
        else if (c < 0x10000) { name[n++] = (char)(0xe0 | c >> 12); name[n++] = (char)(0x80 | ((c >> 6) & 0x3f)); name[n++] = (char)(0x80 | (c & 0x3f)); }
        else { name[n++] = (char)(0xf0 | c >> 18); name[n++] = (char)(0x80 | ((c >> 12) & 0x3f)); name[n++] = (char)(0x80 | ((c >> 6) & 0x3f)); name[n++] = (char)(0x80 | (c & 0x3f)); }
    }
    name[n] = 0;
}
/* teleport.json key of the loaded level: "Pod" (level id level+0x24 == 0; game+0x328 is not enough: it stays 11 "moon"
 * in the Pod after quitting a story level, F86b), a story level's name (mode 5, not creating), "My Moon" (mode 11), else
 * "Level <id>" (moon / community levels, Create) */
static void tp_level_key(uint64_t game, char *key, size_t size) {
    const uint64_t level = RD64(game + 0x70);
    const uint32_t mode = RD32(game + 0x328), creating = RD32(game + 0x108) == 1;
    const uint32_t id = level && mem_readable(level + 0x20, 8) ? RD32(level + 0x24) : 0;
    char name[96];
    lbp3_level_name(game, name, sizeof(name));
    if (!id) snprintf(key, size, "Pod");
    else if (mode == 5 && !creating && name[0]) snprintf(key, size, "%s", name);
    else if (mode == 11 && !creating) snprintf(key, size, "My Moon");
    else snprintf(key, size, "Level %u", id);
}
static void tp_debug(uint64_t game) {
    static double last;
    const double now = now_ms();
    if (now - last < 2000.0) return;
    last = now;
    const uint64_t w = world_of(game);
    if (!w || !mem_readable(w + TP_WORLD_YH, 16)) { printf("TPDBG no world\n"); return; }
    const uint64_t arr = RD64(w + TP_WORLD_YH); const uint32_t n = RD32(w + TP_WORLD_YH_COUNT);
    {
        const uint64_t lv = RD64(game + 0x70), players = RD64(game + 0x3c0);
        printf("TPDBG mode %u create %u level %llx id %u ui %x yellowheads %u arr %llx last lookup '%s'\n", RD32(game + 0x328), RD32(game + 0x108),
               (unsigned long long)lv, lv && mem_readable(lv + 0x20, 8) ? RD32(lv + 0x24) : 0,
               players && mem_readable(players + 0xb08, 4) ? RD32(players + 0xb08) : 0, n, (unsigned long long)arr, tp.why ? tp.why : "-");
    }
    for (uint32_t i = 0; i < n && i < 8 && mem_readable(arr + 8ull * i, 8); ++i) {
        const uint64_t yh = RD64(arr + 8ull * i);
        if (!yh || !mem_readable(yh, 0x80)) continue;
        const uint64_t th = RD64(yh + 8);
        printf("TPDBG yh %llx hdr %llx thing %llx id %u\n", (unsigned long long)yh, (unsigned long long)RD64(yh), (unsigned long long)th, RD32(yh + TP_YH_ID));
        if (!th || !mem_readable(th, 0xb8)) continue;
        const uint64_t pp = RD64(th + 0x40), body = RD64(th + 0xb0);
        printf("TPDBG  thing hdr %llx +18 %llx own yh %llx pp %llx body %llx\n", (unsigned long long)RD64(th), (unsigned long long)RD64(th + 0x18),
               (unsigned long long)tp_thing_part(th, TP_PART_YH), (unsigned long long)pp, (unsigned long long)body);
        if (pp && mem_readable(pp, 0x130))
            printf("TPDBG  pp hdr %llx +8 %llx cur +%llx A %.2f %.2f %.2f B %.2f %.2f %.2f\n", (unsigned long long)RD64(pp), (unsigned long long)RD64(pp + 8), (unsigned long long)(RD64(pp + 0x10) - pp), RDF(pp + 0x90), RDF(pp + 0x94), RDF(pp + 0x98),
                   RDF(pp + 0x110), RDF(pp + 0x114), RDF(pp + 0x118));
        if (body && mem_readable(body, 0x1b0)) {
            printf("TPDBG  body hdr %llx +8 %llx state +%llx:", (unsigned long long)RD64(body), (unsigned long long)RD64(body + 8),
                   (unsigned long long)(RD64(body + 0x140) - body));
            for (int k = 0; k < 16; ++k) printf(" %.3f", RDF(body + 0x20 + 4 * k));
            printf("\n");
        }
    }
}
#include <xmmintrin.h>
static volatile uint64_t tp_guard_thing, tp_guard_level; static volatile double tp_guard_until; static volatile unsigned tp_guard_blocked;
static int tp_guard_ms = 3000; /* LBP3_TELEPORT_GUARD: ms after a teleport, -1 = until the level changes, 0 = off */
#ifdef _WIN32
/* lbp3: F86c diagnostics (LBP3_TELEPORT_DEBUG=2): a software PAGE_GUARD watch (not a hardware watch, as RINGGUARD F62e) on
 * player 1's creature state word +0xee0 for 3 s after a teleport: every write there is logged once per rip with the guest
 * return addresses on the stack (who decides to kill / respawn him). The access is single-stepped and the guard re-armed. */
static volatile int tpg_on; static uint64_t tpg_page, tpg_addr; static _Thread_local int tpg_step;
static struct { uint64_t rip, ret[8]; uint16_t value; } tpg_log[64]; static volatile LONG tpg_n;
static void tpg_protect(int on) {
    MEMORY_BASIC_INFORMATION mbi; DWORD old;
    if (!VirtualQuery((void *)(uintptr_t)tpg_page, &mbi, sizeof(mbi))) return;
    const DWORD prot = mbi.Protect & ~PAGE_GUARD;
    VirtualProtect((void *)(uintptr_t)tpg_page, 0x1000, on ? (prot | PAGE_GUARD) : prot, &old);
}
static LONG CALLBACK tpg_veh(EXCEPTION_POINTERS *x) {
    const DWORD code = x->ExceptionRecord->ExceptionCode;
    if (code == STATUS_SINGLE_STEP && tpg_step) {
        tpg_step = 0; x->ContextRecord->EFlags &= ~0x100u;
        if (tpg_on) {
            const LONG j = tpg_n - 1; /* the value written by the logged instruction (read before the guard is back) */
            if (j >= 0 && j < 64 && tpg_log[j].value == 0xffff) tpg_log[j].value = *(volatile uint16_t *)(uintptr_t)tpg_addr;
            tpg_protect(1);
        }
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (code != STATUS_GUARD_PAGE_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    const uint64_t a = (uint64_t)x->ExceptionRecord->ExceptionInformation[1];
    if ((a & ~0xfffull) != tpg_page) return EXCEPTION_CONTINUE_SEARCH;
    if ((int)x->ExceptionRecord->ExceptionInformation[0] == 1 && a >= tpg_addr && a < tpg_addr + 2) {
        const LONG j = InterlockedIncrement(&tpg_n) - 1;
        if (j < 64) {
            const uint64_t base = (uint64_t)(uintptr_t)g, *sp = (const uint64_t *)(uintptr_t)x->ContextRecord->Rsp;
            tpg_log[j].rip = (uint64_t)x->ContextRecord->Rip - base; tpg_log[j].value = 0xffff;
            MEMORY_BASIC_INFORMATION smb; int spn = 0;
            if (VirtualQuery((void *)(uintptr_t)x->ContextRecord->Rsp, &smb, sizeof(smb)))
                spn = (int)(((uint64_t)(uintptr_t)smb.BaseAddress + smb.RegionSize - x->ContextRecord->Rsp) / 8);
            memset(tpg_log[j].ret, 0, sizeof(tpg_log[j].ret));
            for (int s = 0, n = 0; s < 4000 && s < spn && n < 8; ++s) if (sp[s] >= base && sp[s] < base + 0x2000000) tpg_log[j].ret[n++] = sp[s] - base;
        }
    }
    tpg_step = 1; x->ContextRecord->EFlags |= 0x100u;
    return EXCEPTION_CONTINUE_EXECUTION;
}
static void tpg_arm(uint64_t cr, int on) {
    static int veh;
    if (on) {
        if (!veh) { AddVectoredExceptionHandler(1, tpg_veh); veh = 1; }
        tpg_addr = cr + 0xee0; tpg_page = tpg_addr & ~0xfffull; tpg_n = 0; tpg_on = 1; tpg_protect(1);
        printf("TPGUARD armed on %llx\n", (unsigned long long)tpg_addr);
    } else if (tpg_on) {
        tpg_on = 0; tpg_protect(0);
        const LONG n = tpg_n < 64 ? tpg_n : 64;
        for (LONG j = 0; j < n; ++j)
            printf("TPGUARD write %u at g+%llx ret g+%llx g+%llx g+%llx g+%llx g+%llx g+%llx g+%llx g+%llx\n", tpg_log[j].value, (unsigned long long)tpg_log[j].rip,
                   (unsigned long long)tpg_log[j].ret[0], (unsigned long long)tpg_log[j].ret[1], (unsigned long long)tpg_log[j].ret[2],
                   (unsigned long long)tpg_log[j].ret[3], (unsigned long long)tpg_log[j].ret[4], (unsigned long long)tpg_log[j].ret[5],
                   (unsigned long long)tpg_log[j].ret[6], (unsigned long long)tpg_log[j].ret[7]);
        printf("TPGUARD done (%ld writes)\n", (long)tpg_n);
    }
}
#else
static void tpg_arm(uint64_t cr, int on) { (void)cr; (void)on; }
#endif
/* lbppc (M-R17): the free camera runs online too (Ethan). Its "Pause the game" skips this machine's simulation steps,
 * which online would leave it behind the other players' (online steps in lockstep): never online. */
static int fc_session_online(void) {
    static int online = -1;
    if (online < 0) {
        const char *npid = getenv("BB_SHADNET_NPID"), *flag = getenv("BB_ONLINE");
        online = (npid && *npid) || (flag && flag[0] == '1');
    }
    return online;
}
/* lbppc: teleport moves Sackboy on this PC only, but not the way the Create mouse moves the cursor: the mouse writes
 * the Popit cursor point before a step (runtime_lbp3_mouse.c, online since 0.2.0-beta1, Ethan), teleport calls the
 * game's own TeleportSackthings from the host, which changes a player's body, not a cursor. So it stays offline only
 * (lockstep co-op could go out of step) unless LBPPC_TELEPORT_ONLINE=1 (a co-op test). */
static int tp_online_blocked(void) {
    static int blocked = -1;
    if (blocked < 0) {
        const char *allow = getenv("LBPPC_TELEPORT_ONLINE"), *offline_only = getenv("LBPPC_MOUSE_FREECAM_OFFLINE_ONLY");
        blocked = fc_session_online() && (!(allow && allow[0] == '1') || (offline_only && offline_only[0] == '1'));
        if (blocked) printf("Teleport: offline only (LBPPC_TELEPORT_ONLINE=1 allows it online for a co-op test)\n");
    }
    return blocked;
}
static void tp_before_sim(uint64_t game) {
    if (!tp.checked) { tp.checked = 1; const char *v = getenv("LBP3_TELEPORT_DEBUG"); tp.debug = v && (*v == '1' || *v == '2'); tp.debug2 = v && *v == '2'; }
    if (!game) return;
    if (tp.debug) tp_debug(game);
    Lbp3TeleportReport rep;
    memset(&rep, 0, sizeof(rep));
    TpPlayer pl;
    const int found = mem_readable(game + 0x3c0, 16) && mem_readable(game + 0x328, 8) && tp_player(game, &pl);
    uint32_t ui = 0;
    if (found) {
        const uint64_t players = RD64(game + 0x3c0);
        const uint32_t np = RD32(game + 0x3c8);
        ui = np && players && mem_readable(players + 0xb08, 4) ? RD32(players + 0xb08) : 0;
        const float *wm = (const float *)(uintptr_t)(RD64(pl.pp + 0x10) + 0x40);
        rep.x = wm[12]; rep.y = wm[13]; rep.z = wm[14];
        rep.valid = isfinite(rep.x) && isfinite(rep.y) && isfinite(rep.z);
        /* player +0xb08 (R16c): 0x1 playing; 0x4000 pause menu, 0x80 / 0x400 Popit, 0x4 / 0x20 seen at the Pod computer / menus */
        rep.controllable = rep.valid && (ui & 0x1) && !(ui & 0x44a4);
        tp_level_key(game, rep.level, sizeof(rep.level));
    }
    rep.freecam = fc.on;
    lbp3gpu_teleport_report(&rep);
    if (tp.guard_on && now_ms() > tp.trace_until) { tpg_arm(0, 0); tp.guard_on = 0; }
    if (tp.debug && tp.trace_until > now_ms() && found) { /* what happens to him after a teleport (state, position, camera) */
        const uint64_t c = tp_thing_part(pl.thing, TP_PART_CREATURE);
        const uint64_t cam = RD64(GADDR(D_RENDER_CAMERA));
        printf("TPTRACE %.0f sim %u pos %.1f %.1f %.1f ui %x cr state %u %u vel %.2f %.2f cam %.0f %.0f %.0f\n", now_ms(), sim_frame(game), rep.x, rep.y,
               rep.z, ui, c && !tp.guard_on && mem_readable(c, 0xef0) ? RD8(c + 0xee0) : 999, c && !tp.guard_on && mem_readable(c, 0xef0) ? RD8(c + 0xee1) : 999,
               pl.body ? RDF(RD64(pl.body + 0x140) + 0x10) : 0.0f, pl.body ? RDF(RD64(pl.body + 0x140) + 0x14) : 0.0f,
               cam ? RDF(cam + CAM_TO_WORLD + 48) : 0.0f, cam ? RDF(cam + CAM_TO_WORLD + 52) : 0.0f, cam ? RDF(cam + CAM_TO_WORLD + 56) : 0.0f);
    }
    if (tp.check_pp && now_ms() >= tp.check_at) { /* did he stay? (the sync position 1 s after the teleport) */
        if (found && pl.pp == tp.check_pp) {
            const float d[2] = {rep.x - tp.check_to[0], rep.y - tp.check_to[1]};
            printf("Teleport: 1 s later at %.1f,%.1f,%.1f (%.1f u from the target)%s\n", rep.x, rep.y, rep.z, sqrtf(d[0] * d[0] + d[1] * d[1]),
                   tp_guard_blocked ? " (a level script tried to kill him: ignored)" : "");
        }
        tp.check_pp = 0;
    }
    Lbp3TeleportRequest rq;
    if (!lbp3gpu_teleport_take(&rq)) return;
    char text[256];
    if (tp_online_blocked()) {
        snprintf(text, sizeof(text), "%s: teleport is offline only for now", rq.what);
        ++tp.refused; lbp3gpu_teleport_result(text); return;
    }
    if (!found || !rep.valid) {
        snprintf(text, sizeof(text), "%s: no Sackboy in a loaded level", rq.what);
        ++tp.refused; lbp3gpu_teleport_result(text); return;
    }
    if (!rep.controllable) {
        snprintf(text, sizeof(text), "%s: not now (paused, Popit, menu or loading; state %x)", rq.what, ui);
        ++tp.refused; lbp3gpu_teleport_result(text); return;
    }
    float to[3] = {rq.x, rq.y, rq.has_z ? rq.z : rep.z};
    if (rq.kind == 2) { /* the free camera's look point on Sackboy's layer (plane z = his z), else straight in front of it */
        if (!fc.on) { snprintf(text, sizeof(text), "%s: the free camera is off (F7)", rq.what); ++tp.refused; lbp3gpu_teleport_result(text); return; }
        float r0[3], r1[3], r2[3], fwd[3];
        fc_axes(fc.yaw, fc.pitch, r0, r1, r2, fwd);
        const float dz = rep.z - fc.pos[2];
        const float t = fabsf(fwd[2]) > 0.05f ? dz / fwd[2] : -1.0f;
        if (t > 0.0f && t < 20000.0f) { to[0] = fc.pos[0] + fwd[0] * t; to[1] = fc.pos[1] + fwd[1] * t; }
        else { to[0] = fc.pos[0]; to[1] = fc.pos[1]; }
        to[2] = rep.z;
    }
    if (!(isfinite(to[0]) && isfinite(to[1]) && isfinite(to[2])) || fabsf(to[0]) > 1e6f || fabsf(to[1]) > 1e6f || fabsf(to[2]) > 1e6f) {
        snprintf(text, sizeof(text), "%s: bad target", rq.what); ++tp.refused; lbp3gpu_teleport_result(text); return;
    }
    /* F86c: the game's own teleport (script native TeleportSackthings 0x80c660 -> 0x3ca080, what teleporter gadgets use), per
     * player: release (0x216010 / 0x2ebce0), move 0xd5c10(thing, pivot target, check collision 1, 0, keep z 1), creature state
     * (0x129820 / 0x101340), rope (0xd9e20), grab state +0x1270, physics reset 0x72ae10 (velocity, state +0x50, angular) for
     * him and what he holds (creature +0xf00), body layer depth (+0x160 / +0x1a0) and 0x17d580, part 23 reset 0xe4150.
     * A bare SetPosition (F86) left other physics history behind: far jumps "accelerated him extremely fast" and killed him. */
    const uint64_t cr = tp_thing_part(pl.thing, TP_PART_CREATURE);
    const uint64_t pivot_obj = RD64(pl.thing + 0x48);
    const uint64_t pivot_pp = pivot_obj && mem_readable(pivot_obj, 0x108) ? RD64(pivot_obj + 0x100) : 0;
    const uint64_t pivot_cur = pivot_pp && mem_readable(pivot_pp, 0x18) ? RD64(pivot_pp + 0x10) : 0;
    if (!pl.body || !cr || !mem_readable(cr, 0x1280) || RD64(cr + 0x8) != pl.thing || !pivot_cur || !mem_readable(pivot_cur + 0x40, 0x40) ||
        !pl.yh || !mem_readable(pl.yh, 0x908) || RD8(pl.yh + 0x905)) {
        snprintf(text, sizeof(text), "%s: Sackboy's parts are not in a state to teleport (body %d creature %d pivot %d)", rq.what, pl.body != 0,
                 cr != 0, pivot_cur != 0);
        ++tp.refused; lbp3gpu_teleport_result(text); return;
    }
    /* 0xd5c10 moves the thing (and its hierarchy) so that its pivot (thing+0x48 object +0x60, in the world of its [+0x100]) lands
     * on the given point: target pivot = current pivot + (target - current origin) */
    const float *pv = (const float *)(uintptr_t)(pivot_obj + 0x60), *pm = (const float *)(uintptr_t)(pivot_cur + 0x40);
    float piv[3];
    for (int i = 0; i < 3; ++i) piv[i] = pv[0] * pm[i] + pv[1] * pm[4 + i] + pv[2] * pm[8 + i] + pv[3] * pm[12 + i];
    typedef uint8_t (ABI *WarpFn)(uint64_t thing, __m128 pos, uint32_t check, uint32_t b, uint32_t keep_z);
    typedef uint64_t (ABI *PtrFn)(uint64_t);
    typedef void (ABI *VoidFn)(uint64_t);
    typedef uint8_t (ABI *BoolFn)(uint64_t);
    typedef void (ABI *StateFn)(uint64_t, uint32_t, uint32_t, uint32_t);
    typedef void (ABI *ArgFn)(uint64_t, uint32_t);
    { const uint64_t a = ((PtrFn)GADDR(0x216010))(pl.yh); if (a) ((VoidFn)GADDR(0x2ebce0))(a); }
    /* collision-checked like a teleporter (0xd5c10 moves back and returns 0 if he would overlap something): if the spot is
     * blocked, a little higher (in the air he just falls) */
    static const float lift[] = {0.0f, 40.0f, 100.0f, 200.0f, 400.0f};
    int ok = 0; float used_lift = 0;
    for (size_t k = 0; k < sizeof(lift) / sizeof(lift[0]) && !ok; ++k) {
        const __m128 target = _mm_setr_ps(piv[0] + to[0] - rep.x, piv[1] + to[1] + lift[k] - rep.y, piv[2] + to[2] - rep.z, 1.0f);
        ok = ((WarpFn)GADDR(0xd5c10))(pl.thing, target, 1, 0, 1) != 0;
        used_lift = lift[k];
    }
    if (!ok) {
        snprintf(text, sizeof(text), "%s: %.1f,%.1f,%.1f is blocked (inside something, also 40-400 u higher)", rq.what, to[0], to[1], to[2]);
        ++tp.refused; lbp3gpu_teleport_result(text); return;
    }
    to[1] += used_lift;
    if (!((BoolFn)GADDR(0x129820))(cr)) ((StateFn)GADDR(0x101340))(cr, 0, 0, 1);
    if (RD8(pl.thing + 0x1e) & 0x4) {
        const uint64_t table = RD64(pl.thing + 0x50);
        const uint64_t rope = table && mem_readable(table + 0x190, 8) ? RD64(table + 0x190) : 0;
        if (rope) ((VoidFn)GADDR(0xd9e20))(rope);
    }
    if (RD8(cr + 0xee0) == 4 && RD64(cr + 0x1270)) { ((VoidFn)GADDR(0xc3c10))(cr + 0x1270); ((ArgFn)GADDR(0xc3b60))(cr + 0x1270, 0); }
    ((VoidFn)GADDR(0x72ae10))(pl.thing);
    const uint64_t held = RD64(cr + 0xf00);
    ((VoidFn)GADDR(0x72ae10))(held); /* tests for 0 itself */
    /* the body's layer depth as 0x3ca46a: +0x160 lane z = the old +0x1a0, +0x1a0 = the target depth; then 0x17d580 */
    FLT(pl.body + 0x168) = FLT(pl.body + 0x1a0);
    FLT(pl.body + 0x1a0) = to[2];
    ((VoidFn)GADDR(0x17d580))(pl.body);
    if (held && mem_readable(held, 0xb8)) {
        const uint64_t hb = RD64(held + 0xb0);
        if (hb && mem_readable(hb, 0x150) && RD64(hb + 8) == held) ((VoidFn)GADDR(0x17d580))(hb);
    }
    { const uint64_t p23 = tp_thing_part(pl.thing, TP_PART_23); if (p23 && mem_readable(p23, 0x10) && RD64(p23 + 8) == pl.thing) ((VoidFn)GADDR(0xe4150))(p23); }
    ++tp.done;
    snprintf(text, sizeof(text), "%s: %.1f,%.1f,%.1f -> %.1f,%.1f,%.1f in '%s'%s", rq.what, rep.x, rep.y, rep.z, to[0], to[1], to[2], rep.level,
             used_lift > 0 ? " (lifted: the spot was blocked)" : "");
    lbp3gpu_teleport_result(text);
    tp.check_pp = pl.pp; memcpy(tp.check_to, to, sizeof(to)); tp.check_at = now_ms() + 1000.0;
    tp.trace_until = now_ms() + 4000.0;
    tp_guard_thing = pl.thing; tp_guard_until = now_ms() + tp_guard_ms; tp_guard_level = RD64(game + 0x70); tp_guard_blocked = 0;
    if (tp.debug2 && !tp.guard_on) { tpg_arm(cr, 1); tp.guard_on = 1; }
}
static ABI void lbp3_sim_step_hook(uint64_t game, uint64_t frames, uint32_t flag) {
    tp_before_sim(game); /* lbp3: F86 TELEPORT */
    f89_dbg_present('T'); /* lbp3: F89DBG, before each sim step (also with 60 fps off at launch) */
    lbp3_mouse_before_sim(g, game);
    if (fc.on && fc.pause && !fc_session_online()) { ++fc.n_skipped_steps; return; }
    ((void (ABI *)(uint64_t, uint64_t, uint32_t))GADDR(G_SIM_STEP))(game, frames, flag);
}
static ABI void lbp3_frame_ui_hook(uint64_t add_ui, uint64_t post_ui) {
    if (fc.hide_ui && fc.ret_stub) add_ui = post_ui = fc.ret_stub;
    ((void (ABI *)(uint64_t, uint64_t))GADDR(G_FRAME_UI))(add_ui, post_ui);
}
static ABI uint64_t lbp3_frontend_render_get_hook(void) { /* 0xbada: 0 = no frontend UI render this frame */
    if (fc.hide_ui) return 0;
    return ((uint64_t (ABI *)(void))GADDR(G_FRONTEND))();
}
static void findf_run(void);
void lbp3_mouse_real(int begin); /* runtime_lbp3_mouse.c (R18g) */
static ABI void lbp3_after_frontend_hook(uint64_t player_colours) {
    const uint64_t cam = RD64(GADDR(D_RENDER_CAMERA));
    pb_point_a2(); /* F49b PFBIS */
    if (ui_probe == 3) lbp3_probe_after_mid();
    ui_script_end(); /* lbppc: UISWAY */
    peek("F");
    findf_run();
    if (teardown_check_window()) fe_before_valid = 0; /* lbppc: TEARDOWN in the frontend update: nothing of the window is blended */
    if (fe_obj) fe_objects_mid(fe_before_valid && !fe_saved_n);
    if (fe_obj) fe_sets_mid(fe_before_valid && !fe_sets_mod);
    if (fe_anim) fe_poses_mid(fe_before_valid && !fe_poses_mod); /* FEANIM (F39) */
    if (ui60 && ui_menu) { /* UIMENU: the window stays open over the UI manager update (lbp3_ui_update_hook) */
        ui_menu_pending = 1;
        ui_menu_interp = fe_before_valid && !ui_nodes_mod;
    } else if (ui60) ui_nodes_mid(fe_before_valid && !ui_nodes_mod);
    if (fe_before_valid && extra_camera_valid && cam && !fe_mod) {
        Mat16 now, proj, c, p;
        memcpy(&now, (const void *)(uintptr_t)(cam + CAM_TO_WORLD), sizeof(Mat16));
        memcpy(&proj, (const void *)(uintptr_t)(cam + CAM_PROJ), sizeof(Mat16));
        if (cam_dbg && cam_dbg_lines < 3000000 && (memcmp(&now, &fe_before_camera, sizeof(Mat16)) || memcmp(&proj, &fe_before_projection, sizeof(Mat16)))) {
            float dc = 0, dp = 0, de = 0;
            for (int i = 0; i < 16; ++i) {
                dc = fmaxf(dc, fabsf(now.m[i] - fe_before_camera.m[i]));
                dp = fmaxf(dp, fabsf(proj.m[i] - fe_before_projection.m[i]));
                de = fmaxf(de, fabsf(now.m[i] - extra_camera.m[i]));
            }
            ++cam_dbg_lines;
            printf("CAMFE %.3f frontend camera change: cam-to-world %.5f proj %.6f, vs extra frame %.5f, pos %.3f %.3f %.3f\n", now_ms(), dc, dp,
                   de, now.m[12], now.m[13], now.m[14]);
        }
        /* lbp3: F96: the segment starts at S(n-1). The last extra's camera is only that when this pass had fps_n presents: at N = 3 of 5 it sits at
         * .867 of its segment, so a frontend camera stepped .23 .38 .38 and drifted against the FEOBJ scenery on S(n-1). At N = 2 it is the same thing. */
        static int fe_seg_on = -1; if (fe_seg_on < 0) { const char *sv = getenv("LBP3_60FPS_F96SEG"); fe_seg_on = !sv || *sv != '0'; }
        const Mat16 *fe_seg_cam = fps_n > 2 && fe_s_ok && fe_seg_on ? &fe_s_cam : &extra_camera, *fe_seg_proj = fps_n > 2 && fe_s_ok && fe_seg_on ? &fe_s_proj : &extra_projection;
        const Mat16 fe_seg_cam_v = *fe_seg_cam, fe_seg_proj_v = *fe_seg_proj;
        fe_s_cam = now; fe_s_proj = proj; fe_s_ok = 1;
        if ((memcmp(&now, &fe_before_camera, sizeof(Mat16)) || memcmp(&proj, &fe_before_projection, sizeof(Mat16))) &&
            camera_mid(&fe_seg_cam_v, &now, fe_real_t, &c)) {
            for (int i = 0; i < 16; ++i) p.m[i] = fe_seg_proj_v.m[i] + (proj.m[i] - fe_seg_proj_v.m[i]) * fe_real_t;
            memcpy(fe_saved, (const void *)(uintptr_t)(cam + CAM_SAVE_BEGIN), sizeof(fe_saved));
            fe_camera = now;
            fe_from_camera = fe_seg_cam_v; fe_from_projection = fe_seg_proj_v; /* lbp3: F94 */
            const int blur_cleared = !memcmp((const void *)(uintptr_t)(cam + CAM_PREV), (const void *)(uintptr_t)(cam + CAM_VIEWPROJ), sizeof(Mat16));
            ((SetCameraFn)GADDR(G_SET_CAMERA))(c, p);
            if (blur_cleared) memcpy((void *)(uintptr_t)(cam + CAM_PREV), (const void *)(uintptr_t)(cam + CAM_VIEWPROJ), sizeof(Mat16));
            fe_mod = fe_next = 1;
            ++st.cam_fe_real;
        }
    }
    fe_before_valid = extra_camera_valid = 0;
    fc_real(cam); /* FREECAM (R17) */
    lbp3_mouse_real(1); /* R18g: drawn brush on the smoothed path in the real frame */
    const int f115_on = f115_badge && player_colours == (uint64_t)GADDR(D_PLAYER_COLOURS); /* lbp3: F115 BADGE */
    const float f115_b[2] = {f115_on ? f115_rd(0) : 0.0f, f115_on ? f115_rd(1) : 0.0f};
    ((PtrFn)GADDR(G_PLAYER_COLOURS))(player_colours);
    if (f115_on) f115_after_step(f115_b);
}
static ABI void lbp3_end_stage_hook(uint64_t game) {
    teardown_check_end(game); /* lbppc: TEARDOWN: a teardown inside this pass discards the restores below */
    dj_n = 0; fe_nsets_x = 0; fe_nposes_x = 0; /* lbp3: F94: the restores below note this pass's segment for the next pass's extra frames */
    lbp3_mouse_real(0);
    { /* F59 diagnostics (LBP3_60FPS_F59DBG=1): world / frontend world / loading flips per pass, on change */
        static int dbg = -1; static uint64_t lw, lfw; static unsigned lfl, pass, lst;
        if (dbg < 0) { const char *e = getenv("LBP3_60FPS_F59DBG"); dbg = e && *e == '1'; }
        ++pass;
        if (dbg) {
            const uint64_t w = game ? world_of(game) : 0;
            const int stepped = fe_step_n != lst;
            static int lstepped = -1;
            if (w != lw || few_world != lfw || load60_flips != lfl || stepped != lstepped)
                printf("F59DBG %.1f pass %u world %llx few %llx stepped %d loadflips %u poses %d mod %d%c", now_ms(), pass, (unsigned long long)w,
                       (unsigned long long)few_world, stepped, load60_flips, fe_nposes, fe_poses_mod, 10);
            static char ring[4][1024]; static int ri;
            if (w != lw) for (int q = 0; q < 4; ++q) printf("F59RING %s%c", ring[(ri + q) & 3], 10);
            { char *o = ring[ri & 3]; int len = 0; ++ri;
              uint32_t nfw = 0; if (few_world && mem_readable(few_world, 0x400)) world_ppos(few_world, &nfw);
              len += snprintf(o + len, 1024 - len, "pass %u fwppos %u", pass, nfw);
              for (int k = 0; k < fe_nposes && k < 6 && len < 900; ++k) {
                  const FePose *r = &fe_poses[k]; const uint64_t m = r->mesh;
                  if (!m || !mem_readable(m, 0x100)) { len += snprintf(o + len, 1024 - len, " | m %llx unreadable", (unsigned long long)m); continue; }
                  const uint64_t hs = RD64(m + 0x48); const uint32_t nb = RD32(m + 0x50);
                  uint64_t t = 0; for (uint32_t i = 1; i < nb && i < 64 && hs && mem_readable(hs, 0x18ull * nb); ++i) if ((t = RD64(hs + 0x18ull * i))) break;
                  const int tok = t && mem_readable(t, 0x100);
                  len += snprintf(o + len, 1024 - len, " | m %llx q0 %llx/%llx q1 %d pose %d nb %u t %llx tq0 %llx tpp %llx", (unsigned long long)m,
                                  (unsigned long long)RD64(m), (unsigned long long)r->mesh_vt, RD64(m + 8) == r->mesh_q1, RD64(m + 0x90) == r->pose, nb,
                                  (unsigned long long)t, tok ? (unsigned long long)RD64(t) : 0ull, tok ? (unsigned long long)RD64(t + 0x40) : 0ull);
              }
            }
            lw = w; lfw = few_world; lfl = load60_flips; lst = fe_step_n; lstepped = stepped;
        }
    }
    if (ui_dialog) dlg_end_pass();
    moon_pv_armed = 0; ++moon_pass_no;
    if (page_dbg) {
        if (page_dbg_left > 0) --page_dbg_left;
        else if (page_dbg_trig && GetFileAttributesA(page_dbg_trig) != INVALID_FILE_ATTRIBUTES) { DeleteFileA(page_dbg_trig); { const char *pp = getenv("LBP3_60FPS_PAGEDBG_PASSES"); page_dbg_left = pp && atoi(pp) > 0 ? atoi(pp) : 16; } /* lbp3: F102: window length */ printf("PAGEDBG armed pass %u%c", moon_pass_no, 10); }
    }
    if (spring_mod) springs_restore();
    if (ui_menu_pending) { ui_menu_pending = 0; ui_nodes_mid(0); } /* UI manager update not reached: close the window */
    if (fe_saved_n) fe_objects_restore();
    if (pfx_n) player_fix_restore();
    alt_test_restore();
    if (mt_rmod_n) reveal_real_restore(); else ++mt_real_pass; /* F69 REVEALDELAY */
    if (pose_delay) pose_delay_restore();
    if (fe_sets_mod) fe_sets_restore();
    if (fe_poses_mod) fe_poses_restore();
    podfold_pass_end(); /* F49b: what the real frame drew */
    pf2_pass_end(); /* F49b round 3 PODFOLD2 */
    pfh_pass_end();
    pfs_pass_end();
    /* lbp3: F100 CURCARRY: a completed cursor move's carry (F94, ui_carry) is for the NEXT pass's extra frames only. ui_cur_restore clears and refills it, but it
     * runs only in a pass that blended a cursor, so after the last move the carry stayed: every later pass's extras drew the cursor between the move's OLD from
     * rect and the target at delay_t (Costumes OUTFITS bar: E1 t .863, E2 .925, E3 .988, R 1.000 forever: the E1 "other rect" and glide back, F98) */
    if (f100_carry && !ui_cur_mod) ui_ncarry = 0;
    if (ui_nodes_mod || ui_anims_mod || ui_comps_mod || ui_sps_mod || ui_cur_mod || pe_ncarry) ui_nodes_restore(); /* PAGEEASE carries too */
    if (f112_sub) f112_sub_restore(); /* lbp3: F112 SUBMENU */
    if (f115_badge) f115_real_restore(); /* lbp3: F115 BADGE */
    fc.real_mod = 0; /* FREECAM: fe_saved holds the game's block (restored just below) */
    if (fe_mod) { /* the scene threads are done (0x1a8c50): the game's own camera again, bit-exact */
        const uint64_t cam = RD64(GADDR(D_RENDER_CAMERA));
        if (cam) memcpy((void *)(uintptr_t)(cam + CAM_SAVE_BEGIN), fe_saved, sizeof(fe_saved));
        fe_mod = 0;
    }
    ((PtrFn)GADDR(G_END_RENDER_STAGE))(game);
}
void lbp3_mouse_extra(int begin); /* runtime_lbp3_mouse.c (R18b) */
static void f89_live_poll(void); /* lbp3: F89 diagnostics (LBP3_60FPS_LIVEFILE) */
/* lbp3: F94 round 2: the rate controller, once per pass. A frame needs the flip-to-flip interval vr_f (recording + GPU) and the main thread's
 * vr_x (+ recording vr_y, both must fit too) per extra. Step down when the level does not fit (two passes in a row say so), one level per 4 passes; step up only after 15 passes (45 after a failed try)
 * that fit one more with a margin. If a step up fails soon, that level (not the ones below it) waits twice as long for the next try (2 s .. 32 s): no flicker. */
static double vr_fit(double margin, double add) {
    const double gpu = vr_P / (vr_f * margin + add), cpu = 1.0 + (vr_P - vr_b) / ((vr_x + vr_y) * margin), rec = vr_P / (vr_y * margin);
    double fit = gpu < cpu ? gpu : cpu;
    if (rec < fit) fit = rec;
    return fit < 2.0 ? 2.0 : fit > FR_N_MAX ? FR_N_MAX : fit; /* lbp3: F119: was 8 (240/s) */
}
static void vr_set_q(double q) { vr_q = q < 2.0 ? 2.0 : q > vr_cap ? vr_cap : q; vr_level = (int)ceil(vr_q - 1e-6); if (vr_log) fprintf(vr_log, "%.3f Q %.1f f %.2f%c", now_ms(), vr_q * 30.0, vr_f, 10); }
static void vr_step_failed(void) { /* a step up soon followed by a step down: that rate (not the ones below it) waits twice as long for the next try */
    if (vr_since_up < 90 && vr_hitch_recent > 0) { ++vr_free_downs; return; } /* lbppc F120 (a): the hitch's, not the rate's */
    if (vr_since_up < 90) { vr_lock_len = vr_lock_len * 2 > 960 ? 960 : vr_lock_len * 2; vr_up_lock = vr_lock_len; vr_lock_q = vr_q; }
}
static void vr_control(void) {
    double d[8];
    lbp3gpu_rate_take(d);
    if (d[7] > 0.0) vr_y += (d[6] / d[7] - vr_y) * 0.1; /* recording per frame */
    int late_now = 0;
    if (d[0] > 0.0) {
        const double f = d[1] / d[0];
        static double f_last;
        const double c = f > f_last && f_last > 0.0 ? (f_last > vr_f ? f_last : vr_f) : f; /* rises only when two passes in a row say so: a one-off hitch is no measure of the scene */
        f_last = f;
        vr_f += (c - vr_f) * (c > vr_f ? 0.12 : 0.05); /* a heavy moment of a few passes is the cut's and the catch-up's, not a new level */
        vr_frames += (unsigned)d[0]; vr_late_frames += (unsigned)d[4]; vr_late_sum += d[5];
        if (d[3] > vr_late_max) vr_late_max = d[3];
        if (d[2] > vr_f_max) vr_f_max = d[2];
        vr_f_win += d[1]; vr_f_n += d[0];
        vr_late_run = d[4] * 2.0 >= d[0] && d[5] / d[0] > 2.0 ? vr_late_run + 1 : 0; late_now = vr_late_run >= 12; /* most frames of 12 passes in a row really late (shorter bursts: vr_pass_begin) */
    }
    if (vr_ex_n) {
        const double x = vr_ex_sum / vr_ex_n;
        vr_x += (x - vr_x) * (x > vr_x ? 0.3 : 0.06);
    }
    vr_ex_n = 0; vr_ex_sum = 0.0;
    if (vr_fixed) return;
    if (vr_since_up < (1 << 20)) ++vr_since_up;
    if (vr_since_up == 90) vr_released = 0; /* lbppc F120: a step up that held: the next lock may end early again */
    if (vr_hitch_recent > 0) --vr_hitch_recent;
    if (vr_up_lock > 0) --vr_up_lock;
    if (vr_down_wait > 0) --vr_down_wait;
    /* lbp3: F94 round 3: continuous: down to what fits, on the 5/s grid. The dead zone (down at 100 %, up only when q + 5/s fits at 96 %) is about 10/s */
    double down = vr_fit(1.0, 0.1);
    if (late_now && vr_q > 2.0 && down >= vr_q) down = vr_q - 2.0 * VR_STEP;
    if (vr_cut_flag) { vr_cut_score += 4; vr_cut_flag = 0; } else if (vr_cut_score > 0) --vr_cut_score;
    if (vr_cut_score >= 8) { vr_cut_score = 0; if (down >= vr_q) down = vr_q - VR_STEP; } /* more than the GPU's measure says: extra frames were cut */
    if (down < vr_q - 1e-6 && vr_down_wait == 0) { /* the backlog of the last rate clears first */
        vr_step_failed();
        double q = floor(down / VR_STEP + 1e-6) * VR_STEP;
        if (q > vr_q - VR_STEP) q = vr_q - VR_STEP;
        vr_set_q(q);
        vr_up_ok = 0; vr_since_up = 1 << 20;
        vr_down_wait = 4;
        ++vr_downs;
        return;
    }
    const double up = vr_fit(1.04, 0.3);
    if (vr_release && vr_up_lock > 0 && !vr_released && up >= vr_lock_q + 3.0 * VR_STEP - 1e-6) { /* lbppc F120 (b) */
        if (++vr_release_ok >= 45) { vr_up_lock = 0; vr_released = 1; vr_release_ok = 0; ++vr_releases; }
    } else vr_release_ok = 0;
    if (vr_up_lock == 0 && vr_lock_q > 0.0) { vr_lock_q = 0.0; if (vr_lock_len > 60) vr_lock_len /= 2; } /* its wait is over; a clean try shortens the next */
    if (vr_q < vr_cap - 1e-6 && !(vr_up_lock > 0 && vr_q + VR_STEP >= vr_lock_q - 1e-6) && up >= vr_q + VR_STEP - 1e-6) {
        if (++vr_up_ok >= (vr_lock_len > 60 ? 45 : 15)) {
            double s = floor((up - vr_q) * 0.5 / VR_STEP + 1e-6) * VR_STEP; /* far below what fits (a heavy moment over): half the way, at most 15/s at a time */
            s = s < VR_STEP ? VR_STEP : s > 0.5 ? 0.5 : s;
            if (vr_up_lock > 0 && vr_q + s >= vr_lock_q - 1e-6) s = VR_STEP;
            vr_set_q(vr_q + s); vr_up_ok = 0; vr_since_up = 0; ++vr_ups;
        }
    } else vr_up_ok = 0;
}
/* The pass's plan: real frame at vr_R1, extra frames evenly from vr_R0. Late by a little: catches up (the game keeps its speed); late by a lot: starts over. */
static void vr_pass_begin(double now) {
    vr_control();
    vr_R0 = vr_R1;
    if (!vr_R0 || now - vr_R0 > vr_P * 0.5) { vr_R0 = now; vr_gpu_free = now; } /* first pass, after a load or a long hitch */
    vr_R1 = vr_R0 + vr_P;
    vr_pred = vr_R0;
    { const double start = now - vr_b; vr_gpu_free = (vr_gpu_free > start ? vr_gpu_free : start) + vr_f; } /* the real frame just flipped */
    vr_pass_active = 1;
    { /* lbp3: F94 round 3: fractional rate: the counts mix evenly; each frame still draws its own time */
        pass_n = (int)floor(vr_q + 1e-6);
        const double frac = vr_q - (double)pass_n;
        if (frac > 1e-6) { vr_acc += frac; if (vr_acc >= 1.0 - 1e-6) { vr_acc -= 1.0; ++pass_n; } } else vr_acc = 0.0;
        if (pass_n > fps_n) pass_n = fps_n;
    }
    if (vr_late_run > 0 && pass_n > 2) --pass_n; /* a heavy moment: one present fewer while it lasts, the level stays */
    if (pass_n < 2) pass_n = 2;
}
/* Extra frame k of the plan: when it can be shown, and its t. 0 = no time for it before the real frame (always drawn when k = 1, as in the 60 mode) */
static int vr_extra_plan(int k) {
    const double now = now_ms(), plan = vr_R0 + vr_P * k / pass_n;
    /* lbp3: F94 round 3: when this frame can be done: recorded from now on, after the frame before it on the GPU. A frame finished before its time waits for it (timed flips), so a pass that
     * did not need all its time lends it to the next: that is what lets 2 and 3 presents mix at a GPU time between 33/3 and 33/2 ms */
    const double rec = now + vr_x + vr_y, fin = (rec > vr_gpu_free ? rec : vr_gpu_free) + vr_f;
    double pred = plan;
    if (pred < fin) pred = fin;
    if (pred < vr_pred) pred = vr_pred;
    const float tmax = 1.0f - fe_real_t;
    float t = (float)((pred - vr_R0) / vr_P);
    if (k > 1) {
        if (fin + vr_f > vr_R1 + 1.0 || t > tmax + 1e-4f) { ++vr_aborts; vr_cut_flag = 1; return 0; }
        if (t < extra_t + 0.02f) t = extra_t + 0.02f;
    } else if (t > 0.5f) { /* running late: stays on the plan's half (60 mode) */
        t = 0.5f; pred = vr_R0 + vr_P * 0.5;
    }
    if (t > tmax) t = tmax;
    if (t < 0.05f) t = 0.05f;
    vr_pred = pred;
    vr_gpu_free = fin;
    extra_t = t;
    layer_t = t;
    delay_t = t + fe_real_t;
    if (delay_t > 0.999f) delay_t = 0.999f; /* always the segment's path: the "as is" state at exactly 1 is not the limit of every system's blend (N = 4 measured E3 as an outlier) */
    if (vr_log) fprintf(vr_log, "%.3f E %u %d %d %.4f %.4f %.3f %.3f %.3f\n", now, pose_pass, k, pass_n, t, delay_t, pred, vr_R0, vr_R1);
    return 1;
}
/* lbp3: F119: the frame rate limit, live. Each pass (at its start, before the plan) reads frame_rate_limit, the display's refresh and VSync (atomics) and
 * applies a change at once: above 60 the F94 variable rate with its cap (vr_cap = target / 30, any fraction: 75 = 2.5, 143.9 = 4.797; up to FR_N_MAX
 * presents per pass); 59..61 the 60 fixed path (2 per pass on the vblank, as before F94); 31..58 the 60 path with single-present passes mixed in
 * evenly (45/s = every other pass once). Leaving or entering the variable rate swaps the delay scheme's constant (fe_real_t) once: one step in
 * the lag at the moment of the change, nothing after. A session started at 30 has no hooks: the menu says restart. */
static double fr_target_now(void) {
    const int limit = lbp3gpu_frame_rate_limit();
    const double hz = lbp3gpu_display_refresh_hz();
    const int vs = lbp3gpu_vsync();
    double t = limit == 0 ? hz : limit < 0 ? (vs ? hz : 1000.0) : (vs && limit > hz ? hz : (double)limit);
    if (t > 1000.0) t = 1000.0;
    if (t < 30.0) t = 30.0;
    return t;
}
static void fr_apply(double target, int first) {
    const int vr = fr_vr_ok && target > 61.0;
    if (!vr && target > 61.0) target = 60.0; /* modes below 19 hold no clocks: 60 */
    if (vr) {
        const double cap = target / 30.0;
        const int was = vr_on;
        if (!vr_on) { vr_on = 1; dj_on = 1; vr_R1 = 0.0; vr_acc = 0.0; vr_pass_active = 0; lbp3gpu_timed_flips(1); }
        vr_cap = cap;
        vr_rate = (int)(target + 0.5);
        fps_n = (int)ceil(cap - 1e-6);
        if (fps_n < 3) fps_n = 3;
        if (fps_n > FR_N_MAX) fps_n = FR_N_MAX;
        fe_real_t = 1.0f / (float)fps_n;
        if (!was) vr_set_q(cap < 3.0 ? cap : 3.0); /* climbs when it fits */
        else if (vr_q > cap) vr_set_q(cap);
        fr_low = 0.0;
    } else {
        if (vr_on) { vr_on = 0; dj_on = 0; vr_pass_active = 0; lbp3gpu_timed_flips(0); }
        fps_n = 2; fe_real_t = 0.5f; extra_t = 0.5f; layer_t = 0.5f; delay_t = 1.0f;
        fr_low = target < 59.0 ? target : 0.0;
        fr_low_acc = 0.0;
    }
    fr_applied = target;
    if (!first) printf("LBP3 60fps: F119: frame rate limit %.2f/s: %s%c", target, vr ? "variable rate" : fr_low > 0.0 ? "60 path with single-present passes" : "60 fixed", 10);
}
static int fr_pass(void) { /* once per pass: 1 = this pass presents once (a cap below 60) */
    const double target = fr_target_now();
    if (fr_live && fabs(target - fr_applied) > 0.01 && !(target > 61.0 && !fr_vr_ok && fr_applied == 60.0)) fr_apply(target, 0); /* not live: the startup's (the menu says restart) */
    lbp3gpu_frame_rate_report(fr_applied, vr_on ? vr_q * 30.0 : fr_low > 0.0 ? fr_low : 60.0, fr_live);
    if (fr_low <= 0.0) return 0;
    fr_low_acc += (60.0 - fr_low) / 30.0; /* the share of passes that present once: 30 * (2 - share) = target */
    if (fr_low_acc >= 1.0 - 1e-9) { fr_low_acc -= 1.0; return 1; }
    return 0;
}
static ABI int lbp3_render_prep_hook(uint64_t game, float alpha) {
    const PrepFn prep = (PrepFn)GADDR(G_RENDER_PREP);
    cam_watch_arm();
    teardown_check_prep(game); /* lbppc: TEARDOWN, before anything of this pass writes */
    ++pose_pass;
    pb_poll(); /* F49b PFBIS */
    load_ui_restore(); /* LOADUI (F63): the loader's last in-between draw */
    if (mirror) ++*mirror; /* one animation tick per main-loop pass */
    wobble_set(0);
    { static const char *skip_file; static int skip_init; /* LBP3_60FPS_SKIPFILE: live extra_skip mask (bisecting, F30) */
      if (!skip_init) { skip_init = 1; skip_file = getenv("LBP3_60FPS_SKIPFILE"); }
      if (skip_file && pose_pass % 15 == 0) {
          FILE *f = fopen(skip_file, "r");
          if (f) { unsigned long m = 0; if (fscanf(f, "%lx", &m) == 1 && (uint32_t)m != extra_skip) {
                       extra_skip = (uint32_t)m; printf("LBP3 60fps: SKIPFILE extra_skip 0x%x at %.1f%c", extra_skip, now_ms(), 10); }
                   fclose(f); }
      } }
    f89_live_poll(); /* lbp3: F89 diagnostics: LBP3_60FPS_LIVEFILE */
    set_phase(2);
    if (RD8(GADDR(D_PAL)) || !game || RD32(GADDR(D_FLIP_MODE)) != 2) {
        lbp3gpu_60fps_status(LBP3_STATUS_WAITING);
        return prep(game, alpha);
    }
    const uint32_t steps = RD32(game + 0x3e0);
    pass_steps = steps;
    ++st.passes;
    st.steps += steps;
    const double t0 = now_ms();
    ps_t[1] = t0; ps_have = 0;
    if (ps_sample_ms && !ps_started) ps_sampler_start();
    const uint64_t cam = RD64(GADDR(D_RENDER_CAMERA));
    /* F1 > Display > 60 fps switched off (live), or frame generation on: present once */
    const int wanted = lbp3gpu_60fps_wanted();
    if (sp_force > 0 && skip_passes < sp_force) { skip_passes = sp_force; sp_force = 0; }
    { /* lbp3: F90 diagnostic LBP3_F90_KICK=<file>: when it exists, one pass presents once (as an adaptive fallback does), which
       * swaps which frame type sees an even render counter (0x1202b54) for the rest of the session */
        static const char *kick = (const char *)1; static unsigned kick_poll;
        if (kick == (const char *)1) { kick = getenv("LBP3_F90_KICK"); if (kick && !*kick) kick = NULL; }
        if (kick && ++kick_poll % 8 == 0 && DeleteFileA(kick)) {
            if (skip_passes < 1) skip_passes = 1;
            printf("F90: KICK one single-present pass at %.1f (counter %u)%c", now_ms(), RD32(GADDR(D_RENDER_COUNTER)), 10);
        }
    }
    const int fr_single = mode && wanted ? fr_pass() : 0; /* lbp3: F119: the limit, live; 1 = a cap below 60 presents once this pass */
    pass_n = 2;
    if (vr_on) vr_pass_begin(t0); /* lbp3: F94 */
    if (!wanted || skip_passes > 0 || fr_single) { /* adaptive fallback: this pass presents once, at 30 Hz */
        if (wanted && skip_passes > 0) --skip_passes;
        ++st.skipped;
        ++sp_single;
        ++vr_singles; /* lbp3: F94 */
        pass_delay = pass_delay_on && wanted && mode >= 3 && obj_lerp; /* PASSDELAY: keep the player's delay */
        if (pass_delay) ++pdl.pass_delayed;
        lbp3gpu_60fps_status(wanted ? (fr_single && skip_passes <= 0 ? LBP3_STATUS_ACTIVE : LBP3_STATUS_FALLBACK) : LBP3_STATUS_OFF);
        if (f89_dbg) { f89_dbg_present('<'); const int r = prep(game, alpha); f89_dbg_present('>'); return r; } /* lbp3: F89DBG */
        return prep(game, alpha);
    }
    unsigned char saved[CAM_SAVE_END - CAM_SAVE_BEGIN];
    Mat16 cur_camera, cur_projection, mid_viewproj;
    int camera_moved = 0;
    int cam_lerp = 0, cam_ahead = 0, cam_hold = 0; /* lbp3: F94 */
    extra_k = 1;
    if (vr_on) vr_extra_plan(1); /* lbp3: F94: first extra frame */
    cut_rel_pass = 0;
    cut_any_pass = 0;
    f117_hide_pass = f117_first_hide && !prev_valid; /* lbp3: F117 FIRSTHIDE */
    if (cam) {
        memcpy(&cur_camera, (const void *)(uintptr_t)(cam + CAM_TO_WORLD), sizeof(Mat16));
        memcpy(&cur_projection, (const void *)(uintptr_t)(cam + CAM_PROJ), sizeof(Mat16));
        memcpy(saved, (const void *)(uintptr_t)(cam + CAM_SAVE_BEGIN), sizeof(saved));
        /* Cuts: ClearMotionBlur (0x3fffe0) sets the previous view*proj (+0x160, else last
         * pass's) to the current one. Scripted cameras (Pod, level entry, Popit) call it on every
         * step while they glide, so it alone is no cut: only together with a jump well beyond
         * the camera's recent speed (or the absolute cut distance in camera_mid). */
        const float *pa = &prev_camera.m[12], *pb = &cur_camera.m[12];
        const float step[3] = {pb[0] - pa[0], pb[1] - pa[1], pb[2] - pa[2]};
        const float moved = prev_valid ? len3(step) : 0.0f;
        const int game_cut = prev_valid &&
            !memcmp((const void *)(uintptr_t)(cam + CAM_PREV), (const void *)(uintptr_t)(cam + CAM_VIEWPROJ), sizeof(Mat16)) &&
            moved > 100.0f && moved > 3.0f * last_camera_step;
        /* lbp3: CUTREL (F90, LBP3_60FPS_CUTREL=1): cutscene cuts between two nearby shots (Heroes cutscene ~5 s in: 749 u
         * and 23 deg in one step, after steps of ~1 u) stay under camera_mid's absolute limits (1000 u, 30 deg) and the game does
         * not call ClearMotionBlur there, so the extra frame showed a camera halfway between the two shots. A step far beyond the
         * camera's recent motion (position or view direction) is a cut too: the extra frame shows the new shot as it is. */
        float turned = 0.0f;
        if (prev_valid) {
            const float *za = &prev_camera.m[8], *zb = &cur_camera.m[8];
            const float la = len3(za), lb = len3(zb);
            if (la > 1e-6f && lb > 1e-6f) {
                const float c = (za[0] * zb[0] + za[1] * zb[1] + za[2] * zb[2]) / (la * lb);
                turned = acosf(fmaxf(-1.0f, fminf(1.0f, c))) * 57.29578f;
            }
        }
        const float prev_step = last_camera_step;
        cut_any_pass = prev_valid && isfinite(moved) && isfinite(turned) && (game_cut ||
            ((moved > cut_rel_units && moved > cut_rel_ratio * last_camera_step) ||
             (turned > cut_rel_deg && turned > cut_rel_ratio * fmaxf(last_camera_turn, 0.1f)) || moved > 1000.0f || turned > 30.0f));
        if (cut_blur && prev_valid && !game_cut && isfinite(moved) && isfinite(turned) &&
            ((moved > cut_rel_units && moved > cut_rel_ratio * last_camera_step) ||
             (turned > cut_rel_deg && turned > cut_rel_ratio * fmaxf(last_camera_turn, 0.1f)) || moved > 1000.0f || turned > 30.0f) &&
            memcmp((const void *)(uintptr_t)(cam + CAM_PREV), (const void *)(uintptr_t)(cam + CAM_VIEWPROJ), sizeof(Mat16))) {
            /* lbp3: F90 round 2 CUTBLUR: the motion-blur camera starts over at the cut (as ClearMotionBlur) */
            memcpy((void *)(uintptr_t)(cam + CAM_PREV), (const void *)(uintptr_t)(cam + CAM_VIEWPROJ), sizeof(Mat16));
            memcpy(saved + (CAM_PREV - CAM_SAVE_BEGIN), (const void *)(uintptr_t)(cam + CAM_VIEWPROJ), sizeof(Mat16));
            if (++cut_blur_n <= 200) printf("LBP3 60fps: CUTBLUR: camera cut at %.1f (moved %.1f u, turned %.2f deg; previous step %.1f u): motion-blur camera cleared%c",
                                            now_ms(), moved, turned, prev_step, 10);
        }
        const int rel_cut = cut_rel && prev_valid && !game_cut &&
            ((moved > cut_rel_units && moved > cut_rel_ratio * last_camera_step) ||
             (turned > cut_rel_deg && turned > cut_rel_ratio * fmaxf(last_camera_turn, 0.1f)));
        last_camera_step = moved;
        last_camera_turn = turned;
        if (game_cut) ++st.cuts;
        if (rel_cut) {
            ++st.cuts; ++cut_rel_n;
            if (cut_rel_n <= 200) printf("LBP3 60fps: CUTREL: camera cut at %.1f (moved %.1f u, turned %.2f deg; previous step %.1f u): extra frame at the new shot%c",
                                         now_ms(), moved, turned, prev_step, 10);
        }
        cut_rel_pass = rel_cut;
        /* Frontend-driven cameras (Pod computer, level entry and exit glides) are set by the
         * pass's logic after RenderPrep, so here the block still holds the camera the last real
         * frame showed: continue its motion half a step (extrapolation from the last two shown
         * cameras) instead of showing the midpoint of the previous step (a step back).
         * With CAMFIX those cameras are handled after the frontend update; the only other writers
         * are the camera update before RenderPrep (gameplay) and our own, so this test would only
         * fire when a gameplay camera stops exactly (an overshooting extra frame): off. */
        const int not_yet_set = !cam_fix && prev_valid && prev2_valid && !memcmp(&prev_camera, &cur_camera, sizeof(Mat16)) &&
                                memcmp(&prev2_camera, &prev_camera, sizeof(Mat16));
        /* CAMFIX: the last real frame showed the frontend camera halfway (see lbp3_after_frontend_hook); the
         * block holds the frontend camera itself again, which is the next half step: shown as it is */
        const int fe_hold = fe_next && !memcmp(&cur_camera, &fe_camera, sizeof(Mat16));
        fe_next = 0;
        if (fe_hold) ++st.cam_fe_extra;
        cam_hold = fe_hold && !(fps_n > 2 && cut_any_pass); cam_ahead = not_yet_set; /* lbp3: F94; F96: no in-between camera across a cut in E2+ (hidden frames still bring up the shot) */
        if (camx_dbg() && camx_lines < 200000) { /* F57 LBP3_60FPS_CAMX=1: render camera at the extra frame's start */
            ++camx_lines;
            printf("CAMX %.1f cam %llx cur %.3f %.3f %.3f prev %.3f %.3f %.3f cut %d hold %d%c", now_ms(), (unsigned long long)cam, cur_camera.m[12], cur_camera.m[13],
                   cur_camera.m[14], prev_camera.m[12], prev_camera.m[13], prev_camera.m[14], game_cut, fe_hold, 10);
        }
        if (mode >= 2 && prev_valid && !game_cut && !rel_cut && !fe_hold) {
            Mat16 c, p;
            const Mat16 *from = not_yet_set ? &prev2_camera : &prev_camera, *to = not_yet_set ? &prev_camera : &cur_camera;
            const Mat16 *pfrom = not_yet_set ? &prev2_projection : &prev_projection, *pto = not_yet_set ? &prev_projection : &cur_projection;
            const float t = not_yet_set ? 1.0f + extra_t : extra_t;
            cam_lerp = 1;
            if (not_yet_set) ++st.cam_ahead;
            if (camera_mid(from, to, t, &c)) {
                for (int i = 0; i < 16; ++i)
                    p.m[i] = pfrom->m[i] + (pto->m[i] - pfrom->m[i]) * t;
                ((SetCameraFn)GADDR(G_SET_CAMERA))(c, p);
                memcpy(&mid_set_camera, (const void *)(uintptr_t)(cam + CAM_TO_WORLD), sizeof(Mat16));
                mid_camera_set = 1;
                camera_moved = 1;
                ++st.interp_cam;
            } else {
                ++st.cuts;
            }
        }
        if (vr_on && fe_hold && delay_t < 1.0f && prev_valid && !game_cut && !rel_cut) { /* lbp3: F94: on the frontend segment */
            Mat16 c, p;
            if (camera_mid(&fe_from_camera, &cur_camera, delay_t, &c)) {
                for (int i = 0; i < 16; ++i) p.m[i] = fe_from_projection.m[i] + (cur_projection.m[i] - fe_from_projection.m[i]) * delay_t;
                ((SetCameraFn)GADDR(G_SET_CAMERA))(c, p);
                camera_moved = 1;
            }
        }
    }
    camb_mod = 0;
    if (camb && cam && cam != GADDR(D_CAMERA_B) && camb_pass && camb_pass2 + 1 == camb_pass && camb_pass + 1 == pose_pass &&
        !memcmp((const void *)(uintptr_t)(GADDR(D_CAMERA_B) + CAM_TO_WORLD), &camb_prev, sizeof(Mat16)) &&
        memcmp(&camb_prev, &camb_prev2, sizeof(Mat16))) { /* CAMB: unchanged since the last real frame drew it, and moving */
        Mat16 c, pj;
        const float camb_t = 1.0f + extra_t; /* lbp3: F94 (1.5 in the 60 mode); the first extra's t: the backdrop camera steps once per pass in this block */
        if (camera_mid(&camb_prev2, &camb_prev, camb_t, &c)) {
            for (int i = 0; i < 16; ++i) pj.m[i] = camb_prev2_p.m[i] + (camb_prev_p.m[i] - camb_prev2_p.m[i]) * camb_t;
            memcpy(camb_saved, (const void *)(uintptr_t)(GADDR(D_CAMERA_B) + CAM_SAVE_BEGIN), sizeof(camb_saved));
            volatile uint64_t *ptr = (volatile uint64_t *)(uintptr_t)GADDR(D_RENDER_CAMERA);
            const uint64_t was = *ptr;
            *ptr = GADDR(D_CAMERA_B);
            ((SetCameraFn)GADDR(G_SET_CAMERA))(c, pj);
            *ptr = was;
            memcpy((void *)(uintptr_t)(GADDR(D_CAMERA_B) + CAM_PREV), camb_saved + (CAM_PREV - CAM_SAVE_BEGIN), sizeof(Mat16)); /* the game's motion-blur camera */
            camb_mod = 1; ++camb_set;
        } else ++camb_cut;
    }
    const int objects = mode >= 3 && steps == 1 && !obj_lerp; /* engine PBodyUpdate path */
    interp_now = mode >= 3 && obj_lerp && !(cut_rel_pass && cut_rel == 2); /* CUTREL=2: objects at their new state at a cut */
    if (objects || interp_now) ++st.interp_obj;
    for (;;) { /* lbp3: F94: pass_n - 1 extra frames (one at N = 2) */
    interp_now = mode >= 3 && obj_lerp && !(cut_rel_pass && cut_rel == 2);
    fc.extra_mod = fc.hooks && cam && fc_present(cam); /* FREECAM (R17): the extra frame draws the free camera */
    if (fc.extra_mod) ++fc.n_extra;
    const uint32_t fc_skip_was = extra_skip;
    if (fc.hide_ui) { extra_skip |= 1u << 15; fc_hide_now = 1; } /* no frontend/UI render, no gooey */
    if (probe_from < 0) lbp3_probe_before_mid();
    in_extra_frame = 1;
    set_phase(1);
    if (ui_hold) ui_flipbook_patch(1);
    if (ui_dialog) dlg_mid(extra_t); /* UIDIALOG (F48): phase-0 dialog node sets at the half step in the extra frame */
    if (pe_ncarry) page_ease_extra(1); /* PAGEEASE (F70) */
    page_log_sample();
    lbp3_mouse_extra(1); /* R18b: Popit cursor at the half step */
    f87_sample(0);
    vr_ex_start = now_ms(); /* lbp3: F94 */
    run_mid(game, alpha, objects, t0);
    fl_after_extra(); /* lbppc: FLUID60 */
    if (vr_on) { /* main thread per extra, without the flip's wait */
        const double fl = ps_t[3] - ps_t[2];
        vr_ex_sum += now_ms() - vr_ex_start - fl; ++vr_ex_n;
    }
    lbp3_mouse_extra(0);
    alt_test_restore();
    if (pe_ncarry) page_ease_extra(0);
    if (ui_dialog) dlg_restore();
    ui_grow_restore(); /* lbppc: UIGROW */
    if (ui_hold) ui_flipbook_patch(0);
    extra_skip = fc_skip_was;
    fc_hide_now = fc_hide_all;
    const int fc_extra_was = fc.extra_mod;
    fc.extra_mod = 0; /* FREECAM: only for the extra pass */
    set_phase(2);
    in_extra_frame = 0;
    interp_now = 0;
    mid_camera_set = 0;
    if (probe_from < 0) lbp3_probe_after_mid();
    ++st.mids;
    pass_has_mid = !extra_unshown && !(cut_hide && cut_any_pass) && !f117_hide_pass; /* G, I, J (and CUTHIDE): no extra flip shown, the real one keeps flip rate 1 */
    lbp3gpu_60fps_status(LBP3_STATUS_ACTIVE);
    if (cam) {
        memcpy(&extra_camera, (const void *)(uintptr_t)(cam + CAM_TO_WORLD), sizeof(Mat16)); /* what the extra frame showed */
        memcpy(&extra_projection, (const void *)(uintptr_t)(cam + CAM_PROJ), sizeof(Mat16));
        extra_camera_valid = !fc_extra_was; /* FREECAM: not the game's camera */
        memcpy(&mid_viewproj, (const void *)(uintptr_t)(cam + CAM_VIEWPROJ), sizeof(Mat16));
        memcpy((void *)(uintptr_t)(cam + CAM_SAVE_BEGIN), saved, sizeof(saved)); /* bit-exact */
        if (camb_mod) { memcpy((void *)(uintptr_t)(GADDR(D_CAMERA_B) + CAM_SAVE_BEGIN), camb_saved, sizeof(camb_saved)); camb_mod = 0; } /* CAMB */
        /* motion blur of the real frame spans the half step since the extra frame */
        if (camera_moved && blur) memcpy((void *)(uintptr_t)(cam + CAM_PREV), &mid_viewproj, sizeof(Mat16));
    }
    if (++extra_k >= pass_n) break;
    /* lbp3: F94: the next extra frame at its time (none when there is no room before the real frame); the camera block is the game's again (restored above), +0x160 = the extra frame just drawn */
    if (!vr_extra_plan(extra_k)) { pass_n = extra_k; break; }
    if (cam && cam_lerp) {
        Mat16 c, p;
        const Mat16 *from = cam_ahead ? &prev2_camera : &prev_camera, *to = cam_ahead ? &prev_camera : &cur_camera;
        const Mat16 *pfrom = cam_ahead ? &prev2_projection : &prev_projection, *pto = cam_ahead ? &prev_projection : &cur_projection;
        const float t = cam_ahead ? 1.0f + extra_t : extra_t;
        if (camera_mid(from, to, t, &c)) {
            for (int i = 0; i < 16; ++i) p.m[i] = pfrom->m[i] + (pto->m[i] - pfrom->m[i]) * t;
            ((SetCameraFn)GADDR(G_SET_CAMERA))(c, p);
            memcpy(&mid_set_camera, (const void *)(uintptr_t)(cam + CAM_TO_WORLD), sizeof(Mat16));
            mid_camera_set = 1;
            camera_moved = 1;
        }
    } else if (cam && cam_hold && delay_t < 1.0f) {
        Mat16 c, p;
        if (camera_mid(&fe_from_camera, &cur_camera, delay_t, &c)) {
            for (int i = 0; i < 16; ++i) p.m[i] = fe_from_projection.m[i] + (cur_projection.m[i] - fe_from_projection.m[i]) * delay_t;
            ((SetCameraFn)GADDR(G_SET_CAMERA))(c, p);
            camera_moved = 1;
        }
    }
    } /* extra frames */
    if (vr_on) { ++vr_cnt[pass_n & 7]; delay_t = 1.0f; vr_real_fold = pass_n > 2 ? (uint32_t)pass_n - 2u : 0u; vr_two_run = pass_n == 2 && vr_level == 2 ? vr_two_run + 1 : 0; } /* lbp3: F94 */
    const double dt = now_ms() - t0;
    last_mid_ms = dt;
    ps_t[4] = now_ms(); ps_have = 1;
    st.mid_ms += dt;
    if (dt > st.mid_max_ms) st.mid_max_ms = dt;
    if (!objects) {
        const int r = prep(game, alpha);
        f87_sample(3);
        ps_t[5] = now_ms();
        if (ps_sample_ms && ps_have) { ps_win_t = ps_t[5]; ps_win = 1; }
        fe_before_note();
        pb_point_a(); /* F49b PFBIS */
        return r;
    }
    /* The extra frame left the bodies' render copies (PPos +0xa0 buffer) half a step back; the
     * simulation only rewrites them on its next step. Re-run the same body update with a
     * vanishing fraction (frac = alpha - 1 = -1e-5) so the real frame shows the current state. */
    RD8(GADDR(D_PAL)) = 1;
    const int r = prep(game, 0.99999f);
    RD8(GADDR(D_PAL)) = 0;
    ps_t[5] = now_ms();
    if (ps_sample_ms && ps_have) { ps_win_t = ps_t[5]; ps_win = 1; }
    fe_before_note();
    pb_point_a(); /* F49b PFBIS */
    return r;
}

/* Replaces the main-loop flip at 0xbb09. A pass without an extra frame (adaptive fallback, no
 * game yet) is paced to 33.3 ms like the other flips, so the simulation keeps its 30 Hz.
 * Adaptive pacing (LBP3_60FPS_ADAPT=0 turns it off). ADAPT=3 (F34, default): a pass with an
 * extra frame over 40 ms makes the next pass present once (catch-up); 6 late passes among the last
 * 30 (_ADAPT_WINDOW) -> 30 passes (_ADAPT_FALLBACK) present once (twice as long, up to 4 s, when the
 * retry fails again within 30 passes: sustained overload); passes over 200 ms (_ADAPT_HITCH)
 * or without exactly one sim step are load hitches, not counted. ADAPT=1/2 (F05/F30): two passes
 * with an extra frame in a row over 40 ms -> the next passes present once (30 fps); the pause
 * doubles on each repeat (1 s .. 8 s) and is reset after 10 s on time. */
static ABI uint64_t lbp3_main_flip(int arg) {
    ++paced_main_passes;
    const uint64_t game = RD64(GADDR(D_GAME));
    const int had_mid = pass_has_mid;
    pass_has_mid = 0;
    pose_delay_present('R');
    layer_delay_present('R');
    pass_delay = 0;
    if (!had_mid && RD32(GADDR(D_FLIP_MODE)) == 2) flip_rate(1);
    if (vr_pass_active) { /* lbp3: F94: the real frame at its time */
        vr_pass_active = 0;
        lbp3gpu_flip_target_ms(vr_R1);
        if (had_mid && ps_t[0] > 0) { /* main thread per pass: sim + real frame */
            const double b = (ps_t[1] - ps_t[0]) + (now_ms() - ps_t[4]);
            vr_b += (b - vr_b) * (b > vr_b ? 0.3 : 0.06);
        }
        if (vr_log) fprintf(vr_log, "%.3f R %u %d %d 1 %.4f %.3f %.3f %.3f\n", now_ms(), pose_pass, pass_n, pass_n, fe_real_t, vr_R1, vr_R0, vr_R1);
    }
    b4b_scan_present(had_mid ? 'R' : 'S'); b4b_heap_present(had_mid ? 'R' : 'S'); b4b_cb_present(had_mid ? 'R' : 'S'); /* lbp3: B4-BLINK diagnostics */
    lbp3gpu_mark_next_flip(rec_mark(had_mid ? 'R' : 'S')); /* present dumps print the kind (F50); R16c recording state */
    peek("Rf");
    f87_sample(had_mid ? 4 : 5);
    bone_things_record(); /* F50: bone things as this frame draws them */
    trace_present('R', game);
    b1_dbg_present(had_mid ? 'R' : 'S');
    bone_dump('R');
    layer_dbg_present('R');
    f89_dbg_present(had_mid ? 'R' : 'S');
    sack_dbg_present(had_mid ? 'R' : 'S');
    obj_log_present(had_mid ? 'R' : 'S');
    off_jump_present(had_mid ? 'R' : 'S');
    eye_dbg_present(had_mid ? 'R' : 'S');
    {   /* the camera this real frame shows: start point of the next extra frame */
        const uint64_t cam = RD64(GADDR(D_RENDER_CAMERA));
        if (cam) {
            prev2_camera = prev_camera; prev2_projection = prev_projection; prev2_valid = prev_valid;
            memcpy(&prev_camera, (const void *)(uintptr_t)(cam + CAM_TO_WORLD), sizeof(Mat16));
            memcpy(&prev_projection, (const void *)(uintptr_t)(cam + CAM_PROJ), sizeof(Mat16));
            if (fc.real_mod) { prev_camera = fc.game_c2w; prev_projection = fc.game_proj; } /* FREECAM: the game's camera */
            prev_valid = 1;
            if (camb && cam != GADDR(D_CAMERA_B)) { /* CAMB: the backdrop camera this real frame drew */
                camb_prev2 = camb_prev; camb_prev2_p = camb_prev_p; camb_pass2 = camb_pass;
                memcpy(&camb_prev, (const void *)(uintptr_t)(GADDR(D_CAMERA_B) + CAM_TO_WORLD), sizeof(Mat16));
                memcpy(&camb_prev_p, (const void *)(uintptr_t)(GADDR(D_CAMERA_B) + CAM_PROJ), sizeof(Mat16));
                camb_pass = pose_pass;
            } else camb_pass = camb_pass2 = 0;
            if (camx_dbg() && camx_lines < 200000) { ++camx_lines; printf("CAMR %.1f cam %llx pos %.3f %.3f %.3f%c", now_ms(), (unsigned long long)cam, prev_camera.m[12], prev_camera.m[13], prev_camera.m[14], 10); }
        }
    }
    ps_t[6] = now_ms();
    ps_win = 0;
    const int hide_real = cut_hide >= 2 && cut_any_pass && !extra_unshown; /* lbp3: F90 round 2 CUTHIDE=2: nor the real frame */
    if (hide_real) lbp3gpu_discard_next_flip(1);
    const uint64_t r = ((FlipFn)GADDR(G_FLIP))(arg);
    if (hide_real) lbp3gpu_discard_next_flip(0);
    cut_any_pass = 0;
    f117_hide_pass = 0;
    vr_real_fold = 0; /* lbp3: F94 round 3 */
    set_phase(0);
    if (had_mid) lbp3_probe_after_real();
    const double t = now_ms();
    if (had_mid && ps_have && ps_t[0] > 0) { /* F65 pass split */
        ps_add(PS_SIM, ps_t[1] - ps_t[0]); ps_add(PS_XCPU, ps_t[2] - ps_t[1]); ps_add(PS_XFLIP, ps_t[3] - ps_t[2]);
        ps_add(PS_XTAIL, ps_t[4] - ps_t[3]); ps_add(PS_RPREP, ps_t[5] - ps_t[4]); ps_add(PS_RREST, ps_t[6] - ps_t[5]);
        ps_add(PS_RFLIP, t - ps_t[6]); ++ps_n;
    }
    else if (!had_mid && ps_t[0] > 0 && ps_t[1] > ps_t[0]) { /* single-present pass: sim, CPU to the flip, flip */
        const double v[3] = {ps_t[1] - ps_t[0], ps_t[6] - ps_t[1], t - ps_t[6]};
        for (int k = 0; k < 3; ++k) { ps1_sum[k] += v[k]; if (v[k] > ps1_max[k]) ps1_max[k] = v[k]; }
        ++ps1_n;
    }
    ps_have = 0; ps_t[0] = t; ps_t[1] = 0;
    static unsigned dt_logs, dt_count;
    if (had_mid && last_real_flip_ms && dt_logs < 3 && ++dt_count % 100 == 0) {
        ++dt_logs;
        printf("LBP3 60fps: game frame time %.3f (pass %.3f ms)\n", *(volatile float *)(uintptr_t)GADDR(D_FRAME_DT), t - last_real_flip_ms);
    }
    if (had_mid && last_real_flip_ms) /* the measured frame time (ms) spans the pass, as at 30 fps: its
                                         * reader, the lateness test at 0x254077, keeps its meaning */
        *(volatile float *)(uintptr_t)GADDR(D_FRAME_DT) = (float)(t - last_real_flip_ms);
    if (had_mid && adapt == 3 && last_real_flip_ms) {
        /* F34: one pass a vblank late (50 ms) is the common case in heavy scenes (GPU command thread
         * saturated); F05's "two in a row -> 1..8 s at 30" made it "very frequently 30" (Seth). Now a late
         * pass only skips the next extra frame (the next pass presents once and the pass time is back in
         * step); only a sustained late rate falls back, for 1 s, without doubling. Load hitches (> 200 ms,
         * or a pass without exactly one sim step) are not the extra frame's fault: not counted. */
        const double interval = t - last_real_flip_ms;
        const int hitch = interval > adapt_hitch_ms || pass_steps != 1;
        const int late = interval > (vr_on ? 50.0 : 40.0) && !hitch; /* lbp3: F94: in the 60 mode a late pass means a missed vblank, 50 ms; timed flips have no such step */
        if (vr_hitch_ms > 0.0 && (interval > vr_hitch_ms || pass_steps != 1)) vr_hitch_recent = VR_HITCH_PASSES; /* lbppc F120 (a): before this pass's late-pass down below */
        if (hitch && interval > 40.0) ++st_hitches3;
        { static unsigned late_lines;
          if (interval > 40.0 && late_lines < 200) { ++late_lines; printf("LBP3 60fps: slow pass %.1f ms (extra frame %.1f ms, rest %.1f ms)%s%c", interval, last_mid_ms, interval - last_mid_ms, hitch ? " hitch, not counted" : "", 10); } }
        const uint32_t bit = 1u << adapt_pos;
        if (adapt_ring & bit) --adapt_late_count;
        adapt_ring &= ~bit;
        if (late) { adapt_ring |= bit; ++adapt_late_count; }
        adapt_pos = (adapt_pos + 1) % ADAPT_WINDOW;
        if (adapt_since_fb < (1 << 20)) ++adapt_since_fb;
        if (late) {
            ++st.late;
            if (vr_on && vr_two_run < 4) { /* lbp3: F94: more presents than the 60 mode did not fit: the rate controller's, never a single present. Only a late pass after 4 passes
                                            * of 2 presents is what the 60 mode would have seen: its fallback then (else the floor breaks: Newton measured 17 s at 30) */
                static uint32_t late_pass; const int twice = late_pass + 1 == pose_pass; late_pass = pose_pass; /* two in a row: one hitch is no reason */
                if (!vr_fixed && vr_q > 2.0 + 1e-6 && twice && vr_down_wait == 0) { ++vr_downs; vr_step_failed(); vr_set_q(vr_q - 2.0 * VR_STEP); vr_up_ok = 0; vr_since_up = 1 << 20; vr_down_wait = 4; }
                if (adapt_ring & bit) { adapt_ring &= ~bit; --adapt_late_count; }
            } else if (adapt_late_count >= adapt_window_late) {
                /* sustained overload (the 60 fps retry after a fallback failed again within 30 passes):
                 * the next fallback is twice as long, up to 4 s; otherwise 1 s */
                adapt_len = adapt_since_fb < ADAPT_WINDOW && adapt_len ? (adapt_len * 2 > 4 * adapt_fallback_passes ? 4 * adapt_fallback_passes : adapt_len * 2)
                                                                        : adapt_fallback_passes;
                skip_passes = adapt_len;
                adapt_since_fb = 0;
                adapt_ring = 0; adapt_late_count = 0;
                ++st.fallbacks;
            } else if (skip_passes < 1) {
                skip_passes = 1;
                ++st_catchups;
            }
        }
    } else if (had_mid && adapt && last_real_flip_ms) {
        const double interval = t - last_real_flip_ms;
        /* ADAPT=2 (F30): a pass is late because of the extra frame only if it would have been on time without it.
         * One-off hitches (Popit Customize opening, page switches: costume loads; 60-80 ms real passes) are not the
         * extra frame's fault: with ADAPT=1 two of them in a row switched the extra frame off for 1 s, doubling up to
         * 8 s on repeats (Seth: "opening any sub-screen in the Popit makes everything 30 fps"). */
        const int hitch = adapt == 2 && interval - last_mid_ms > 36.0;
        if (hitch && interval > 40.0) ++st_hitches;
        { static unsigned late_lines; /* first 200 slow passes: why (F30) */
          if (interval > 40.0 && late_lines < 200) { ++late_lines; printf("LBP3 60fps: slow pass %.1f ms (extra frame %.1f ms, rest %.1f ms)%s%c", interval, last_mid_ms, interval - last_mid_ms, hitch ? " hitch, not counted" : "", 10); } }
        if (interval > 40.0 && !hitch) {
            ++st.late;
            if (++late_in_row >= 2) {
                skip_passes = skip_length;
                skip_length = skip_length * 2 > 240 ? 240 : skip_length * 2;
                late_in_row = 0;
                good_since_ms = 0;
                ++st.fallbacks;
            }
        } else if (!hitch || interval <= 40.0) {
            late_in_row = 0;
            if (!good_since_ms) good_since_ms = t;
            else if (t - good_since_ms > 10000.0) skip_length = 30;
        }
    }
    last_real_flip_ms = t;
    last_flip_ms = t;
    ++st.main_flips;
    stats_tick(game);
    return r;
}
/* Replaces every other flip: one flip per 33.3 ms, so loops outside the main loop (loading
 * screens, movies, dialogs, catch-up passes) keep their 30 Hz speed with the 60 Hz flip rate. */
/* LOAD60 (F54; LBP3_60FPS_LOAD60=0/1). The loading screen (spinning "Loading..." badge, save icon; boot, level loads)
 * is not drawn by the main loop: loaders call the tick 0x236060 (10 callers) between chunks; it flips (call 0x2360ef,
 * a paced flip) only when >= 34.3 ms (41 ms with 0x120ac62 set) passed since the last flip (0xaaec0 = ms since the flip
 * stamp 0x1202b48), so it ran at ~29 flips/s at flip rate 1. LOAD60 (UNSURE, default off) points the two threshold loads
 * (vmovss xmm1 at 0x2360d1 / 0x2360db) at our constants (x _LOAD60_K, default 0.5: 17.2 / 20.5 ms) and flips that site
 * at rate 0 (60 Hz vblank): ~55 flips/s, flip call 2.8 ms (0.42 = 14.4 ms blocked 16.4 ms per flip and tripled the boot
 * load). Badge sway, background and text fades are wall-clock (now ~55 fps); the "Loading..." ring rotation (2.5 deg per
 * tick) and the save icon still step at 30 Hz: the ring reads the 30 Hz mirror through one of anim_sites 5..10 (bisect;
 * candidates 0x5303b9 / 0x53128c: counter x const = angle), which is ticked at most once per 30 ms from these flips. */
enum { LOAD_FLIP_RET2 = 0x73a1, LOAD_FLIP_CALL2 = 0x739c };
enum { LOAD_FLIP_RET = 0x2360f4, LOAD_THRESH_INSN1 = 0x2360d1, LOAD_THRESH_INSN2 = 0x2360db, D_FADE_RATE = 0x1060a00,
       RING_SITE = 0x54acd3, RING_MUL = 0x54ace5, RING_CONST = 0xe91d84 };
static uint64_t run_site; static unsigned run_n; static double run_t0, run_t1, run_fms; /* PACEDDBG runs */
static int paced_dbg; /* LBP3_60FPS_PACEDDBG=1 (F54 diagnostics): PACED lines = runs of flips from one other flip site */
static int lu_fok(uint32_t u) { const uint32_t e = (u >> 23) & 0xff; return (u & 0x7fffffffu) == 0 || (e >= 0x71 && e <= 0x93); }
static void load_ui_restore(void) { /* put the block back to s(n+1) after an in-between draw */
    if (!lu_pending) return;
    lu_pending = 0;
    uint32_t *b = (uint32_t *)(g + LU_BEG);
    for (size_t w = 0; w < (LU_END - LU_BEG) / 4; ++w)
        if (LU_BEG + w * 4 >= LU_SPR || (lu_fok(lu_cur[w]) && lu_fok(b[w]))) b[w] = lu_cur[w];
}
static void load_ui_flip(int tick, double start) {
    load_ui_restore();
    if (start - lu_last > 100.0) lu_have_prev = 0; /* a new loading run: no half step from stale state */
    lu_last = start;
    uint32_t *b = (uint32_t *)(g + LU_BEG);
    if (tick || !lu_have_prev) { memcpy(lu_prev, b, sizeof(lu_prev)); lu_have_prev = 1; return; }
    memcpy(lu_cur, b, sizeof(lu_cur));
    for (size_t w = 0; w < (LU_END - LU_BEG) / 4; ++w) {
        if (lu_prev[w] == lu_cur[w] || !lu_fok(lu_prev[w]) || !lu_fok(lu_cur[w])) continue;
        float a, c; memcpy(&a, &lu_prev[w], 4); memcpy(&c, &lu_cur[w], 4);
        if (fabsf(c - a) >= 1e4f) continue;
        const float m = a + (c - a) * 0.5f; memcpy(&b[w], &m, 4);
    }
    lu_pending = 1; ++load_ui_n;
}
static ABI uint64_t lbp3_paced_flip(int arg) {
    const double start = now_ms();
    if (paced_dbg) {
        const uint64_t site = (uint64_t)((uintptr_t)__builtin_return_address(0) - (uintptr_t)g);
        if (site != run_site || start - run_t1 > 500.0) {
            if (run_n) printf("PACED site %llx flips %u from %.1f to %.1f ms (%.1f/s) mode %u, flip call %.2f ms avg%c", (unsigned long long)run_site, run_n, run_t0, run_t1,
                              run_t1 > run_t0 ? (run_n - 1) * 1000.0 / (run_t1 - run_t0) : 0.0, RD32(GADDR(D_FLIP_MODE)), run_fms / run_n, 10);
            run_site = site; run_n = 0; run_t0 = start; run_fms = 0;
            printf("PACED start site %llx at %.1f ms, passes so far %llu%c", (unsigned long long)site, start, (unsigned long long)paced_main_passes, 10);
            static int fired;
            static const char *dsite; static int dsite_read;
            if (!dsite_read) { dsite_read = 1; dsite = getenv("LBP3_60FPS_PACED_DUMPSITE"); }
            if (paced_dbg == 2 && !fired && (dsite && *dsite ? site == strtoull(dsite, NULL, 16) : paced_main_passes > 300)) { /* PACEDDBG=2: present-dump trigger at the first run after gameplay started */
                const char *trig = getenv("LBP3_PRESENT_DUMP_TRIGGER");
                if (trig && *trig) { FILE *f = fopen(trig, "w"); if (f) { fputs("x", f); fclose(f); fired = 1; printf("PACED dump trigger%c", 10); } }
            }
        }
        ++run_n; run_t1 = start;
    }
    const uintptr_t flip_ret = (uintptr_t)__builtin_return_address(0) - (uintptr_t)g;
    /* LOADGAME (F70): the in-game loading screen (Pod -> planet / level loads: white screen, "Loading..." badge drawn by
     * 0x517150) is a loop over 0x7200 that flips at 0x739c (ret 0x73a1) at rate 1 (30 Hz), between the loader ticks'
     * own flips (0x2360f4). Same treatment as the boot loader: 60 Hz flips, 30 Hz mirror, RING60, LOADUI. */
    if (flip_ret == LOAD_FLIP_RET || flip_ret == LOAD_FLIP_RET2) ++tf_load_flips; /* lbppc: TEARDOWN: a loading screen flipped */
    const int game_load_site = load60 && load_game && flip_ret == LOAD_FLIP_RET2;
    const int load_site = load60 && (flip_ret == LOAD_FLIP_RET || game_load_site);
    if (RD32(GADDR(D_FLIP_MODE)) == 2) flip_rate(load_site ? 0 : 1); /* the boot flow flips at 60 Hz by itself; LOAD60: loading screen at 60 */
    st.paced_ms += now_ms() - start;
    ++st.paced;
    int load_tick = 0;
    if (load_site) { /* the 30 Hz animation mirror keeps its rate: one tick per >= 30 ms of loading-screen flips */
        ++load60_flips; if (game_load_site) ++load_game_flips;
        if (start - load60_mirror_ms >= 30.0) { load60_mirror_ms = start; if (mirror) ++*mirror; ++load60_mirror; load_tick = 1; }
    } else if (mirror) ++*mirror;
    wobble_set(0);
    if (load_site && !load_tick && ring_fine && mirror) *ring_fine = *mirror * 2u + 1u; /* RING60: the in-between loading flip */
    if (load_site && f96_tick60_p && mirror) *f96_tick60_p = *mirror * 2u + (load_tick ? 0u : 1u); /* lbp3: F96 COUNTERS */
    if (load_site && load_ui) load_ui_flip(load_tick, start); else load_ui_restore();
    { /* LBP3_60FPS_LOADDIFF=1 (F63 diagnostics): image data words in [0,1] that change between loading flips (LDIFF lines) */
        static int on = -1; static uint32_t *snap; static unsigned n;
        if (on < 0) { const char *dv = getenv("LBP3_60FPS_LOADDIFF"); on = dv && *dv == '1'; }
        enum { LD_BEG = 0x1000000, LD_END = 0x1400000 };
        if (on && load_site && n < 24) {
            const uint32_t *cur = (const uint32_t *)(g + LD_BEG);
            if (!snap) { snap = malloc(LD_END - LD_BEG); memcpy(snap, cur, LD_END - LD_BEG); }
            else {
                unsigned shown = 0;
                for (size_t w = 0; w < (LD_END - LD_BEG) / 4 && shown < 40; ++w) {
                    if (cur[w] == snap[w]) continue;
                    float a0, a1; memcpy(&a0, &snap[w], 4); memcpy(&a1, &cur[w], 4);
                    if (!(a0 >= 0.0f && a0 <= 1.001f && a1 >= 0.0f && a1 <= 1.001f) || fabsf(a1 - a0) < 1e-4f) continue;
                    printf("LDIFF %u %.1f +%llx %g -> %g%c", n, start, (unsigned long long)(LD_BEG + w * 4), a0, a1, 10); ++shown;
                }
                memcpy(snap, cur, LD_END - LD_BEG);
            }
            ++n;
        }
    }
    /* LOADFADE (F63; LBP3_60FPS_LOADFADE=0 off): the flip steps the screen fade 0x1296384 toward its target by the
     * constant rate [0x1060a00] once per call (0x5cbc8 -> 0x4c1060, linear). LOAD60 flips about twice as often (17.2 ms
     * threshold, ~56/s vs ~28.6/s), so loading-screen fades ran at ~2x speed. Those flips step rate x (time since the
     * previous loading flip / 35 ms, the 30 Hz loader's flip interval), at most the full rate; restored after the flip. */
    float fade_rate_saved = 0; int fade_scaled = 0;
    if (load_site && (load_fade || (game_load_site && load_game_fade))) {
        static double last_load_flip_ms;
        const double dt = start - last_load_flip_ms;
        last_load_flip_ms = start;
        if (dt > 0 && dt < 33.3) { /* LOADGAME: its fades (0x1296384, per flip) keep the 30 Hz speed at 60 Hz flips */
            float *rate = (float *)GADDR(D_FADE_RATE);
            fade_rate_saved = *rate; *rate = fade_rate_saved * (float)(dt / (game_load_site ? 33.3 : 35.0)); fade_scaled = 1; ++load_fade_n;
        }
    }
    trace_present('O', RD64(GADDR(D_GAME)));
    lbp3gpu_mark_next_flip(rec_mark('O'));
    const double fstart = now_ms();
    const uint64_t r = ((FlipFn)GADDR(G_FLIP))(arg);
    if (fade_scaled) *(float *)GADDR(D_FADE_RATE) = fade_rate_saved;
    last_flip_ms = now_ms();
    run_fms += last_flip_ms - fstart;
    ++st.other_flips;
    return r;
}

/* ---- installation ---- */
/* lbppc (0.2.0-beta3): the hooks are installed after the graphics driver has loaded; the free places near the image were
 * then sometimes all taken, and the whole session ran at 30 ("unavailable (no memory within reach of the image)"):
 * NVIDIA's driver (nvoglv64.dll) reserves 1 GiB at the lowest place it fits, just above the image. A wider search
 * (960 MiB each way instead of 256) ended inside that block and did not cure it. The memory now comes from the pool
 * probe.c reserves first thing in main (runtime_hook_memory); the search is the fallback, past the end of that block,
 * and a failure logs what is in the way. The search goes 1728 MiB above the image and 256 MiB below it, so every block
 * is within 2 GiB of the image and of every other block (rel32 both ways). */
#define ALLOC_NEAR_UP 26624  /* x 64 KiB from image + 64 MiB: to image + 1728 MiB */
#define ALLOC_NEAR_DOWN 4096 /* x 64 KiB = 256 MiB */
extern void *runtime_hook_memory(size_t bytes); /* probe.c */
static void *alloc_near_search(size_t bytes);
#ifdef _WIN32
#define HOOK_REACH UINT64_C(0x7ff00000) /* rel32, less the image's own end */
/* Test (LBPPC_TEST_HOOK_SPACE): reserves every free 64 KiB place within reach of the image. */
static unsigned hook_space_fill(void) {
    unsigned n = 0;
    const uintptr_t lo = (uintptr_t)g > HOOK_REACH ? (uintptr_t)g - HOOK_REACH : 0x10000, hi = (uintptr_t)g + HOOK_REACH;
    for (uintptr_t at = lo & ~(uintptr_t)0xffff; at < hi;) {
        MEMORY_BASIC_INFORMATION m;
        if (!VirtualQuery((void *)at, &m, sizeof(m)) || !m.RegionSize) break;
        const uintptr_t end = (uintptr_t)m.BaseAddress + m.RegionSize;
        if (m.State == MEM_FREE)
            for (uintptr_t a = (at + 0xffff) & ~(uintptr_t)0xffff; a + 0x10000 <= end && a < hi; a += 0x10000)
                n += VirtualAlloc((void *)a, 0x10000, MEM_RESERVE, PAGE_NOACCESS) != NULL;
        at = end;
    }
    return n;
}
/* Why there is no hook memory: the largest free gap in reach, and the largest allocation there. */
static void hook_space_report(void) {
    const uintptr_t lo = (uintptr_t)g > HOOK_REACH ? (uintptr_t)g - HOOK_REACH : 0x10000, hi = (uintptr_t)g + HOOK_REACH;
    uintptr_t gap = 0, gap_size = 0, big = 0, big_size = 0, run = 0, run_base = 0, committed = 0, big_committed = 0, total_free = 0;
    DWORD type = 0, big_type = 0;
    for (uintptr_t at = lo; at < hi;) {
        MEMORY_BASIC_INFORMATION m;
        if (!VirtualQuery((void *)at, &m, sizeof(m)) || !m.RegionSize) break;
        const uintptr_t end = (uintptr_t)m.BaseAddress + m.RegionSize;
        if (m.State == MEM_FREE) {
            const uintptr_t a = (at + 0xffff) & ~(uintptr_t)0xffff, usable = end > a ? (end - a) & ~(uintptr_t)0xffff : 0;
            total_free += usable;
            if (usable > gap_size) { gap = a; gap_size = usable; }
            run_base = run = 0;
        } else {
            if ((uintptr_t)m.AllocationBase != run_base) { run_base = (uintptr_t)m.AllocationBase; run = committed = 0; type = m.Type; }
            run += m.RegionSize;
            if (m.State == MEM_COMMIT) committed += m.RegionSize;
            if (run >= big_size) { big = run_base; big_size = run; big_committed = committed; big_type = type; }
        }
        at = end;
    }
    char name[MAX_PATH] = "";
    if (big_type == MEM_IMAGE) GetModuleFileNameA((HMODULE)big, name, sizeof(name));
    const char *base = strrchr(name, '\\');
    printf("LBP3 60fps: image %p; within 2 GiB of it: largest free gap %llu KiB at %llx, %llu KiB free in 64 KiB places; largest allocation %llu MiB at %llx (%s%s%s, %llu MiB committed)%c",
           (void *)g, (unsigned long long)gap_size >> 10, (unsigned long long)gap, (unsigned long long)total_free >> 10,
           (unsigned long long)big_size >> 20, (unsigned long long)big, big_type == MEM_IMAGE ? "module" : big_type == MEM_MAPPED ? "mapped" : "private",
           base ? " " : "", base ? base + 1 : "", (unsigned long long)big_committed >> 20, 10);
}
#else
static void hook_space_report(void) {}
#endif
static void *alloc_near(size_t bytes) {
    static int said, test = -1; /* LBPPC_TEST_HOOK_SPACE (test, off): full = no free place left near the image; nopool = full and without the pool (as before) */
#ifdef _WIN32
    if (test < 0) {
        const char *v = getenv("LBPPC_TEST_HOOK_SPACE");
        test = v && !strcmp(v, "full") ? 1 : v && !strcmp(v, "nopool") ? 2 : 0;
        if (test) printf("LBP3 60fps: LBPPC_TEST_HOOK_SPACE: %u free places near the image taken%s%c", hook_space_fill(), test == 2 ? ", the pool not used" : "", 10);
    }
#endif
    void *p = test == 2 ? NULL : runtime_hook_memory(bytes);
    const int pool = p != NULL;
    if (!p) p = alloc_near_search(bytes);
    if (!p) { hook_space_report(); return NULL; }
    if (!said || (!pool && said == 1)) { /* the first block, and the first one the pool did not give */
        printf("LBP3 60fps: hook memory at %p (%s), image %p%c", p, pool ? "the pool reserved at start" : "found by searching", (void *)g, 10);
        said = pool ? 1 : 2;
    }
    return p;
}
static void *alloc_near_search(size_t bytes) {
    for (int i = 1; i < ALLOC_NEAR_UP; ++i) {
        const intptr_t delta = (intptr_t)i * 0x10000;
        uintptr_t candidates[2] = {(uintptr_t)g + 0x4000000 + delta, (uintptr_t)g - delta};
        for (int k = 0; k < 2; ++k) {
            if (k && (i > ALLOC_NEAR_DOWN || (uintptr_t)g < (uintptr_t)delta + 0x10000)) continue;
#ifdef _WIN32
            void *p = VirtualAlloc((void *)candidates[k], bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            if (p) return p;
#else
            void *p = mmap((void *)candidates[k], bytes, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
            if (p != MAP_FAILED) return p;
#endif
        }
    }
    return NULL;
}
#ifdef _WIN32
/* LBPPC-Game.exe --hook-memory-test: with every free place near the image taken, the search alone (what the hooks had
 * before) must find nothing and the pool must still give all the blocks an install takes. 0 = passed. */
int runtime_lbp3_hook_memory_test(unsigned char *image) {
    g = image;
    printf("Hook memory test: %u free places near the image taken%c", hook_space_fill(), 10);
    void *old = alloc_near_search(0x10000);
    printf("Hook memory test: the search alone (before the fix): %s%c", old ? "found memory (the test does not show the fault)" : "nothing", 10);
    hook_space_report();
    int got = 0, bad = 0;
    for (int i = 0; i < 24; ++i) { /* 5 blocks of 64 KiB and up to a dozen of 4 KiB in a real install */
        const size_t size = i < 8 ? 0x10000 : 0x1000;
        unsigned char *p = alloc_near(size);
        if (!p) break;
        ++got;
        const int64_t d = (int64_t)(uintptr_t)p - (int64_t)(uintptr_t)g;
        DWORD was;
        for (size_t k = 0; k < size; k += 0x1000) if (p[k]) bad = 1;
        p[0] = 0xc3; p[size - 1] = 0xc3;
        if (d < -0x70000000ll || d > 0x70000000ll || !VirtualProtect(p, size, PAGE_EXECUTE_READ, &was)) bad = 1;
        else ((void (*)(void))(uintptr_t)p)();
    }
    printf("Hook memory test: %d of 24 blocks with the pool%s: %s%c", got, bad ? ", a block not usable" : "", !old && got == 24 && !bad ? "PASSED" : "FAILED", 10);
    return !old && got == 24 && !bad ? 0 : 1;
}
#endif
static int rel32_target(uint64_t site, uint64_t *target) {
    if (g[site] != 0xe8) return 0;
    int32_t rel;
    memcpy(&rel, g + site + 1, 4);
    *target = site + 5 + (int64_t)rel;
    return 1;
}
static int retarget_call(uint64_t site, const unsigned char *stub) {
    const int64_t delta = (int64_t)(uintptr_t)stub - (int64_t)(uintptr_t)(g + site + 5);
    if (delta < INT32_MIN || delta > INT32_MAX) return 0;
    const int32_t rel = (int32_t)delta;
    memcpy(g + site + 1, &rel, 4);
    return 1;
}
/* Tutorial TVs in the extra frame (LBP3_TVFIX=0/1, default 1 with the extra-frame guards).
 * The video player 0x4c810 (player = r13; Bink = [player]; its frame buffers: FrameNum at
 * player+0x94, plane sets at player+0x158 + FrameNum*0xa0) starts decoding the next frame into
 * buffer FrameNum (0x4cb6b BinkDoFrameAsync) and draws FrameNum right away (0x4cf20; it waits
 * for the decode first only when player+0x439 is set). The port uploads the texture when the
 * draw is processed, before the Bink threads have written it, so the real frame of pass n shows
 * that buffer's previous content (video frame n-2): monotonic at 30 fps, two frames late. The
 * extra frame of pass n+1 (drawn before its real frame, decode skipped) drew the same buffer,
 * by then decoded = frame n, then the real frame showed n-1: presents went n, n-1, n+1, n, ...
 * Waiting for the decode before the real draw instead fell back to 30 fps (decode too slow).
 * Fix: when the last real pass started a decode for this video, the extra frame binds the other
 * buffer (FrameNum ^ 1, frame n-1, complete and not being written), the one the next real frame
 * will show: n-2, n-1, n-1, n, n, ... FrameNum itself is not touched (the Bink threads use it and
 * the draw writes it to GPU label 81 for the buffer guard). */
static int tv_fix;
static volatile uint64_t *tv_player_slot; /* r15 at the bind calls in 0x4cf20 (the player), stored by the trampoline */
static struct { uint64_t bink; uint32_t pass; } tv_decodes[8];

typedef uint64_t (ABI *Fn6)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
enum { TV_BIND_FN = 0x4edf0, TV_DECODE_FN = 0xde7090, TV_DECODE_SITE = 0x4cb6b, TV_FRAMENUM = 0x94, TV_PLANES_STRIDE = 0xa0 };
static const uint32_t tv_bind_calls[] = {0x4d221, 0x4d242, 0x4d263, 0x4d2c8}; /* 0x4edf0(player+0x158/0x180/0x1a8/0x1d0 + FrameNum*0xa0, plane) */
static ABI uint64_t lbp3_tv_decode_hook(uint64_t bink, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e) {
    if (!call_phase || *call_phase != 1) { /* real frame (the extra frame's stub returns before this) */
        unsigned k = 0, oldest = 0;
        for (; k < 8 && tv_decodes[k].bink != bink; ++k)
            if (tv_decodes[k].pass < tv_decodes[oldest].pass) oldest = k;
        if (k == 8) k = oldest;
        tv_decodes[k].bink = bink; tv_decodes[k].pass = pose_pass;
    }
    return ((Fn6)GADDR(TV_DECODE_FN))(bink, a, b, c, d, e);
}
static ABI uint64_t lbp3_tv_bind_hook(uint64_t plane, uint64_t slot, uint64_t c, uint64_t d, uint64_t e, uint64_t f) {
    const uint64_t tv_player = tv_player_slot ? *tv_player_slot : 0;
    if (tv_fix && call_phase && *call_phase == 1 && tv_player) {
        const uint64_t bink = *(volatile uint64_t *)(uintptr_t)tv_player;
        int decoded = 0;
        for (unsigned k = 0; k < 8; ++k)
            if (tv_decodes[k].bink == bink && bink) decoded = tv_decodes[k].pass == pose_pass - 1;
        if (decoded) {
            const uint32_t frame_num = RD32(tv_player + TV_FRAMENUM); /* 2 buffers (the guard tests parity) */
            if (frame_num <= 1) plane = frame_num ? plane - TV_PLANES_STRIDE : plane + TV_PLANES_STRIDE;
            ++tv_swapped;
        } else ++tv_kept;
    }
    return ((Fn6)GADDR(TV_BIND_FN))(plane, slot, c, d, e, f);
}
/* Script-set render camera (the only caller of the setter 0x963d10 is the script native 0x854920,
 * call at 0x8549f2): LBP3_60FPS_CAMDBG=1 logs every call (phase, position, guest return chain). */
enum { SET_CAMERA_NATIVE_CALL = 0x8549f2 };
static int cam_dbg;
static unsigned cam_dbg_lines;
static volatile uint64_t *cam_rbp_slot;
static ABI void lbp3_set_camera_hook(Mat16 c, Mat16 p) {
    if (cam_dbg && cam_dbg_lines < 3000000) {
        ++cam_dbg_lines;
        printf("CAMDBG %.3f ph%d pos %.3f %.3f %.3f chain", now_ms(), call_phase ? *call_phase : -1, c.m[12], c.m[13], c.m[14]);
        uint64_t bp = cam_rbp_slot ? *cam_rbp_slot : 0;
        for (int k = 0; k < 10 && bp > (uint64_t)(uintptr_t)0x10000 && mem_readable(bp, 16); ++k) {
            const uint64_t ret = RD64(bp + 8);
            printf(" %llx", (unsigned long long)(ret - (uint64_t)(uintptr_t)g));
            bp = RD64(bp);
        }
        printf("\n");
    }
    ((SetCameraFn)GADDR(G_SET_CAMERA))(c, p);
}
#ifdef _WIN32
/* CAMDBG=2: hardware write watch on the render camera's position z (+0xd8) and on the camera
 * pointer 0x13a2a60 (main thread): every write logged with phase, guest rip and return chain. */
static DWORD cam_watch_tid;
static int cam_watch_rw = 1;
static uint64_t cam_watch_addr[2];
static LONG CALLBACK cam_watch_veh(EXCEPTION_POINTERS *e) {
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP) return EXCEPTION_CONTINUE_SEARCH;
    CONTEXT *c = e->ContextRecord;
    const uint64_t hits = c->Dr6 & 3;
    if (!hits || !cam_watch_addr[0]) return EXCEPTION_CONTINUE_SEARCH;
    if (cam_dbg_lines < 40000) {
        ++cam_dbg_lines;
        const int host = !(c->Rip >= (uint64_t)(uintptr_t)g && c->Rip < (uint64_t)(uintptr_t)g + 0x2000000);
        printf("CAMW %.3f ph%d %s rip %llx z %.3f chain", now_ms(), call_phase ? *call_phase : -1, (hits & 2) ? "ptr" : "z",
               (unsigned long long)(host ? c->Rip : c->Rip - (uint64_t)(uintptr_t)g), *(volatile float *)(uintptr_t)cam_watch_addr[0]);
        uint64_t bp = c->Rbp;
        for (int k = 0; !host && k < 12 && bp > 0x10000 && mem_readable(bp, 16); ++k) {
            const uint64_t ret = RD64(bp + 8), next = RD64(bp);
            printf(" %llx", (unsigned long long)(ret - (uint64_t)(uintptr_t)g));
            if (next <= bp) break;
            bp = next;
        }
        printf("\n");
    }
    c->Dr6 = 0;
    return EXCEPTION_CONTINUE_EXECUTION;
}
static DWORD WINAPI cam_watch_thread(void *arg) {
    (void)arg;
    HANDLE t = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, cam_watch_tid);
    if (t && SuspendThread(t) != (DWORD)-1) {
        CONTEXT c = {.ContextFlags = CONTEXT_DEBUG_REGISTERS};
        if (GetThreadContext(t, &c)) {
            c.Dr0 = cam_watch_addr[0]; c.Dr1 = cam_watch_addr[1];
            /* L0, L1; RW = 01 (write; CTRWATCH: 11 read/write on Dr0 only); LEN0 = 11 (4 bytes), LEN1 = 10 (8 bytes) */
            c.Dr7 = (c.Dr7 & ~0xff0000full) | 1 | ((uint64_t)cam_watch_rw << 16) | (3ull << 18) |
                    (cam_watch_addr[1] ? 4 | (1ull << 20) | (2ull << 22) : 0);
            c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
            SetThreadContext(t, &c);
        }
        ResumeThread(t);
    }
    if (t) CloseHandle(t);
    return 0;
}
/* LBP3_60FPS_CTRWATCH=<s> (F31 diagnostics): after <s> seconds, a read/write watch (CAMW lines, main thread) on
 * the frame counter +0x98 of the first Popit item object (class 0x10898a0) stepped through the component hook. */
static void ctr_watch_arm(uint64_t addr) {
    static int veh;
    cam_watch_addr[0] = addr; cam_watch_addr[1] = 0; cam_watch_rw = 3;
    cam_watch_tid = GetCurrentThreadId();
    if (!veh) { AddVectoredExceptionHandler(1, cam_watch_veh); veh = 1; }
    HANDLE h = CreateThread(NULL, 0, cam_watch_thread, NULL, 0, NULL);
    if (h) { WaitForSingleObject(h, INFINITE); CloseHandle(h); }
    printf("LBP3 60fps: CTRWATCH: read/write watch on item counter %llx%c", (unsigned long long)addr, 10);
}
static void cam_watch_arm(void) {
    static int veh;
    const uint64_t cam = RD64(GADDR(D_RENDER_CAMERA));
    if (cam_dbg < 2 || !cam || cam + CAM_POS + 8 == cam_watch_addr[0]) return;
    cam_watch_addr[0] = cam + CAM_POS + 8;
    cam_watch_addr[1] = GADDR(D_RENDER_CAMERA);
    cam_watch_tid = GetCurrentThreadId();
    if (!veh) { AddVectoredExceptionHandler(1, cam_watch_veh); veh = 1; }
    HANDLE h = CreateThread(NULL, 0, cam_watch_thread, NULL, 0, NULL);
    if (h) { WaitForSingleObject(h, INFINITE); CloseHandle(h); }
    printf("LBP3 60fps: CAMDBG: write watch on camera z %llx and pointer\n", (unsigned long long)cam_watch_addr[0]);
}
/* LBP3_60FPS_FINDF=<value>,<tolerance>,<seconds> (diagnostics): once, after the frontend update
 * that many seconds after start, scan guest memory for a float near <value>, print the hits, and
 * put the write watch (CAMW lines) on the first one. */
static double findf_value, findf_tol, findf_at, findf_value2, findf_tol2;
static int findf_done = 1;
/* LBP3_60FPS_FINDV=<v1>,<tol1>,<v2>,<tol2> + _FINDV_TRIG=<file> (F57 diagnostics, no watch): once the file exists, scan guest memory for a float
 * near v1 with |v2| (tol2) within 16 floats after it; then print the 16 floats at each hit (64-byte aligned) at the
 * extra frame's start ('E') and after the frontend update ('F') for 8 passes. */
static uint64_t findv_hits[64]; static int findv_n, findv_left = -1; static double findv_v[4];
static void findv_print(char tag) {
    if (findv_left <= 0 || !findv_n) return;
    if (tag == 'F') --findv_left;
    for (int k = 0; k < findv_n; ++k) {
        const float *f = (const float *)(uintptr_t)(findv_hits[k] & ~63ull);
        printf("FINDV %c %.1f %llx:", tag, now_ms(), (unsigned long long)findv_hits[k]);
        for (int j = 0; j < 16; ++j) printf(" %.6g", f[j]);
        printf("%c", 10);
    }
}
static void findv_run(void) {
    if (findv_left < 0) {
        const char *v = getenv("LBP3_60FPS_FINDV");
        findv_left = 0;
        if (v && sscanf(v, "%lf,%lf,%lf,%lf", &findv_v[0], &findv_v[1], &findv_v[2], &findv_v[3]) == 4) findv_left = 9;
    }
    const char *trig = findv_left == 9 ? getenv("LBP3_60FPS_FINDV_TRIG") : NULL;
    if (trig && GetFileAttributesA(trig) != INVALID_FILE_ATTRIBUTES) {
        DeleteFileA(trig);
        findv_left = 8;
        MEMORY_BASIC_INFORMATION mbi;
        for (uintptr_t a = 0x80000000ull; a < 0x2000000000ull && VirtualQuery((void *)a, &mbi, sizeof(mbi)); a = (uintptr_t)mbi.BaseAddress + mbi.RegionSize) {
            if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) || !(mbi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)))
                continue;
            const float *f = (const float *)mbi.BaseAddress;
            const size_t n = mbi.RegionSize / 4;
            for (size_t i = 0; i + 16 < n && findv_n < 64; ++i)
                if (fabs(f[i] - findv_v[0]) < findv_v[1]) {
                    int ok2 = 0;
                    for (int j = -15; !ok2 && j <= 15; ++j) if ((ptrdiff_t)i + j >= 0) ok2 = fabs(fabs(f[i + j]) - findv_v[2]) < findv_v[3];
                    if (ok2) findv_hits[findv_n++] = (uint64_t)(uintptr_t)&f[i];
                }
        }
        printf("FINDV scan: %d hits%c", findv_n, 10);
    }
    findv_print('F');
}
static void findf_run(void) {
    findv_run();
    if (findf_done || now_ms() < findf_at) return;
    findf_done = 1;
    uint64_t hits[64];
    int nh = 0;
    MEMORY_BASIC_INFORMATION mbi;
    for (uintptr_t a = 0x80000000ull; a < 0x2000000000ull && VirtualQuery((void *)a, &mbi, sizeof(mbi)); a = (uintptr_t)mbi.BaseAddress + mbi.RegionSize) {
        if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) ||
            !(mbi.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_WRITECOPY)))
            continue;
        const float *f = (const float *)mbi.BaseAddress;
        const size_t n = mbi.RegionSize / 4;
        for (size_t i = 0; i + 16 < n && nh < 64; ++i)
            if (fabs(f[i] - findf_value) < findf_tol) {
                int ok2 = findf_tol2 <= 0;
                for (int j = 1; !ok2 && j <= 16; ++j) ok2 = fabs(fabs(f[i + j]) - findf_value2) < findf_tol2;
                if (ok2) hits[nh++] = (uint64_t)(uintptr_t)&f[i];
            }
    }
    printf("FINDF %.3f: %d hits\n", findf_value, nh);
    for (int k = 0; k < nh; ++k) {
        const float *f = (const float *)(uintptr_t)(hits[k] & ~63ull);
        printf("FINDF %llx:", (unsigned long long)hits[k]);
        for (int j = 0; j < 32; ++j) printf(" %.4g", f[j]);
        printf("\n");
    }
    if (nh) {
        static int veh;
        cam_watch_addr[0] = hits[0] & ~3ull;
        cam_watch_addr[1] = hits[0] & ~7ull;
        cam_watch_tid = GetCurrentThreadId();
        if (!veh) { AddVectoredExceptionHandler(1, cam_watch_veh); veh = 1; }
        HANDLE h = CreateThread(NULL, 0, cam_watch_thread, NULL, 0, NULL);
        if (h) { WaitForSingleObject(h, INFINITE); CloseHandle(h); }
        printf("FINDF: write watch on %llx\n", (unsigned long long)cam_watch_addr[0]);
    }
    fflush(stdout);
}
#else
static void cam_watch_arm(void) {}
static void findf_run(void) {}
static void findv_print(char tag) { (void)tag; }
#endif
/* ---- UIANCHOR (LBP3_60FPS_UIANCHOR=0/1, default 1 with camera interpolation; work/60FPS_FIXES.md F25) ----
 * The player gooey (the Popit in levels; also the level-map info panel, e.g. "Needlepoint Peaks 93%") is drawn by
 * RenderAdditionalUIItems 0x4050 -> per player 0x6e6580(gooey) (call at 0x42a6) as a plane in the world: matrix
 * gooey+0x9e0 (Popit sub-object +0x810, +0x1d0; written by 0x6f7140, only caller 0x6ecf58, from the source matrices
 * +0x430 (object +0x400) or +0x2b0 (object +0x280)). The logic writes it once per pass, in extra-pass call #9
 * (0x257000 -> 0x19d170 -> .. 0x2176eb), after RenderPrep and after the CAMFIX hook, i.e. placed for the camera the
 * real frame shows. The next extra frame drew that placement with its own (interpolated / frontend) camera: the
 * plane sat about one camera half-step off and stepped back on the following real frame (level-map Play zoom:
 * panel top 699/705/696/700/686/692.., Popit about 10 px low while the gameplay camera moved).
 * Fix: in the extra frame the three matrices are re-expressed for the camera that frame shows,
 * M' = M * inverse(C_real) * C_shown (row vectors; C_real = the camera the last real frame showed, prev_camera),
 * so the plane keeps its place relative to the view; restored right after the draw. No fraction involved: works
 * for any number of extra frames (each uses its own camera). The plane's own motion relative to the view stays
 * at 30 Hz (held in the extra frame, not interpolated).
 * Ruled out on the way (R12 section 23): script gooey trees (0x6829b3 / 0x945bb0 draws, node setter 0x634270) are
 * placed per draw and were smooth; the frontend-update node sets through 0x944cb0 did not move the panel. */
enum { POPIT_DRAW_CALL = 0x42a6, G_POPIT_DRAW = 0x6e6580, POPIT_M = 0x9e0, POPIT_SRC_A = 0x430, POPIT_SRC_B = 0x2b0 };
static int ui_anchor, ui_dbg;
static unsigned ui_dbg_lines, ui_popit_moved, ui_popit_draws;
/* screen position (2560x1440 pixels) of world point p drawn with the render camera's view*proj (+0x20; row vectors) */
static float ui_screen(uint64_t cam, const float *p, int axis) {
    const float *vp = (const float *)(uintptr_t)(cam + CAM_VIEWPROJ);
    float c[4];
    for (int j = 0; j < 4; ++j) c[j] = p[0] * vp[j] + p[1] * vp[4 + j] + p[2] * vp[8 + j] + vp[12 + j];
    if (!(fabsf(c[3]) > 1e-6f)) return 0;
    return axis ? (0.5f - 0.5f * c[1] / c[3]) * 1440.0f : (0.5f + 0.5f * c[0] / c[3]) * 2560.0f;
}
static void mat_mul(const Mat16 *a, const Mat16 *b, Mat16 *out) { /* row vectors: a, then b */
    Mat16 r;
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            r.m[i * 4 + j] = a->m[i * 4] * b->m[j] + a->m[i * 4 + 1] * b->m[4 + j] + a->m[i * 4 + 2] * b->m[8 + j] + a->m[i * 4 + 3] * b->m[12 + j];
    *out = r;
}
static int mat_inverse(const Mat16 *a, Mat16 *out) { /* general 4x4 (cofactors) */
    const float *m = a->m;
    float inv[16];
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    const float det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    if (!(fabsf(det) > 1e-12f)) return 0;
    for (int i = 0; i < 16; ++i) out->m[i] = inv[i] / det;
    return 1;
}
static int ui_probe; /* LBP3_60FPS_UIPROBE=1/3 (diagnostics): the write probe brackets extra-frame gooey draw .. real-frame gooey draw */
static unsigned node_dbg_lines;
static int node_dbg, node_dbg_watch;
/* ---- UI60 (LBP3_60FPS_UI60=0/1, default 1 with CAMFIX; work/60FPS_FIXES.md F26) ----
 * Same scheme as CAMFIX/FEOBJ, for UI state the logic writes once per pass after RenderPrep:
 * (a) gooey nodes placed by the frontend update. The level-map info panel ("Needlepoint Peaks 93%") is a script gooey
 *     node anchored to the hovered level: 0x944cb0 (frontend update, call 0x584c8b) projects the level's world
 *     position with the render camera and sets the node matrix through SetTransform 0x634270 (vtable +0x490, writes
 *     node+0x90, no direct callers; entered through a jump to lbp3_node_set_hook). When the cursor moves to another
 *     level the panel slides there over ~9 passes; the extra frame showed the previous pass's place (held) and the
 *     real frame the new one: the panel moved only on every second present. Now every node set during the frontend
 *     update keeps its previous matrix; the real frame draws lerp(previous, new, fe_real_t), the new matrix is
 *     restored at 0xbc16 and the next extra frame shows it.
 * (b) the player gooey plane (Popit) relative to the view: placed in #9 after RenderPrep (F25). UIANCHOR re-expresses
 *     the new placement for each extra frame's camera; the real frame now draws the view-relative placement
 *     lerp(V(n-1), V(n), fe_real_t) * C_shown with V = M * inverse(camera shown by that real frame).
 * Fractions: the real frame shows t = fe_real_t = 1/N of the segment, the extra frame the new state (t = 1); for
 * N presents the extras j would show (j+1)/N (needs the previous state kept for them, as for CAMFIX). */
enum { G_NODE_SET = 0x634270 };
static int ui60, ui_node_window;
static int ui_script_mod; /* lbppc: UISCRIPT */
typedef struct { uint64_t node, vt; Mat16 prev, now; int mod; } UiNode; /* vt: node vtable at the first set (freed/reused check, F28) */
static UiNode ui_nodes[256];
static int ui_nnodes, ui_nodes_mod;
static unsigned ui_node_mid, ui_node_cut, ui_popit_mid;
static int b5_ppdbg; static unsigned b5_pp_far, b5_pp_nocons, b5_pp_same, b5_pp_aff; static float b5_pp_max; /* lbp3: B5-POPIT diagnostics: why the Popit placement blend was skipped */
static float ui_node_cut_units = 400.0f; /* LBP3_60FPS_UI60_CUT: a node jump beyond this (gooey units) is shown as is */
static void ui_node_note(uint64_t node) { /* before the set: keep the matrix the last frames showed */
    for (int k = 0; k < ui_nnodes; ++k) if (ui_nodes[k].node == node) return;
    if (ui_nnodes == (int)(sizeof(ui_nodes) / sizeof(ui_nodes[0]))) return;
    ui_nodes[ui_nnodes].node = node;
    ui_nodes[ui_nnodes].vt = RD64(node);
    ui_nodes[ui_nnodes].mod = 0;
    memcpy(&ui_nodes[ui_nnodes].prev, (const void *)(uintptr_t)(node + 0x90), sizeof(Mat16));
    ++ui_nnodes;
}
static int mat_finite(const Mat16 *m) {
    for (int i = 0; i < 16; ++i) if (!isfinite(m->m[i])) return 0;
    return 1;
}
static void ui_mat_lerp(const Mat16 *a, const Mat16 *b, float t, Mat16 *out) {
    for (int i = 0; i < 16; ++i) out->m[i] = a->m[i] + (b->m[i] - a->m[i]) * t;
}
static void ui_anims_mid(int interpolate);
static void ui_tails_mid(int interpolate);
static void ui_comps_mid(int interpolate);
static void ui_comps_restore(void);
static void ui_nodes_mid_body(int interpolate);
static void ui_nodes_mid(int interpolate) { /* after the frontend update: the real frame draws the nodes at fe_real_t */
    const double t0 = now_ms();
    if ((unsigned)ui_nanims > ui_rec_max_anims) ui_rec_max_anims = (unsigned)ui_nanims;
    if ((unsigned)ui_ncomps > ui_rec_max_comps) ui_rec_max_comps = (unsigned)ui_ncomps;
    if ((unsigned)ui_nnodes > ui_rec_max_nodes) ui_rec_max_nodes = (unsigned)ui_nnodes;
    if ((unsigned)ui_nsps > ui_rec_max_sps) ui_rec_max_sps = (unsigned)ui_nsps;
    if (interpolate && teardown_check_window()) interpolate = 0; /* lbppc: TEARDOWN over the UI manager update / #9 */
    ui_nodes_mid_body(interpolate);
    ui_cost_ms += now_ms() - t0; ui_cost_mid += now_ms() - t0;
}
static void ui_nodes_mid_body(int interpolate) {
    if (node_dbg && page_dbg_left > 0) printf("UIWIN close %.1f p%u ph%d nodes %d\n", now_ms(), pose_pass, call_phase ? *call_phase : -1, ui_nnodes); /* lbp3: F112 diagnostics */
    ui_node_window = 0;
    ui_nodes_mod = 0;
    ui_anims_mid(interpolate);
    ui_tails_mid(interpolate);
    ui_comps_mid(interpolate);
    ui_script_mid(interpolate); /* lbppc: UISCRIPT */
    ui_sps_mid(interpolate);
    ui_cur_mid(interpolate);
    if (!interpolate) { ui_nnodes = 0; return; }
    for (int k = 0; k < ui_nnodes; ++k) {
        UiNode *e = &ui_nodes[k];
        e->mod = 0;
        if (RD64(e->node) != e->vt) continue; /* freed / reused inside the window */
        Mat16 *m = (Mat16 *)(uintptr_t)(e->node + 0x90);
        e->now = *m;
        if (!memcmp(&e->prev, &e->now, sizeof(Mat16)) || !mat_finite(&e->prev) || !mat_finite(&e->now)) continue;
        const float d[3] = {e->now.m[12] - e->prev.m[12], e->now.m[13] - e->prev.m[13], e->now.m[14] - e->prev.m[14]};
        if (len3(d) > ui_node_cut_units) { ++ui_node_cut; continue; }
        ui_mat_lerp(&e->prev, &e->now, fe_real_t, m);
        if (node_dbg && node_dbg_lines < 300000) {
            ++node_dbg_lines;
            printf("UINODE %.1f node %llx prev %.3f %.3f now %.3f %.3f real %.3f %.3f\n", now_ms(), (unsigned long long)e->node, e->prev.m[12],
                   e->prev.m[13], e->now.m[12], e->now.m[13], m->m[12], m->m[13]);
        }
        e->mod = 1;
        ui_nodes_mod = 1;
        ++ui_node_mid;
    }
    if (!ui_nodes_mod) ui_nnodes = 0;
    if (ui_anims_mod || ui_tails_mod || ui_comps_mod || ui_script_mod || ui_sps_mod || ui_cur_mod) ui_nodes_mod = 1; /* ui_nodes_restore also restores the animated states and tails */
}
/* (c) animated gooey node state. The gooey tree update in the frontend update (0x584b55 -> 0x650e05 .. 0x638b17)
 * steps every node's animated state toward its target with 0x635c40(state, velocity, target, params) (only caller
 * 0x638b17): state +0x00 vec4 (x, y, width, height; spring 0x6328b0), +0x10 vec4, +0x20/+0x24, +0x40 vec4,
 * +0x94..+0xbc scalars (lerps / constant-rate approaches 0x4c1060). The level-map panel's size (node+0x280 = state:
 * width +0x288 914 -> 639 when it collapses) changed only on real frames. Same scheme: the state before the step is
 * kept, the real frame draws the floats above at fe_real_t between it and the stepped state, restored at 0xbc16. */
/* F30: per-window dedupe of recorded gooey objects in O(1). The first versions searched the record lists linearly
 * and called VirtualQuery for every new component: in the Popit Customize screen (thousands of gooey steps per pass,
 * all inside the window since UIPOPIT) the main thread spent ~70 ms per pass there, the passes dropped to 11.5/s and the
 * adaptive fallback switched the extra frame off. Open addressing keyed by address; the generation (bumped when a
 * window opens) empties the table without clearing it. */
typedef struct { uint64_t key; uint32_t gen; int idx; } HSlot;
enum { HS_SIZE = 32768 };
static HSlot anim_hs[HS_SIZE], comp_hs[HS_SIZE];
static uint32_t hs_gen = 1;
static int hs_get(HSlot *t, uint64_t key) { /* index or -1 */
    uint32_t h = (uint32_t)((key >> 4) * 2654435761u) & (HS_SIZE - 1);
    for (int n = 0; n < HS_SIZE; ++n, h = (h + 1) & (HS_SIZE - 1)) {
        if (t[h].gen != hs_gen) return -1;
        if (t[h].key == key) return t[h].idx;
    }
    return -1;
}
static void hs_put(HSlot *t, uint64_t key, int idx) {
    uint32_t h = (uint32_t)((key >> 4) * 2654435761u) & (HS_SIZE - 1);
    for (int n = 0; n < HS_SIZE; ++n, h = (h + 1) & (HS_SIZE - 1))
        if (t[h].gen != hs_gen || t[h].key == key) { t[h].key = key; t[h].gen = hs_gen; t[h].idx = idx; return; }
}
static void ui_comps_rehash(void);
/* PAGEZERO (F63; LBP3_60FPS_PAGEZERO=0 off): animated states stepped in the previous window (two tables, swapped per
 * window, own generations), so a layout word that starts a slide from an exact 0 is blended when the node existed last pass. */
static HSlot pz_hs[2][HS_SIZE];
static uint32_t pz_gen[2], pz_gen_n;
static int pz_cur, page_zero = 1; static float page_zero_max = 64.0f;
static unsigned page_zero_words;
static int pz_find(int t, uint64_t key) {
    uint32_t h = (uint32_t)((key >> 4) * 2654435761u) & (HS_SIZE - 1);
    for (int n = 0; n < HS_SIZE; ++n, h = (h + 1) & (HS_SIZE - 1)) {
        if (pz_hs[t][h].gen != pz_gen[t]) return 0;
        if (pz_hs[t][h].key == key) return 1;
    }
    return 0;
}
static void pz_add(uint64_t key) {
    uint32_t h = (uint32_t)((key >> 4) * 2654435761u) & (HS_SIZE - 1);
    for (int n = 0; n < HS_SIZE; ++n, h = (h + 1) & (HS_SIZE - 1))
        if (pz_hs[pz_cur][h].gen != pz_gen[pz_cur] || pz_hs[pz_cur][h].key == key) { pz_hs[pz_cur][h].key = key; pz_hs[pz_cur][h].gen = pz_gen[pz_cur]; return; }
}
static void ui_hash_begin(void) { ++hs_gen; ui_comps_rehash(); pz_cur ^= 1; pz_gen[pz_cur] = ++pz_gen_n; }
enum { NODE_ANIM_CALL = 0x638b17, G_NODE_ANIM = 0x635c40, NODE_ANIM_BYTES = 0xc0 };
typedef struct { uint64_t state, vt; float prev[NODE_ANIM_BYTES / 4], now[NODE_ANIM_BYTES / 4]; int mod, seen; uint64_t ease; } UiAnim; /* vt: owner node (state - 0x280) vtable */
static UiAnim *ui_anims;
static int ui_nanims, ui_anims_cap, ui_anims_mod;
static unsigned ui_anim_mid;
static int anim_fok(float f) { uint32_t u; memcpy(&u, &f, 4); return comp_float_ok(u); } /* normal float or zero (F31: no ints) */
static int ui_tween_counter = 0; /* LBP3_60FPS_UITWEEN (F31): item frame counter +0x98; blended it only shifts the 30 Hz icon zoom by one present (the zoom is quantized per counter step), default off */
static int ui_page_slide = 0; /* LBP3_60FPS_UIPAGE (F31 experiment): class 0x10898a0 +0xc0 tween (-1 -> 0 by 0.2/pass; runs when the Popit/Customize opens, not on page switches), default off */
/* UIPAGES (F47; LBP3_60FPS_UIPAGES=0/1, default 1 with UI60; old name LBP3_60FPS_UIDERIVED): also blend the node
 * fields derived from the animated state in the same update (node+0x2d0..+0x313: layout outputs and their approaches).
 * They place the Popit page contents: a Customize page switch (Body -> Player Color) slid only on real frames (panel x
 * steps -13/0/-40/0/-67/0 ... per present); blended, -6.8/-6.8/-20/-20/-33/-33 ... (F31's "no effect" was measured on
 * the cursor box, which was itself still at 30 then). A word that was exactly 0 before the step is shown as is (a node
 * laid out for the first time, not a slide). */
static int ui_derived = 0;
static unsigned ui_derived_words;
static int ui_anim_field(int w) { /* the floats 0x635c40 writes (word index into the state = node+0x280) */
    const int o = w * 4;
    if (o < 0x28 || (o >= 0x40 && o < 0x50) || (o >= 0x94 && o < 0xc0)) return 1;
    /* F31: right after 0x635c40 the node update (0x638b1c..) approaches node+0x2e0/+0x2f0/+0x300 (vec4) and +0x310 to
     * their targets (0x4c10a0/0x4c1060) and 0x632740 writes the layout outputs node+0x2d0 and node+0x480 (vec4) that the
     * draw reads (Popit menu cursor highlight, item zoom, page slide). Blending only the state did not reach the draw. */
    return ui_derived && o >= 0x50 && o < 0x94; /* (node+0x480 is outside the recorded 0xc0 bytes) */
}
/* PAGEEASE (F70; LBP3_60FPS_PAGEEASE=0 off). A Popit page slide (sticker page 1 -> 2) accelerates by a constant step per
 * pass (x per pass -10/-30/-50/-70/-90 at 1080p) and then covers the rest in ONE pass (-216, 2.4x the previous step; the
 * game does the same at 30 fps: the slide's last pass holds about two passes of motion). With the 60 fps halves that is
 * -45/-45/-108/-108 per present: the visible jump at the end. A layout word whose step is >= 1.8x its step in the previous
 * pass (same direction) is shown at 1/3 of the step in the real frame, 2/3 in the next pass's extra frame (written before the
 * extra pass, restored after it) and whole in the next real frame (the game's state): -72/-72/-72 per present, one present
 * later at the end of the slide only. Game state per pass unchanged. */
static int page_ease = 1; static unsigned page_ease_n;
typedef struct { uint64_t key; float d, d2; uint32_t pass, pass2; } PeStep;
static PeStep pe_steps[512];
/* F70b: the cut is a slide that skips its deceleration. Sticker page 1 -> 2 (leaving page 1 only) steps 20/60/100/140/179 and
 * then the remaining 430 in one pass (200 ms in all), while every other page switch decelerates 166/126/86/46/8 (10 passes,
 * 333 ms; layout units). The eased word now replays a linear deceleration from its last step over n = round(2 R / last step)
 * passes (5 here: 155/120/86/52/17), half steps in the real frames and whole steps in the extra frames, while the game state
 * is already at the end: the 1 -> 2 slide takes as long as the others and ends without a jump. */
enum { PE_MAXN = 12 };
static struct { uint64_t state, vt; int w, n, j; float base, target, written; float step[PE_MAXN]; } pe_carry[32];
static uint32_t pe_pass;
static PeStep *pe_slot(uint64_t state, int w) {
    const uint64_t key = state * 64 + (uint64_t)w;
    uint32_t h = (uint32_t)((key * 0x9e3779b97f4a7c15ull) >> 55);
    for (int i = 0; i < 512; ++i, h = (h + 1) & 511)
        if (pe_steps[h].key == key || pe_steps[h].pass + 2 < pe_pass || !pe_steps[h].key) { if (pe_steps[h].key != key) { pe_steps[h].key = key; pe_steps[h].d = pe_steps[h].d2 = 0; pe_steps[h].pass = pe_steps[h].pass2 = 0; } return &pe_steps[h]; }
    return NULL;
}
static float pe_cum(int i, int m) { float c = pe_carry[i].base; for (int k = 0; k < m && k < pe_carry[i].n; ++k) c += pe_carry[i].step[k]; return c; }
static int pe_live(int i) { /* node still there and the game state still at the slide's end */
    if (RD64(pe_carry[i].state - 0x280) != pe_carry[i].vt) return 0;
    const float *cur = (const float *)(uintptr_t)pe_carry[i].state + pe_carry[i].w;
    return *cur == pe_carry[i].target;
}
static void pe_drop(int i) { pe_carry[i] = pe_carry[--pe_ncarry]; }
static void page_ease_extra(int on) { /* extra pass: the carried words after j + 1 whole steps */
    for (int i = 0; i < pe_ncarry; ++i) {
        float *cur = (float *)(uintptr_t)pe_carry[i].state + pe_carry[i].w;
        if (on) {
            if (!pe_live(i) || *cur != pe_carry[i].target) { pe_drop(i--); continue; }
            pe_carry[i].written = delay_t < 1.0f ? pe_cum(i, pe_carry[i].j) + pe_carry[i].step[pe_carry[i].j] * delay_t : pe_cum(i, pe_carry[i].j + 1); *cur = pe_carry[i].written; /* lbp3: F94 */
            if (page_log) printf("PECARRY E %llx w %d j %d n %d base %.1f write %.1f target %.1f (log %llx w %d)%c", (unsigned long long)pe_carry[i].state, pe_carry[i].w, pe_carry[i].j, pe_carry[i].n, pe_carry[i].base, pe_carry[i].written, pe_carry[i].target, (unsigned long long)pl_state, pl_w, 10);
        } else if (RD64(pe_carry[i].state - 0x280) == pe_carry[i].vt) *cur = pe_carry[i].target; /* the draw may step it from our value */
    }
    if (!on && delay_t >= 1.0f) for (int i = 0; i < pe_ncarry; ++i) if (pe_carry[i].j + 1 >= pe_carry[i].n) pe_drop(i--); /* reached the end */
}
static void page_ease_real(void) { /* real frame of a later pass: j whole steps + the half step */
    for (int i = 0; i < pe_ncarry; ++i) {
        float *cur = (float *)(uintptr_t)pe_carry[i].state + pe_carry[i].w;
        if (!pe_live(i) || *cur != pe_carry[i].target || ++pe_carry[i].j >= pe_carry[i].n) { pe_drop(i--); continue; }
        pe_carry[i].written = pe_cum(i, pe_carry[i].j) + pe_carry[i].step[pe_carry[i].j] * fe_real_t; *cur = pe_carry[i].written;
        if (page_log) printf("PECARRY R %llx w %d j %d n %d write %.1f target %.1f%c", (unsigned long long)pe_carry[i].state, pe_carry[i].w, pe_carry[i].j, pe_carry[i].n, pe_carry[i].written, pe_carry[i].target, 10);
    }
}
static void page_ease_real_restore(void) {
    for (int i = 0; i < pe_ncarry; ++i) {
        float *cur = (float *)(uintptr_t)pe_carry[i].state + pe_carry[i].w;
        if (RD64(pe_carry[i].state - 0x280) == pe_carry[i].vt) *cur = pe_carry[i].target; /* was the game state before our write */
    }
}
/* lbppc: UISNAP (LBP3_60FPS_UISNAP=0 off). The node's reveal word (state +0x20: -1 -> 0 appearing, 0 -> 1 going away) moves a
 * small step per pass while it animates (level details page 0.067, power-up wheel 0.2 .. 0.4). When a page is laid out the game
 * also puts it at 1 and steps it to 0 within one pass, which means "shown at once". Blended, the real frame drew the finished page
 * half dissolved and the extra frames brought it back, once per layout: the page flashed (tickets #48, #110). Such a jump is
 * drawn as the game set it; same limit as the component copies of this word (comp_delta_ok). */
static int ui_snap = 1;
static int ui_anim_blend(int w, float prev, float now, int seen) {
    if (!ui_anim_field(w) || !anim_fok(prev) || !anim_fok(now)) return 0;
    if (ui_snap && w * 4 == 0x20 && fabsf(now - prev) > 0.6f) return 0; /* lbppc: UISNAP */
    /* UIPAGES: first layout shown as is. PAGEZERO (F63): a node stepped last pass whose layout word leaves an exact 0 by a
     * small step is the first step of a slide/scroll (sticker pages: 0 -> -10): blended, else that step went whole into
     * the real frame and the next extra frame repeated it (R -10, E 0, R -15, E -15 ...). */
    if (w * 4 >= 0x50 && w * 4 < 0x94 && prev == 0.0f && now != 0.0f) return seen && page_zero && fabsf(now) <= page_zero_max;
    return 1;
}
/* lbppc: UISCROLL (LBP3_60FPS_UISCROLL=0 off). A frame whose text is longer than the frame scrolls by itself (node+0x644: 1 sideways, 2 up
 * and down; the description in a selected community card). The layout pass (0x636b6e) moves node+0x2d0 / +0x2d4 a constant step per
 * pass before the node's animated state is stepped (0x638b17), so the value noted there was already the new one: nothing to blend, the
 * text went on at 30 fps. The value from the end of the last pass stands in. The jump back to the start is shown as is. */
enum { NODE_AUTOSCROLL = 0x644, SCROLL_MAX = 256 };
typedef struct { uint64_t state; uint32_t pass; float at; } UiScroll;
static UiScroll ui_scrolls[SCROLL_MAX]; static int ui_scroll = 1; static unsigned ui_scroll_n;
static void ui_scroll_prev(uint64_t state, float *prev, const float *now) {
    const uint32_t style = RD32(state - 0x280 + NODE_AUTOSCROLL);
    if (style != 1 && style != 2) return;
    const int w = 0x50 / 4 + (int)style - 1;
    uint32_t h = (uint32_t)((state >> 4) * 2654435761u) >> 24;
    for (int n = 0; n < SCROLL_MAX; ++n, h = (h + 1) & (SCROLL_MAX - 1)) {
        UiScroll *e = &ui_scrolls[h];
        if (e->state != state && e->state && e->pass + 1 >= pe_pass) continue;
        const float d = now[w] - e->at;
        if (e->state == state && e->pass + 1 == pe_pass && prev[w] == now[w] && d != 0.0f && fabsf(d) < 8.0f) { prev[w] = e->at; ++ui_scroll_n; }
        e->state = state; e->pass = pe_pass; e->at = now[w];
        return;
    }
}
typedef void (ABI *NodeAnimFn)(uint64_t state, uint64_t velocity, uint64_t target, uint64_t params);
static ABI void lbp3_node_anim_hook(uint64_t state, uint64_t velocity, uint64_t target, uint64_t params) {
    { const int ph = call_phase ? *call_phase : 0; if (ph >= 0 && ph < 3) ++ui_calls[1][ph][ui_node_window != 0]; }
    const double hook_t0 = ui_node_window ? now_ms() : 0;
    if (ui_node_window && state) {
        if (hs_get(anim_hs, state) < 0 && ui_nanims < 8192) {
            if (ui_nanims == ui_anims_cap) {
                const int cap = ui_anims_cap ? ui_anims_cap * 2 : 256;
                UiAnim *n = cap <= 8192 ? realloc(ui_anims, (size_t)cap * sizeof(UiAnim)) : NULL;
                if (n) { ui_anims = n; ui_anims_cap = cap; }
            }
            if (ui_nanims < ui_anims_cap) {
                hs_put(anim_hs, state, ui_nanims);
                pz_add(state);
                ui_anims[ui_nanims].state = state;
                ui_anims[ui_nanims].vt = RD64(state - 0x280);
                if (comp_dbg == 6) { static uint32_t *nsnap; if (!nsnap) nsnap = malloc((size_t)8192 * 0x800); node_snap = nsnap;
                    if (nsnap) memcpy(nsnap + (size_t)ui_nanims * (0x800 / 4), (const void *)(uintptr_t)(state - 0x280), 0x800); }
                ui_anims[ui_nanims].mod = 0;
                ui_anims[ui_nanims].seen = pz_find(pz_cur ^ 1, state);
                memcpy(ui_anims[ui_nanims].prev, (const void *)(uintptr_t)state, NODE_ANIM_BYTES);
                ++ui_nanims;
            }
        }
    }
    if (hook_t0) ui_cost_ms += now_ms() - hook_t0;
    ((NodeAnimFn)GADDR(G_NODE_ANIM))(state, velocity, target, params);
}
static void ui_anims_mid(int interpolate) {
    ui_anims_mod = 0;
    ++pe_pass;
    if (comp_dbg == 6 && node_snap) /* COMPDBG=6 (F31): node fields (outside the animated state) that change in the window */
        for (int k = 0; k < ui_nanims && node_dbg_lines < 60000; ++k) {
            const uint32_t *o = node_snap + (size_t)k * (0x800 / 4), *c = (const uint32_t *)(uintptr_t)(ui_anims[k].state - 0x280);
            if (RD64(ui_anims[k].state - 0x280) != ui_anims[k].vt) continue;
            for (int w = 0; w < 0x800 / 4; ++w) {
                if (o[w] == c[w] || (w >= 0x280 / 4 && w < 0x340 / 4) || !comp_float_ok(o[w]) || !comp_float_ok(c[w])) continue;
                float a, b; memcpy(&a, &o[w], 4); memcpy(&b, &c[w], 4); ++node_dbg_lines;
                printf("NODEW %llx vt %llx +%x %g -> %g%c", (unsigned long long)(ui_anims[k].state - 0x280), (unsigned long long)(ui_anims[k].vt - (uintptr_t)g), w * 4, a, b, 10);
            }
        }
    if (page_log) { /* PAGELOG: track the layout word with the largest step this pass */
        float best = 3.0f; int moved = 0;
        for (int k = 0; k < ui_nanims; ++k) {
            const UiAnim *e = &ui_anims[k];
            if (RD64(e->state - 0x280) != e->vt) continue;
            const float *c = (const float *)(uintptr_t)e->state;
            for (int w = 0x50 / 4; w < 0x94 / 4; ++w) {
                const float d = fabsf(c[w] - e->prev[w]);
                if (e->state == pl_state && w == pl_w && d > 0.0f) moved = 1;
                if (d > best && d < 5000.0f && (!pl_state || pl_still > 15)) { best = d; pl_state = e->state; pl_vt = e->vt; pl_w = w; moved = 1; }
            }
        }
        pl_still = moved ? 0 : pl_still + 1;
    }
    if (!interpolate) { ui_nanims = 0; pe_ncarry = 0; return; }
    const int pe_old = pe_ncarry; /* carries of earlier passes: written after the loop (it reads the game state into e->now) */
    for (int k = 0; k < ui_nanims; ++k) {
        UiAnim *e = &ui_anims[k];
        e->mod = 0;
        if (RD64(e->state - 0x280) != e->vt) continue; /* node freed / reused inside the window */
        float *cur = (float *)(uintptr_t)e->state;
        memcpy(e->now, cur, NODE_ANIM_BYTES);
        e->ease = 0;
        if (ui_scroll && ui_derived) ui_scroll_prev(e->state, e->prev, e->now); /* lbppc: UISCROLL */
        if (!memcmp(e->prev, e->now, NODE_ANIM_BYTES)) continue;
        if (f102_dbg && page_dbg_left > 0) { /* lbp3: F102: animated node states that changed this pass (word: prev -> now, * = blended) */
            printf("F102A p%u st %llx vt %llx", pose_pass, (unsigned long long)e->state, (unsigned long long)(e->vt - (uint64_t)(uintptr_t)g));
            for (int w = 0; w < NODE_ANIM_BYTES / 4; ++w) if (memcmp(&e->prev[w], &e->now[w], 4)) printf(" +%x%s %g>%g", w * 4, ui_anim_blend(w, e->prev[w], e->now[w], e->seen) ? "*" : "", e->prev[w], e->now[w]);
            printf("%c", 10);
        }
        for (int w = 0; w < NODE_ANIM_BYTES / 4; ++w)
            if (ui_anim_blend(w, e->prev[w], e->now[w], e->seen)) {
                if (page_ease && ui_derived && w * 4 >= 0x50 && w * 4 < 0x94 && e->prev[w] != e->now[w]) {
                    PeStep *ps = pe_slot(e->state, w);
                    const float d = e->now[w] - e->prev[w];
                    if (ps) {
                        /* a jump, not the slide's steady acceleration (-10/-30/-50: +20 per pass): two earlier steps in the
                         * previous passes, same direction, and this step's increase > 2x the last increase */
                        const float a1 = fabsf(ps->d), a2 = fabsf(ps->d2), ad = fabsf(d);
                        if (ps->pass + 1 == pe_pass && ps->pass2 + 2 == pe_pass && ps->d * d > 0 && ps->d2 * d > 0 && a1 >= 2.0f &&
                            ad >= 1.8f * a1 && ad - a1 > 2.0f * fmaxf(a1 - a2, 1.0f) && ad < 2000.0f && pe_ncarry < 32) {
                            e->ease |= 1ull << w;
                            int n = (int)lrintf(2.0f * ad / a1);
                            n = n < 2 ? 2 : n > PE_MAXN ? PE_MAXN : n;
                            pe_carry[pe_ncarry].state = e->state; pe_carry[pe_ncarry].vt = e->vt; pe_carry[pe_ncarry].w = w;
                            pe_carry[pe_ncarry].n = n; pe_carry[pe_ncarry].j = 0;
                            pe_carry[pe_ncarry].base = e->prev[w]; pe_carry[pe_ncarry].target = e->now[w];
                            for (int q = 0; q < n; ++q) pe_carry[pe_ncarry].step[q] = d * ((float)n - (float)q - 0.5f) / ((float)n * (float)n * 0.5f);
                            pe_carry[pe_ncarry].written = e->prev[w] + pe_carry[pe_ncarry].step[0] * fe_real_t;
                            ++pe_ncarry;
                            ++page_ease_n;
                            if (page_log) printf("PECARRY new %llx w %d d %.1f last %.1f %.1f n %d base %.1f target %.1f%c", (unsigned long long)e->state, w, d, ps->d, ps->d2, n, e->prev[w], e->now[w], 10);
                        }
                        ps->d2 = ps->d; ps->pass2 = ps->pass; ps->d = d; ps->pass = pe_pass;
                    }
                }
                cur[w] = (e->ease >> w) & 1 ? pe_carry[pe_ncarry - 1].written : e->prev[w] + (e->now[w] - e->prev[w]) * fe_real_t;
                if (w * 4 >= 0x50 && w * 4 < 0x94 && e->prev[w] != e->now[w]) ++ui_derived_words;
                if (w * 4 >= 0x50 && w * 4 < 0x94 && e->prev[w] == 0.0f && e->now[w] != 0.0f) ++page_zero_words;
            }
        e->mod = 1;
        ui_anims_mod = 1;
        ++ui_anim_mid;
    }
    if (pe_old) { /* PAGEEASE: the earlier carries (the new ones of this pass are at the end, already written) */
        const int n_new = pe_ncarry - pe_old;
        pe_ncarry = pe_old; page_ease_real(); /* may drop entries: move the new ones after the survivors */
        if (n_new > 0) { for (int i = 0; i < n_new; ++i) pe_carry[pe_ncarry + i] = pe_carry[pe_old + i]; pe_ncarry += n_new; }
    }
    if (!ui_anims_mod) ui_nanims = 0;
}
static void ui_anims_restore(void) {
    page_ease_real_restore();
    for (int k = 0; k < ui_nanims; ++k) {
        UiAnim *e = &ui_anims[k];
        if (!e->mod || RD64(e->state - 0x280) != e->vt) continue;
        float *cur = (float *)(uintptr_t)e->state;
        int same = 1;
        for (int w = 0; w < NODE_ANIM_BYTES / 4 && same; ++w) {
            if ((e->ease >> w) & 1) continue; /* PAGEEASE word: restored by page_ease_real_restore */
            float mid = e->now[w];
            if (ui_anim_blend(w, e->prev[w], e->now[w], e->seen)) mid = e->prev[w] + (e->now[w] - e->prev[w]) * fe_real_t;
            same = !memcmp(&cur[w], &mid, 4);
        }
        /* lbppc: COMPBOUNDS: only the words we blended go back (the whole 0xc0 bytes put the window-close snapshot over every other
         * word of the state, also ones the game rewrote after the window, e.g. in #6 / #9 / the scene draw) */
        if (same && comp_bounds) { for (int w = 0; w < NODE_ANIM_BYTES / 4; ++w) if (ui_anim_blend(w, e->prev[w], e->now[w], e->seen)) cur[w] = e->now[w]; }
        else if (same) memcpy(cur, e->now, NODE_ANIM_BYTES);
        if (same && dj_on)
            for (int w = 0; w < NODE_ANIM_BYTES / 4; ++w)
                if (!((e->ease >> w) & 1) && ui_anim_blend(w, e->prev[w], e->now[w], e->seen)) dj_word(&cur[w], e->prev[w], e->now[w], e->state - 0x280, e->vt);
    }
    ui_nanims = 0;
    ui_anims_mod = 0;
}
/* (d) the bubble tail: 0x944cb0 also sets the panel's tail target with 0x6418b0(node, flag, vec4, float) (vtable
 * +0x2b8; writes node+0x4f1 byte, +0x500 vec4, +0x4f4 float; entered through a jump). Set once per pass in the
 * frontend update like the node matrix, so the bubble's left side (tail) still moved only on real frames. Same scheme
 * for the 5 floats. */
enum { G_TAIL_SET = 0x6418b0 };
typedef struct { uint64_t node, vt; float prev[5], now[5]; int mod; } UiTail; /* lbppc: vt = the node's vtable at the set (freed / reused check, as UiNode) */
static UiTail ui_tails[64];
static int ui_ntails, ui_tails_mod;
static unsigned ui_tail_mid;
static void tail_read(uint64_t node, float *v) {
    v[0] = FLT(node + 0x4f4);
    memcpy(&v[1], (const void *)(uintptr_t)(node + 0x500), 16);
}
static void tail_write(uint64_t node, const float *v) {
    FLT(node + 0x4f4) = v[0];
    memcpy((void *)(uintptr_t)(node + 0x500), &v[1], 16);
}
static ABI void lbp3_tail_set_hook(uint64_t node, int flag, __m128 target, float f) {
    if (ui_node_window && node) {
        int k = 0;
        while (k < ui_ntails && ui_tails[k].node != node) ++k;
        if (k == ui_ntails && k < (int)(sizeof(ui_tails) / sizeof(ui_tails[0]))) {
            ui_tails[k].node = node;
            ui_tails[k].vt = RD64(node);
            ui_tails[k].mod = 0;
            tail_read(node, ui_tails[k].prev);
            ++ui_ntails;
        }
    }
    *(volatile uint8_t *)(uintptr_t)(node + 0x4f1) = (uint8_t)flag;
    _mm_store_ps((float *)(uintptr_t)(node + 0x500), target);
    FLT(node + 0x4f4) = f;
}
static void ui_tails_mid(int interpolate) {
    ui_tails_mod = 0;
    if (!interpolate) { ui_ntails = 0; return; }
    for (int k = 0; k < ui_ntails; ++k) {
        UiTail *e = &ui_tails[k];
        e->mod = 0;
        if (RD64(e->node) != e->vt) continue; /* lbppc: freed / reused inside the window */
        tail_read(e->node, e->now);
        if (!memcmp(e->prev, e->now, sizeof(e->now))) continue;
        float mid[5];
        int ok = 1;
        for (int i = 0; i < 5; ++i) { ok &= isfinite(e->prev[i]) && isfinite(e->now[i]); mid[i] = e->prev[i] + (e->now[i] - e->prev[i]) * fe_real_t; }
        if (!ok) continue;
        tail_write(e->node, mid);
        e->mod = 1;
        ui_tails_mod = 1;
        ++ui_tail_mid;
    }
    if (!ui_tails_mod) ui_ntails = 0;
}
static void ui_tails_restore(void) {
    for (int k = 0; k < ui_ntails; ++k) {
        UiTail *e = &ui_tails[k];
        if (!e->mod || RD64(e->node) != e->vt) continue; /* lbppc: freed meanwhile: leave the memory alone */
        float cur[5], mid[5];
        tail_read(e->node, cur);
        for (int i = 0; i < 5; ++i) mid[i] = e->prev[i] + (e->now[i] - e->prev[i]) * fe_real_t;
        if (!memcmp(cur, mid, sizeof(mid))) {
            tail_write(e->node, e->now);
            if (dj_on) {
                dj_word((float *)(uintptr_t)(e->node + 0x4f4), e->prev[0], e->now[0], e->node, e->vt);
                for (int i = 1; i < 5; ++i) dj_word((float *)(uintptr_t)(e->node + 0x500) + (i - 1), e->prev[i], e->now[i], e->node, e->vt);
            }
        }
    }
    ui_ntails = 0;
    ui_tails_mod = 0;
}
static void ui_nodes_restore_body(void);
static void ui_nodes_restore(void) { /* 0xbc16: the game's own matrices again (unless the game set the node meanwhile) */
    const double t0 = now_ms();
    ui_nodes_restore_body();
    ui_cost_ms += now_ms() - t0; ui_cost_rest += now_ms() - t0;
}
static void ui_nodes_restore_body(void) {
    if (ui_anims_mod) ui_anims_restore(); else page_ease_real_restore();
    if (ui_tails_mod) ui_tails_restore();
    if (ui_comps_mod) ui_comps_restore();
    if (ui_script_mod) ui_script_restore(); /* lbppc: UISCRIPT */
    if (ui_sps_mod) ui_sps_restore();
    if (ui_cur_mod) ui_cur_restore();
    for (int k = 0; k < ui_nnodes; ++k) {
        const UiNode *e = &ui_nodes[k];
        if (!e->mod || RD64(e->node) != e->vt) continue;
        Mat16 *m = (Mat16 *)(uintptr_t)(e->node + 0x90);
        Mat16 mid;
        ui_mat_lerp(&e->prev, &e->now, fe_real_t, &mid);
        if (!memcmp(m, &mid, sizeof(Mat16))) { *m = e->now; if (dj_on) dj_mat(m, &e->prev, &e->now, e->node, e->vt); }
        else if (node_dbg && node_dbg_lines < 300000) {
            ++node_dbg_lines;
            printf("UINODE %.1f node %llx not restored: %.3f %.3f\n", now_ms(), (unsigned long long)e->node, m->m[12], m->m[13]);
        }
    }
    ui_nnodes = 0;
    ui_nodes_mod = 0;
    ui_nanims = 0;
}
/* (e) UIMENU (F27; LBP3_60FPS_UIMENU=0/1, default 1 with UI60). Pod computer menus and the pause menu: the menu
 * buttons' highlight/size/wobble animations are gooey node *components* (behaviours), stepped once per pass in the
 * gooey tree update (0x650e05 -> 0x636d8e -> 0x6345xx loop over node+0x78[i], count +0x80: call [vtbl+0x58](comp,
 * node) at 0x634640), e.g. the button spring at 0x695f.. (comp +0x1c4/+0x1c8, +0x1d0/+0x1d4, +0x1dc/+0x1e0, Verlet).
 * Inside the UI60 window (the frontend update) each component's first COMP_BYTES are kept before its first step; after
 * the window the real frame draws the WHITELISTED float fields (comp_field_ok: class vtable + offset, from COMPDBG=1
 * logs in the Pod Home and pause menus) at lerp(prev, new, fe_real_t), only when the object still has the vtable it had
 * at its step (components are freed and their memory reused inside the window: the first version blended every
 * float-looking word, wrote into freed/reallocated heap memory and crashed the game in free() at 0x9a4d8d/0x9a862a);
 * restored at 0xbc16 (same vtable check) word by word where the midpoint is still there. Entered through a call at 0x63463a
 * (mov rax,[rdi]; mov rsi,r14; call [rax+0x58] -> call stub; nop x4). */
enum { COMP_CALL_SITE = 0x63463a, COMP_BYTES = 0x200 };
typedef struct { uint64_t comp, vt; uint32_t prev[COMP_BYTES / 4], now[COMP_BYTES / 4]; uint8_t lerped[COMP_BYTES / 4]; int mod; } UiComp;
static UiComp *ui_comps;
static int ui_comps_cap;
static unsigned ui_comp_mid, ui_comp_words;
static int comp_dbg; /* LBP3_60FPS_COMPDBG=1: log every component word lerped (COMPW lines) */
typedef uint64_t (ABI *CompUpdateFn)(uint64_t comp, uint64_t node);
static void ctr_watch_arm(uint64_t addr);
static double ctr_watch_at;
static ABI uint64_t lbp3_comp_update_hook(uint64_t comp, uint64_t node) {
#ifdef _WIN32
    if (ctr_watch_at > 0 && comp && RD64(comp) - (uintptr_t)g == 0x10898a0 && now_ms() >= ctr_watch_at) { ctr_watch_at = -1; ctr_watch_arm(comp + 0x98); }
#endif
    { const int ph = call_phase ? *call_phase : 0; if (ph >= 0 && ph < 3) ++ui_calls[0][ph][ui_node_window != 0]; }
    if (ui_menu && ui_node_window && comp && (comp_dbg == 3 || comp_class_ok(RD64(comp))) && hs_get(comp_hs, comp) < 0) {
        { /* whitelisted classes only (their fields reach +0x1f8: the object spans COMP_BYTES); no VirtualQuery here */
            if (ui_ncomps == ui_comps_cap) {
                const int cap = ui_comps_cap ? ui_comps_cap * 2 : 256;
                UiComp *n = cap <= 8192 ? realloc(ui_comps, (size_t)cap * sizeof(UiComp)) : NULL;
                if (n) { ui_comps = n; ui_comps_cap = cap; }
            }
            if (ui_ncomps < ui_comps_cap) {
                hs_put(comp_hs, comp, ui_ncomps);
                ui_comps[ui_ncomps].comp = comp;
                ui_comps[ui_ncomps].vt = RD64(comp);
                ui_comps[ui_ncomps].mod = 0;
                memcpy(ui_comps[ui_ncomps].prev, (const void *)(uintptr_t)comp, COMP_BYTES);
                ++ui_ncomps;
            }
        }
    }
    return ((CompUpdateFn)(uintptr_t)RD64(RD64(comp) + 0x58))(comp, node);
}
static void ui_comps_rehash(void) { for (int k = 0; k < ui_ncomps; ++k) hs_put(comp_hs, ui_comps[k].comp, k); }
static int comp_float_ok(uint32_t w) { /* zero, or a normal float of magnitude 1e-4 .. 1e6 */
    if (!(w & 0x7fffffffu)) return 1;
    const uint32_t e = (w >> 23) & 0xff;
    return e >= 127 - 14 && e <= 127 + 20;
}
/* Animation floats per component class (guest vtable offsets), from COMPDBG=1 (COMPW lines): 0x10870a0 = button
 * spring (writer 0x6960cf, Verlet x/x_prev), 0x1086ed0 = button transform/highlight state. Anything else is left alone. */
/* lbppc: COMPBOUNDS (LBP3_60FPS_COMPBOUNDS=0 off = the old whitelist). Each class's allocation (operator new size before its
 * constructor): 0x1086ed0 0x140 (0xc15b47, ctor 0x693a60), 0x10870a0 0x280 (0xc165ad), 0x1087b90 0x1e0 (0xc15f7d), 0x1088850 0x140
 * (0xc1807d), 0x10898a0 0x110 (0xc169cd). The 0x1086ed0 list had +0x168..+0x1f8 (COMPDBG saw floats change there): 0x28..0xb8 bytes
 * PAST its 0x140-byte object, i.e. the next heap block, usually the next button component, whose base-class fields there include
 * the draw-item array pointer +0x50 and count +0x58 that 0x632f80 walks (ticket #122: 0x9501c0 read [comp+0x50] + i*0x60 + 0x40 as
 * float data, under the scene draw, right after our blend and before the 0xbc16 restore). A word is only blended inside the object. */
static int comp_bounds = 1;
static uint32_t comp_class_size(uint64_t v) {
    return v == 0x1086ed0 ? 0x140 : v == 0x10870a0 ? 0x280 : v == 0x1087b90 ? 0x1e0 : v == 0x1088850 ? 0x140 : v == 0x10898a0 ? 0x110 : 0;
}
static int comp_field_ok(uint64_t vt, int off) {
    const uint64_t v = vt - (uintptr_t)g;
    if (comp_bounds && (uint32_t)off + 4 > comp_class_size(v)) return 0;
    if (v == 0x10870a0) return (off >= 0x1c0 && off <= 0x1c8) || off == 0xa0 || off == 0xa4;
    if (v == 0x1086ed0) return (off >= 0x90 && off <= 0x98) || (off >= 0x168 && off <= 0x1f8);
    /* F31: Popit menu item behaviour (writer 0x6d7508): +0x98 is a float frame counter (221, 222, ...) stepped once per
     * pass that the draw turns into the highlight / zoom / page tweens: blended, the real frame evaluates the tweens
     * half a step back, the extra frame at the new count */
    if (v == 0x10898a0) return (ui_tween_counter && off == 0x98) || (ui_page_slide && off == 0xc0);
    /* lbp3: F102 COMPCOPY: the power-up wheel's item (class 0x1087b90, also the Popit items) keeps its own copy of the node's
     * animated size (+0xd8/+0xdc = node state +0x8/+0xc) and a fade tween (+0xf4); the gauge (class 0x1088850, the wheel's
     * disc and wedge) the node's open tween (+0xe0 = node state +0x20, -1 -> 0) and three more tweens (+0x130..+0x138).
     * UI60 blends the node states but these copies stayed at the new value: the icon's position (from the node) moved per
     * present while its size stepped per pass, so every extra frame drew a mismatched quad. */
    if (f102_comp && v == 0x1087b90) return off == 0xd8 || off == 0xdc || off == 0xf4;
    if (f102_comp && v == 0x1088850) return off == 0xe0 || (off >= 0x130 && off <= 0x138);
    return 0;
}
/* F31 (UITWEEN): class 0x10898a0 (ctor 0x6d73d0) +0x98 is a per-item frame counter (+1.0 per pass, 0x6d74f0; 0 at
 * construction), +0xc0 a tween (-1 -> 0 in 0.2 steps per pass when the Popit/Customize opens, read by 0x6d759e). Items are destroyed and
 * re-created on selection/page changes; a record whose memory was re-used inside the window by a new item of the same
 * class held the OLD counter as prev (blended far off: the icon zoom stepped back). Blend only a normal step. */
static unsigned ui_comp_skipped;
static int comp_delta_ok(uint64_t vt, int off, float a, float b) {
    if (f102_comp && vt - (uintptr_t)g == 0x1087b90 && (off == 0xd8 || off == 0xdc)) return fabsf(b - a) <= 0.5f * fmaxf(fabsf(a), fabsf(b)); /* lbp3: F102: a new item in re-used memory: as is */
    if (f102_comp && (vt - (uintptr_t)g == 0x1088850 || vt - (uintptr_t)g == 0x1087b90)) return fabsf(b - a) <= 0.6f; /* lbp3: F102: tweens step 0.2 .. 0.4 per pass */
    if (vt - (uintptr_t)g != 0x10898a0) return 1;
    if (off == 0x98) return b - a == 1.0f;
    if (off == 0xc0) return fabsf(b - a) <= 0.25f;
    return 1;
}
static int comp_class_ok(uint64_t vt) {
    const uint64_t v = vt - (uintptr_t)g;
    return v == 0x10870a0 || v == 0x1086ed0 || ((ui_tween_counter || ui_page_slide) && v == 0x10898a0) || (f102_comp && (v == 0x1087b90 || v == 0x1088850)); /* lbp3: F102 */
}
static void ui_comps_mid(int interpolate) {
    ui_comps_mod = 0;
    if (!interpolate) { ui_ncomps = 0; return; }
    for (int k = 0; k < ui_ncomps; ++k) {
        UiComp *e = &ui_comps[k];
        uint32_t *cur = (uint32_t *)(uintptr_t)e->comp;
        e->mod = 0;
        memset(e->lerped, 0, sizeof(e->lerped));
        /* no VirtualQuery here (F30): on the guest heap it took ~60 us per call (~12 ms per pass in the Customize screen); the object was readable when recorded in this window and heap pages stay committed */
        if ((!comp_class_ok(e->vt) && comp_dbg != 3) || RD64(e->comp) != e->vt) continue; /* freed / reused */
        memcpy(e->now, cur, COMP_BYTES);
        for (int w = 0; w < COMP_BYTES / 4; ++w) {
            const uint32_t a = e->prev[w], b = e->now[w];
            if (a == b || !comp_float_ok(a) || !comp_float_ok(b)) continue;
            if (!comp_field_ok(e->vt, w * 4)) { /* COMPDBG=3: candidates outside the whitelist (logged, not blended) */
                if (comp_bounds) { /* lbppc: COMPBOUNDS statistics: what the old whitelist would have written beyond the object */
                    comp_bounds = 0; const int old_ok = comp_field_ok(e->vt, w * 4); comp_bounds = 1;
                    if (old_ok) {
                        ++comp_oob_words;
                        const uint32_t rel = (uint32_t)(w * 4) - comp_class_size(e->vt - (uintptr_t)g); /* offset in the next block if packed */
                        if (rel >= 0x50 && rel < 0x60) ++comp_oob_array;
                    }
                }
                if (comp_dbg == 3 && node_dbg_lines < 300000 && (!f102_dbg || page_dbg_left > 0)) { /* lbp3: F102: only in the PAGEDBG window with F102DBG */
                    float x, y; memcpy(&x, &a, 4); memcpy(&y, &b, 4); ++node_dbg_lines;
                    printf("COMPX p%u c %llx vt %llx +%x %g -> %g\n", pose_pass, (unsigned long long)e->comp, (unsigned long long)(e->vt - (uintptr_t)g), w * 4, x, y);
                }
                continue;
            }
            float fa, fb, m;
            memcpy(&fa, &a, 4); memcpy(&fb, &b, 4);
            if (!(fabsf(fb - fa) < 1e4f)) continue;
            if (!comp_delta_ok(e->vt, w * 4, fa, fb)) { ++ui_comp_skipped; continue; }
            m = fa + (fb - fa) * fe_real_t;
            memcpy(&cur[w], &m, 4);
            e->lerped[w] = 1;
            e->mod = 1;
            ++ui_comp_words;
            if ((comp_dbg == 1 || (comp_dbg == 3 && f102_dbg && page_dbg_left > 0)) && node_dbg_lines < 300000) {
                ++node_dbg_lines;
                printf("COMPW p%u c %llx vt %llx +%x %g -> %g\n", pose_pass, (unsigned long long)e->comp, (unsigned long long)(RD64(e->comp) - (uintptr_t)g), w * 4, fa, fb);
            }
        }
        if (e->mod) { ui_comps_mod = 1; ++ui_comp_mid; }
    }
    if (!ui_comps_mod) ui_ncomps = 0;
}
static void ui_comps_restore(void) {
    for (int k = 0; k < ui_ncomps; ++k) {
        UiComp *e = &ui_comps[k];
        if (!e->mod) continue;
        if (RD64(e->comp) != e->vt) continue; /* freed meanwhile: leave the memory alone */
        uint32_t *cur = (uint32_t *)(uintptr_t)e->comp;
        for (int w = 0; w < COMP_BYTES / 4; ++w) {
            if (!e->lerped[w]) continue;
            float fa, fb, m;
            memcpy(&fa, &e->prev[w], 4); memcpy(&fb, &e->now[w], 4);
            m = fa + (fb - fa) * fe_real_t;
            if (!memcmp(&cur[w], &m, 4)) { cur[w] = e->now[w]; if (dj_on) dj_word((float *)&cur[w], fa, fb, e->comp, e->vt); }
        }
    }
    ui_ncomps = 0;
    ui_comps_mod = 0;
}
/* lbppc: UISCRIPT (LBP3_60FPS_UISCRIPT=0 off). The Pod computer's pages are drawn by a game script: its update function (0x6d81f0, called
 * once per pass by the frontend update at 0x53ef64) steps where every card, title, badge and arrow is, its draw function (0x6d8250, called
 * by every frame, also the extra ones) reads those places. So on the Community page the row of cards slid, came up and sank on real frames
 * only: 30 fps at any frame rate. Everything the update function stores in the scripts' own variables goes through one function of the
 * script interpreter (0x3d6ea0: instance, type, offset, source; calls 0x3cfe1b and 0x3cfeeb), which knows the type. During the update the
 * number, vector and matrix variables are noted with their value from before the first store; after the frontend update they are set to
 * lerp(before, after, fe_real_t) for the real frame, put back at 0xbc16 as every other UI60 value, and the extra frames of the next pass
 * walk the same segment through the delay journal. The scripts' next update always starts from the game's own values.
 * Shown as is: a variable of an instance that was not there in the last pass (a card just made), and a vector that jumps further than
 * ui_script_cut (a card that leaves on one side is used again on the other side; cards are 600 units apart). */
enum { UI_SCRIPT_CALL = 0x53ef64, G_UI_SCRIPT_UPDATE = 0x6d81f0, SCRIPT_STORE_CALL_A = 0x3cfe1b, SCRIPT_STORE_CALL_B = 0x3cfeeb, G_SCRIPT_STORE = 0x3d6ea0,
       SCRIPT_F32 = 4, SCRIPT_V4 = 5, SCRIPT_M44 = 6, UI_SCRIPT_MAX = 8192 };
typedef struct { uint64_t inst, data; uint32_t off; int n, mod; float prev[16], now[16]; } UiScriptVar;
static UiScriptVar *ui_svars; static int ui_nsvars, ui_script = 1; static __thread int ui_script_window; /* scripts also run on other threads */
static HSlot svar_hs[HS_SIZE]; static uint32_t svar_gen = 1;
static uint64_t sinst_key[2][1024]; static uint32_t sinst_gen[2][1024], sinst_now = 2; /* instances the last updates stored to: [pass & 1] */
static float ui_script_cut = 400.0f; static unsigned ui_script_blends, ui_script_jumps, ui_script_kept;
static void sinst_add(uint64_t data) {
    const int t = sinst_now & 1; uint32_t h = (uint32_t)((data >> 4) * 2654435761u) >> 22;
    for (int k = 0; k < 1024; ++k, h = (h + 1) & 1023)
        if (sinst_gen[t][h] != sinst_now || sinst_key[t][h] == data) { sinst_gen[t][h] = sinst_now; sinst_key[t][h] = data; return; }
}
static int sinst_was(uint64_t data) { /* the update of the last pass stored to it too */
    const int t = (sinst_now - 1) & 1; uint32_t h = (uint32_t)((data >> 4) * 2654435761u) >> 22;
    for (int k = 0; k < 1024 && sinst_gen[t][h] == sinst_now - 1; ++k, h = (h + 1) & 1023) if (sinst_key[t][h] == data) return 1;
    return 0;
}
static int svar_find(uint64_t a, int add) { /* index of the variable at a, or -1 (add >= 0: it gets that index) */
    uint32_t h = (uint32_t)((a >> 2) * 2654435761u) & (HS_SIZE - 1);
    for (int n = 0; n < HS_SIZE && svar_hs[h].gen == svar_gen; ++n, h = (h + 1) & (HS_SIZE - 1)) if (svar_hs[h].key == a) return svar_hs[h].idx;
    if (add >= 0) { svar_hs[h].key = a; svar_hs[h].gen = svar_gen; svar_hs[h].idx = add; }
    return -1;
}
static ABI uint64_t lbp3_script_store_hook(uint64_t inst, uint32_t type, uint32_t off, uint64_t src) {
    if (ui_script_window && type >= SCRIPT_F32 && type <= SCRIPT_M44) {
        const int n = type == SCRIPT_F32 ? 1 : type == SCRIPT_V4 ? 4 : 16;
        const uint64_t data = RD64(inst + 0x10);
        if (data && (uint64_t)off + 4u * (unsigned)n <= RD32(inst + 0x18)) {
            sinst_add(data);
            if (memcmp((const void *)(uintptr_t)(data + off), (const void *)(uintptr_t)src, 4u * (size_t)n) && ui_nsvars < UI_SCRIPT_MAX && svar_find(data + off, ui_nsvars) < 0) {
                UiScriptVar *e = &ui_svars[ui_nsvars++];
                e->inst = inst; e->data = data; e->off = off; e->n = n; e->mod = 0;
                memcpy(e->prev, (const void *)(uintptr_t)(data + off), 4u * (size_t)n);
            }
        }
    }
    return ((uint64_t (ABI *)(uint64_t, uint32_t, uint32_t, uint64_t))GADDR(G_SCRIPT_STORE))(inst, type, off, src);
}
/* lbppc: UISWAY (LBP3_60FPS_UISWAY=0 off). The scripts of the frontend's things run in the same frontend update. One of them holds the
 * hand-held sway of the Pod computer's view: it places the garden (FEOBJ shows that on the segment) and keeps the sway in its variables,
 * and the draw functions of the pages (friends, profile, playlists, level details) take the sway off again. With the new sway against the
 * garden on the segment the page and the planet stood up to a pixel off in the real frame and came back over the extra frames, 30 times a
 * second. So the variables are noted from the start of the frontend update, not only while the page's own update function runs. */
static int ui_sway = 1;
static void ui_script_begin(void) { /* the frontend update starts */
    ui_nsvars = 0; ++svar_gen; ++sinst_now;
    ui_script_window = ui_sway && ui_script && ui60 && !ui_script_mod;
}
static void ui_script_end(void) { ui_script_window = 0; }
static ABI void lbp3_ui_script_hook(uint64_t ui, uint32_t flag) {
    const int before = ui_script_window;
    ui_script_window = ui_script && ui60 && ui_node_window && !ui_script_mod;
    ((void (ABI *)(uint64_t, uint32_t))GADDR(G_UI_SCRIPT_UPDATE))(ui, flag);
    ui_script_window = before;
}
static void ui_script_drop(void) { ui_nsvars = 0; ui_script_mod = ui_script_window = 0; sinst_now += 2; }
static int ui_script_glides(const UiScriptVar *e) {
    float d = 0;
    for (int k = 0; k < e->n; ++k) if (!(fabsf(e->prev[k]) < 1e6f) || !(fabsf(e->now[k]) < 1e6f)) return 0;
    if (e->n == 1) { d = fabsf(e->now[0] - e->prev[0]); return d < ui_script_cut && fabsf(d - 6.2831853f) > 0.35f; } /* not an angle that starts over */
    const int at = e->n == 16 ? 12 : 0;
    for (int k = at; k < at + 3; ++k) d += (e->now[k] - e->prev[k]) * (e->now[k] - e->prev[k]);
    return d < ui_script_cut * ui_script_cut;
}
static void ui_script_mid(int interpolate) {
    ui_script_mod = 0;
    if (!interpolate) { ui_nsvars = 0; return; }
    for (int i = 0; i < ui_nsvars; ++i) {
        UiScriptVar *e = &ui_svars[i];
        if (RD64(e->inst + 0x10) != e->data) continue; /* gone or used again since */
        float *cur = (float *)(uintptr_t)(e->data + e->off);
        memcpy(e->now, cur, 4u * (size_t)e->n);
        if (!memcmp(e->now, e->prev, 4u * (size_t)e->n)) continue;
        if (!sinst_was(e->data) || !ui_script_glides(e)) { ++ui_script_jumps; continue; }
        for (int k = 0; k < e->n; ++k) cur[k] = e->prev[k] + (e->now[k] - e->prev[k]) * fe_real_t;
        e->mod = 1; ui_script_mod = 1; ++ui_script_blends;
    }
}
static void ui_script_restore(void) {
    for (int i = 0; i < ui_nsvars; ++i) {
        const UiScriptVar *e = &ui_svars[i];
        if (!e->mod || RD64(e->inst + 0x10) != e->data) continue;
        float *cur = (float *)(uintptr_t)(e->data + e->off);
        for (int k = 0; k < e->n; ++k) {
            const float mid = e->prev[k] + (e->now[k] - e->prev[k]) * fe_real_t;
            if (memcmp(&cur[k], &mid, 4)) { ++ui_script_kept; continue; } /* the draw function stored to it: that wins */
            cur[k] = e->now[k];
            if (dj_on) dj_word(&cur[k], e->prev[k], e->now[k], e->inst + 0x10, e->data);
        }
    }
    ui_nsvars = 0; ui_script_mod = 0;
}
/* UISPRING (F31; LBP3_60FPS_UISPRING=0/1, default 0 = work in progress). Scrolling inside the Popit menus (the cursor
 * highlight, item zoom, page slides) is driven by the gooey spring primitive 0x632a40(state, velocity, target, params)
 * (state +0x00 vec4 spring via 0x6328b0, +0x10 vec4 lerp, +0x20 rate-limited, +0x24 clamped approach; 15 callers: the
 * node animation 0x635c40 and many component behaviours, e.g. 0x958ccb), stepped once per pass in #9 (Popit) or the
 * frontend update. Only the node path (0x638b17) and two component classes were on the UI60 scheme, so the menus'
 * own motion stayed at 30. The entry of 0x632a40 jumps to lbp3_spring_state_hook (the first three instructions,
 * 14 bytes without RIP-relative operands, run from a trampoline). Inside the window each state keeps its 10 floats from
 * before its first step and the values after its last step; after the window the real frame draws lerp(prev, post,
 * fe_real_t), restored at 0xbc16. Freed/reused guard: a state is blended only if its memory still holds exactly the
 * values the step wrote (post), and restored only if it still holds the blend. */
enum { G_SPRING_PRIM = 0x632a40, SPRING_PRIM_COPY = 14, SPS_MAX = 8192 };
typedef struct { uint64_t st; float prev[10], post[10]; uint8_t lerped; uint16_t mask; } UiSps;
static UiSps *ui_sps;
static HSlot sps_hs[HS_SIZE];
static unsigned ui_sps_mid_count;
static unsigned char *spring_prim_tramp;
typedef void (ABI *SpringPrimFn)(uint64_t st, uint64_t vel, uint64_t target, uint64_t params);
static unsigned sps_calls[3][2];
static ABI void lbp3_spring_state_hook(uint64_t st, uint64_t vel, uint64_t target, uint64_t params) {
    int k = -1;
    { const int ph = call_phase ? *call_phase : 0; if (ph >= 0 && ph < 3) ++sps_calls[ph][ui_node_window != 0]; }
    if (ui_spring_states && ui_node_window && st) {
        k = hs_get(sps_hs, st);
        if (k < 0 && ui_nsps < SPS_MAX) {
            k = ui_nsps++;
            hs_put(sps_hs, st, k);
            ui_sps[k].st = st;
            ui_sps[k].lerped = 0;
            memcpy(ui_sps[k].prev, (const void *)(uintptr_t)st, sizeof(ui_sps[k].prev));
        }
    }
    ((SpringPrimFn)(uintptr_t)spring_prim_tramp)(st, vel, target, params);
    if (k >= 0) memcpy(ui_sps[k].post, (const void *)(uintptr_t)st, sizeof(ui_sps[k].post));
}
static void ui_sps_mid(int interpolate) {
    ui_sps_mod = 0;
    if (!interpolate) { ui_nsps = 0; return; }
    for (int k = 0; k < ui_nsps; ++k) {
        UiSps *e = &ui_sps[k];
        e->lerped = 0;
        float *cur = (float *)(uintptr_t)e->st;
        if (comp_dbg == 5 && node_dbg_lines < 40000) { int d = 0, m = 0; for (int w = 0; w < 10; ++w) { d += memcmp(&cur[w], &e->post[w], 4) != 0; m += memcmp(&e->prev[w], &e->post[w], 4) != 0; }
            (void)d; if (m) { ++node_dbg_lines; printf("SPS %llx", (unsigned long long)e->st);
                     for (int w = 0; w < 10; ++w) if (memcmp(&e->prev[w], &e->post[w], 4) || memcmp(&cur[w], &e->post[w], 4)) printf(" w%d %g>%g cur %g", w, e->prev[w], e->post[w], cur[w]);
                     printf("%c", 10); } }
        /* freed/reused guard: at least 8 of the 10 words still hold what the step wrote (callers adjust +0x20/+0x24
         * after the step); only those words are blended (mask in lerped bits 1..10) */
        int same = 0;
        for (int w = 0; w < 10; ++w) same += !memcmp(&cur[w], &e->post[w], 4);
        if (same < 8 || !memcmp(e->prev, e->post, sizeof(e->post))) continue;
        unsigned mask = 0;
        for (int w = 0; w < 10; ++w) {
            if (memcmp(&cur[w], &e->post[w], 4) || !isfinite(e->prev[w]) || !isfinite(e->post[w]) || !(fabsf(e->post[w] - e->prev[w]) < 1e5f)) continue;
            cur[w] = e->prev[w] + (e->post[w] - e->prev[w]) * fe_real_t;
            mask |= 1u << w;
        }
        if (!mask) continue;
        e->mask = (uint16_t)mask;
        e->lerped = 1;
        ui_sps_mod = 1;
        ++ui_sps_mid_count;
    }
    if (!ui_sps_mod) ui_nsps = 0;
}
static void ui_sps_restore(void) {
    for (int k = 0; k < ui_nsps; ++k) {
        UiSps *e = &ui_sps[k];
        if (!e->lerped) continue;
        float *cur = (float *)(uintptr_t)e->st;
        int same = 1;
        for (int w = 0; w < 10 && same; ++w)
            if (e->mask & (1u << w)) { const float m = e->prev[w] + (e->post[w] - e->prev[w]) * fe_real_t; same = !memcmp(&cur[w], &m, 4); }
        if (same) for (int w = 0; w < 10; ++w) if (e->mask & (1u << w)) { cur[w] = e->post[w]; if (dj_on) dj_word(&cur[w], e->prev[w], e->post[w], 0, 0); }
        e->lerped = 0;
    }
    ui_nsps = 0;
    ui_sps_mod = 0;
}
/* UIHOLD=2 (F28; default in modes 21-23, UIHOLD=1 = F19 hold as before). The HUD/Popit springs (D_UI_SPRINGS, 0xa6c
 * bytes) are stepped AND drawn by 0x519380 (call at 0x3f2e from RenderPostCompUI 0x3ef0, in #12; one Verlet step
 * x' = x + (t-x)k1 + (x-xp)k2 per draw, then the prompt/Popit-spring draws 0x4cab10, 0x528bf0..).
 * F19 (UIHOLD=1) stepped them in the extra frame and put them back: extra and real frame both drew s(n+1), half a pass
 * ahead of the parts on the UI60 scheme (extra = last state, real = fe_real_t blend) -> the Popit expansion wobbled
 * (Seth's A/B on 3517ee4). 33f1894 skipped the call in the extra frame: no wobble, but the prompt ("Close Popit") was
 * not drawn in any extra frame (flashing) and the real-frame blend came after the draw (30 fps).
 * Now: the real frame steps and draws as the game does (one step per pass) and keeps the state before its step,
 * s(n-1). The extra frame of the next pass draws from the input lerp(s(n-1), s(n), fe_real_t) (float words only):
 * the step is linear, so it draws about lerp(s(n), s(n+1), fe_real_t) with this pass's targets, i.e. half a step
 * ahead of the last real frame, and the block is put back right after the call (F19's restore after #12 too), so
 * nothing advances twice. Springs and the UI60 parts then keep a constant offset (no back-and-forth) and the springs
 * move on every present. Counters/flags (denormals) and request ints keep s(n). */
enum { SPRING_CALL = 0x3f2e, G_SPRING_STEP = 0x519380 };
static uint32_t spring_prev[UI_SPRINGS_SIZE / 4], spring_save[UI_SPRINGS_SIZE / 4];
static unsigned spring_pass, spring_steps[3], spring_blends;
static int spring_valid;
typedef void (ABI *VoidFn)(void);
static ABI void lbp3_spring_hook(void) {
    const int ph = call_phase ? *call_phase : 0;
    if (ph >= 0 && ph < 3) ++spring_steps[ph];
    uint32_t *cur = (uint32_t *)(uintptr_t)(g + D_UI_SPRINGS);
    if (!ui_spring_blend || ph == 0) { ((VoidFn)GADDR(G_SPRING_STEP))(); return; }
    if (ph == 2) { /* real frame: as the game; keep the state before the step for the next extra frame */
        memcpy(spring_prev, cur, UI_SPRINGS_SIZE);
        spring_pass = pose_pass;
        spring_valid = 1;
        f112_keep_pass = moon_pass_no; /* lbp3: F112 PROMPTKEEP */
        /* lbp3: F94 round 3: the stamp (counter + 3) is set before the extra frames: with 3 or more presents per pass the real frame's own step saw it expired, so the prompts'
         * target stayed 0 (Close Popit, Previous View, Set Camera gone in real frames, a stub in the extras, 30 Hz): the same fold as the extras' below, for this call only. */
        { const uint32_t rf = (f112_sh & 8) ? 0u : vr_real_fold;
        RD32(GADDR(D_RENDER_COUNTER)) -= rf;
        ((VoidFn)GADDR(G_SPRING_STEP))();
        RD32(GADDR(D_RENDER_COUNTER)) += rf; }
        return;
    }
    /* extra frame */
    memcpy(spring_save, cur, UI_SPRINGS_SIZE);
    if (spring_valid && spring_pass + 1 == pose_pass && !(f112_sh & 1)) {
        int n = 0;
        for (int w = 0; w < UI_SPRINGS_SIZE / 4; ++w) {
            const uint32_t a = spring_prev[w], b = spring_save[w];
            if (a == b || !comp_float_ok(a) || !comp_float_ok(b)) continue;
            float fa, fb, m;
            memcpy(&fa, &a, 4); memcpy(&fb, &b, 4);
            if (!(fabsf(fb - fa) < 1e4f)) continue;
            m = fa + (fb - fa) * extra_t; /* lbp3: F94: k/N of the step */
            memcpy(&cur[w], &m, 4);
            ++n;
        }
        if (n) ++spring_blends;
    }
    /* lbp3: F112 PROMPTKEEP (LBP3_F112_PROMPTKEEP=0 off). Prompt slots are 0x38 bytes in this block; the logic's setters (0x519130 and the like, in the
     * per-pass call #9 for the paint tool's bar: Scatter Tool / Choose Colour / Choose Brush / Colour Picker) set +0x34 = 1 ("requested this pass") and the
     * real frame's step consumes it. The extra frames start from the block after that step (+0x34 = 0), so a prompt kept alive only by the request (not
     * by a stamp) was drawn in the real frame only: the bar flashed at 30 Hz / collapsed into one pill (also at 60 fixed, runs h60-h63; adding #9 to the
     * extra pass made it steady). The extra frame's input gets the real frame's request flags back (from the state before its step); the block is put
     * back after the call as before, so nothing is consumed twice. */
    if (f112_keep && spring_valid && f112_keep_pass + 1 == moon_pass_no && !(f112_sh & 16)) {
        for (int k = 0; k + 0x38 <= UI_SPRINGS_SIZE - 0x24; k += 0x38) {
            const int32_t pv = (int32_t)spring_prev[(k + 0x34) / 4], cv = (int32_t)cur[(k + 0x34) / 4];
            if (pv > 0 && pv < 16 && cv <= 0) { cur[(k + 0x34) / 4] = (uint32_t)pv; ++f112_keep_n; }
        }
    }
    /* lbp3: F94: this step keeps a prompt on while its stamp (counter + 3 at the logic, once per pass) is above the counter (0x5192e4, 0x519563): from the third extra frame the
     * button prompt bars vanished (Close Popit, Previous View, Set Camera: a 30 Hz flash, measured at N = 4 and 5). For this call only the counter stays at the second extra's. */
    { const uint32_t fold = vr_on && extra_k >= 3 && !(f112_sh & 2) ? (uint32_t)extra_k - 2u : 0u;
      RD32(GADDR(D_RENDER_COUNTER)) -= fold;
      ((VoidFn)GADDR(G_SPRING_STEP))();
      RD32(GADDR(D_RENDER_COUNTER)) += fold; }
    if (!(f112_sh & 4)) memcpy(cur, spring_save, UI_SPRINGS_SIZE); /* nothing advances in the extra frame */
}
static void springs_restore(void) { spring_mod = 0; }
/* UICURSOR (F31; LBP3_60FPS_UICURSOR=0/1, default 1 with UIMENU). Moving the cursor inside Popit menus (and
 * between pages) was 30 fps although the extra frame runs the whole Popit draw (0x42a6 -> 0x6e6580 -> .. 0x6539d0 ->
 * 0x654910 per node, counted 1/1 per extra/real pass with _CALLS): the highlight box is not a node, component or spring
 * but a gooey CURSOR, one entry per gooey in the global map 0x13aff70 (tree node + 0x30 = cursor C, from
 * 0xc12930(map, gooey+0x1b0)):
 *   C+0x000 "from" rect (0x90 bytes) and C+0x090 "to" rect, both rewritten during every draw from the drawn rect of the
 *           from/to node (0x6549f8 -> 0x678ad0, 0x654c3f -> 0x678b50);
 *   C+0x1b0 from record {id, node, ..} (24 bytes), C+0x1c8 to record, C+0x1e0 t (float), C+0x1e4 frame stamp;
 *   0x678ef0 (set target, gooey update): new target -> from record = old to record, to = new, t = 0;
 *   0x679340 (cursor step, from the UI manager update 0x52d720 at 0x52d741, once per pass): per cursor
 *           0x678c10(C, C+0x120) (eased lerp of from/to by t), t = min(t + 0.25, 1), t >= 0.99 -> from = to;
 *   the highlight draw 0x654160 calls 0x678c10(C, local) itself, i.e. it draws ease(t) between the rects.
 * t advances once per pass, so the extra frame drew the same t as the last real frame. The call at 0x6793d9 (the step's
 * 0x678c10) goes to lbp3_cursor_step_hook, which keeps C's t, from record and from rect from before the step (first
 * time per window). After the window the real frame draws t at lerp(t_prev, t_new, fe_real_t) (t_prev = 0 when the to
 * record changed: a new target restarts at 0), with the previous from record/rect when the step completed the move
 * (from = to); put back at 0xbc16 where our values are still there. Cursors are checked against the live map (freed
 * guard). The extra frame of the next pass draws t_new: the cursor moves on every present. */
enum { CURSOR_CALL = 0x6793d9, G_CURSOR_EASE = 0x678c10, D_CURSOR_MAP = 0x13aff70, CUR_MAX = 64 };
typedef struct { uint64_t c; float t_prev, t_new, t_mid, t0_shown; uint8_t from_prev[0x90], rec_prev[24], from_new[0x90], rec_new[24], to_prev[24]; int from_set, mod; } UiCur;
static UiCur ui_curs[CUR_MAX];
static unsigned ui_cur_steps[3][2], ui_cur_blends;
static int cur_dbg;
static ABI void lbp3_cursor_step_hook(uint64_t c, uint64_t out) {
    { const int ph = call_phase ? *call_phase : 0; if (ph >= 0 && ph < 3) ++ui_cur_steps[ph][ui_node_window != 0]; }
    if (ui_cursor && ui_node_window && c) {
        int k = 0;
        while (k < ui_ncur && ui_curs[k].c != c) ++k;
        if (k == ui_ncur && ui_ncur < CUR_MAX) {
            UiCur *e = &ui_curs[ui_ncur++];
            e->c = c; e->mod = 0; e->from_set = 0;
            memcpy(&e->t_prev, (const void *)(uintptr_t)(c + 0x1e0), 4);
            memcpy(e->from_prev, (const void *)(uintptr_t)c, 0x90);
            memcpy(e->rec_prev, (const void *)(uintptr_t)(c + 0x1b0), 24);
            memcpy(e->to_prev, (const void *)(uintptr_t)(c + 0x1c8), 24);
        }
    }
    ((void (ABI *)(uint64_t, uint64_t))GADDR(G_CURSOR_EASE))(c, out);
}
/* lbp3: F100: the cursor's set target 0x678ef0(C, rec) (only caller 0x650cd6, the gooey's per-pass cursor call 0x650bb0). LBP3_60FPS_F100DBG=1: F100S lines
 * per call (phase, extra index, counters, C, the record in and C's records/t/stamp before and after). */
enum { CURSOR_SET_CALL = 0x650cd6, G_CURSOR_SET = 0x678ef0 };
static int f100_dbg; static unsigned f100_dbg_lines;
static ABI void lbp3_cursor_set_hook(uint64_t c, uint64_t rec) {
    float t0 = 0.0f; uint32_t st0 = 0, to0 = 0, fr0 = 0; uint64_t ton0 = 0;
    if (f100_dbg && c) { memcpy(&t0, (const void *)(uintptr_t)(c + 0x1e0), 4); st0 = RD32(c + 0x1e4); to0 = RD32(c + 0x1c8); ton0 = RD64(c + 0x1d0); fr0 = RD32(c + 0x1b0); }
    ((void (ABI *)(uint64_t, uint64_t))GADDR(G_CURSOR_SET))(c, rec);
    if (f100_dbg && c && f100_dbg_lines < 400000) {
        ++f100_dbg_lines;
        float t1; memcpy(&t1, (const void *)(uintptr_t)(c + 0x1e0), 4);
        printf("F100S %.1f ph%d k %d/%d ctr %u mir %u c %llx rec %u %llx | to %u %llx from %u t %.3f st %u -> to %u %llx from %u t %.3f st %u\n", now_ms(), call_phase ? *call_phase : -1,
               in_extra_frame ? extra_k : 0, pass_n, RD32(GADDR(0x1202b54)), mirror ? *mirror : 0, (unsigned long long)c, RD32(rec), (unsigned long long)RD64(rec + 8),
               to0, (unsigned long long)ton0, fr0, (double)t0, st0, RD32(c + 0x1c8), (unsigned long long)RD64(c + 0x1d0), RD32(c + 0x1b0), (double)t1, RD32(c + 0x1e4));
    }
}
static int cursor_live(uint64_t c) { /* C = tree node + 0x30 of the map at 0x13aff70 (left +0, parent +8, right +0x10, isnil +0x19) */
    const uint64_t head = RD64(GADDR(D_CURSOR_MAP) + 8);
    if (!head) return 0;
    uint64_t n = RD64(head);
    for (int guard = 0; n && n != head && guard < 4096; ++guard) {
        if (n + 0x30 == c) return 1;
        const uint64_t r = RD64(n + 0x10);
        if (!*(volatile uint8_t *)(uintptr_t)(r + 0x19)) {
            n = r;
            while (!*(volatile uint8_t *)(uintptr_t)(RD64(n) + 0x19)) n = RD64(n);
        } else {
            uint64_t p = RD64(n + 8);
            while (!*(volatile uint8_t *)(uintptr_t)(p + 0x19) && n == RD64(p + 0x10)) { n = p; p = RD64(p + 8); }
            n = p;
        }
    }
    return 0;
}
static void ui_cur_mid(int interpolate) {
    ui_cur_mod = 0;
    if (!interpolate) { ui_ncur = 0; return; }
    for (int k = 0; k < ui_ncur; ++k) {
        UiCur *e = &ui_curs[k];
        e->mod = 0;
        if (!cursor_live(e->c)) continue;
        float *t = (float *)(uintptr_t)(e->c + 0x1e0);
        e->t_new = *t;
        const int retarget = memcmp(e->to_prev, (const void *)(uintptr_t)(e->c + 0x1c8), 24) != 0;
        const float t0 = retarget ? 0.0f : e->t_prev;
        if (!isfinite(t0) || !isfinite(e->t_new) || t0 < 0.0f || e->t_new > 1.0f || e->t_new < t0 || t0 == e->t_new) continue;
        e->t_mid = t0 + (e->t_new - t0) * fe_real_t;
        e->t0_shown = t0; /* lbp3: F94 */
        e->from_set = !retarget && memcmp(e->rec_prev, (const void *)(uintptr_t)(e->c + 0x1b0), 24) != 0; /* the step completed the move */
        if (e->from_set) {
            memcpy(e->from_new, (const void *)(uintptr_t)e->c, 0x90);
            memcpy(e->rec_new, (const void *)(uintptr_t)(e->c + 0x1b0), 24);
            memcpy((void *)(uintptr_t)e->c, e->from_prev, 0x90);
            memcpy((void *)(uintptr_t)(e->c + 0x1b0), e->rec_prev, 24);
        }
        if (cur_dbg && node_dbg_lines < 300000) {
            ++node_dbg_lines;
            printf("UICUR %.1f c %llx t %.3f -> %.3f real %.3f retarget %d from_set %d\n", now_ms(), (unsigned long long)e->c, t0, e->t_new, e->t_mid,
                   retarget, e->from_set);
        }
        *t = e->t_mid;
        e->mod = 1;
        ui_cur_mod = 1;
        ++ui_cur_blends;
    }
    if (!ui_cur_mod) ui_ncur = 0;
}
/* lbp3: F94: the step that completed a cursor move set from = to, so the real frame drew it with the old from rect; the extra frames of the next pass do the
 * same up to delay_t (the same fields as the real frame's restore, same guards), else that move's last step jumps at once. */
typedef struct { uint64_t c; float t0, t1, t_shown; uint8_t from_prev[0x90], rec_prev[24], from_new[0x90], rec_new[24]; int on; } UiCurCarry;
static UiCurCarry ui_carry[CUR_MAX];
static void f94_cursor_apply(void) {
    for (int k = 0; k < ui_ncarry; ++k) {
        UiCurCarry *e = &ui_carry[k];
        e->on = 0;
        if (!cursor_live(e->c)) continue;
        float *t = (float *)(uintptr_t)(e->c + 0x1e0);
        if (memcmp(t, &e->t1, 4) || memcmp((const void *)(uintptr_t)e->c, e->from_new, 0x90) || memcmp((const void *)(uintptr_t)(e->c + 0x1b0), e->rec_new, 24)) continue;
        e->t_shown = e->t0 + (e->t1 - e->t0) * delay_t;
        memcpy((void *)(uintptr_t)e->c, e->from_prev, 0x90);
        memcpy((void *)(uintptr_t)(e->c + 0x1b0), e->rec_prev, 24);
        *t = e->t_shown;
        e->on = 1;
    }
}
static void f94_cursor_restore(void) {
    for (int k = 0; k < ui_ncarry; ++k) {
        UiCurCarry *e = &ui_carry[k];
        if (!e->on) continue;
        e->on = 0;
        if (!cursor_live(e->c)) continue;
        float *t = (float *)(uintptr_t)(e->c + 0x1e0);
        if (memcmp(t, &e->t_shown, 4)) continue;
        *t = e->t1;
        if (!memcmp((const void *)(uintptr_t)(e->c + 0x1b0), e->rec_prev, 24)) {
            memcpy((void *)(uintptr_t)e->c, e->from_new, 0x90);
            memcpy((void *)(uintptr_t)(e->c + 0x1b0), e->rec_new, 24);
        }
    }
}
static void ui_cur_restore(void) {
    ui_ncarry = 0; /* lbp3: F94: this pass's completed moves, for the next pass's extra frames */
    for (int k = 0; k < ui_ncur; ++k) {
        UiCur *e = &ui_curs[k];
        if (!e->mod || !cursor_live(e->c)) continue;
        float *t = (float *)(uintptr_t)(e->c + 0x1e0);
        e->mod = 0;
        if (memcmp(t, &e->t_mid, 4)) continue; /* the game wrote it meanwhile */
        *t = e->t_new;
        if (dj_on && !e->from_set) dj_word(t, e->t0_shown, e->t_new, 0, 0); /* lbp3: F94 (a completed move: the from rect is the game's again, shown at its end) */
        if (e->from_set && !memcmp((const void *)(uintptr_t)(e->c + 0x1b0), e->rec_prev, 24)) {
            memcpy((void *)(uintptr_t)e->c, e->from_new, 0x90);
            memcpy((void *)(uintptr_t)(e->c + 0x1b0), e->rec_new, 24);
            if (dj_on && ui_ncarry < CUR_MAX) { /* lbp3: F94 */
                UiCurCarry *q = &ui_carry[ui_ncarry++];
                q->c = e->c; q->t0 = e->t0_shown; q->t1 = e->t_new; q->on = 0;
                memcpy(q->from_prev, e->from_prev, 0x90); memcpy(q->rec_prev, e->rec_prev, 24);
                memcpy(q->from_new, e->from_new, 0x90); memcpy(q->rec_new, e->rec_new, 24);
            }
        }
    }
    ui_ncur = 0;
    ui_cur_mod = 0;
}
/* TRAIL (F67; LBP3_60FPS_TRAIL=0/1, default 1 with UICURSOR). The gooey cursor highlight (Pod computer Home buttons,
 * Popit menus) is drawn by 0x654160 as a head plus a TRAIL of 8 copies (loop 0x654320..0x654555, s = i * [0xe9b1bc])
 * lerped between a tail rect A = 0x679220(C) = copy of C+0x120 (0x90 bytes, written only by the once-per-pass cursor step
 * 0x679340: 0x678c10(C, C+0x120) = ease(t) before t += 0.25) and the head B = 0x678c10(C) at draw time (from/to rects
 * rewritten per draw from the nodes' drawn rects). At 30 fps the tail is the head of the previous frame (33 ms ago);
 * with the extra frame the tail moved only once per pass (head at 60, tail at 30: the trail's end stepped at 30 Hz,
 * well visible during the Square zoom into the Pod computer where the to-node rect moves every present).
 * Fix (draw-time only, no game state written): the draw's calls 0x654238 (tail copy into its local) and 0x65424e (head)
 * go to lbp3_trail_tail_hook / lbp3_trail_head_hook. Each drawn head is recorded per cursor with the GPU frame counter
 * 0x1202b54 (one tick per present) and the phase; when the previous two presents were drawn in alternating extra/real
 * phases, the local tail of this draw is replaced by the head drawn two presents (= one 30 Hz step) ago: float fields
 * +0x00..+0x77 and +0x80..+0x8f (+0x78 = record pointer, left). Otherwise (single-present passes, 60 fps off, first
 * draw, other cursor) the game's tail is drawn as is. Guard: a recorded head farther from this head than 3x the
 * game's own tail + 64 px (a snap / new target far away) is not used. */
enum { TRAIL_TAIL_CALL = 0x654238, TRAIL_HEAD_CALL = 0x65424e, G_CURSOR_TAIL = 0x679220, D_GPU_FRAME = 0x1202b54, TRAIL_MAX = 16, TRAIL_HIST = FR_N_MAX + 6 }; /* lbp3: F119: one pass back at up to 34 presents per pass (was 8) */
typedef struct { uint64_t c; uint32_t ctr[TRAIL_HIST]; uint8_t ph[TRAIL_HIST]; float tm[TRAIL_HIST]; float head[TRAIL_HIST][0x90 / 4]; int n; } TrailRec;
static TrailRec trail_recs[TRAIL_MAX];
static int ui_trail, trail_dbg, trail_dbg_lines;
static uint64_t trail_c, trail_out; /* pending tail of the current draw */
static float trail_game_tail[0x90 / 4];
static unsigned trail_draws[3], trail_used, trail_guarded;
static float trail_dist(const float *a, const float *b) { /* rect corners +0x40 / +0x50 (x, y) */
    const float d0 = fabsf(a[0x40 / 4] - b[0x40 / 4]) + fabsf(a[0x44 / 4] - b[0x44 / 4]), d1 = fabsf(a[0x50 / 4] - b[0x50 / 4]) + fabsf(a[0x54 / 4] - b[0x54 / 4]);
    return d0 > d1 ? d0 : d1;
}
static ABI void lbp3_trail_tail_hook(uint64_t c, uint64_t out) {
    ((void (ABI *)(uint64_t, uint64_t))GADDR(G_CURSOR_TAIL))(c, out);
    trail_c = c; trail_out = out;
    memcpy(trail_game_tail, (const void *)(uintptr_t)out, 0x90);
}
static ABI void lbp3_trail_head_hook(uint64_t c, uint64_t out) {
    ((void (ABI *)(uint64_t, uint64_t))GADDR(G_CURSOR_EASE))(c, out);
    const int ph = call_phase ? *call_phase : 0;
    if (ph >= 0 && ph < 3) ++trail_draws[ph];
    if (!ui_trail || !c || c != trail_c || !trail_out) { trail_c = 0; trail_out = 0; return; }
    const uint32_t ctr = *(volatile uint32_t *)GADDR(D_GPU_FRAME);
    const float *head = (const float *)(uintptr_t)out;
    int k = 0;
    while (k < TRAIL_MAX && trail_recs[k].c != c) ++k;
    if (k == TRAIL_MAX) { /* new cursor: take the oldest slot */
        k = 0;
        for (int j = 1; j < TRAIL_MAX; ++j) if (!trail_recs[j].c || (trail_recs[k].c && trail_recs[j].ctr[0] < trail_recs[k].ctr[0])) k = j;
        memset(&trail_recs[k], 0, sizeof(trail_recs[k]));
        trail_recs[k].c = c;
    }
    TrailRec *r = &trail_recs[k];
    /* r->ctr[0] = newest. Use the head of present ctr-2 when ctr-1 and ctr-2 were drawn in the other / this phase. */
    int used = 0, guarded = 0, i1 = -1, i2 = -1;
    for (int j = 0; j < r->n; ++j) { if (r->ctr[j] == ctr - 1) i1 = j; if (r->ctr[j] == ctr - (uint32_t)pass_n) i2 = j; }
    float hist[0x90 / 4];
    /* lbp3: F96: above 60 the head of one pass ago by time (real pass + t, real frame = pass + 1), blended between the two presents around it: "pass_n
     * presents ago" looked back 1.67 passes in a pass of 5 after a pass of 3, so the trail changed length from pass to pass */
    const float tm_now = (float)(mt_real_pass & 0xffffff) + (in_extra_frame ? extra_t : 1.0f);
    int have_hist = 0;
    if (fps_n > 2) {
        if (ph == 1 || ph == 2) for (int j = 0; j + 1 < r->n && r->ctr[j] != ctr; ++j) {
            const float t1 = r->tm[j], t0 = r->tm[j + 1], want = tm_now - 1.0f;
            if (t1 >= want && t0 <= want && t1 - t0 < 1.01f) {
                const float f = t1 > t0 ? (want - t0) / (t1 - t0) : 1.0f;
                for (int w = 0; w < 0x90 / 4; ++w) hist[w] = r->head[j + 1][w] + (r->head[j][w] - r->head[j + 1][w]) * f;
                have_hist = 1;
                break;
            }
        }
    } else if ((ph == 1 || ph == 2) && i1 >= 0 && i2 >= 0 && r->ph[i1] == 3 - ph && r->ph[i2] == ph) {
        memcpy(hist, r->head[i2], 0x90);
        have_hist = 1;
    }
    if (have_hist) {
        int ok = 1;
        for (int w = 0; w < 0x90 / 4; ++w) if (w != 0x78 / 4 && w != 0x7c / 4 && !isfinite(hist[w])) ok = 0;
        if (ok && trail_dist(hist, head) > 3.0f * trail_dist(trail_game_tail, head) + 64.0f) { ok = 0; guarded = 1; ++trail_guarded; }
        if (ok) {
            float *tail = (float *)(uintptr_t)trail_out;
            memcpy(tail, hist, 0x78);
            memcpy(tail + 0x80 / 4, hist + 0x80 / 4, 0x10);
            used = 1;
            ++trail_used;
        }
    }
    if (trail_dbg && trail_dbg_lines < 200000) {
        ++trail_dbg_lines;
        printf("TRAIL %.1f ph%d ctr %u c %llx t %.3f head %.1f %.1f %.1f %.1f gtail %.1f %.1f %.1f %.1f hist %.1f %.1f used %d guard %d\n", now_ms(), ph, ctr,
               (unsigned long long)c, *(const float *)(uintptr_t)(c + 0x1e0), head[0x40 / 4], head[0x44 / 4], head[0x50 / 4], head[0x54 / 4],
               trail_game_tail[0x40 / 4], trail_game_tail[0x44 / 4], trail_game_tail[0x50 / 4], trail_game_tail[0x54 / 4],
               i2 >= 0 ? r->head[i2][0x40 / 4] : -1.0f, i2 >= 0 ? r->head[i2][0x44 / 4] : -1.0f, used, guarded);
        printf("TRAILM ph%d ctr %u head %.2f %.2f %.2f %.3f %.3f gtail %.2f %.2f %.2f %.3f %.3f hist %.2f %.2f %.2f\n", ph, ctr, head[12], head[13], head[14], head[0], head[5],
               trail_game_tail[12], trail_game_tail[13], trail_game_tail[14], trail_game_tail[0], trail_game_tail[5], i2 >= 0 ? r->head[i2][12] : -1.0f,
               i2 >= 0 ? r->head[i2][13] : -1.0f, i2 >= 0 ? r->head[i2][14] : -1.0f);
    }
    if (r->n > 0 && r->ctr[0] == ctr) memcpy(r->head[0], head, 0x90); /* drawn twice in one present: keep the last */
    else {
        memmove(&r->ctr[1], &r->ctr[0], sizeof(r->ctr[0]) * (TRAIL_HIST - 1));
        memmove(&r->ph[1], &r->ph[0], sizeof(r->ph[0]) * (TRAIL_HIST - 1));
        memmove(&r->tm[1], &r->tm[0], sizeof(r->tm[0]) * (TRAIL_HIST - 1));
        memmove(&r->head[1], &r->head[0], sizeof(r->head[0]) * (TRAIL_HIST - 1));
        r->ctr[0] = ctr; r->ph[0] = (uint8_t)ph; r->tm[0] = tm_now;
        memcpy(r->head[0], head, 0x90);
        if (r->n < TRAIL_HIST) ++r->n;
    }
    trail_c = 0; trail_out = 0;
}
/* UISTRIP (F31; LBP3_60FPS_UISTRIP=0/1, default 1 with UI60). The Popit menu page strip (Customize pages,
 * list scrolling) is placed per DRAW by 0x55b070(obj, ..) (Popit draw 0x6f6870, call 0x6f68f9; node set 0x64a010 ->
 * NODEDBG "ret 55bcaf"; callers 0x6f68f9 Popit draw, 0x55c1eb, 0x5cebd7/0x5cef26/0x5cf061): obj+0x80 (vec4 offset) approaches its target by k = 0.4 per call (0x55b9ab..0x55b9cc,
 * vmulps by [0xe925f0]; snap while obj+0x68 <= 15) and obj+0x70 (scroll offset, set by the logic once per pass: the
 * linear part of a page slide) builds the translation. Called in the extra and the real frame, so the approach ran
 * at 2x speed while the linear slide moved only on real frames. Now (UI60 scheme, real frame at fe_real_t, extra =
 * new): the real frame draws +0x70 at lerp(prev, new, fe_real_t) and the approach after the fraction
 * h = 1 - (1-k)^fe_real_t of its step (the instruction's constant operand at 0x55b9c0 points to strip_k), then sets
 * +0x80 to the full step s + (shown - s) * k/h, i.e. exactly the game's 30 fps state; the extra frame draws the state
 * as it is (strip_k = 0, +0x80 put back). NODEDBG=3: STRIP lines. N presents: extras j would need (j+1)/N of the
 * segment (prev kept), as F26. */
static const uint32_t strip_calls_sites[] = {0x6f68f9, 0x55c1eb, 0x5cebd7, 0x5cef26, 0x5cf061}; /* every call of 0x55b070 */
enum { G_STRIP_PLACE = 0x55b070, STRIP_K_INSN = 0x55b9c0, D_STRIP_K = 0xe925f0 };
static int ui_strip, strip_dbg; /* LBP3_60FPS_STRIPDBG=1: STRIP lines */
static float *strip_k; /* 4 floats near the image, read by the patched vmulps */
static unsigned strip_calls[3], strip_half;
typedef void (ABI *StripFn)(uint64_t obj, uint64_t a, uint64_t b, uint64_t c);
static struct { uint64_t obj; float v70, v70_from, s_from[4]; unsigned pass; } strip_prev[16];
static ABI void lbp3_strip_hook(uint64_t obj, uint64_t a, uint64_t b, uint64_t c) {
    const int ph = call_phase ? *call_phase : 0;
    if (ph >= 0 && ph < 3) ++strip_calls[ph];
    if (!ui_strip || (ph != 1 && ph != 2) || !obj) { ((StripFn)GADDR(G_STRIP_PLACE))(obj, a, b, c); return; }
    const float k = *(const float *)GADDR(D_STRIP_K), h = 1.0f - powf(1.0f - k, fe_real_t);
    float *v80 = (float *)(uintptr_t)(obj + 0x80), *v70 = (float *)(uintptr_t)(obj + 0x70);
    const int snap = *(const int32_t *)(uintptr_t)(obj + 0x68) <= 15;
    float s0[4];
    memcpy(s0, v80, 16);
    if (ph == 1) { /* extra frame: the state after the last real frame, no step (strip_k = 0), nothing kept */
        int f94_slot = -1; /* lbp3: F94: the segment of the last real frame at delay_t */
        const float v70_game = *v70;
        if (delay_t < 1.0f) for (int q = 0; q < 16; ++q) if (strip_prev[q].obj == obj && strip_prev[q].pass + 1 == pose_pass) { f94_slot = q; break; }
        if (f94_slot >= 0) {
            const float v0 = strip_prev[f94_slot].v70_from;
            if (isfinite(v0) && fabsf(v70_game - v0) < 2000.0f) *v70 = v0 + (v70_game - v0) * delay_t;
            if (!snap && k > 0.0f) {
                const float hd = 1.0f - powf(1.0f - k, delay_t);
                float d[4];
                for (int i = 0; i < 4; ++i) d[i] = strip_prev[f94_slot].s_from[i] + (s0[i] - strip_prev[f94_slot].s_from[i]) * (hd / k);
                memcpy(v80, d, 16);
            }
        }
        for (int i = 0; i < 4; ++i) strip_k[i] = 0.0f;
        ((StripFn)GADDR(G_STRIP_PLACE))(obj, a, b, c);
        for (int i = 0; i < 4; ++i) strip_k[i] = k;
        memcpy(v80, s0, 16);
        if (f94_slot >= 0) *v70 = v70_game;
        return;
    }
    /* real frame: offset +0x70 (set by the logic once per pass, linear page slide) drawn at lerp(prev, new, fe_real_t);
     * the approach +0x80 drawn after the fraction h of its step, then set to the full step (as the game) */
    int slot = 0;
    while (slot < 16 && strip_prev[slot].obj && strip_prev[slot].obj != obj) ++slot;
    if (slot == 16) { slot = 0; memset(&strip_prev[0], 0, sizeof(strip_prev[0])); }
    const float v_new = *v70;
    const int lerp70 = strip_prev[slot].obj == obj && strip_prev[slot].pass + 1 == pose_pass && isfinite(strip_prev[slot].v70) &&
                       isfinite(v_new) && fabsf(v_new - strip_prev[slot].v70) < 2000.0f && v_new != strip_prev[slot].v70;
    if (lerp70) *v70 = strip_prev[slot].v70 + (v_new - strip_prev[slot].v70) * fe_real_t;
    if (!snap) for (int i = 0; i < 4; ++i) strip_k[i] = h;
    ((StripFn)GADDR(G_STRIP_PLACE))(obj, a, b, c);
    for (int i = 0; i < 4; ++i) strip_k[i] = k;
    if (!snap && h > 0.0f) {
        float d[4];
        memcpy(d, v80, 16);
        for (int i = 0; i < 4; ++i) d[i] = s0[i] + (d[i] - s0[i]) * (k / h);
        memcpy(v80, d, 16);
    }
    *v70 = v_new;
    if (lerp70 || !snap) ++strip_half;
    if (page_dbg && ui_probe && s0[0] != 0.0f && fabsf(s0[0]) < 5000.0f && fabsf(v80[0] - s0[0]) > 250.0f) { /* F47: page switch -> write-probe trigger */
        const char *t = getenv("LBP3_60FPS_PROBE_TRIGGER");
        if (t && *t) { FILE *f = fopen(t, "w"); if (f) fclose(f); printf("PAGEDBG strip jump %.1f -> %.1f: probe trigger%c", s0[0], v80[0], 10); }
    }
    if (strip_dbg && node_dbg_lines < 300000) { ++node_dbg_lines; printf("STRIP %.1f obj %llx v70 %.3f -> %.3f lerp %d snap %d v80 %.3f -> %.3f\n", now_ms(), (unsigned long long)obj, strip_prev[slot].v70, v_new, lerp70, snap, s0[0], v80[0]); }
    strip_prev[slot].v70_from = strip_prev[slot].obj == obj ? strip_prev[slot].v70 : v_new; memcpy(strip_prev[slot].s_from, s0, 16); /* lbp3: F94 */
    strip_prev[slot].obj = obj; strip_prev[slot].v70 = v_new; strip_prev[slot].pass = pose_pass;
}
/* lbp3: F92 WHEEL (LBP3_60FPS_F92WHEEL=0/1, default on): the power-up wheel's selection wedge is drawn by the gauge
 * component 0x6cb7a0 (vtable 0x1088850, this = r15) on its [this+0xaa] path: [this+0x94] = integer percent of a half turn, set once
 * per pass; the pie angles are fixed there (0x6719d0 replaces them) and only the rotation of the quad moves (call 0x6cbc50 ->
 * 0x670890(out, x, y, scale, rot = pi * [this+0x94] / 100)). The value changes between the extra and the real frame of a pass, so
 * the wedge turned in pairs R(n) = E(n+1). Only this call's argument changes, no guest state: a present whose rot differs from the
 * previous present's (same object, consecutive presents) draws lerp(prev, new, fe_real_t), the next one the value itself. A jump of
 * a quarter turn or more is shown as is. The stub passes r15 in rsi (not an argument of the callee). */
enum { GAUGE_XF_CALL = 0x6cbc50, G_XF_PUSH = 0x670890, VT_GAUGE = 0x1088850 };
static int f92_wheel = 1, f92_dbg; /* lbp3: default on (Seth OK 2026-11-05), =0 off */
typedef void (ABI *XfFn)(uint64_t out, float x, float y, float sc, float rot);
static struct { uint64_t obj; float v; uint32_t pass; int ph; float from; uint32_t from_pass; } f92_g[16];
static unsigned f92_half, f92_cut;
static ABI void lbp3_gauge_xf_hook(uint64_t out, uint64_t obj, float x, float y, float sc, float rot) {
    const int ph = call_phase ? *call_phase : 0;
    const float v = rot;
    if (RD64(obj) == (uint64_t)(uintptr_t)GADDR(VT_GAUGE) && RD8(obj + 0xaa)) f102_gauge_pass = pose_pass; /* lbp3: F102 CLOSEHOLD */
    if ((f92_wheel || f92_dbg) && (ph == 1 || ph == 2) && RD64(obj) == (uint64_t)(uintptr_t)GADDR(VT_GAUGE) && RD8(obj + 0xaa)) {
        int k = 0, old = 0;
        for (; k < 16 && f92_g[k].obj != obj; ++k) if (f92_g[k].pass < f92_g[old].pass) old = k;
        if (k == 16) { k = old; f92_g[k].obj = obj; f92_g[k].pass = 0; f92_g[k].ph = 0; f92_g[k].v = v; }
        const int consecutive = (ph == 2 && f92_g[k].ph == 1 && f92_g[k].pass == moon_pass_no) || (ph == 1 && f92_g[k].ph == 2 && f92_g[k].pass + 1 == moon_pass_no);
        if (consecutive && v != f92_g[k].v) {
            if (fabsf(v - f92_g[k].v) >= 1.5707964f) ++f92_cut;
            else if (f92_wheel) { f92_g[k].from = f92_g[k].v; f92_g[k].from_pass = moon_pass_no; rot = f92_g[k].v + (v - f92_g[k].v) * fe_real_t; ++f92_half; }
        } else if (f92_wheel && ph == 1 && delay_t < 1.0f && f92_g[k].from_pass + 1 == moon_pass_no) rot = f92_g[k].from + (v - f92_g[k].from) * delay_t; /* lbp3: F94 */
        if (f92_dbg) printf("F92XF %.1f ph %d p %u obj %llx v %.5f shown %.5f x %.2f y %.2f s %.3f%c", now_ms(), ph, moon_pass_no, (unsigned long long)obj, v, rot, x, y, sc, 10);
        f92_g[k].v = v; f92_g[k].pass = moon_pass_no; f92_g[k].ph = ph;
    }
    ((XfFn)GADDR(G_XF_PUSH))(out, x, y, sc, rot);
}
/* lbp3: F92 ZOOM (LBP3_60FPS_F92ZOOM=0/1, default on): a Popit item growing when it is highlighted (F31's parked icon zoom).
 * The item draw 0x6bb9a0 (this = r15) pushes its transform at call 0x6bbfaf -> 0x670890(out, x, y, scale = [rbp-0x350] * [this+0x184], rot);
 * the scale steps 0.2 per pass (1.2, 1.4, ... 2.0 on the hovered item, the other way on the old one) between the extra and the real frame,
 * so R(n) = E(n+1): pairs. Same as WHEEL: only the call's argument, no guest state: a present whose scale differs from the previous
 * present's (same object, consecutive presents) draws lerp(prev, new, fe_real_t), the next one the value itself. A step of 1.0 or more
 * is shown as is. The stub passes r15 in rsi. */
enum { ITEM_XF_CALL = 0x6bbfaf, ITEM_N = 64 };
static int f92_zoom = 1; /* lbp3: default on (Seth OK 2026-11-05), =0 off */
static struct { uint64_t obj, vt; float v; uint32_t pass; int ph; float from; uint32_t from_pass; } f92_it[ITEM_N];
static unsigned f92_zhalf, f92_zcut;
static ABI void lbp3_item_xf_hook(uint64_t out, uint64_t obj, float x, float y, float sc, float rot) {
    const int ph = call_phase ? *call_phase : 0;
    const float v = sc;
    if ((f92_zoom || f92_dbg) && (ph == 1 || ph == 2)) {
        const uint64_t vt = RD64(obj);
        int k = 0, old = 0;
        for (; k < ITEM_N && f92_it[k].obj != obj; ++k) if (f92_it[k].pass < f92_it[old].pass) old = k;
        if (k == ITEM_N || f92_it[k].vt != vt) { if (k == ITEM_N) k = old; f92_it[k].obj = obj; f92_it[k].vt = vt; f92_it[k].pass = 0; f92_it[k].ph = 0; f92_it[k].v = v; }
        const int consecutive = (ph == 2 && f92_it[k].ph == 1 && f92_it[k].pass == moon_pass_no) || (ph == 1 && f92_it[k].ph == 2 && f92_it[k].pass + 1 == moon_pass_no);
        if (consecutive && v != f92_it[k].v) {
            if (fabsf(v - f92_it[k].v) >= 1.0f) ++f92_zcut;
            else if (f92_zoom) { f92_it[k].from = f92_it[k].v; f92_it[k].from_pass = moon_pass_no; sc = f92_it[k].v + (v - f92_it[k].v) * fe_real_t; ++f92_zhalf; }
        } else if (f92_zoom && ph == 1 && delay_t < 1.0f && f92_it[k].from_pass + 1 == moon_pass_no) sc = f92_it[k].from + (v - f92_it[k].from) * delay_t; /* lbp3: F94 */
        if (f92_dbg && v != f92_it[k].v) printf("F92ZOOM %.1f ph %d p %u obj %llx vt %llx v %.4f shown %.4f prev %.4f x %.1f y %.1f%c", now_ms(), ph, moon_pass_no, (unsigned long long)obj, (unsigned long long)(vt - (uint64_t)(uintptr_t)g), v, sc, f92_it[k].v, x, y, 10);
        f92_it[k].v = v; f92_it[k].pass = moon_pass_no; f92_it[k].ph = ph;
    }
    ((XfFn)GADDR(G_XF_PUSH))(out, x, y, sc, rot);
}
/* lbp3: F92 diagnostics (LBP3_60FPS_F92DBG=2): every other call of the gooey transform push 0x670890 with a scale != 1: F92XS lines (caller, value of r14 for the owner) */
static const uint32_t xs_sites[] = {0x501bf7, 0x501cbe, 0x50cb8b, 0x52e277, 0x52e6ba, 0x52ea05, 0x52ec3e, 0x530441, 0x530813, 0x5309fc, 0x531302, 0x534e11, 0x5364b5, 0x5364e4, 0x5366d7, 0x536f36, 0x537258, 0x537317, 0x537546, 0x53763f, 0x549ff9, 0x57b722, 0x639338, 0x6394a4, 0x6396ac, 0x639818, 0x639a22, 0x639c30, 0x63bad6, 0x63bc9d, 0x63c34d, 0x63c79b, 0x63d1c2, 0x676479, 0x67a1b7, 0x696451, 0x696d0b, 0x697833, 0x6986c6, 0x698b59, 0x698c22, 0x699a1c, 0x6b79da, 0x6b891f, 0x6bb7c2, 0x6bb8b5, 0x6bbfaf, 0x6bdb89, 0x6bdc6b, 0x6be104, 0x6c783d, 0x6c7f56, 0x6c8037, 0x6c8c09, 0x6c8ceb, 0x6c9e07, 0x6c9ecf, 0x6c9fcd, 0x6ca827, 0x6ce253, 0x6d095e, 0x6d0a88, 0x6d17f1, 0x6d64f6, 0x6d6832, 0x917d42, 0x950f56, 0x951473, 0x9592c7};
static ABI void lbp3_xs_hook(uint64_t out, uint64_t r14v, float x, float y, float sc, float rot) {
    if (sc != 1.0f) printf("F92XS %.1f ph %d p %u ret %llx r14 %llx x %.3f y %.3f s %.4f rot %.5f%c", now_ms(), call_phase ? *call_phase : 0, moon_pass_no, (unsigned long long)((uintptr_t)__builtin_return_address(0) - (uintptr_t)g), (unsigned long long)r14v, x, y, sc, rot, 10);
    ((XfFn)GADDR(G_XF_PUSH))(out, x, y, sc, rot);
}
/* lbp3: F115 diagnostics (LBP3_F115_MVPLOG=1): every "modelViewProj" commit (0x272a20 with hash 0x356ef243, 20 call/jmp
 * sites) whose matrix has a 45-degree basis (|m0| == |m1|, the Pod computer "Loading..." badge of F114): F115MVP lines with the
 * site, phase, pass, matrix and the guest rbp return chain. Each site has its own stub (site and guest rbp to globals). */
static const uint32_t f115_mvp_sites[] = {0x2e77a8, 0x410bd9, 0x410d27, 0x411106, 0x411213, 0x4342c4, 0x435d7a, 0x437e2c, 0x48c0df, 0x66fa2e,
                                          0x670d4d, 0x670f37, 0x6713bf, 0x67143e, 0x6714a8, 0x673ed6, 0x6788bd, 0x745fed, 0x8b0dab, 0x8b1888};
enum { G_SHADER_CONST_SET = 0x272a20 };
static volatile uint64_t f115_site, f115_rbp;
static unsigned char *emit_jump(unsigned char *at, const void *host); static int mem_readable(uint64_t a, size_t len);
static unsigned f115_mvp_lines;
typedef uint64_t (ABI *ConstSetFn)(uint64_t, uint64_t, uint64_t, uint32_t, const float *, uint32_t);
static int f115_mvp_mode; static const char *f115_mvp_trig; static double f115_mvp_from, f115_mvp_poll;
static ABI uint64_t lbp3_f115_mvp_hook(uint64_t a, uint64_t b, uint64_t name, uint32_t hash, const float *m, uint32_t n) {
    const uint64_t site = f115_site, rbp = f115_rbp;
    int log = 0;
    if (hash == 0x356ef243u && m && f115_mvp_lines < 60000) {
        if (f115_mvp_mode == 1) log = m[0] != 0.0f && fabsf(fabsf(m[0]) - fabsf(m[1])) < 1e-3f * fabsf(m[0]);
        else { /* 2: every commit for 4 s after the trigger file appears */
            const double t = now_ms();
            if (!f115_mvp_from && f115_mvp_trig && t > f115_mvp_poll) { f115_mvp_poll = t + 50.0; if (GetFileAttributesA(f115_mvp_trig) != INVALID_FILE_ATTRIBUTES) f115_mvp_from = t; }
            log = f115_mvp_from && t < f115_mvp_from + 4000.0;
        }
    }
    if (log) {
        uint64_t ch[5] = {0}, fp = rbp;
        for (int j = 0; j < 5 && fp && mem_readable(fp, 16); ++j) { ch[j] = RD64(fp + 8) - (uint64_t)(uintptr_t)g; const uint64_t nx = RD64(fp); if (nx <= fp) break; fp = nx; }
        if (f115_mvp_mode == 2) { /* only a matrix that differs from the last one of the same site + chain */
            static struct { uint64_t key; float m[8]; } tab[512];
            const uint64_t key = site * 0x9e3779b97f4a7c15ull ^ ch[0] * 0xc2b2ae3d27d4eb4full ^ ch[1] * 0x165667b19e3779f9ull ^ ch[2];
            unsigned k = (unsigned)(key >> 40) & 511u;
            for (int q = 0; q < 512 && tab[k].key && tab[k].key != key; ++q) k = (k + 1) & 511u;
            if (tab[k].key == key && !memcmp(tab[k].m, m, 32)) return ((ConstSetFn)GADDR(G_SHADER_CONST_SET))(a, b, name, hash, m, n);
            tab[k].key = key; memcpy(tab[k].m, m, 32);
        }
        ++f115_mvp_lines;
        printf("F115MVP %.1f ph %d p %u site %llx chain %llx %llx %llx %llx %llx m %g %g %g %g | %g %g %g %g%c", now_ms(), call_phase ? *call_phase : 0, pose_pass,
               (unsigned long long)site, (unsigned long long)ch[0], (unsigned long long)ch[1], (unsigned long long)ch[2], (unsigned long long)ch[3], (unsigned long long)ch[4],
               m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], 10);
    }
    return ((ConstSetFn)GADDR(G_SHADER_CONST_SET))(a, b, name, hash, m, n);
}
static int f115_install_mvp_log(unsigned char *stubs) { /* 48 bytes per site */
    int n = 0;
    if (!stubs) return -1;
    for (unsigned i = 0; i < sizeof(f115_mvp_sites) / sizeof(f115_mvp_sites[0]); ++i) {
        const uint32_t s = f115_mvp_sites[i];
        if (g[s] != 0xe8 && g[s] != 0xe9) continue;
        int32_t rel; memcpy(&rel, g + s + 1, 4);
        if (s + 5 + (int64_t)rel != G_SHADER_CONST_SET) continue;
        unsigned char *c = stubs + 48 * i;
        const uint64_t sv = s, sa = (uint64_t)(uintptr_t)&f115_site, ra = (uint64_t)(uintptr_t)&f115_rbp;
        c[0] = 0x48; c[1] = 0xb8; memcpy(c + 2, &sv, 8);        /* movabs rax, site */
        c[10] = 0x48; c[11] = 0xa3; memcpy(c + 12, &sa, 8);     /* movabs [f115_site], rax */
        c[20] = 0x48; c[21] = 0x89; c[22] = 0xe8;               /* mov rax, rbp */
        c[23] = 0x48; c[24] = 0xa3; memcpy(c + 25, &ra, 8);     /* movabs [f115_rbp], rax */
        emit_jump(c + 33, (const void *)lbp3_f115_mvp_hook);
        if (retarget_call(s, c)) ++n;
    }
#ifdef _WIN32
    DWORD old; VirtualProtect(stubs, 0x1000, PAGE_EXECUTE_READ, &old); FlushInstructionCache(GetCurrentProcess(), stubs, 0x1000);
#endif
    return n;
}
/* UIMENU, second part: overlay menus (the pause menu) are gooey layers of the UI manager update 0x52d720(*0x119a588)
 * (main-loop calls 0xb8e1 / 0xb98b, after the frontend update): the window stays open over that call and ui_nodes_mid
 * runs after it. */
enum { UI_UPDATE_CALL_A = 0xb8e1, UI_UPDATE_CALL_B = 0xb98b }; /* target G_UI_SMOOTH 0x52d720 */
static ABI void lbp3_ui_update_hook(uint64_t mgr) {
    if (ui_probe == 5) lbp3_probe_before_mid(); /* UIPROBE=5 (F47): UI manager update .. after #9 */
    ((PtrFn)GADDR(G_UI_SMOOTH))(mgr);
    peek("U");
    if (ui_menu_pending && !ui_popit) {
        ui_menu_pending = 0;
        ui_nodes_mid(ui_menu_interp);
    }
}
/* UIPOPIT (F28; LBP3_60FPS_UIPOPIT=0/1, default 1 with UIMENU). In levels the player gooey (Popit) tree -- node
 * animated states (0x635c40) and components (0x634640) -- is stepped by the logic call #9 0x257000 (main loop 0xba1d;
 * 0xb8ec on the other path), after the UI manager update: all 10/pass component and 4/pass state steps ran outside
 * the UI60 window (COMPDBG=2), so the Popit's insides moved at 30 while its plane placement was already at 60 (F26):
 * when the expansion moves the plane one way and the insides the other (bottom kept in place), the sum stepped back
 * and forth between extra and real frames. The window now stays open over #9 and ui_nodes_mid runs after it. */
/* lbp3: B6-COLLECT BLEND (default on; LBP3_B6COLLECT_BLEND=0 off; replaces B1-ANIM BUBBLE, which never ran on a real pop-up). The collected-item
 * pop-up (CCollectBubble: the green disc with the item picture and the "New Sticker!" / "New Costume!" text after a prize bubble is
 * collected; list 0x13a4fd0 = array, count; ~97 steps, removed after age 0x5f) is drawn by CCollectBubble::DrawAll 0x50ef10 from the scene
 * draw, one 0x50c510(bubble) per bubble. Measured on real pop-ups (Needlepoint Peaks prizes, LBP3_B1ANIM_DBG=1/3 CBUB / CBSTEP lines):
 * every draw input changes once per pass, so the extra frames drew the last real frame's state (30 Hz at any rate), and not all in #9:
 * the follow position +0x50 (vec4, read by 0x50eb20), the pop scale spring +0x70 (0x50e3e0), the centre +0x420 and the bounds
 * +0x430/+0x440 step in #9 (0x50ac30), but the soft-body points ([+0x1a0], count +0x1a8, 16 bytes each; drawn by 0x54cb50(+0x180)) move
 * after #9 and before the real draw, so a #9 snapshot (B1) was overwritten before every real frame. Fix at the draw itself: the call
 * 0x50ef49 -> lbp3_cb_draw_hook. Each real-frame draw records the bubble's whitelisted floats (the points and the 17 words below; never the
 * +0x60/+0x64/+0x78 velocities and spring state or the previous points: only this draw call sees our values). Delay scheme as F115: in a
 * pass with an extra frame the real frame draws lerp(last real state, this one, fe_real_t), the next pass's extra frames draw it at delay_t
 * (N > 2; N = 2: as is), and the hook writes the live values back right after the draw call. A bubble that is new, skipped a step, changed
 * its point array or count, moved > 600 u in one step or holds non-finite values is drawn as is. */
enum { D_CB_LIST = 0x13a4fd0, CB_MAX = 16, CB_PTS = 256, CB_PTS_PTR = 0x1a0, CB_PTS_N = 0x1a8, CB_NF = 17 };
enum { G_CB_DRAW = 0x50c510, CB_DRAW_CALL = 0x50ef49 };
static const uint16_t cb_foff[CB_NF] = {0x50, 0x54, 0x58, 0x5c, 0x70, 0x420, 0x424, 0x428, 0x42c, 0x430, 0x434, 0x438, 0x43c, 0x440, 0x444, 0x448, 0x44c};
typedef struct { uint64_t b, vt, arr; uint32_t n, age, pass; int have_prev; float prev[CB_PTS * 4 + CB_NF], cur[CB_PTS * 4 + CB_NF]; } CbTrack;
static CbTrack cb_trk[CB_MAX];
static float cb_live[CB_PTS * 4 + CB_NF], cb_show[CB_PTS * 4 + CB_NF];
static unsigned cb_n_real, cb_n_extra, cb_n_cut, cb_n_asis;
static int cb_read(uint64_t b, uint64_t *arr, uint32_t *n, float *out) { /* points then the 17 words */
    if (!b || !mem_readable(b, 0x460)) return 0;
    *arr = RD64(b + CB_PTS_PTR); *n = RD32(b + CB_PTS_N);
    if (*n > CB_PTS || (*n && (!*arr || !mem_readable(*arr, (size_t)*n * 16)))) return 0;
    if (*n) memcpy(out, (const void *)(uintptr_t)*arr, (size_t)*n * 16);
    for (int k = 0; k < CB_NF; ++k) memcpy(out + *n * 4 + k, (const void *)(uintptr_t)(b + cb_foff[k]), 4);
    return 1;
}
static void cb_write(uint64_t b, uint64_t arr, uint32_t n, const float *v) {
    if (n) memcpy((void *)(uintptr_t)arr, v, (size_t)n * 16);
    for (int k = 0; k < CB_NF; ++k) memcpy((void *)(uintptr_t)(b + cb_foff[k]), v + n * 4 + k, 4);
}
/* lbp3: B6-COLLECT AGE (LBP3_B6COLLECT_AGE=0 off; with the blend): the draw also reads the age +0x98 (an int, +1 a step) through three
 * vcvtsi2ss: 0x50e52a (icon turn: age * 1 degree, sin/cos), 0x50e49d and 0x50ebe5 (fade-out after age 90: 1 - (age - 90) / 5, picture and
 * ring/text colour). Each is patched to a jump to a stub that converts as before, adds b6_age_slot[0] and floors at 0 (both values are >= 0
 * on those paths), then jumps back. The draw hook sets the fraction to t - 1 for a bubble drawn blended at t, 0 otherwise, so the turn and
 * the fade move with the blended position: age - 1 + t. */
static int b6_age = 1; static unsigned b6_age_draws;
static float b6_age_slot[2]; /* [0] fraction added to the converted age, [1] = 0 (the floor) */
static ABI void lbp3_cb_draw_hook(uint64_t b) {
    uint64_t arr = 0; uint32_t n = 0; float t = -1.0f; char how = '-';
    const int live = b1_bubble && cb_read(b, &arr, &n, cb_live);
    const int nf = (int)n * 4 + CB_NF;
    CbTrack *c = NULL;
    if (live) for (int i = 0; i < CB_MAX; ++i) if (cb_trk[i].b == b && cb_trk[i].vt == RD64(b)) { c = &cb_trk[i]; break; }
    if (live && !in_extra_frame) { /* real frame: record, blend at fe_real_t */
        const uint32_t age = RD32(b + 0x98);
        if (!c) { /* a free or stale slot */
            for (int i = 0; i < CB_MAX && !c; ++i) if (!cb_trk[i].b || cb_trk[i].pass + 1 < pose_pass) c = &cb_trk[i];
            if (c) { c->b = b; c->vt = RD64(b); c->have_prev = 0; c->pass = 0; }
        }
        if (c && c->pass != pose_pass) { /* the first draw of this bubble in this real frame */
            const int next = c->pass && c->pass + 1 == pose_pass && c->arr == arr && c->n == n && c->age + 1 == age;
            c->have_prev = 0;
            if (next) {
                memcpy(c->prev, c->cur, sizeof(float) * (size_t)nf);
                c->have_prev = 1;
                for (int k = 0; k < nf; ++k)
                    if (!isfinite(c->prev[k]) || !isfinite(cb_live[k]) || fabsf(cb_live[k] - c->prev[k]) > 600.0f) { c->have_prev = 0; ++cb_n_cut; break; }
            }
            c->arr = arr; c->n = n; c->age = age; c->pass = pose_pass;
            memcpy(c->cur, cb_live, sizeof(float) * (size_t)nf);
            if (c->have_prev && pass_has_mid) ++cb_n_real;
        }
        if (c && c->pass == pose_pass && c->have_prev && pass_has_mid && !memcmp(c->cur, cb_live, sizeof(float) * (size_t)nf)) { t = fe_real_t; how = 'r'; } /* any draw of it in this real frame */
    } else if (live && c && c->have_prev && c->pass + 1 == pose_pass && c->arr == arr && c->n == n && c->age == RD32(b + 0x98)
               && !memcmp(c->cur, cb_live, sizeof(float) * (size_t)nf)) { /* an extra frame of the next pass, nothing moved since the real draw */
        if (delay_t < 1.0f) { t = delay_t; how = 'x'; ++cb_n_extra; } else ++cb_n_asis;
    }
    if (t >= 0.0f) {
        for (int k = 0; k < nf; ++k) cb_show[k] = c->prev[k] + (c->cur[k] - c->prev[k]) * t;
        cb_write(b, arr, n, cb_show);
    }
    const float fr = t >= 0.0f && b6_age ? t - 1.0f : 0.0f;
    if (fr != 0) ++b6_age_draws;
    if (b1_dbg && mem_readable(b, 0x460)) /* what this draw shows: follow position, scale, centre, first point, age + fraction */
        printf("CBDRAW %.1f %c p %u ph %d b %llx age %u fr %.3f p50 %.2f %.2f s70 %.3f c420 %.2f %.2f pt %.2f %.2f n %u%c", now_ms(), how, pose_pass, call_phase ? *call_phase : -1, (unsigned long long)b,
               RD32(b + 0x98), fr, FLT(b + 0x50), FLT(b + 0x54), FLT(b + 0x70), FLT(b + 0x420), FLT(b + 0x424), n ? FLT(arr) : 0.0f, n ? FLT(arr + 4) : 0.0f, n, 10);
    b6_age_slot[0] = fr;
    ((PtrFn)GADDR(G_CB_DRAW))(b);
    b6_age_slot[0] = 0;
    if (t >= 0.0f) cb_write(b, arr, n, cb_live); /* the live state back */
}
static int b6_install_age(void) {
    static const uint32_t site[3] = {0x50e49d, 0x50e52a, 0x50ebe5};
    static const uint8_t reg[3] = {0, 4, 1};
    static const uint8_t orig[3][5] = {{0xc4, 0xe1, 0xfa, 0x2a, 0xc0}, {0xc4, 0xe1, 0xfa, 0x2a, 0xe0}, {0xc4, 0xe1, 0xfa, 0x2a, 0xc9}};
    uint64_t t;
    if (!rel32_target(CB_DRAW_CALL, &t) || t != G_CB_DRAW) return 0;
    for (int i = 0; i < 3; ++i) if (memcmp(g + site[i], orig[i], 5)) return 0;
    unsigned char *st = alloc_near(0x1000);
    if (!st) return 0;
    const uint64_t slot = (uint64_t)(uintptr_t)b6_age_slot;
    for (int i = 0; i < 3; ++i) {
        unsigned char *c = st + 64 * i; int k = 0;
        const uint8_t n = reg[i], vex = (uint8_t)(0x80 | ((~n & 0xf) << 3) | 2); /* VEX2: R=0, vvvv = ~n, L=0, pp = F3 */
        memcpy(c, orig[i], 5); k = 5;                                            /* vcvtsi2ss as before */
        const uint8_t a[] = {0x48, 0x8d, 0x64, 0x24, 0x80, 0x50, 0x48, 0xb8};   /* lea rsp, [rsp-128]; push rax; movabs rax, */
        memcpy(c + k, a, sizeof(a)); k += sizeof(a);
        memcpy(c + k, &slot, 8); k += 8;
        c[k++] = 0xc5; c[k++] = vex; c[k++] = 0x58; c[k++] = (uint8_t)(n << 3);              /* vaddss xmmN, xmmN, [rax] */
        c[k++] = 0xc5; c[k++] = vex; c[k++] = 0x5f; c[k++] = (uint8_t)(0x40 | (n << 3)); c[k++] = 4; /* vmaxss xmmN, xmmN, [rax+4] */
        const uint8_t z[] = {0x58, 0x48, 0x8d, 0xa4, 0x24, 0x80, 0x00, 0x00, 0x00}; /* pop rax; lea rsp, [rsp+128] */
        memcpy(c + k, z, sizeof(z)); k += sizeof(z);
        const int64_t back = (int64_t)(uintptr_t)(g + site[i] + 5) - (int64_t)(uintptr_t)(c + k + 5);
        const int64_t to = (int64_t)(uintptr_t)c - (int64_t)(uintptr_t)(g + site[i] + 5);
        if (back < INT32_MIN || back > INT32_MAX || to < INT32_MIN || to > INT32_MAX) return 0;
        c[k++] = 0xe9; { const int32_t r = (int32_t)back; memcpy(c + k, &r, 4); k += 4; }
    }
    unsigned char *hook = emit_jump(st + 0x100, (const void *)lbp3_cb_draw_hook);
#ifdef _WIN32
    DWORD old; VirtualProtect(st, 0x1000, PAGE_EXECUTE_READ, &old); FlushInstructionCache(GetCurrentProcess(), st, 0x1000);
#endif
    for (int i = 0; i < 3; ++i) {
        const int32_t r = (int32_t)((int64_t)(uintptr_t)(st + 64 * i) - (int64_t)(uintptr_t)(g + site[i] + 5));
        uint8_t j[5] = {0xe9}; memcpy(j + 1, &r, 4);
        memcpy(g + site[i], j, 5);
    }
    return retarget_call(CB_DRAW_CALL, hook);
}
/* lbp3: B6-COLLECT diagnostics (LBP3_B1ANIM_DBG=3): which words of each collect bubble (0x460 bytes) and of its soft-body points the
 * step 0x50ac30 (in #9) changes: CBSTEP lines (offset, before, after as float). */
enum { B6_OBJ = 0x460 };
static uint8_t b6_raw[8][B6_OBJ]; static uint64_t b6_rawb[8]; static int b6_nraw;
static void b6_dbg_before(void) {
    b6_nraw = 0;
    const uint64_t arr = RD64(GADDR(D_CB_LIST)); const uint32_t n = RD32(GADDR(D_CB_LIST) + 8);
    if (!arr || !n || n > 64 || !mem_readable(arr, (size_t)n * 8)) return;
    for (uint32_t i = 0; i < n && b6_nraw < 8; ++i) {
        const uint64_t b = RD64(arr + 8ull * i);
        if (!b || !mem_readable(b, B6_OBJ)) continue;
        b6_rawb[b6_nraw] = b; memcpy(b6_raw[b6_nraw], (const void *)(uintptr_t)b, B6_OBJ); ++b6_nraw;
    }
}
static void b6_dbg_after(void) {
    for (int i = 0; i < b6_nraw; ++i) {
        const uint64_t b = b6_rawb[i];
        if (!mem_readable(b, B6_OBJ)) continue;
        const uint8_t *now = (const uint8_t *)(uintptr_t)b;
        printf("CBSTEP %.1f p %u b %llx st %d age %u:", now_ms(), moon_pass_no, (unsigned long long)b, (int)RD32(b + 0x20), RD32(b + 0x98));
        for (int o = 0; o < B6_OBJ; o += 4) {
            if (o >= 0x190 && o < 0x1b0) continue; /* soft-body array pointers */
            if (memcmp(b6_raw[i] + o, now + o, 4)) { float x, y; memcpy(&x, b6_raw[i] + o, 4); memcpy(&y, now + o, 4); printf(" %x:%g>%g", o, x, y); }
        }
        printf("%c", 10);
    }
}
enum { THINGS_CALL_A = 0xba1d, THINGS_CALL_B = 0xb8ec };
static ABI void lbp3_things_hook(uint64_t game) {
    if (ui_probe == 4) lbp3_probe_before_mid(); /* UIPROBE=4: what #9 writes, and who (F31) */
    peek("9b");
    if (b1_dbg >= 3) b6_dbg_before(); /* lbp3: B6-COLLECT diagnostics */
    ((PtrFn)GADDR(G_THINGS_EVERY_PASS))(game);
    if (b1_dbg >= 3) b6_dbg_after(); /* lbp3: B6-COLLECT diagnostics */
    peek("9a");
    if (ui_probe == 4 || ui_probe == 5) lbp3_probe_after_mid();
    if (ui_menu_pending && ui_popit) {
        ui_menu_pending = 0;
        ui_nodes_mid(ui_menu_interp);
    }
}
/* UIDIALOG (F48; LBP3_60FPS_UIDIALOG=0/1, default 1 with UI60). The Create-mode "you are about to leave Create
 * Mode: save or discard your changes?" prompt (and the other common Yes/No dialogs, e.g. "go online?") opens with a
 * scale/turn/slide of its root node: SetTransform 0x634270 called from 0x8483a9 in PHASE 0 (the logic before
 * RenderPrep), once per pass (NODEDBG: node+0x90 scale 0.07 -> 1.10 -> 0.99 spring, x 615 -> 283 -> 317). Both frames
 * of a pass drew that state (the extra frame repeated the real one: 30 fps); the UI60 window (phase 2) never saw it.
 * The new state is known before the extra frame, so this is the plain object scheme: the extra frame draws
 * lerp(S(n-1), S(n), t), the real frame S(n) (no added latency). Only nodes set by 0x8483a9 in phase 0 in this pass
 * AND the previous one (the first set of a new dialog is shown as is), owner vtable unchanged, matrix still the one
 * set; a jump > UI60_CUT is shown as is. Restored right after the extra pass where the blend is still there.
 * Per-draw sets (0x8483a9 in phases 1/2, Pod menus) are not touched. */
enum { DLG_SET_RET = 0x8483a9, DLG_MAX = 64 };
typedef struct { uint64_t node, vt; Mat16 prev, now, mid; uint32_t pass, cont, mod; } DlgNode;
static DlgNode dlg[DLG_MAX];
static uint32_t dlg_pass = 2;
static void dlg_note(uint64_t node, const Mat16 *m) {
    const uint64_t vt = RD64(node);
    int k = -1, free_k = -1, old_k = 0;
    for (int i = 0; i < DLG_MAX; ++i) {
        if (dlg[i].node == node) { k = i; break; }
        if (free_k < 0 && dlg[i].pass + 2 < dlg_pass) free_k = i;
        if (dlg[i].pass < dlg[old_k].pass) old_k = i;
    }
    if (k < 0) { k = free_k >= 0 ? free_k : old_k; memset(&dlg[k], 0, sizeof(dlg[k])); dlg[k].node = node; dlg[k].vt = vt; }
    DlgNode *e = &dlg[k];
    if (e->vt != vt) { e->vt = vt; e->pass = 0; } /* memory re-used by another object: a new node */
    if (e->pass != dlg_pass) { /* first set in this pass: node+0x90 still holds what the last real frame drew */
        e->cont = e->pass + 1 == dlg_pass;
        memcpy(&e->prev, (const void *)(uintptr_t)(node + 0x90), sizeof(Mat16));
        e->pass = dlg_pass;
        ++dlg_recorded;
    }
    e->now = *m;
}
static void dlg_mid(float t) {
    for (int i = 0; i < DLG_MAX; ++i) {
        DlgNode *e = &dlg[i];
        e->mod = 0;
        if (!e->node || e->pass != dlg_pass || !e->cont) continue;
        if (RD64(e->node) != e->vt) continue; /* freed / reused */
        Mat16 *m = (Mat16 *)(uintptr_t)(e->node + 0x90);
        if (memcmp(m, &e->now, sizeof(Mat16)) || !memcmp(&e->prev, &e->now, sizeof(Mat16)) || !mat_finite(&e->prev) || !mat_finite(&e->now)) continue;
        const float d[3] = {e->now.m[12] - e->prev.m[12], e->now.m[13] - e->prev.m[13], e->now.m[14] - e->prev.m[14]};
        if (len3(d) > ui_node_cut_units) { ++dlg_cut; continue; }
        ui_mat_lerp(&e->prev, &e->now, t, &e->mid);
        *m = e->mid;
        e->mod = 1;
        ++dlg_blended;
        if (node_dbg && node_dbg_lines < 300000) {
            ++node_dbg_lines;
            printf("DLGMID %.1f node %llx prev %.3f %.3f s %.4f now %.3f %.3f s %.4f extra %.3f %.3f s %.4f\n", now_ms(), (unsigned long long)e->node,
                   e->prev.m[12], e->prev.m[13], e->prev.m[0], e->now.m[12], e->now.m[13], e->now.m[0], e->mid.m[12], e->mid.m[13], e->mid.m[0]);
        }
    }
}
static void dlg_restore(void) {
    for (int i = 0; i < DLG_MAX; ++i) {
        DlgNode *e = &dlg[i];
        if (!e->mod) continue;
        e->mod = 0;
        if (RD64(e->node) != e->vt) continue;
        Mat16 *m = (Mat16 *)(uintptr_t)(e->node + 0x90);
        if (!memcmp(m, &e->mid, sizeof(Mat16))) *m = e->now; else ++dlg_kept; /* a set inside the extra pass wins */
    }
}
static void dlg_end_pass(void) { ++dlg_pass; }
/* lbp3: F112 SUBMENU (LBP3_F112_SUBMENU=0 off). The Popit item "More!" panel (Square on an item, e.g. a saved Pod in Pod Decoration > My Pods)
 * opens and closes by a progress tween (object +0x34, stepped once per pass by 0x5df470: +-0.2 clamped) that its method 0x5df670 turns into
 * a node transform (scale 1 -> 0, translation toward the item) and sets through 0x64a010 -> SetTransform (return 0x5dfba9). That method runs
 * once per pass in phase 2 right AFTER the UI60 window has closed (UIWIN/NODE lines, run b4/d1), so the node was never blended: every
 * present of a pass drew the same state (30 fps close at any rate). Now the real frame draws lerp(prev, new, 0.5) and the game's value is
 * put back at 0xbc16 (where ours is still there), so the next pass's extra frames draw the new state: two states per pass at any rate.
 * The extra frames cannot walk the segment: their drawn transform is derived once per pass before the extras (writing +0x90 in the
 * extras, by the F94 delay journal (run c2) or before their RenderPrep (run c4), moved the node but not the image). So the real frame
 * sits at the half step (not fe_real_t) to keep the two steps per pass even. Whitelisted by return address; freed / reused nodes are
 * left alone (vtable check). */
enum { F112_SUB_RET = 0x5dfba9, F112_SUB_MAX = 8 };
static int f112_sub = 1; static unsigned f112_sub_blended, f112_sub_cut, f112_sub_kept;
static struct { uint64_t node, vt; Mat16 prev, now, mid; int mod; } f112_subs[F112_SUB_MAX];
static int f112_sub_note(uint64_t node, Mat16 *dst, const Mat16 *m) {
    if (!pass_has_mid || !mat_finite(dst) || !mat_finite(m) || !memcmp(dst, m, sizeof(Mat16))) return 0;
    const float d[3] = {m->m[12] - dst->m[12], m->m[13] - dst->m[13], m->m[14] - dst->m[14]};
    if (len3(d) > ui_node_cut_units) { ++f112_sub_cut; return 0; }
    int k = -1;
    for (int i = 0; i < F112_SUB_MAX; ++i) if (f112_subs[i].mod && f112_subs[i].node == node) { k = i; break; }
    if (k < 0) for (int i = 0; i < F112_SUB_MAX; ++i) if (!f112_subs[i].mod) { k = i; break; }
    if (k < 0) return 0;
    if (!f112_subs[k].mod) f112_subs[k].prev = *dst; /* a second set in the same pass keeps the pass's first prev */
    f112_subs[k].node = node; f112_subs[k].vt = RD64(node); f112_subs[k].now = *m;
    ui_mat_lerp(&f112_subs[k].prev, m, 0.5f, &f112_subs[k].mid);
    f112_subs[k].mod = 1;
    *dst = f112_subs[k].mid;
    ++f112_sub_blended;
    if (node_dbg && node_dbg_lines < 300000) { ++node_dbg_lines; printf("F112S p%u node %llx prev %.3f %.3f s %.4f now %.3f %.3f s %.4f real %.3f %.3f s %.4f\n", pose_pass, (unsigned long long)node,
        f112_subs[k].prev.m[12], f112_subs[k].prev.m[13], f112_subs[k].prev.m[0], m->m[12], m->m[13], m->m[0], f112_subs[k].mid.m[12], f112_subs[k].mid.m[13], f112_subs[k].mid.m[0]); }
    return 1;
}
static void f112_sub_restore(void) { /* 0xbc16: the game's value back (the next pass's extras draw it) */
    for (int i = 0; i < F112_SUB_MAX; ++i) {
        if (!f112_subs[i].mod) continue;
        f112_subs[i].mod = 0;
        const uint64_t node = f112_subs[i].node;
        if (RD64(node) != f112_subs[i].vt) continue; /* freed / reused: leave it alone */
        Mat16 *dst = (Mat16 *)(uintptr_t)(node + 0x90);
        if (memcmp(dst, &f112_subs[i].mid, sizeof(Mat16))) { ++f112_sub_kept; continue; } /* a later game write wins */
        *dst = f112_subs[i].now;

    }
}
/* LBP3_60FPS_NODEDBG=1 (diagnostics): gooey node SetTransform 0x634270 (node+0x90 = 4x4 matrix, a vtable method
 * without direct callers) is entered through a jump to this hook; every set that changes the matrix is logged. */
/* lbppc: UIGROW (LBP3_60FPS_UIGROW=0 off). The level details page grows from nothing to its full size in 10 passes (smooth-step,
 * scale 0.04 .. 1.52). The frontend update sets that matrix in the UI60 window, so it is blended there, but the page's draw then sets
 * the game's whole matrix again (same call, after the window), so the page grew on real frames only: 30 fps at any frame rate. Now
 * a set in the real draw leaves the blend where the node's size changed in this pass; ui_nodes_restore puts the game's matrix back
 * at 0xbc16 as for every other node. With more than one extra frame per pass each extra draw's set is put on the same segment at
 * delay_t and taken back after that extra. A node that only moves or turns keeps the draw's own set, which follows the camera
 * of that frame. */
enum { UI_GROW_MAX = 8 };
static int ui_grow = 1; static unsigned ui_grow_n;
static struct { uint64_t node, vt; Mat16 prev, now, full, mid; uint32_t pass; int mod; } ui_grows[UI_GROW_MAX];
static int ui_grow_set(uint64_t node, Mat16 *dst, const Mat16 *m) { /* 1: the node's matrix is taken care of */
    if (!ui_grow || !call_phase || ui_node_window) return 0;
    if (*call_phase == 2) {
        for (int k = 0; k < ui_nnodes; ++k) {
            const UiNode *e = &ui_nodes[k];
            if (e->node != node || !e->mod || RD64(node) != e->vt) continue;
            const float a = len3(&e->prev.m[0]), b = len3(&e->now.m[0]);
            Mat16 mid;
            ui_mat_lerp(&e->prev, &e->now, fe_real_t, &mid);
            if (fabsf(a - b) <= 1e-3f * fmaxf(a, b) || memcmp(dst, &mid, sizeof(Mat16))) return 0;
            int s = 0;
            for (int i = 0; i < UI_GROW_MAX; ++i) {
                if (ui_grows[i].node == node) { s = i; break; }
                if (ui_grows[i].pass < ui_grows[s].pass) s = i;
            }
            ui_grows[s].node = node; ui_grows[s].vt = e->vt; ui_grows[s].prev = e->prev; ui_grows[s].now = e->now; ui_grows[s].pass = pose_pass; ui_grows[s].mod = 0;
            ++ui_grow_n;
            return 1;
        }
    } else if (*call_phase == 1 && delay_t < 1.0f) {
        for (int i = 0; i < UI_GROW_MAX; ++i) {
            if (ui_grows[i].node != node || ui_grows[i].pass + 1 != pose_pass || RD64(node) != ui_grows[i].vt || !mat_finite(m)) continue;
            if (memcmp(m, &ui_grows[i].now, sizeof(Mat16))) return 0; /* lbppc: UISCRIPT: made from variables that are on the segment already */
            ui_grows[i].full = *m;
            ui_mat_lerp(&ui_grows[i].prev, m, delay_t, &ui_grows[i].mid);
            ui_grows[i].mod = 1;
            *dst = ui_grows[i].mid;
            return 1;
        }
    }
    return 0;
}
static void ui_grow_restore(void) { /* after an extra frame */
    for (int i = 0; i < UI_GROW_MAX; ++i) {
        if (!ui_grows[i].mod) continue;
        ui_grows[i].mod = 0;
        if (RD64(ui_grows[i].node) != ui_grows[i].vt) continue; /* freed / reused: leave it alone */
        Mat16 *m = (Mat16 *)(uintptr_t)(ui_grows[i].node + 0x90);
        if (!memcmp(m, &ui_grows[i].mid, sizeof(Mat16))) *m = ui_grows[i].full;
    }
}
static ABI void lbp3_node_set_hook(uint64_t node, const Mat16 *m) {
    Mat16 *dst = (Mat16 *)(uintptr_t)(node + 0x90);
    if (node_dbg && node_dbg_lines < 300000 && memcmp(dst, m, sizeof(Mat16))) {
        ++node_dbg_lines;
        printf("NODE %.1f ph%d w%d p%u ret %llx node %llx t %.3f %.3f %.3f -> %.3f %.3f %.3f s %.4f -> %.4f\n", now_ms(), call_phase ? *call_phase : -1, ui_node_window, pose_pass,
               (unsigned long long)((uintptr_t)__builtin_return_address(0) - (uintptr_t)g), (unsigned long long)node,
               dst->m[12], dst->m[13], dst->m[14], m->m[12], m->m[13], m->m[14], dst->m[0], m->m[0]);
    }
    if (node_dbg && (uintptr_t)__builtin_return_address(0) - (uintptr_t)g == 0x945aae) { /* level-map panel: other fields that change */
        static uint32_t snap[0x400 / 4]; static uint64_t snap_node; static int vt_logged;
        const uint32_t *cur = (const uint32_t *)(uintptr_t)node;
        if (!vt_logged) { vt_logged = 1; const uint64_t vt = RD64(node); printf("NODEVT %llx +0x2b8 %llx +0x18 %llx\n", (unsigned long long)(vt - (uintptr_t)g),
                                                                               (unsigned long long)(RD64(vt + 0x2b8) - (uintptr_t)g), (unsigned long long)(RD64(vt + 0x18) - (uintptr_t)g)); }
        if (snap_node == node)
            for (int w = 0; w < 0x400 / 4 && node_dbg_lines < 300000; ++w)
                if (snap[w] != cur[w] && (w < 0x90 / 4 || w >= 0xd0 / 4)) { float a, b; memcpy(&a, &snap[w], 4); memcpy(&b, &cur[w], 4); ++node_dbg_lines;
                    printf("NODEF %.1f +%x %g -> %g\n", now_ms(), w * 4, a, b); }
        memcpy(snap, cur, sizeof(snap)); snap_node = node;
#ifdef _WIN32
        static int watched;
        if (node_dbg_watch && !watched) { /* NODEDBG=2: write watch (CAMW lines) on the panel's current width +0x288 */
            watched = 1;
            cam_watch_addr[0] = node + 0x288; cam_watch_addr[1] = node + 0x288;
            cam_watch_tid = GetCurrentThreadId();
            AddVectoredExceptionHandler(1, cam_watch_veh);
            HANDLE h = CreateThread(NULL, 0, cam_watch_thread, NULL, 0, NULL);
            if (h) { WaitForSingleObject(h, INFINITE); CloseHandle(h); }
        }
#endif
    }
    if (ui_node_window) ui_node_note(node);
    if (ui_dialog && call_phase && *call_phase == 0 && (uintptr_t)__builtin_return_address(0) - (uintptr_t)g == DLG_SET_RET) dlg_note(node, m);
    if (f112_sub && !ui_node_window && call_phase && *call_phase == 2 && (uintptr_t)__builtin_return_address(0) - (uintptr_t)g == F112_SUB_RET && f112_sub_note(node, dst, m)) return; /* lbp3: F112 SUBMENU */
    if ((uintptr_t)__builtin_return_address(0) - (uintptr_t)g == DLG_SET_RET && ui_grow_set(node, dst, m)) return; /* lbppc: UIGROW */
    *dst = *m;
}
static struct { uint64_t gooey; Mat16 v[3], from[3]; int valid[3]; uint32_t pass, from_pass[3]; float raw_t[3]; uint32_t raw_pass, hold_pass; Mat16 hold_v; } prevs[4]; /* UI60 (b); lbp3: F94 from; F102 raw_t/hold */
/* lbp3: F102 CLOSEHOLD (LBP3_60FPS_F102HOLD=0 off). Closing the power-up wheel, the first pass's placement (gooey +0x9e0) is the
 * closed target itself (source +0x430 = the Popit at Sackboy, 0x6ecf58), then the close starts from the open place on the next
 * pass: a one-pass jump of ~200 px out and back. 30 fps does not show it (run d30), every 60 fps mode does (also 60 fixed, run e60:
 * S 494 -> 592 R, 690 E, 609 R, 528 E, ...). Such a pass (placement jumps > 150 u onto the +0x430 source, the last one was > 150 u
 * from it) is held at the previous placement in its real frame and the next pass's extra frames; the next real frame blends
 * from the held placement. Only while the wheel's gauge was drawn this or the last pass: opening the Popit starts the same way
 * (first placement at +0x430) but stays there, and a hold made it slide in from where the last close ended (run q60). */
static int f102_hold = 1; static unsigned f102_holds;
static ABI void lbp3_popit_draw_hook(uint64_t gooey) {
    ++rec_popit_calls; /* R16c recording: Popit heuristic */
    const int ph = call_phase ? *call_phase : 0;
    if (ui_probe == 1 && gooey) { if (ph == 1) lbp3_probe_before_mid(); else if (ph == 2) lbp3_probe_after_mid(); }
    if (comp_dbg == 4 && ph == 2 && gooey && mem_readable(gooey, 0x2000)) { /* COMPDBG=4: Popit gooey floats that change per real draw */
        static uint32_t snap[0x2000 / 4]; static uint64_t snap_g;
        const uint32_t *cur = (const uint32_t *)(uintptr_t)gooey;
        if (snap_g == gooey)
            for (int w = 0; w < 0x2000 / 4 && node_dbg_lines < 300000; ++w)
                if (snap[w] != cur[w] && comp_float_ok(snap[w]) && comp_float_ok(cur[w])) {
                    float a, b; memcpy(&a, &snap[w], 4); memcpy(&b, &cur[w], 4); ++node_dbg_lines;
                    printf("POPW %.1f +%x %g -> %g\n", now_ms(), w * 4, a, b);
                }
        memcpy(snap, cur, sizeof(snap)); snap_g = gooey;
    }
    const uint64_t cam = RD64(GADDR(D_RENDER_CAMERA));
    static const uint32_t offs[3] = {POPIT_M, POPIT_SRC_A, POPIT_SRC_B};
    Mat16 f102_raw; const int f102_on = f102_dbg && gooey && mem_readable(gooey, POPIT_M + sizeof(Mat16)); /* lbp3: F102 diagnostics */
    float f102_ab[6] = {0};
    if (f102_on) { memcpy(&f102_raw, (const void *)(uintptr_t)(gooey + POPIT_M), sizeof(Mat16)); memcpy(f102_ab, (const void *)(uintptr_t)(gooey + POPIT_SRC_A + 48), 12); memcpy(f102_ab + 3, (const void *)(uintptr_t)(gooey + POPIT_SRC_B + 48), 12); }
    Mat16 saved[3], delta;
    int moved = 0;
    if (ui60 && ph == 2 && gooey && cam && mem_readable(gooey, POPIT_M + sizeof(Mat16))) {
        /* UI60 (b): view-relative placement V = M * inverse(C) of the last real draw per gooey; this real frame draws
         * lerp(V_prev, V_now, fe_real_t) * C (C = the camera this real frame shows) */
        int slot = 0;
        while (slot < 4 && prevs[slot].gooey && prevs[slot].gooey != gooey) ++slot;
        if (slot == 4) { slot = 0; memset(&prevs[0], 0, sizeof(prevs[0])); }
        Mat16 shown, inv;
        memcpy(&shown, (const void *)(uintptr_t)(cam + CAM_TO_WORLD), sizeof(Mat16));
        const int consecutive = prevs[slot].gooey == gooey && prevs[slot].pass + 1 == pose_pass && pass_has_mid;
        int hold = 0; /* lbp3: F102 CLOSEHOLD */
        {
            const float *m0 = (const float *)(uintptr_t)(gooey + POPIT_M), *sa = (const float *)(uintptr_t)(gooey + POPIT_SRC_A);
            const float *r = prevs[slot].raw_t;
            const float dj[3] = {m0[12] - r[0], m0[13] - r[1], m0[14] - r[2]}, da[3] = {m0[12] - sa[12], m0[13] - sa[13], m0[14] - sa[14]}, dr[3] = {r[0] - sa[12], r[1] - sa[13], r[2] - sa[14]};
            if (f102_hold && f102_gauge_pass && f102_gauge_pass + 1 >= pose_pass && consecutive && prevs[slot].valid[0] && prevs[slot].raw_pass + 1 == pose_pass && prevs[slot].hold_pass + 1 != pose_pass &&
                len3(dj) > 150.0f && len3(da) < 60.0f && len3(dr) > 150.0f) { hold = 1; ++f102_holds; }
            else { prevs[slot].raw_t[0] = m0[12]; prevs[slot].raw_t[1] = m0[13]; prevs[slot].raw_t[2] = m0[14]; }
            prevs[slot].raw_pass = pose_pass;
            if (f102_dbg) printf("F102H p%u hold %d jump %.1f toA %.1f lastToA %.1f%c", pose_pass, hold, len3(dj), len3(da), len3(dr), 10);
        }
        if (mat_inverse(&shown, &inv)) {
            for (int k = 0; k < 3; ++k) {
                Mat16 *m = (Mat16 *)(uintptr_t)(gooey + offs[k]);
                saved[k] = *m;
                if (hold && k == 0) { /* lbp3: F102 CLOSEHOLD: the previous placement, kept as the blend base */
                    mat_mul(&prevs[slot].v[0], &shown, m);
                    prevs[slot].hold_v = prevs[slot].v[0]; prevs[slot].hold_pass = pose_pass; prevs[slot].from_pass[0] = 0;
                    moved = 1;
                    continue;
                }
                const int affine = m->m[15] == 1.0f && m->m[3] == 0.0f && m->m[7] == 0.0f && m->m[11] == 0.0f && mat_finite(m);
                Mat16 v;
                mat_mul(m, &inv, &v);
                if (k == 0) { /* lbp3: B5-POPIT diagnostics */
                    if (!affine) ++b5_pp_aff; else if (!consecutive || !prevs[slot].valid[k]) ++b5_pp_nocons; else if (!memcmp(&prevs[slot].v[k], &v, sizeof(Mat16))) ++b5_pp_same;
                    else { const float *a0 = prevs[slot].v[k].m; const float d0[3] = {v.m[12] - a0[12], v.m[13] - a0[13], v.m[14] - a0[14]}; const float l0 = len3(d0);
                           if (l0 >= cut_distance) ++b5_pp_far; if (l0 > b5_pp_max) b5_pp_max = l0;
                           if (b5_ppdbg) printf("B5PP p%u gooey %llx dV %.1f scale %.4f%c", pose_pass, (unsigned long long)gooey, l0, m->m[0], 10); }
                }
                if (affine && consecutive && prevs[slot].valid[k] && memcmp(&prevs[slot].v[k], &v, sizeof(Mat16))) {
                    const float *a = prevs[slot].v[k].m;
                    const float d[3] = {v.m[12] - a[12], v.m[13] - a[13], v.m[14] - a[14]};
                    if (len3(d) < cut_distance) {
                        Mat16 mid;
                        ui_mat_lerp(&prevs[slot].v[k], &v, fe_real_t, &mid);
                        mat_mul(&mid, &shown, m);
                        moved = 1;
                        prevs[slot].from[k] = prevs[slot].v[k]; prevs[slot].from_pass[k] = pose_pass; /* lbp3: F94 */
                    }
                }
                prevs[slot].v[k] = v;
                prevs[slot].valid[k] = affine;
            }
            if (moved) ++ui_popit_mid;
        }
        prevs[slot].gooey = gooey;
        prevs[slot].pass = pose_pass;
    }
    if (!moved && ph == 1 && ui60 && f102_hold && gooey && cam && mem_readable(gooey, POPIT_M + sizeof(Mat16))) /* lbp3: F102 CLOSEHOLD: the held placement in the next pass's extra frames */
        for (int q = 0; q < 4; ++q) {
            if (prevs[q].gooey != gooey || prevs[q].hold_pass + 1 != pose_pass) continue;
            Mat16 shown;
            memcpy(&shown, (const void *)(uintptr_t)(cam + CAM_TO_WORLD), sizeof(Mat16));
            for (int k = 0; k < 3; ++k) saved[k] = *(Mat16 *)(uintptr_t)(gooey + offs[k]);
            mat_mul(&prevs[q].hold_v, &shown, (Mat16 *)(uintptr_t)(gooey + POPIT_M));
            moved = 1;
            break;
        }
    if (!moved && delay_t < 1.0f && ph == 1 && ui60 && gooey && cam && mem_readable(gooey, POPIT_M + sizeof(Mat16))) { /* lbp3: F94: the placement on its segment, for this extra frame's camera */
        Mat16 shown;
        memcpy(&shown, (const void *)(uintptr_t)(cam + CAM_TO_WORLD), sizeof(Mat16));
        for (int q = 0; q < 4; ++q) {
            if (prevs[q].gooey != gooey) continue;
            int any = 0;
            for (int k = 0; k < 3; ++k) if (prevs[q].from_pass[k] + 1 == pose_pass && prevs[q].valid[k]) any = 1;
            if (!any) break;
            for (int k = 0; k < 3; ++k) {
                Mat16 *m = (Mat16 *)(uintptr_t)(gooey + offs[k]), mid;
                saved[k] = *m;
                if (prevs[q].from_pass[k] + 1 != pose_pass || !prevs[q].valid[k]) continue;
                ui_mat_lerp(&prevs[q].from[k], &prevs[q].v[k], delay_t, &mid);
                mat_mul(&mid, &shown, m);
            }
            moved = 1;
            break;
        }
    }
    if (!moved && ui_anchor && gooey && cam && mem_readable(gooey, POPIT_M + sizeof(Mat16))) {
        const Mat16 *placed = ph == 1 && prev_valid ? &prev_camera : NULL;
        Mat16 shown, inv;
        memcpy(&shown, (const void *)(uintptr_t)(cam + CAM_TO_WORLD), sizeof(Mat16));
        if (placed && memcmp(placed, &shown, sizeof(Mat16)) && mat_inverse(placed, &inv)) {
            mat_mul(&inv, &shown, &delta);
            for (int k = 0; k < 3; ++k) {
                Mat16 *m = (Mat16 *)(uintptr_t)(gooey + offs[k]);
                saved[k] = *m;
                if (m->m[15] == 1.0f && m->m[3] == 0.0f && m->m[7] == 0.0f && m->m[11] == 0.0f) mat_mul(&saved[k], &delta, m);
            }
            moved = 1;
            ++ui_popit_moved;
        }
        ++ui_popit_draws;
    }
    if (ui_dbg && ui_dbg_lines < 30000000 && gooey && cam && mem_readable(gooey, POPIT_M + sizeof(Mat16))) {
        const float *m = (const float *)(uintptr_t)(gooey + POPIT_M), *c = (const float *)(uintptr_t)(cam + CAM_TO_WORLD);
        if (m[0] != 1.0f || m[12] != 0.0f) {
            ++ui_dbg_lines;
            printf("UIDBG %.3f ph%d gooey %llx moved %d scale %.4f M %.3f %.3f %.3f C %.3f %.3f %.3f S %.2f %.2f\n", now_ms(), ph, (unsigned long long)gooey, moved, m[0],
                   m[12], m[13], m[14], c[12], c[13], c[14], ui_screen(cam, &m[12], 0), ui_screen(cam, &m[12], 1));
        }
    }
    if (f102_on && (f102_raw.m[0] != 1.0f || f102_raw.m[12] != 0.0f)) { /* lbp3: F102: the plane as the game left it and as drawn, per present */
        const float *d = (const float *)(uintptr_t)(gooey + POPIT_M);
        printf("F102P %.2f ph%d p%u dt %.4f g %llx moved %d raw %.3f %.3f %.3f s %.4f drawn %.3f %.3f %.3f s %.4f S %.1f %.1f A %.1f %.1f %.1f B %.1f %.1f %.1f%c", now_ms(), ph, pose_pass, ph == 2 ? fe_real_t : delay_t,
               (unsigned long long)gooey, moved, f102_raw.m[12], f102_raw.m[13], f102_raw.m[14], sqrtf(f102_raw.m[0] * f102_raw.m[0] + f102_raw.m[1] * f102_raw.m[1] + f102_raw.m[2] * f102_raw.m[2]),
               d[12], d[13], d[14], sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]), cam ? ui_screen(cam, &d[12], 0) : 0.0f, cam ? ui_screen(cam, &d[12], 1) : 0.0f,
               f102_ab[0], f102_ab[1], f102_ab[2], f102_ab[3], f102_ab[4], f102_ab[5], 10);
    }
    ((PtrFn)GADDR(G_POPIT_DRAW))(gooey);
    if (moved)
        for (int k = 0; k < 3; ++k) memcpy((void *)(uintptr_t)(gooey + offs[k]), &saved[k], sizeof(Mat16));
}
static void ui_anchor_stats(void) {
    if (ui_anchor && ui_popit_draws)
        printf("LBP3 60fps: UIANCHOR: player gooey (Popit, level panels) draws %u, re-placed for the extra frame's camera %u\n", ui_popit_draws,
               ui_popit_moved);
    if (f92_zoom) { printf("LBP3 60fps: F92 ZOOM: half steps %u, steps shown as is %u%c", f92_zhalf, f92_zcut, 10); f92_zhalf = f92_zcut = 0; } /* lbp3: F92 */
    if (f92_wheel) { printf("LBP3 60fps: F92 WHEEL: half steps %u, steps shown as is %u%c", f92_half, f92_cut, 10); f92_half = f92_cut = 0; } /* lbp3: F92 */
    if (f102_holds) { printf("LBP3 60fps: F102 CLOSEHOLD: power-up wheel placements held %u%c", f102_holds, 10); f102_holds = 0; } /* lbp3: F102 */
    if (ui60) printf("LBP3 60fps: UI60: frontend gooey nodes shown at the half step %u (jumps shown as is %u), animated node states %u, tails %u, Popit view placement at the half step %u, components %u (%u words)\n",
                     ui_node_mid, ui_node_cut, ui_anim_mid, ui_tail_mid, ui_popit_mid, ui_comp_mid, ui_comp_words);
    if (ui60 && (b5_pp_far || b5_pp_nocons || b5_pp_aff || b5_pp_same)) printf("LBP3 60fps: B5-POPIT: Popit real-frame draws not blended: moved > %.0f u %u (max %.0f), not consecutive %u, not affine %u, unchanged %u (blended: the half-step count above)%c", cut_distance, b5_pp_far, b5_pp_max, b5_pp_nocons, b5_pp_aff, b5_pp_same, 10);
    b5_pp_far = b5_pp_nocons = b5_pp_aff = b5_pp_same = 0; b5_pp_max = 0;
    ui_node_mid = ui_node_cut = ui_anim_mid = ui_tail_mid = ui_popit_mid = ui_comp_mid = ui_comp_words = 0;
    if (ui_derived) printf("LBP3 60fps: UIPAGES: node layout words at the half step %u (PAGEZERO: slide starts from 0 %u, PAGEEASE: last slide steps eased %u)%c", ui_derived_words, page_zero_words, page_ease_n, 10);
    ui_derived_words = 0; page_zero_words = 0; page_ease_n = 0;
    if (b1_bubble && (cb_n_real || cb_n_cut)) { printf("LBP3 60fps: B6COLLECT BLEND: real frames at the half step %u, extra frames on the segment %u, extra frames as is (N = 2) %u, cut %u, age draws %u%c", cb_n_real, cb_n_extra, cb_n_asis, cb_n_cut, b6_age_draws, 10); cb_n_real = cb_n_extra = cb_n_asis = cb_n_cut = b6_age_draws = 0; }
    if (f115_badge && (f115_n_real || f115_n_cut)) { printf("LBP3 60fps: F115 BADGE: real frames at the half step %u, extra frames on the segment %u, cut %u, overwritten %u%c", f115_n_real, f115_n_extra, f115_n_cut, f115_n_over, 10); f115_n_real = f115_n_extra = f115_n_cut = f115_n_over = 0; }
    if (f112_sub && (f112_sub_blended || f112_sub_cut)) { printf("LBP3 60fps: F112 SUBMENU: More! panel sets blended %u, cut %u, overwritten %u%c", f112_sub_blended, f112_sub_cut, f112_sub_kept, 10); f112_sub_blended = f112_sub_cut = f112_sub_kept = 0; }
    if (ui60) {
        printf("LBP3 60fps: UI hooks cost %.2f ms/s (mid %.2f restore %.2f), records per pass max: anim states %u, components %u, nodes %u, spring states %u blended %u%c", ui_cost_ms / 5.0, ui_cost_mid / 5.0, ui_cost_rest / 5.0,
               ui_rec_max_anims, ui_rec_max_comps, ui_rec_max_nodes, ui_rec_max_sps, ui_sps_mid_count, 10);
        ui_rec_max_sps = ui_sps_mid_count = 0;
        printf("LBP3 60fps: spring primitive calls ph0 %u/%u ph1 %u/%u ph2 %u/%u (out/in window)%c", sps_calls[0][0], sps_calls[0][1], sps_calls[1][0], sps_calls[1][1], sps_calls[2][0], sps_calls[2][1], 10);
        memset(sps_calls, 0, sizeof(sps_calls));
        if (ui_tween_counter || ui_page_slide) { printf("LBP3 60fps: UITWEEN/UIPAGE: component blends skipped (not a normal step) %u%c", ui_comp_skipped, 10); ui_comp_skipped = 0; }
    if (ui_strip) { printf("LBP3 60fps: UISTRIP: strip calls ph0/1/2 %u/%u/%u, extra frames at the half-pass position %u%c", strip_calls[0], strip_calls[1], strip_calls[2], strip_half, 10); memset(strip_calls, 0, sizeof(strip_calls)); strip_half = 0; }
        if (ui_cursor) printf("LBP3 60fps: UICURSOR: cursor steps ph0 %u/%u ph2 %u/%u (out/in window), real frames at the half step %u%c", ui_cur_steps[0][0], ui_cur_steps[0][1], ui_cur_steps[2][0], ui_cur_steps[2][1], ui_cur_blends, 10);
        memset(ui_cur_steps, 0, sizeof(ui_cur_steps)); ui_cur_blends = 0;
        if (ui_trail && (trail_used || trail_guarded)) printf("LBP3 60fps: TRAIL: highlight draws ph0/1/2 %u/%u/%u, trail end at the head 2 presents ago %u, guarded %u%c", trail_draws[0], trail_draws[1], trail_draws[2], trail_used, trail_guarded, 10);
        memset(trail_draws, 0, sizeof(trail_draws)); trail_used = trail_guarded = 0;
        if (ui_dialog && dlg_recorded) printf("LBP3 60fps: UIDIALOG: phase-0 dialog node sets %u, extra frames at the half step %u, cut %u, overwritten in the extra pass %u%c", dlg_recorded, dlg_blended, dlg_cut, dlg_kept, 10);
        dlg_recorded = dlg_blended = dlg_cut = dlg_kept = 0;
        if (ui_script_blends || ui_script_jumps) printf("LBP3 60fps: UISCRIPT: page variables between two steps in the real frame %u, shown as is (new or a jump) %u, changed by the draw %u%c", ui_script_blends, ui_script_jumps, ui_script_kept, 10);
        if (ui_scroll_n) printf("LBP3 60fps: UISCROLL: steps of self-scrolling text between two passes %u%c", ui_scroll_n, 10);
        ui_scroll_n = 0;
        ui_script_blends = ui_script_jumps = ui_script_kept = 0;
        ui_cost_ms = ui_cost_mid = ui_cost_rest = 0; ui_rec_max_anims = ui_rec_max_comps = ui_rec_max_nodes = 0;
    }
    if (ui_spring_blend || comp_dbg == 2) {
        printf("LBP3 60fps: springs: steps per phase 0/1/2 %u/%u/%u, extra-frame blended inputs %u, F112 prompt requests kept %u\n", spring_steps[0], spring_steps[1], spring_steps[2], spring_blends, f112_keep_n); f112_keep_n = 0;
        memset(spring_steps, 0, sizeof(spring_steps)); spring_blends = 0;
    }
    if (comp_dbg == 2) {
        printf("UICALLS comp ph0 %u/%u ph1 %u/%u ph2 %u/%u | anim ph0 %u/%u ph1 %u/%u ph2 %u/%u (out/in window)\n", ui_calls[0][0][0],
               ui_calls[0][0][1], ui_calls[0][1][0], ui_calls[0][1][1], ui_calls[0][2][0], ui_calls[0][2][1], ui_calls[1][0][0], ui_calls[1][0][1],
               ui_calls[1][1][0], ui_calls[1][1][1], ui_calls[1][2][0], ui_calls[1][2][1]);
        memset(ui_calls, 0, sizeof(ui_calls));
    }
    ui_popit_draws = ui_popit_moved = 0;
}
static unsigned char *emit_jump(unsigned char *at, const void *host) { /* movabs rax, host; jmp rax */
    const uintptr_t target = (uintptr_t)host;
    at[0] = 0x48; at[1] = 0xb8;
    memcpy(at + 2, &target, 8);
    at[10] = 0xff; at[11] = 0xe0;
    return at;
}


/* MOONUI=2 (F42 round 5, default with FEOBJ): the My Moon selection marker (green ring/disc, UI shader 828ca39eddbd172f,
 * 25 draws per present) is drawn by the moon UI render at 0x579e76: 0x66f8b0(world, camera) sets "modelViewProj" =
 * camera VP x world (0x272a20, hash 0x356ef243). Its world matrix is composed from the moon pivot (script-placed thing at
 * the origin, uniform scale 5.5) with an offset the logic made for the pivot's NEW state. In the real frame FEOBJ shows the
 * pivot halfway (fe_sets_mid), so the marker came out half a pivot step back in real frames only. Here, in the real frame
 * while that pivot is blended, the marker's world is re-expressed for the pivot the logic placed it for (UIANCHOR's
 * re-projection, in the marker's local frame): world' = A x world, A = the remaining pivot step Q = S inverse(P_mid) P_new S
 * (S = diag(-1,1,1), 3x3) as a rotation about the marker-local point c = (0, 0, 0.402) (the moon centre: the marker's
 * local origin is on the surface, scale 10863 x 0.402 = the moon radius ~4370). Fitted on logged real/extra worlds of two
 * moves (MOONDBG=2, work/tools/moon/fitc.py): basis error 1 of 10863, c the same on both spots; raw difference 306.
 * The extra frame (pivot at P_new) and every other caller are untouched; the moon body and rings keep the halfway pivot
 * (moon turn at 60). LBP3_60FPS_MOONC=<c> overrides 0.402. */
enum { MOON_MVP_CALL = 0x579e76, G_SET_MVP = 0x66f8b0 };
typedef uint64_t (ABI *SetMvpFn)(const Mat16 *world, uint64_t camera);
static ABI uint64_t lbp3_moon_mvp_hook(const Mat16 *world, uint64_t camera) {
    if (moon_dbg == 2 && world && moon_dbg_lines < 20000) {
        ++moon_dbg_lines;
        printf("MOONW %.1f ph%d armed %d w", now_ms(), call_phase ? *call_phase : -1, moon_pv_armed);
        for (int k = 0; k < 16; ++k) printf(" %.5g", world->m[k]);
        if (moon_pv_armed) {
            printf(" new");
            for (int k = 0; k < 16; ++k) printf(" %.5g", moon_pv_new.m[k]);
            printf(" mid");
            for (int k = 0; k < 16; ++k) printf(" %.5g", moon_pv_mid.m[k]);
        }
        printf("\n");
    }
    if (world && moon_pv_armed && !moon_sc_active && call_phase && *call_phase == 2) { /* not when the placement is blended (MOONSCALE) */
        ++moon_marker_seen;
        Mat16 inv, d, w2;
        if (mat_inverse(&moon_pv_mid, &inv)) {
            mat_mul(&inv, &moon_pv_new, &d); /* the pivot step still to come: inverse(P_mid) x P_new */
            float q[9];                      /* Q = S d S, S = diag(-1, 1, 1): the marker's frame is x-mirrored */
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j) q[i * 3 + j] = d.m[i * 4 + j] * ((i == 0) != (j == 0) ? -1.0f : 1.0f);
            const float c[3] = {0.0f, 0.0f, moon_marker_c}; /* marker-local point it turns about (the moon centre) */
            float tq[3];                                    /* c - c Q */
            for (int j = 0; j < 3; ++j) tq[j] = c[j] - (c[0] * q[j] + c[1] * q[3 + j] + c[2] * q[6 + j]);
            for (int j = 0; j < 4; ++j) { /* world' = A world, A = [Q 0; c - cQ 1] (row vectors) */
                for (int i = 0; i < 3; ++i)
                    w2.m[i * 4 + j] = q[i * 3] * world->m[j] + q[i * 3 + 1] * world->m[4 + j] + q[i * 3 + 2] * world->m[8 + j];
                w2.m[12 + j] = world->m[12 + j] + tq[0] * world->m[j] + tq[1] * world->m[4 + j] + tq[2] * world->m[8 + j];
            }
            ++moon_marker_fixed;
            if (moon_dbg == 2 && moon_dbg_lines < 20000) {
                ++moon_dbg_lines;
                printf("MOONOUT %.1f", now_ms());
                for (int k = 0; k < 16; ++k) printf(" %.5g", w2.m[k]);
                printf("\n");
            }
            return ((SetMvpFn)GADDR(G_SET_MVP))(&w2, camera);
        }
    }
    return ((SetMvpFn)GADDR(G_SET_MVP))(world, camera);
}

/* MOONSCALE (F42 round 6, default with MOONUI=2; LBP3_60FPS_MOONSCALE=0 off): the marker draw
 * 0x579960(obj, placement, flags) (calls 0x579129: placement = obj+0x1f0; 0x57a8fd: placement = other+0x2b0) builds the
 * marker mesh from placement floats 0..7: +0x00 vec3 = spot direction in the pivot frame (the slide), +0x10 = size (the
 * grow/shrink), written once per pass by the logic after RenderPrep, so the extra frame repeated the last real frame's
 * values (30 Hz). In the real frame these 8 floats are set to lerp(previous pass, new, fe_real_t) for the call (previous
 * = what the extra frame drew), then put back bit-exactly; a step > 0.3 in any float is shown as is. The marker is then
 * drawn wholly at the half step together with the halfway pivot, so the round-5 world re-projection (lbp3_moon_mvp_hook)
 * is skipped for that draw (it still applies when no blend happens). MOONDBG=3: MDRAW lines. */
enum { MOON_DRAW_CALL1 = 0x579129, MOON_DRAW_CALL2 = 0x57a8fd, G_MOON_DRAW = 0x579960 };
typedef void (ABI *MoonDrawFn)(uint64_t obj, uint64_t placement, uint64_t flags);
static ABI void lbp3_moon_draw_hook(uint64_t obj, uint64_t placement, uint64_t flags) {
    if (moon_dbg == 3 && moon_dbg_lines < 40000 && mem_readable(placement, 0x30) && mem_readable(obj, 0x300)) {
        ++moon_dbg_lines;
        const float *pf = (const float *)(uintptr_t)placement, *of = (const float *)(uintptr_t)obj;
        printf("MDRAW %.1f ph%d armed %d ret %llx obj %llx pl %llx f %llx p", now_ms(), call_phase ? *call_phase : -1, moon_pv_armed,
               (unsigned long long)((uintptr_t)__builtin_return_address(0) - (uintptr_t)g), (unsigned long long)obj,
               (unsigned long long)placement, (unsigned long long)flags);
        for (int k = 0; k < 8; ++k) printf(" %.5g", pf[k]);
        printf(" o20");
        for (int k = 0x20 / 4; k < 0x30 / 4; ++k) printf(" %.5g", of[k]);
        printf(" o220 %.5g d4 %u\n", of[0x220 / 4], *(const uint32_t *)(uintptr_t)(obj + 0xd4));
    }
    if (moon_scale && vr_on && call_phase && *call_phase == 1 && delay_t < 1.0f && moon_sc_from_ok && moon_sc_obj == obj && moon_sc_pass + 1 == moon_pass_no &&
        mem_readable(placement, 0x20) && !memcmp((const void *)(uintptr_t)placement, moon_sc_prev, sizeof(moon_sc_prev))) { /* lbp3: F94: extra frame: the last real frame's segment at delay_t */
        float *pf = (float *)(uintptr_t)placement, now[8], mid[8];
        memcpy(now, pf, sizeof(now));
        for (int k = 0; k < 8; ++k) mid[k] = moon_sc_from[k] + (now[k] - moon_sc_from[k]) * delay_t;
        memcpy(pf, mid, sizeof(mid));
        moon_sc_active = 1;
        ((MoonDrawFn)GADDR(G_MOON_DRAW))(obj, placement, flags);
        moon_sc_active = 0;
        if (!memcmp(pf, mid, sizeof(mid))) memcpy(pf, now, sizeof(now)); /* exact restore */
        return;
    }
    if (moon_scale && call_phase && *call_phase == 2 && mem_readable(placement, 0x20)) {
        float *pf = (float *)(uintptr_t)placement, now[8], mid[8];
        memcpy(now, pf, sizeof(now));
        int blend = 0;
        if (moon_sc_obj == obj && moon_sc_pass + 1 == moon_pass_no && memcmp(moon_sc_prev, now, sizeof(now))) {
            blend = 1;
            for (int k = 0; k < 8; ++k) {
                if (!(fabsf(now[k] - moon_sc_prev[k]) < 0.3f)) blend = 0; /* a jump: shown as is */
                mid[k] = moon_sc_prev[k] + (now[k] - moon_sc_prev[k]) * fe_real_t;
            }
        }
        moon_sc_from_ok = blend; if (blend) memcpy(moon_sc_from, moon_sc_prev, sizeof(moon_sc_from)); /* lbp3: F94 */
        memcpy(moon_sc_prev, now, sizeof(now)); moon_sc_obj = obj; moon_sc_pass = moon_pass_no;
        if (blend) {
            memcpy(pf, mid, sizeof(mid));
            moon_sc_active = 1;
            ((MoonDrawFn)GADDR(G_MOON_DRAW))(obj, placement, flags);
            moon_sc_active = 0;
            if (!memcmp(pf, mid, sizeof(mid))) memcpy(pf, now, sizeof(now)); /* exact restore */
            ++moon_sc_blended;
            return;
        }
    }
    ((MoonDrawFn)GADDR(G_MOON_DRAW))(obj, placement, flags);
}

/* UIPROMPT (F53; LBP3_60FPS_UIPROMPT=0/1). Button prompts drawn as a list of 0xa0-byte entries by
 * 0x950ce0(entry, owner, rect, first) (calls 0x63318d: gooey prompt bar, entries owner+0x40 / count +0x48;
 * 0x94048f: world-placed prompt list, entries +0x298 / count +0x2a0), e.g. the My Moon "Edit / Delete / More" buttons
 * that pop in next to a level spot. Their pop-in (scale/turn/slide floats in the entry) is stepped once per pass by the
 * logic after RenderPrep, so the extra frame repeated the last real frame (30 fps). In the real frame (phase 2) every
 * changed float of the entry is drawn at lerp(previous pass, new, fe_real_t) (the UI60 time base: the extra frame of the
 * next pass shows the new state) and put back bit-exactly right after the call. Safety: only entries whose extra frame
 * of this pass drew exactly what the last real frame drew (the 30 Hz signature; some gooey prompt bars are stepped per
 * present and are left alone), and identity words (+0x00..+0x2f: type id, text, icon) unchanged since the last pass. LBP3_60FPS_PROMPTDBG=1: PROMPT
 * lines (every draw's floats +0x30..+0x9f). */
enum { PROMPT_CALL1 = 0x63318d, PROMPT_CALL2 = 0x94048f, G_PROMPT_DRAW = 0x950ce0, PROMPT_WORDS = 0xa0 / 4, PROMPT_ID_WORDS = 0x30 / 4, PROMPT_MAX = 64 };
typedef void (ABI *PromptDrawFn)(uint64_t entry, uint64_t owner, uint64_t rect, uint64_t first);
typedef struct { uint64_t e; uint32_t pass, base_valid, held_pass; uint32_t last[PROMPT_WORDS], base[PROMPT_WORDS]; } PromptRec;
static PromptRec prompt_recs[PROMPT_MAX];
static int prompt_float_ok(uint32_t w) { /* zero, or a normal float of magnitude 1e-4 .. 1e6 */
    if (!(w & 0x7fffffffu)) return 1;
    const uint32_t e = (w >> 23) & 0xff;
    return e >= 127 - 14 && e <= 127 + 20;
}
/* F53 follow-up: only the entry's own pop-in animation is blended: +0x34 = the spring's scale (Verlet x; +0x38 = x_prev,
 * not drawn), consumed at 0x950d0f / 0x950f34 (scale x +0x80 into the pushed matrix). PROMPTDBG logs on My Moon: per pass
 * only +0x34/+0x38 change during the pop-in (+0x30, +0x64, +0x74, +0x84, +0x88 change rarely: appearance/layout). Blending
 * every changed float also moved layout words that other fields depend on (level map: camera-derived values; the jitter
 * agent saw TAA rim flicker 19-27 -> 100-211 px/present with UIPROMPT on). */
static int prompt_all; /* LBP3_60FPS_PROMPTALL=1: diagnostics, old rule (every changed float) */
static int prompt_field_ok(int off) { return prompt_all || off == 0x34; }
static ABI void lbp3_prompt_draw_hook(uint64_t entry, uint64_t owner, uint64_t rect, uint64_t first) {
    const int ph = call_phase ? *call_phase : -1;
    if (fc.hide_ui) { /* FREECAM hide UI (R17, F70 also without the free camera): world button prompts too */
        static double last; static int n;
        if (getenv("LBP3_FREECAM_TRACE") && n < 6 && now_ms() - last > 2000) { /* diagnostics: guest return chain */
            last = now_ms(); ++n;
            uint64_t *fp = (uint64_t *)__builtin_frame_address(0);
            printf("FCTRACE prompt ret %llx", (unsigned long long)((uintptr_t)__builtin_return_address(0) - (uintptr_t)g));
            uint64_t *bp = (uint64_t *)(uintptr_t)fp[0];
            for (int i = 0; i < 14 && bp && mem_readable((uint64_t)(uintptr_t)bp, 16); ++i) {
                printf(" %llx", (unsigned long long)(bp[1] - (uint64_t)(uintptr_t)g)); bp = (uint64_t *)(uintptr_t)bp[0];
            }
            printf("%c", 10);
        }
        return;
    }
    uint32_t *cur = (uint32_t *)(uintptr_t)entry;
    if (prompt_dbg && entry && prompt_dbg_lines < 60000) {
        ++prompt_dbg_lines;
        printf("PROMPT %.1f p%u ph%d ret %llx e %llx id %x f", now_ms(), moon_pass_no, ph, (unsigned long long)((uintptr_t)__builtin_return_address(0) - (uintptr_t)g),
               (unsigned long long)entry, cur[0x10 / 4]);
        for (int w = PROMPT_ID_WORDS; w < PROMPT_WORDS; ++w) { float f; memcpy(&f, &cur[w], 4); printf(" %.5g", f); }
        printf("\n");
    }
    if (!ui_prompt || (ph != 1 && ph != 2) || !entry) { ((PromptDrawFn)GADDR(G_PROMPT_DRAW))(entry, owner, rect, first); return; }
    if (ph == 1) { /* extra frame: note whether it repeats the last real frame's entry (stepped once per pass after RenderPrep) */
        for (int i = 0; i < PROMPT_MAX; ++i)
            if (prompt_recs[i].e == entry) {
                PromptRec *q = &prompt_recs[i];
                if (q->pass + 1 == moon_pass_no && !memcmp(q->last, (const void *)(uintptr_t)entry, sizeof(q->last))) {
                    q->held_pass = moon_pass_no;
                    if (vr_on && delay_t < 1.0f && q->base_valid && !memcmp(q->base, q->last, PROMPT_ID_WORDS * 4)) { /* lbp3: F94: extra frame: the last real frame's segment at delay_t */
                        enum { W = 0x34 / 4 };
                        const uint32_t a = q->base[W], b = q->last[W];
                        float fa, fb;
                        memcpy(&fa, &a, 4); memcpy(&fb, &b, 4);
                        if (a != b && prompt_float_ok(a) && prompt_float_ok(b) && fabsf(fb - fa) < 1e4f) {
                            const float m = fa + (fb - fa) * delay_t;
                            uint32_t mw;
                            memcpy(&mw, &m, 4);
                            cur[W] = mw;
                            ((PromptDrawFn)GADDR(G_PROMPT_DRAW))(entry, owner, rect, first);
                            if (cur[W] == mw) cur[W] = b;
                            return;
                        }
                    }
                }
                break;
            }
        ((PromptDrawFn)GADDR(G_PROMPT_DRAW))(entry, owner, rect, first);
        return;
    }
    ++prompt_draws;
    int k = -1, free_k = -1, old_k = 0;
    for (int i = 0; i < PROMPT_MAX; ++i) {
        if (prompt_recs[i].e == entry) { k = i; break; }
        if (free_k < 0 && prompt_recs[i].pass + 2 < moon_pass_no) free_k = i;
        if (prompt_recs[i].pass < prompt_recs[old_k].pass) old_k = i;
    }
    if (k < 0) { k = free_k >= 0 ? free_k : old_k; memset(&prompt_recs[k], 0, sizeof(prompt_recs[k])); prompt_recs[k].e = entry; }
    PromptRec *r = &prompt_recs[k];
    if (r->pass != moon_pass_no) { /* first real draw of this pass: the last pass's values are the blend base */
        r->base_valid = r->pass && r->pass + 1 == moon_pass_no;
        if (r->base_valid) memcpy(r->base, r->last, sizeof(r->base));
        r->pass = moon_pass_no;
        memcpy(r->last, cur, sizeof(r->last));
    }
    uint32_t now[PROMPT_WORDS], mid[PROMPT_WORDS];
    uint8_t lerped[PROMPT_WORDS] = {0};
    int any = 0;
    memcpy(now, cur, sizeof(now));
    if (r->base_valid && r->held_pass == moon_pass_no && !memcmp(r->base, now, PROMPT_ID_WORDS * 4) && !memcmp(r->last, now, sizeof(now))) {
        for (int w = PROMPT_ID_WORDS; w < PROMPT_WORDS; ++w) {
            if (!prompt_field_ok(w * 4)) continue; /* whitelist: the pop-in spring only (F53 follow-up) */
            const uint32_t a = r->base[w], b = now[w];
            if (a == b || !prompt_float_ok(a) || !prompt_float_ok(b)) continue;
            float fa, fb, m;
            memcpy(&fa, &a, 4); memcpy(&fb, &b, 4);
            if (!(fabsf(fb - fa) < 1e4f)) continue;
            m = fa + (fb - fa) * fe_real_t;
            memcpy(&mid[w], &m, 4);
            lerped[w] = 1; any = 1;
            if (prompt_dbg && prompt_dbg_lines < 60000) { ++prompt_dbg_lines; printf("PBLEND p%u ret %llx e %llx +%x %g -> %g%c", moon_pass_no,
                (unsigned long long)((uintptr_t)__builtin_return_address(0) - (uintptr_t)g), (unsigned long long)entry, w * 4, fa, fb, 10); }
        }
    }
    if (any) {
        for (int w = 0; w < PROMPT_WORDS; ++w) if (lerped[w]) { cur[w] = mid[w]; ++prompt_words; }
        ++prompt_blended;
    }
    ((PromptDrawFn)GADDR(G_PROMPT_DRAW))(entry, owner, rect, first);
    if (any)
        for (int w = 0; w < PROMPT_WORDS; ++w)
            if (lerped[w]) { if (cur[w] == mid[w]) cur[w] = now[w]; else ++prompt_kept; } /* exact restore; a write by the draw wins */
}

/* ---- lbppc: TEARDOWN (see tf_on): drop every record whose write target came from an earlier part of the pass or an earlier pass ----
 * Systems whose targets come from a live list or the game's own call at the time of the write (objects / PLAYERFIX on the world's PPos
 * list, BONETHINGS candidates, mesh times, collect bubbles, strips, prompts, the wheel / zoom arguments) keep only values; their
 * tables are emptied too so nothing from the old level is taken as "the previous pass". Pending restores are discarded, never applied
 * (the blended values are in objects the teardown frees, or in live ones where they are one present's half step). The pass counters
 * move on by 2, so no "consecutive pass" test can join a pass before the flush to one after it. Static image blocks (springs, the
 * loading UI, the badge, the render camera) keep their own restores. */
static uint64_t tf_world, tf_level; static int tf_lstate = -2; static uint32_t tf_loads_seen; static double tf_prep_ms;
static uint64_t tf_prep_seq, tf_end_seq; static uint32_t tf_drop_pass; static unsigned tf_lines;
static void teardown_drop(const char *why) {
    unsigned n_ui = (unsigned)(ui_nnodes + ui_nanims + ui_ntails + ui_ncomps + ui_nsps + ui_ncur), n_carry = (unsigned)(ui_ncarry + pe_ncarry), n_dlg = 0, n_poses = 0;
    const unsigned n_fe = (unsigned)(fe_saved_n + (size_t)fe_nsets + (size_t)fe_nsets_x + (size_t)fe_nposes_x + (size_t)fe_nposes), n_mesh = mt_rmod_n + mt_mod_n;
    const size_t n_dj = dj_n, n_obj = prev_used;
    /* UI60 window, restores and carries (ui_nodes_restore, page ease, cursor carry, delay journal) */
    ui_menu_pending = 0; ui_node_window = 0;
    ui_nnodes = ui_nanims = ui_ntails = ui_ncomps = ui_nsps = ui_ncur = 0;
    ui_nodes_mod = ui_anims_mod = ui_tails_mod = ui_comps_mod = ui_sps_mod = ui_cur_mod = 0;
    ui_ncarry = 0; pe_ncarry = 0; memset(pe_steps, 0, sizeof(pe_steps));
    ui_script_drop(); /* lbppc: UISCRIPT */
    ++hs_gen; pz_gen[0] = ++pz_gen_n; pz_gen[1] = ++pz_gen_n;
    dj_n = 0;
    for (int i = 0; i < DLG_MAX; ++i) n_dlg += dlg[i].node != 0;
    memset(dlg, 0, sizeof(dlg)); dlg_pass += 2;
    for (int i = 0; i < F112_SUB_MAX; ++i) n_dlg += f112_subs[i].mod != 0;
    memset(ui_grows, 0, sizeof(ui_grows)); /* lbppc: UIGROW */
    memset(f112_subs, 0, sizeof(f112_subs));
    /* frontend things (FEOBJ, script sets, FEANIM poses and their F94 copies) */
    fe_saved_n = 0; fe_nsets = 0; fe_sets_mod = 0; fe_nsets_x = 0; fe_sets_x_mod = 0; memset(fe_sets_x_on, 0, sizeof(fe_sets_x_on));
    fe_nposes = 0; fe_poses_mod = 0; fe_nposes_x = 0; memset(fe_pose_x, 0, sizeof(fe_pose_x)); memset(fe_pose_xm, 0, sizeof(fe_pose_xm));
    fe_pose_window = 0; fe_window = 0; fe_nderived = 0; fe_prev_n = 0; fe_prev_world = 0; fe_world = 0;
    /* PLAYERFIX restore, mesh times (REVEALDELAY), object history (the next real frame starts it over as at a level change) */
    pfx_n = 0; alt_test_p = 0;
    mt_rmod_n = 0; mt_mod_n = 0; memset(mt_tab, 0, sizeof(mt_tab)); mt_real_pass += 2; mt_extra_pass += 2;
    if (prev_pos) memset(prev_pos, 0, prev_cap * sizeof(PrevPos));
    prev_used = 0; obj_world = 0; obj_pass += 2;
    if (bone_recs) memset(bone_recs, 0, BONE_CAP * sizeof(BoneRec));
    bone_n = 0; bone_world = 0; bone_ncand = 0; bone_seq += 2;
    /* creature poses (X / POSEDELAY / POSEMID): arrays of creatures the teardown frees */
    pose_lock_take();
    for (unsigned k = 0; k < nposes; ++k) if (poses[k].creature) { ++n_poses; pose_free(&poses[k]); }
    nposes = 0;
    pose_lock_give();
    /* value-only tables keyed by object address */
    memset(cb_trk, 0, sizeof(cb_trk)); memset(strip_prev, 0, sizeof(strip_prev)); memset(f92_g, 0, sizeof(f92_g)); memset(f92_it, 0, sizeof(f92_it));
    memset(prevs, 0, sizeof(prevs)); memset(prompt_recs, 0, sizeof(prompt_recs));
    pose_pass += 2; moon_pass_no += 2; pe_pass += 2;
    tf_drop_pass = pose_pass;
    if (why) ++tf_flushes; /* (NULL: a second drop in the same pass, at 0xbc16) */
    if (why && (tf_lines < 200 || tf_flushes % 100 == 0)) {
        ++tf_lines;
        printf("LBP3 60fps: TEARDOWN: %s: records dropped (flush %u): ui %u, carries %u, delay journal %zu, poses %u, objects %zu, dialog/submenu %u, "
               "frontend %u, mesh times %u; pending restores discarded%c", why, tf_flushes, n_ui, n_carry, n_dj, n_poses, n_obj, n_dlg, n_fe, n_mesh, 10);
    }
}
static void tf_read(uint64_t game, uint64_t *world, uint64_t *level, int *lstate) {
    *level = game && mem_readable(game + 0x70, 8) ? RD64(game + 0x70) : 0;
    *lstate = *level && mem_readable(*level + 0x40, 8) ? (RD8(*level + 0x45) & 0xfe) : -1;
    *world = game ? world_of(game) : 0;
}
/* the pass start (lbp3_render_prep_hook, before the extra frames): what happened since the last pass's 0xbc16 */
static void teardown_check_prep(uint64_t game) {
    const double t = now_ms();
    const uint64_t seq = fr_seq;
    if (fr_on && seq - fr_pass_start > fr_pass_max) fr_pass_max = seq - fr_pass_start;
    fr_pass_start = seq;
    if (!tf_on || !mode) return;
    uint64_t world, level; int lstate;
    tf_read(game, &world, &level, &lstate);
    char why[160]; why[0] = 0;
    if (tf_lstate != -2) {
        const uint32_t loads = tf_load_flips;
        if (world != tf_world) snprintf(why, sizeof(why), "world changed (%llx -> %llx) before pass %u", (unsigned long long)tf_world, (unsigned long long)world, pose_pass + 1);
        else if (level != tf_level || lstate != tf_lstate) snprintf(why, sizeof(why), "level changed (%llx state %d -> %llx state %d) before pass %u", (unsigned long long)tf_level, tf_lstate, (unsigned long long)level, lstate, pose_pass + 1);
        else if (loads != tf_loads_seen) snprintf(why, sizeof(why), "loading screen (%u flips) before pass %u", loads - tf_loads_seen, pose_pass + 1);
        else if (tf_prep_ms > 0.0 && t - tf_prep_ms > 250.0) snprintf(why, sizeof(why), "main loop paused %.0f ms before pass %u", t - tf_prep_ms, pose_pass + 1);
        else if (fr_on && seq - tf_end_seq > tf_mass) snprintf(why, sizeof(why), "%llu game frees since the last pass, before pass %u", (unsigned long long)(seq - tf_end_seq), pose_pass + 1);
    }
    if (why[0]) teardown_drop(why);
    tf_world = world; tf_level = level; tf_lstate = lstate; tf_loads_seen = tf_load_flips; tf_prep_ms = t; tf_prep_seq = seq;
}
static int tf_changed_in_pass(uint64_t game, char *why, size_t size) {
    uint64_t world, level; int lstate;
    tf_read(game, &world, &level, &lstate);
    if (world != tf_world) { snprintf(why, size, "world changed during pass %u (%llx -> %llx)", pose_pass, (unsigned long long)tf_world, (unsigned long long)world); return 1; }
    if (level != tf_level || lstate != tf_lstate) { snprintf(why, size, "level changed during pass %u (state %d -> %d)", pose_pass, tf_lstate, lstate); return 1; }
    if (tf_loads_seen != tf_load_flips) { snprintf(why, size, "loading screen during pass %u", pose_pass); return 1; }
    if (fr_on && fr_seq - tf_prep_seq > tf_mass) { snprintf(why, size, "%llu game frees during pass %u", (unsigned long long)(fr_seq - tf_prep_seq), pose_pass); return 1; }
    return 0;
}
/* the UI60 window's close (ui_nodes_mid, after the frontend update / UI manager update / #9): 1 = no blends this pass */
static int teardown_check_window(void) {
    if (!tf_on || !mode || tf_lstate == -2) return 0;
    if (tf_drop_pass == pose_pass) return 1;
    char why[160];
    if (!tf_changed_in_pass(RD64(GADDR(D_GAME)), why, sizeof(why))) return 0;
    ++tf_in_pass;
    teardown_drop(why);
    return 1;
}
/* 0xbc16, before the restores: a teardown inside this pass discards them */
static int teardown_check_end(uint64_t game) {
    int r = 0;
    if (tf_on && mode && tf_lstate != -2) {
        char why[160];
        if (tf_drop_pass == pose_pass) { teardown_drop(NULL); r = 1; } /* records made after this pass's flush are of the dying level too */
        else if (tf_changed_in_pass(game, why, sizeof(why))) { ++tf_in_pass; teardown_drop(why); r = 1; }
        if (r) { tf_read(game, &tf_world, &tf_level, &tf_lstate); tf_loads_seen = tf_load_flips; }
    }
    tf_end_seq = fr_seq;
    return r;
}
/* F42 round 5: shader parameter setter 0x272a20(params + 0x60, params + 0x460, name, hash, data, count) (the gooey/UI
 * renderer's named constants, e.g. "modelViewProj" hash 0x356ef243 from the matrix-stack functions 0x670d70 .. 0x671450).
 * Entered through a jump at its entry; the first 14 bytes run from a trampoline. */
enum { G_SHADER_PARAM = 0x272a20, MVP_HASH = 0x356ef243 };
typedef uint64_t (ABI *ShaderParamFn)(uint64_t a, uint64_t b, uint64_t name, uint32_t hash, const float *data, uint32_t count, uint64_t a7);
static unsigned char *mvp_tramp;
/* F47 diagnostic (LBP3_60FPS_PAGEDBG=1 + _PAGEDBG_TRIG=<file>): every shader parameter set (hash, count, data, phase,
 * return chain) for 16 passes after the trigger file appears (deleted then). PPARAM lines. */
/* F56 diagnostics (LBP3_60FPS_POSEWDBG=1, with PAGEDBG=1 + _PAGEDBG_TRIG: only while that 16-pass window is open):
 * every call of the pose-locals writer 0x2db030 from its four call sites (ported from F49 PZDBG=6). PZP lines. */
typedef uint64_t (ABI *Fn5)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
static int posew_dbg; static unsigned posew_lines;
static const uint32_t posew_sites[4] = {0x2e2b3d, 0x2e2f3c, 0x86fcd2, 0x86fdc6};
static uint64_t posew_call(int k, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e) {
    if (page_dbg_left > 0 && posew_lines < 60000) {
        ++posew_lines;
        uint64_t ret[4] = {0}; uint64_t fp = *(const uint64_t *)__builtin_frame_address(0);
        for (int q = 0; q < 4 && fp && mem_readable(fp, 16); ++q) { ret[q] = RD64(fp + 8) - (uint64_t)(uintptr_t)g; fp = RD64(fp); }
        printf("PZP %.1f pass %u site %x ph %d a %llx b %llx c %llx d %llx n %llu ret %llx %llx %llx %llx%c", now_ms(), pose_pass, posew_sites[k],
               call_phase ? *call_phase : -1, (unsigned long long)a, (unsigned long long)b, (unsigned long long)c, (unsigned long long)d,
               (unsigned long long)e, (unsigned long long)ret[0], (unsigned long long)ret[1], (unsigned long long)ret[2], (unsigned long long)ret[3], 10);
    }
    return ((Fn5)GADDR(0x2db030))(a, b, c, d, e);
}
static ABI uint64_t lbp3_posew0(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e) { return posew_call(0, a, b, c, d, e); }
static ABI uint64_t lbp3_posew1(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e) { return posew_call(1, a, b, c, d, e); }
static ABI uint64_t lbp3_posew2(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e) { return posew_call(2, a, b, c, d, e); }
static ABI uint64_t lbp3_posew3(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e) { return posew_call(3, a, b, c, d, e); }
static ABI uint64_t lbp3_shader_param_hook(uint64_t a, uint64_t b, uint64_t name, uint32_t hash, const float *data, uint32_t count, uint64_t a7) {
    static int pd_hash_init; static uint32_t pd_hash; /* lbp3: F102: LBP3_60FPS_PAGEDBG_HASH=<hex>: PPARAM only for that parameter hash */
    if (!pd_hash_init) { const char *hv = getenv("LBP3_60FPS_PAGEDBG_HASH"); pd_hash = hv && *hv ? (uint32_t)strtoul(hv, NULL, 16) : 0; pd_hash_init = 1; }
    if (page_dbg && page_dbg_left > 0 && page_dbg_lines < 400000 && data && count && count <= 16 && (!pd_hash || hash == pd_hash)) {
        uint64_t ret[5] = {0}; uint64_t fp = *(const uint64_t *)__builtin_frame_address(0);
        ret[0] = (uint64_t)(uintptr_t)__builtin_return_address(0) - (uint64_t)(uintptr_t)g;
        for (int k = 1; k < 5 && fp && mem_readable(fp, 16); ++k) { ret[k] = RD64(fp + 8) - (uint64_t)(uintptr_t)g; fp = RD64(fp); }
        ++page_dbg_lines;
        printf("PPARAM %.1f p%u ph%d dt %.4f h %08x n %u ret %llx %llx %llx %llx %llx d", now_ms(), moon_pass_no, call_phase ? *call_phase : -1, delay_t, hash, count, /* lbp3: F102: dt = delay_t (which extra) */
               (unsigned long long)ret[0], (unsigned long long)ret[1], (unsigned long long)ret[2], (unsigned long long)ret[3], (unsigned long long)ret[4]);
        for (uint32_t k = 0; k < count * 4 && k < 16; ++k) printf(" %.4g", data[k]);
        printf("%c", 10);
    }
    if (moon_dbg == 1 && hash == MVP_HASH && count == 4 && moon_dbg_lines < 200000) {
        const float l0 = sqrtf(data[0] * data[0] + data[1] * data[1] + data[2] * data[2]);
        if (l0 > 5000.0f) {
            uint64_t ret[4] = {0}; uint64_t fp = *(const uint64_t *)__builtin_frame_address(0);
            ret[0] = (uint64_t)(uintptr_t)__builtin_return_address(0) - (uint64_t)(uintptr_t)g;
            for (int k = 1; k < 4 && fp && mem_readable(fp, 16); ++k) { ret[k] = RD64(fp + 8) - (uint64_t)(uintptr_t)g; fp = RD64(fp); }
            ++moon_dbg_lines;
            printf("MVP %.1f ph%d armed %d ret %llx %llx %llx %llx m", now_ms(), call_phase ? *call_phase : -1, moon_pv_armed,
                   (unsigned long long)ret[0], (unsigned long long)ret[1], (unsigned long long)ret[2], (unsigned long long)ret[3]);
            for (int k = 0; k < 16; ++k) printf(" %.4g", data[k]);
            printf("\n");
        }
    }
    return ((ShaderParamFn)(void *)mvp_tramp)(a, b, name, hash, data, count, a7); /* a7: stack argument of 7-argument callers */
}
static void hide_probe_install(unsigned char *code);
#include <xmmintrin.h>
void lbp3_mouse_init(unsigned char *image);
extern volatile uint64_t lbp3_mouse_cursor_set; /* runtime_lbp3_mouse.c (R18g) */
ABI __m128 lbp3_mouse_vel_hook(uint64_t obj, uint32_t mask, int submode, int *kind); /* runtime_lbp3_mouse.c (R18d) */
static void fc_emit_stubs(unsigned char *code) { /* before the code block is made read/execute */
    hide_probe_install(code); /* F70 diagnostics, off by default */
    emit_jump(code + 2048, (const void *)lbp3_sim_step_hook); /* FREECAM (R17) */
    emit_jump(code + 3584, (const void *)lbp3_mouse_vel_hook); /* R18d: Popit cursor velocity */
    { /* R18g: 0x6f5276 call 0x54c4a0(set, ...) builds the Popit cursor point set (brush outline / box / tether, F62):
       * mov r11, &lbp3_mouse_cursor_set; mov [r11], rdi; mov r11, 0x54c4a0; jmp r11 */
        unsigned char *c = code + 3616;
        const uint64_t var = (uint64_t)(uintptr_t)&lbp3_mouse_cursor_set, tgt = (uint64_t)GADDR(0x54c4a0);
        c[0] = 0x49; c[1] = 0xbb; memcpy(c + 2, &var, 8);
        c[10] = 0x49; c[11] = 0x89; c[12] = 0x3b;
        c[13] = 0x49; c[14] = 0xbb; memcpy(c + 15, &tgt, 8);
        c[23] = 0x41; c[24] = 0xff; c[25] = 0xe3;
    }
    emit_jump(code + 2064, (const void *)lbp3_frame_ui_hook);
    emit_jump(code + 2080, (const void *)lbp3_frontend_render_get_hook);
    code[2096] = 0xc3; /* ret: the hidden UI callbacks */
    unsigned char *fc_gooey_stubs = code + 2112; /* FREECAM hide UI: mov r11, &fc_hide_now; cmp byte [r11], 0; jne skip;
                                                   * mov r11, 0x654010; jmp r11; skip: xor eax, eax; ret */
    for (size_t i = 0; i < sizeof(fc_gooey_sites) / sizeof(fc_gooey_sites[0]); ++i) {
        unsigned char *c = fc_gooey_stubs + 32 * i;
        const uint64_t flag = (uint64_t)(uintptr_t)&fc_hide_now, tgt = (uint64_t)GADDR(fc_gooey_sites[i].target);
        c[0] = 0x49; c[1] = 0xbb; memcpy(c + 2, &flag, 8);
        c[10] = 0x41; c[11] = 0x80; c[12] = 0x3b; c[13] = 0x00;
        c[14] = 0x75; c[15] = 0x0d;
        c[16] = 0x49; c[17] = 0xbb; memcpy(c + 18, &tgt, 8);
        c[26] = 0x41; c[27] = 0xff; c[28] = 0xe3;
        c[29] = 0x31; c[30] = 0xc0; c[31] = 0xc3;
    }
}
/* F70 diagnostics (LBP3_HIDEUI_PROBE=<hex fn>[,<hex fn>...]): every direct call / tail jmp to those functions goes through a
 * stub that skips the call (returns 0) while fc_hide_now is set and counts the skips per call site (HIDEPROBE lines every 5 s).
 * Finds the draw path of UI that Hide HUD / UI does not remove yet. Never on by default. */
static ABI void hp_log(uint64_t rbp, uint32_t n) { /* first skips per site: guest return chain */
    static unsigned lines[HP_MAX];
    if (n >= HP_MAX || lines[n] >= 3) return;
    ++lines[n];
    printf("HIDEPROBE chain site %x:", hp_site[n]);
    uint64_t *bp = (uint64_t *)(uintptr_t)rbp;
    for (int i = 0; i < 16 && bp && mem_readable((uint64_t)(uintptr_t)bp, 16); ++i) {
        const uint64_t r = bp[1];
        printf(" %llx", (unsigned long long)(r >= (uint64_t)(uintptr_t)g && r < (uint64_t)(uintptr_t)g + 0x2000000 ? r - (uint64_t)(uintptr_t)g : r));
        bp = (uint64_t *)(uintptr_t)bp[0];
    }
    printf("%c", 10);
}
static void hide_probe_install(unsigned char *code) {
    const char *v = getenv("LBP3_HIDEUI_PROBE");
    if (!v || !*v) return;
    uint32_t tg[16]; int nt = 0;
    for (const char *q = v; *q && nt < 16;) { char *e; const unsigned long x = strtoul(q, &e, 16); if (e == q) break; tg[nt++] = (uint32_t)x; q = *e ? e + 1 : e; }
    for (uint32_t i = 0x1000; i < 0xe00000 && hp_n < HP_MAX; ++i) {
        if (g[i] != 0xe8 && g[i] != 0xe9) continue;
        int32_t rel; memcpy(&rel, g + i + 1, 4);
        const int64_t t = (int64_t)i + 5 + rel;
        for (int k = 0; k < nt; ++k) {
            if (t != tg[k]) continue;
            unsigned char *c = code + 0x1000 + 128 * hp_n;
            const uint64_t flag = (uint64_t)(uintptr_t)&fc_hide_now, tgt = (uint64_t)GADDR(tg[k]), cnt = (uint64_t)(uintptr_t)&hp_cnt[hp_n];
            c[0] = 0x49; c[1] = 0xbb; memcpy(c + 2, &flag, 8);
            c[10] = 0x41; c[11] = 0x80; c[12] = 0x3b; c[13] = 0x00;
            c[14] = 0x75; c[15] = 0x0d;
            c[16] = 0x49; c[17] = 0xbb; memcpy(c + 18, &tgt, 8);
            c[26] = 0x41; c[27] = 0xff; c[28] = 0xe3;
            c[29] = 0x49; c[30] = 0xbb; memcpy(c + 31, &cnt, 8);
            c[39] = 0xf0; c[40] = 0x41; c[41] = 0xff; c[42] = 0x03;
            /* mov rdi, rbp; mov esi, n; sub rsp, 8; movabs rax, hp_log; call rax; add rsp, 8; xor eax, eax; ret */
            const uint64_t lg = (uint64_t)(uintptr_t)hp_log; const uint32_t nn = (uint32_t)hp_n;
            c[43] = 0x48; c[44] = 0x89; c[45] = 0xef; c[46] = 0xbe; memcpy(c + 47, &nn, 4);
            c[51] = 0x48; c[52] = 0x83; c[53] = 0xec; c[54] = 0x08; c[55] = 0x48; c[56] = 0xb8; memcpy(c + 57, &lg, 8);
            c[65] = 0xff; c[66] = 0xd0; c[67] = 0x48; c[68] = 0x83; c[69] = 0xc4; c[70] = 0x08; c[71] = 0x31; c[72] = 0xc0; c[73] = 0xc3;
            if (retarget_call(i, c)) hp_site[hp_n++] = i;
        }
    }
    printf("LBP3: HIDEPROBE: %d call sites%c", hp_n, 10);
}
static void hide_probe_report(void) {
    for (int i = 0; i < hp_n; ++i) if (hp_cnt[i]) { printf("HIDEPROBE site %x skipped %u%c", hp_site[i], hp_cnt[i], 10); hp_cnt[i] = 0; }
}
/* lbp3: F86c diagnostics (LBP3_TELEPORT_DEBUG=2): every direct call of the creature state setter 0x101340(creature, state, a, b)
 * goes through a logger that prints the caller for the states that end a life (5) and other changes of player 1's creature, so a
 * respawn after a teleport can be traced to the game code that decided it. Never on by default. */
typedef void (ABI *TpStateFn)(uint64_t cr, uint32_t state, uint32_t a, uint32_t b);
static ABI void tp_state_probe(uint64_t cr, uint32_t state, uint32_t a, uint32_t b) {
    const uint64_t ret = (uint64_t)(uintptr_t)__builtin_return_address(0);
    if (state != 0 && tp.trace_until > now_ms()) {
        const uint64_t r = ret >= (uint64_t)(uintptr_t)g && ret < (uint64_t)(uintptr_t)g + 0x2000000 ? ret - (uint64_t)(uintptr_t)g : ret;
        printf("TPSTATE creature %llx state %u -> %u (%u %u) from %llx\n", (unsigned long long)cr, cr && mem_readable(cr, 0xef0) ? RD8(cr + 0xee0) : 999,
               state, a, b, (unsigned long long)r);
    }
    ((TpStateFn)GADDR(0x101340))(cr, state, a, b);
}
static void tp_state_probe_install(void) {
    const char *v = getenv("LBP3_TELEPORT_DEBUG");
    if (!v || strcmp(v, "2")) return;
    unsigned char *stub = alloc_near(4096);
    if (!stub) return;
    emit_jump(stub, (const void *)tp_state_probe);
#ifdef _WIN32
    DWORD old;
    VirtualProtect(stub, 4096, PAGE_EXECUTE_READ, &old);
    FlushInstructionCache(GetCurrentProcess(), stub, 4096);
#endif
    int n = 0;
    for (uint32_t i = 0x1000; i < 0xe00000; ++i) {
        if (g[i] != 0xe8) continue;
        int32_t rel; memcpy(&rel, g + i + 1, 4);
        if ((int64_t)i + 5 + rel == 0x101340 && retarget_call(i, stub)) ++n;
    }
    printf("LBP3: TELEPORT debug: creature state probe on %d call sites\n", n);
}
/* lbp3: F86c GUARD: for TP_GUARD_MS after a teleport, a level script's SetCreatureState(5) (the native 0x80bf60 calls
 * 0x7e6bf0(thing, state) at 0x80bf92; 5 = the creature's death) on player 1's own thing is ignored and counted. Needlepoint
 * Peaks: a level script killed him ~0.4 s after a far teleport (TPGUARD: write 5 from 0x80bf97 <- script VM 0x3d13a4) and he
 * respawned at the checkpoint; the script retries (a progress / region rule), so 3 s only covers one-shot checks.
 * Only that one call site, only state 5, only player 1's thing, only after a teleport. LBP3_TELEPORT_GUARD=<ms> (3000),
 * =level: until the level changes (he cannot be killed by level scripts there), =0: off (the game's scripts decide). */
enum { TP_SCRIPT_STATE_CALL = 0x80bf92, G_THING_SET_CREATURE_STATE = 0x7e6bf0 };
static ABI void tp_script_state_hook(uint64_t thing, uint32_t state) {
    if (state == 5 && thing && thing == tp_guard_thing) {
        const uint64_t game = RD64(GADDR(D_GAME));
        const int on = tp_guard_ms < 0 ? game && RD64(game + 0x70) == tp_guard_level : now_ms() < tp_guard_until;
        if (on) {
            if (tp_guard_blocked++ < 3) printf("Teleport: a level script tried to kill him after the teleport: ignored (LBP3_TELEPORT_GUARD)\n");
            return;
        }
    }
    ((void (ABI *)(uint64_t, uint32_t))GADDR(G_THING_SET_CREATURE_STATE))(thing, state);
}
static void tp_guard_install(void) {
    const char *v = getenv("LBP3_TELEPORT_GUARD");
    if (v && *v) tp_guard_ms = !strcmp(v, "level") ? -1 : atoi(v);
    if (!tp_guard_ms) { printf("LBP3: TELEPORT guard off (LBP3_TELEPORT_GUARD=0)\n"); return; }
    uint64_t target = 0;
    if (!rel32_target(TP_SCRIPT_STATE_CALL, &target) || target != G_THING_SET_CREATURE_STATE) { printf("LBP3: TELEPORT guard unavailable (code differs)\n"); return; }
    unsigned char *stub = alloc_near(4096);
    if (!stub) return;
    emit_jump(stub, (const void *)tp_script_state_hook);
#ifdef _WIN32
    DWORD old;
    VirtualProtect(stub, 4096, PAGE_EXECUTE_READ, &old);
    FlushInstructionCache(GetCurrentProcess(), stub, 4096);
#endif
    if (retarget_call(TP_SCRIPT_STATE_CALL, stub)) {
        if (tp_guard_ms < 0) printf("LBP3: TELEPORT guard on: script kills of player 1 ignored after a teleport until the level changes\n");
        else printf("LBP3: TELEPORT guard on: script kills of player 1 ignored for %d ms after a teleport\n", tp_guard_ms);
    }
}
static void fc_install_sites(unsigned char *code, const char *how) {
    uint64_t target = 0;
    unsigned char *sim_stub = code + 2048, *ui_stub = code + 2064, *fe_get_stub = code + 2080, *fc_gooey_stubs = code + 2112;
    fc.hooks = 1;
    fc.ret_stub = (uint64_t)(uintptr_t)(code + 2096);
    const int sim_ok = rel32_target(FC_SIM_STEP_CALL, &target) && target == G_SIM_STEP && retarget_call(FC_SIM_STEP_CALL, sim_stub);
    const int ui_ok = rel32_target(FC_UI_CALL1, &target) && target == G_FRAME_UI && rel32_target(FC_UI_CALL2, &target) &&
                      target == G_FRAME_UI && !memcmp(g + FC_UI_CALL1 - 14, "\x48\x8d\x3d", 3) &&
                      retarget_call(FC_UI_CALL1, ui_stub) && retarget_call(FC_UI_CALL2, ui_stub);
    int gooey_ok = 0;
    for (size_t i = 0; i < sizeof(fc_gooey_sites) / sizeof(fc_gooey_sites[0]); ++i) {
        const uint32_t site = fc_gooey_sites[i].site;
        int32_t rel;
        memcpy(&rel, g + site + 1, 4);
        if ((g[site] == 0xe8 || g[site] == 0xe9) && site + 5 + (int64_t)rel == fc_gooey_sites[i].target &&
            retarget_call(site, fc_gooey_stubs + 32 * i)) ++gooey_ok;
    }
    lbp3_mouse_init(g);
    { /* R18d: the three callers of the Popit cursor velocity 0x4ba440 (stick x speed per poppet sub-mode) */
        static const uint32_t vel_sites[] = {0x4b61b0, 0x4b61eb, 0x5725ed};
        int n = 0;
        for (size_t i = 0; i < 3; ++i)
            if (rel32_target(vel_sites[i], &target) && target == 0x4ba440 && retarget_call(vel_sites[i], code + 3584)) ++n;
        printf("LBP3: MOUSE (R18d): cursor velocity hook %d of 3\n", n);
        if (rel32_target(0x6f5276, &target) && target == 0x54c4a0 && retarget_call(0x6f5276, code + 3616))
            printf("LBP3: MOUSE (R18g): cursor point set hook on\n");
    }
    const int fe_ok = rel32_target(FC_FRONTEND_RENDER_CALL, &target) && target == G_FRONTEND && !memcmp(g + 0xbaea, "\xff\x51\x30", 3) &&
                      retarget_call(FC_FRONTEND_RENDER_CALL, fe_get_stub);
    printf("LBP3: FREECAM (R17) on (%s): F7 / F1 > Display > Free camera; pause %s, hide UI %s / %s / gooey %d of %zu\n", how, sim_ok ? "ok" : "unavailable",
           ui_ok ? "ok" : "unavailable", fe_ok ? "ok" : "unavailable", gooey_ok, sizeof(fc_gooey_sites) / sizeof(fc_gooey_sites[0]));
    Lbp3FreecamInput in;
    lbp3gpu_freecam_poll(&in); /* marks the F1 option available */
    tp_state_probe_install(); /* lbp3: F86c diagnostics (LBP3_TELEPORT_DEBUG=2) */
    tp_guard_install(); /* lbp3: F86c */
}
/* 60 fps mode off at start-up: only the free camera's hooks (after the frontend update 0xb8ca, end of the render stage 0xbc16,
 * scene draw 0xba2f, plus its own sites). Every 60 fps feature stays off (cam_fix, fe_obj, ui60 ... = 0), so those hooks only
 * pass through, apart from the free camera. */
static void fc_install_standalone(unsigned char *image, uint64_t size) {
    const char *fv = getenv("LBP3_FREECAM");
    /* lbppc (merge step S1): mode 0 installs nothing unless the free camera is asked for (LBP3_FREECAM=1, which
     * LBPPC_FREECAM=1 sets through the alias layer; step X1 decides its default). Their default was on. */
    if (!(fv && *fv == '1')) return;
    g = image;
    uint64_t t1 = 0, t2 = 0, t3 = 0;
    if (size <= D_RENDER_CAMERA + 8 || !rel32_target(AFTER_FRONTEND_CALL, &t1) || t1 != G_PLAYER_COLOURS || !rel32_target(END_STAGE_CALL, &t2) ||
        t2 != G_END_RENDER_STAGE || !rel32_target(SCENE_CALL, &t3) || t3 != G_SCENE || g[G_SET_CAMERA] != 0x48) {
        printf("LBP3: FREECAM unavailable (code bytes differ)\n");
        return;
    }
    unsigned char *code = alloc_near(0x10000);
    if (!code) { printf("LBP3: FREECAM unavailable (no memory within reach of the image)\n"); return; }
    unsigned char *after_frontend_stub = emit_jump(code + 128, (const void *)lbp3_after_frontend_hook);
    unsigned char *end_stage_stub = emit_jump(code + 144, (const void *)lbp3_end_stage_hook);
    unsigned char *scene_stub = emit_jump(code + 384, (const void *)lbp3_scene_hook);
    fc_emit_stubs(code);
#ifdef _WIN32
    DWORD old;
    VirtualProtect(code, 0x10000, PAGE_EXECUTE_READ, &old);
    FlushInstructionCache(GetCurrentProcess(), code, 0x10000);
#else
    mprotect(code, 0x10000, PROT_READ | PROT_EXEC);
#endif
    if (!retarget_call(AFTER_FRONTEND_CALL, after_frontend_stub) || !retarget_call(END_STAGE_CALL, end_stage_stub) ||
        !retarget_call(SCENE_CALL, scene_stub)) { printf("LBP3: FREECAM hook out of range\n"); exit(1); }
    fc_install_sites(code, "60 fps mode off: free camera hooks only");
}
/* lbp3: F89 diagnostics: unmirrored readers of the frame counter 0x1202b54 (lea r, [rip -> 0x1202b54]) that can be
 * pointed at the 30 Hz mirror while the game runs (LIVEFILE "MIRRORSET=<hex mask>" over f89_ctr_sites, bit i = site i). */
static const uint32_t f89_ctr_sites[] = {
    0x54b435, 0x54b490, 0x54c502, 0x55a788, 0x55a7a2, 0x56363b, 0x564394, 0x5644d4, 0x590ddd, 0x591040,
    0x591b00, 0x591c30, 0x592210, 0x5c20d0, 0x5c2f59, 0x5c36aa, 0x5c3980, 0x636f36, 0x6371aa, 0x6378a8,
    0x637e5f, 0x63bcf1, 0x678f09, 0x67fe49, 0x697db0, 0x6b57b1, 0x6bc9bb, 0x6c2943, 0x6c2c9d, 0x6c2cd4,
    0x6c506f, 0x6c50cb, 0x6d7712, 0x6f4810, 0x741294, 0x742366, 0x74327a, 0x7432d5, 0x744090, 0x746165,
    0x746273, 0x74638c, 0x746514};
/* lbp3: F96 COUNTERS (LBP3_60FPS_F96CTR=0 off; only above 60 fixed unless =2): readers of the render counter 0x1202b54 that mean time, not presents. The counter
 * goes +1 per present, so at N presents per pass an age counted in it runs N/2 times the 60 fps pace, and the pace changes with the rate controller. Each group
 * moves together (the stamp and its age must read the same counter), as F89C did. Two targets:
 * 30 = the 30 Hz mirror (1 per pass, the original game's pace), 60 = f96_tick60 (2 per pass: R 2m, E 2m - 2 until t = .5, then 2m - 1), as the counter runs at 60 fixed. */
typedef struct { uint32_t site; uint8_t to30; } F96Ctr;
static const F96Ctr f96_ctr[] = {
    /* 0x678ef0, UICURSOR's set target (F31), both the stamp and the age: `age >= 4` since the last set means "snap, no glide". Called once per pass, so age = pass_n:
     * at 4 or more presents per pass every highlight box move snapped, at a mix of 3 and 5 some did */
    {0x678f09, 1},
    /* F96 DWELL: age < 2 with stamp, see lbp3_dwell_hook */
    {0x55a788, 0}, {0x55a7a2, 0},
#include "runtime_lbp3_f96ctr.inc"
};
static volatile uint32_t *f96_tick60;
/* F96 DWELL: 0x55a760 (Popit draw, calls 0x5ceb6a and 0x6f707d) counts draws while hovered: `inc [rbx+0x68]`, with UISTRIP's snap window (<= 15) and flags at 15 and 60. An
 * inline inc cannot read another counter, so the calls are wrapped: an inc in a present that did not advance the 60 pace counter is taken back. */
enum { G_DWELL = 0x55a760, DWELL_CALL1 = 0x5ceb6a, DWELL_CALL2 = 0x6f707d };
static ABI void lbp3_dwell_hook(uint64_t o, uint64_t a) {
    const uint32_t before = o >= 0x10000 && mem_readable(o + 0x68, 4) ? RD32(o + 0x68) : 0;
    const int chk = o >= 0x10000 && !f96_tick_new && f96_tick60_p && !f98_dwell_off;
    ((void (ABI *)(uint64_t, uint64_t))GADDR(G_DWELL))(o, a);
    if (chk && RD32(o + 0x68) == before + 1u) *(volatile uint32_t *)(uintptr_t)(o + 0x68) = before;
}
static void f96_counter_sites(unsigned char *g, uint32_t *data) {
    const char *ev = getenv("LBP3_60FPS_F96CTR");
    const int mode = ev && *ev ? atoi(ev) : 1;
    if (!mode || (fps_n <= 2 && !fr_live && mode != 2)) return; /* lbp3: F119: a live session may go above 60 later */
    { const char *fk = getenv("LBP3_60FPS_F98TICK"); if (fk && *fk == '1') { f98_tick_old = 0; printf("LBP3 60fps: F98TICK (diagnostics): every extra frame reads 2m - 1 on the 60 pace counter%c", 10); } } /* lbp3: F98 */
    f96_tick60 = data + 0x40; /* lbp3: a free word of the mirror block (mirror +0, wobble, ring_fine below it) */
    *f96_tick60 = *mirror * 2u;
    f96_tick60_p = f96_tick60;
    unsigned ok = 0, bad = 0;
    const char *only = getenv("LBP3_60FPS_F96ONLY"), *skip = getenv("LBP3_60FPS_F96SKIP");
    for (size_t i = 0; i < sizeof(f96_ctr) / sizeof(f96_ctr[0]); ++i) {
        const uint64_t a = f96_ctr[i].site;
        if (only && *only) { char h[16]; snprintf(h, sizeof(h), "%llx", (unsigned long long)a); if (!strstr(only, h)) continue; } /* diagnostics: LBP3_60FPS_F96ONLY=<hex sites> */
        if (skip && *skip) { char h[16]; snprintf(h, sizeof(h), "%llx", (unsigned long long)a); if (strstr(skip, h)) continue; } /* diagnostics: LBP3_60FPS_F96SKIP=<hex sites> */
        int32_t td; memcpy(&td, g + a + 3, 4);
        if ((g[a] != 0x48 && g[a] != 0x4c) || g[a + 1] != 0x8d || (g[a + 2] & 0xc7) != 0x05 || a + 7 + (int64_t)td != D_RENDER_COUNTER) { ++bad; printf("LBP3 60fps: F96 COUNTERS: site %llx differs%c", (unsigned long long)a, 10); continue; }
        int to30 = f96_ctr[i].to30;
        if (a == 0x678f09) { /* lbp3: F98 diagnostics, LBP3_60FPS_F98CURSOR: unset or 30 = F96 (the 30 Hz mirror), 60 = the 60 pace counter, 0 = the raw counter
                              * (before F96: no E1 flash of the Costumes OUTFITS bar, but every cursor move snaps at 4+ presents per pass). Mirror and 60 both flash (F98 g8, g11) */
            const char *cv = getenv("LBP3_60FPS_F98CURSOR");
            if (cv && *cv == '0') continue;
            to30 = !(cv && atoi(cv) == 60);
        }
        const int64_t nd = (int64_t)(uintptr_t)(to30 || mode == 3 ? (const void *)mirror : (const void *)f96_tick60) - (int64_t)(uintptr_t)(g + a + 7);
        if (nd < INT32_MIN || nd > INT32_MAX) { ++bad; continue; }
        const int32_t d32 = (int32_t)nd; memcpy(g + a + 3, &d32, 4);
        ++ok;
    }
    { /* the Home screen's dark flash when the selection moves to the moon: 0x57cc14 `[rbx+0x36c] += -0.05` (clamped at 0) in the moon's draw, once per render: 20 renders = 667 ms at
       * 30, 133 ms at 150/s. Its constant operand reads a word that holds the step in presents that advance the 60 pace counter, 0 in the others (as RING60's constant) */
        static const unsigned char dim_head[] = {0xc5, 0xfa, 0x58, 0x05};
        const uint64_t a = 0x57cc1c;
        /* lbp3: F98: off unless LBP3_60FPS_F96DIM=1. It did not cure the Home flash it was made for (F96 "still open": the flash still runs per present), and
         * 0x57cc14's object also draws the Popit cursor highlight: with the step only in some presents the Costumes OUTFITS bar took another shape in E1 of every
         * pass (top edge 365 against 371-372; F98 g3 vs g4: B with the patch alone, clean without it). A step shared evenly by the presents (F98DIMOLD=0) still did it. */
        const char *dim_env = getenv("LBP3_60FPS_F96DIM");
        if (!memcmp(g + a, dim_head, 4) && dim_env && *dim_env == '1' && !getenv("LBP3_60FPS_F98NODIM")) {
            int32_t cd; memcpy(&cd, g + a + 4, 4);
            const float v = *(const float *)(g + a + 8 + (int64_t)cd);
            const int64_t nd = (int64_t)(uintptr_t)(data + 0x48) - (int64_t)(uintptr_t)(g + a + 8);
            if (v < 0.0f && v > -1.0f && nd >= INT32_MIN && nd <= INT32_MAX) {
                f96_dim_step = v; f96_dim_p = (volatile float *)(data + 0x48); *f96_dim_p = v;
                const int32_t d32 = (int32_t)nd; memcpy(g + a + 4, &d32, 4);
                { const char *fo = getenv("LBP3_60FPS_F98DIMOLD"); f98_dim_old = fo && *fo == '1'; } /* lbp3: F98 */
                printf("LBP3 60fps: F96 COUNTERS: moon dim fade on the 60 pace (step %.3f, %s; LBP3_60FPS_F98DIMOLD=1 F96's)%c", (double)v, f98_dim_old ? "whole step in the presents that advance the 60 pace (F96)" : "2 steps per pass shared by its presents (F98)", 10);
            }
        }
    }
    { /* diagnostics: LBP3_60FPS_F96FILE=<file of hex sites> sites that read the raw counter also go to the 60 pace counter (bisecting for missed readers) */
        const char *fn = getenv("LBP3_60FPS_F96FILE");
        FILE *ff = fn && *fn ? fopen(fn, "r") : NULL;
        if (ff) {
            unsigned long long a; unsigned n = 0;
            while (fscanf(ff, "%llx", &a) == 1) {
                int32_t td; memcpy(&td, g + a + 3, 4);
                if ((g[a] != 0x48 && g[a] != 0x4c) || g[a + 1] != 0x8d || (g[a + 2] & 0xc7) != 0x05 || a + 7 + (int64_t)td != D_RENDER_COUNTER) continue;
                const int64_t nd = (int64_t)(uintptr_t)f96_tick60 - (int64_t)(uintptr_t)(g + a + 7);
                if (nd < INT32_MIN || nd > INT32_MAX) continue;
                const int32_t d32 = (int32_t)nd; memcpy(g + a + 3, &d32, 4); ++n;
            }
            fclose(ff);
            printf("LBP3 60fps: F96 COUNTERS: %u sites from %s%c", n, fn, 10);
        }
    }
    printf("LBP3 60fps: F96 COUNTERS: %u time-like counter readers on a per-tick counter, %u skipped (LBP3_60FPS_F96CTR=0 off)%c", ok, bad, 10);
}
/* lbp3: F98 diagnostics (LIVEFILE "F96RAW=<hex site>" / "F96T60=<hex site>" / "F96M30=<hex site>"): put one F96 counter site on the raw counter, the 60 pace counter or the 30 Hz mirror */
static void f98_site_set(uint64_t a, int to_tick) {
    if (to_tick == 1 && !f96_tick60) return; /* lbp3: F112: mirror / raw work at 60 fixed too */
    if (!((g[a] == 0x48 || g[a] == 0x4c) && g[a + 1] == 0x8d && (g[a + 2] & 0xc7) == 0x05)) return;
    const int64_t want = to_tick == 2 ? (int64_t)(uintptr_t)mirror - (int64_t)(uintptr_t)(g + a + 7) : to_tick ? (int64_t)(uintptr_t)f96_tick60 - (int64_t)(uintptr_t)(g + a + 7) : (int64_t)D_RENDER_COUNTER - (int64_t)(a + 7);
    if (want < INT32_MIN || want > INT32_MAX) return;
    DWORD old;
    if (!VirtualProtect(g + (a & ~0xfffull), 0x2000, PAGE_EXECUTE_READWRITE, &old)) return;
    const int32_t nd = (int32_t)want; memcpy(g + a + 3, &nd, 4);
    VirtualProtect(g + (a & ~0xfffull), 0x2000, old, &old);
    FlushInstructionCache(GetCurrentProcess(), g + a, 8);
    printf("LBP3 60fps: F98 site %llx on the %s counter%c", (unsigned long long)a, to_tick == 2 ? "30 Hz mirror" : to_tick ? "60 pace" : "raw", 10);
}
static void f89_mirror_set(uint64_t mask) {
    if (!mirror) return;
    unsigned done = 0;
    for (size_t i = 0; i < sizeof(f89_ctr_sites) / sizeof(f89_ctr_sites[0]); ++i) {
        const uint64_t a = f89_ctr_sites[i];
        if (!((g[a] == 0x48 || g[a] == 0x4c) && g[a + 1] == 0x8d && (g[a + 2] & 0xc7) == 0x05)) continue;
        int32_t disp; memcpy(&disp, g + a + 3, 4);
        const uint64_t tgt = a + 7 + (int64_t)disp;
        const int on = (int)(mask >> i & 1);
        const int64_t want = on ? (int64_t)(uintptr_t)mirror - (int64_t)(uintptr_t)(g + a + 7) : (int64_t)D_RENDER_COUNTER - (int64_t)(a + 7);
        if (tgt != D_RENDER_COUNTER && (uintptr_t)(g + tgt) != (uintptr_t)mirror) continue;
        if (want < INT32_MIN || want > INT32_MAX || (int32_t)want == disp) continue;
        DWORD old;
        if (!VirtualProtect(g + (a & ~0xfffull), 0x2000, PAGE_EXECUTE_READWRITE, &old)) continue;
        const int32_t nd = (int32_t)want; memcpy(g + a + 3, &nd, 4);
        VirtualProtect(g + (a & ~0xfffull), 0x2000, old, &old);
        FlushInstructionCache(GetCurrentProcess(), g + a, 8);
        ++done;
    }
    printf("LBP3 60fps: MIRRORSET %llx: %u sites changed\n", (unsigned long long)mask, done);
}
/* lbp3: F89 diagnostics, LBP3_60FPS_LIVEFILE=<file> (default off): "NAME=value" lines re-read every 15 passes switch a
 * few UI flags in a running game for bisecting (UIANCHOR, UIHOLD (0/1/2), UIPOPIT, UICURSOR, UISTRIP, UIPAGES, UI60, UIDBG, NODEDBG, HIDEFLIP). Not for
 * play builds: a flag switched mid-window may leave one pass of state unrestored. */
static void f89_live_poll(void) {
    static const char *file; static int init; static long last_size = -1;
    if (!init) { init = 1; file = getenv("LBP3_60FPS_LIVEFILE"); }
    if (!file || pose_pass % 15) return;
    FILE *f = fopen(file, "r");
    if (!f) return;
    fseek(f, 0, SEEK_END); const long size = ftell(f); fseek(f, 0, SEEK_SET);
    if (size == last_size) { fclose(f); return; }
    last_size = size;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        char name[64]; int val;
        if (!strncmp(line, "MIRRORSET=", 10)) { f89_mirror_set(strtoull(line + 10, NULL, 16)); continue; }
        if (!strncmp(line, "MIDMASK=", 8)) { mid_mask = (unsigned)strtoul(line + 8, NULL, 16) & MID_ALL; printf("LBP3 60fps: LIVE MIDMASK %x%c", mid_mask, 10); continue; } /* lbp3: F112 diagnostics */
        if (!strncmp(line, "F96RAW=", 7)) { f98_site_set(strtoull(line + 7, NULL, 16), 0); continue; } /* lbp3: F98 diagnostics */
        if (!strncmp(line, "F96T60=", 7)) { f98_site_set(strtoull(line + 7, NULL, 16), 1); continue; }
        if (!strncmp(line, "F96M30=", 7)) { f98_site_set(strtoull(line + 7, NULL, 16), 2); continue; }
        if (!strncmp(line, "B3HOLD=", 7)) { /* lbp3: B3-MANGLE diagnostics */
            const uint64_t a = strtoull(line + 7, NULL, 16), abs_a = a < 0x2000000 ? GADDR(a) : a;
            if (b3m_hold_n < 64 && (a < 0x2000000 || mem_readable(abs_a, 4))) { b3m_hold_a[b3m_hold_n++] = abs_a; printf("LBP3 60fps: LIVE B3HOLD %llx (%u held)%c", (unsigned long long)a, b3m_hold_n, 10); }
            continue; }
        if (!strncmp(line, "B4CB=", 5)) { char *e; const unsigned n = (unsigned)strtoul(line + 5, &e, 10); if (n && n < 200) { b4c_want = n; b4c_extra = *e == ',' ? strtoull(e + 1, NULL, 16) : 0; printf("LBP3 60fps: LIVE B4CB %u%c", n, 10); } continue; } /* lbp3: B4-BLINK diagnostics */
        if (!strncmp(line, "B4HEAP=", 7)) { const unsigned n = (unsigned)strtoul(line + 7, NULL, 10); if (!b4h_want && n >= 3 && n < 60) { b4h_want = n; b4h_have = 0; printf("LBP3 60fps: LIVE B4HEAP %u%c", n, 10); } continue; } /* lbp3: B4-BLINK diagnostics */
        if (!strncmp(line, "B4SCAN=", 7)) { /* lbp3: B4-BLINK diagnostics */
            char *e; const unsigned n = (unsigned)strtoul(line + 7, &e, 10);
            if (!b4s_buf && n >= 3 && n < 60) { b4s_a = 0; b4s_len = 0; if (*e == ',') { b4s_a = strtoull(e + 1, &e, 16); if (*e == ',') b4s_len = strtoull(e + 1, NULL, 16); if (!b4s_len || b4s_len > (64ull << 20)) b4s_a = 0; } b4s_want = n; printf("LBP3 60fps: LIVE B4SCAN %u%c", n, 10); }
            continue; }
        if (!strncmp(line, "B3HOLDCLR=", 10)) { b3m_hold_n = 0; printf("LBP3 60fps: LIVE B3HOLDCLR%c", 10); continue; }
        if (sscanf(line, "%63[A-Z0-9_]=%d", name, &val) != 2) continue;
        if (!strcmp(name, "F112KEEP")) { f112_keep = val; printf("LBP3 60fps: LIVE F112KEEP=%d%c", val, 10); }
        else if (!strcmp(name, "F112SH")) { f112_sh = val; printf("LBP3 60fps: LIVE F112SH=%d%c", val, 10); }
        else if (!strcmp(name, "UIANCHOR")) ui_anchor = val;
        else if (!strcmp(name, "UIHOLD")) { ui_hold = val != 0; ui_spring_blend = val == 2; }
        else if (!strcmp(name, "UIPOPIT")) ui_popit = val;
        else if (!strcmp(name, "UICURSOR")) ui_cursor = val;
        else if (!strcmp(name, "UISTRIP")) ui_strip = val;
        else if (!strcmp(name, "UIPAGES")) ui_derived = val;
        else if (!strcmp(name, "UI60")) ui60 = val;
        else if (!strcmp(name, "UIDBG")) ui_dbg = val;
        else if (!strcmp(name, "NODEDBG")) node_dbg = val;
        else if (!strcmp(name, "UIGROW")) ui_grow = val; /* lbppc: UIGROW */
        else if (!strcmp(name, "UISCRIPT")) ui_script = val; /* lbppc: UISCRIPT */
        else if (!strcmp(name, "UISCROLL")) ui_scroll = val; /* lbppc: UISCROLL */
        else if (!strcmp(name, "UISWAY")) ui_sway = val; /* lbppc: UISWAY */
        else if (!strcmp(name, "F92WHEEL")) f92_wheel = val; /* lbp3: F92 */
        else if (!strcmp(name, "F102COMP")) f102_comp = val; /* lbp3: F102 */
        else if (!strcmp(name, "F102HOLD")) f102_hold = val; /* lbp3: F102 */
        else if (!strcmp(name, "F104CLOTH")) f104_cloth = val; /* lbp3: F104 */
        else if (!strcmp(name, "F104CLOTHC")) f104_cloth_c = val; /* lbp3: F104 */
        else if (!strcmp(name, "F104CLOTHX")) f104_cloth_x = val; /* lbp3: F104 */
        else if (!strcmp(name, "F107NONOISE")) f107_nonoise_set(val); /* lbp3: F107 */
        else if (!strcmp(name, "F107WIND")) f107_wind = val; /* lbp3: F107 */
        else if (!strcmp(name, "F92ZOOM")) f92_zoom = val; /* lbp3: F92 */
        else if (!strcmp(name, "HIDEFLIP")) hide_flip = val;
        else if (!strcmp(name, "F98TICK")) f98_tick_old = val == 1 ? 0 : val == 2 ? 2 : 1; /* lbp3: F98 diagnostics: 0 = F96 (default), 1 = every extra 2m - 1, 2 = every extra 2m - 2 */
        else if (!strcmp(name, "F98DWELLOFF")) f98_dwell_off = val; /* lbp3: F98 diagnostics */
        else if (!strcmp(name, "F98DIMOFF")) f98_dim_off = val; /* lbp3: F98 diagnostics */
        else if (!strcmp(name, "F98DIMOLD")) f98_dim_old = val; /* lbp3: F98: 1 = F96's whole step in the presents that advance the 60 pace only */
        else if (!strcmp(name, "TWEENTICK")) f96_tween_tick = val; /* lbp3: F98 diagnostics (hooks installed at start stay; 0 = the game's step) */
        else if (!strcmp(name, "FADETICK")) f96_fade_tick = val;
        else if (!strcmp(name, "FLICKERTICK")) flicker_tick = val;
        else if (!strcmp(name, "PLIGHTTICK")) plight_tick = val;
        else if (!strcmp(name, "BLOOMTICK")) _putenv_s("LBP3_60FPS_BLOOMTICK", val ? "1" : "0");
        else continue;
        printf("LBP3 60fps: LIVEFILE %s=%d at %.1f\n", name, val, now_ms());
    }
    fclose(f);
}
/* ---- lbppc: FREERING hooks (see fr_on) ---- */
enum { G_FREE_A = 0x16ad0, G_FREE_B = 0x16e00 };
static unsigned char *fr_image, *fr_cont[2];
typedef uint64_t (ABI *FreeFn)(uint64_t heap, uint64_t bucket, uint64_t ptr);
static inline void fr_note(uint64_t ptr, uint64_t ret) {
    const uint64_t i = __atomic_fetch_add(&fr_seq, 1, __ATOMIC_RELAXED);
    FrEntry *e = &fr_ring[i & (FR_N - 1)];
    __atomic_store_n(&e->seq, 0, __ATOMIC_RELAXED); /* being written */
    e->ptr = ptr; e->ret = ret;
    __atomic_store_n(&e->seq, i + 1, __ATOMIC_RELEASE);
}
static ABI uint64_t lbp3_free_hook_a(uint64_t heap, uint64_t bucket, uint64_t ptr) {
    if (!ptr) return 0; /* the game's test rdx, rdx; je ret */
    fr_note(ptr, (uint64_t)(uintptr_t)__builtin_return_address(0));
    return ((FreeFn)(uintptr_t)fr_cont[0])(heap, bucket, ptr);
}
static ABI uint64_t lbp3_free_hook_b(uint64_t heap, uint64_t bucket, uint64_t ptr) {
    if (!ptr) return 0;
    fr_note(ptr, (uint64_t)(uintptr_t)__builtin_return_address(0));
    return ((FreeFn)(uintptr_t)fr_cont[1])(heap, bucket, ptr);
}
static void fr_install(unsigned char *image, uint64_t size) {
    const char *v = getenv("LBP3_FREERING");
    if (v && *v == '0') { printf("LBP3: FREERING off (LBP3_FREERING=0)%c", 10); return; }
    static const unsigned char head[5] = {0x48, 0x85, 0xd2, 0x74, 0x44}; /* test rdx, rdx; je +0x44 (ret) */
    if (size <= G_FREE_B + 0x50 || memcmp(image + G_FREE_A, head, 5) || memcmp(image + G_FREE_B, head, 5) || image[G_FREE_A + 0x49] != 0xc3 ||
        image[G_FREE_B + 0x49] != 0xc3) { printf("LBP3: FREERING unavailable (code bytes differ)%c", 10); return; }
    unsigned char *saved_g = g;
    g = image; /* alloc_near searches near the image */
    unsigned char *stub = alloc_near(0x1000);
    g = saved_g;
    if (!stub) { printf("LBP3: FREERING unavailable (no memory within reach of the image)%c", 10); return; }
    emit_jump(stub, (const void *)lbp3_free_hook_a);
    emit_jump(stub + 16, (const void *)lbp3_free_hook_b);
    const int64_t da = (int64_t)(uintptr_t)stub - (int64_t)(uintptr_t)(image + G_FREE_A + 5), db = (int64_t)(uintptr_t)(stub + 16) - (int64_t)(uintptr_t)(image + G_FREE_B + 5);
    if (da < INT32_MIN || da > INT32_MAX || db < INT32_MIN || db > INT32_MAX) { printf("LBP3: FREERING hook out of range%c", 10); return; }
#ifdef _WIN32
    DWORD old;
    VirtualProtect(stub, 0x1000, PAGE_EXECUTE_READ, &old);
    FlushInstructionCache(GetCurrentProcess(), stub, 0x1000);
#endif
    fr_image = image;
    fr_cont[0] = image + G_FREE_A + 5; fr_cont[1] = image + G_FREE_B + 5;
    unsigned char ja[5] = {0xe9}, jb[5] = {0xe9};
    const int32_t ra = (int32_t)da, rb = (int32_t)db;
    memcpy(ja + 1, &ra, 4); memcpy(jb + 1, &rb, 4);
    memcpy(image + G_FREE_A, ja, 5);
    memcpy(image + G_FREE_B, jb, 5);
#ifdef _WIN32
    FlushInstructionCache(GetCurrentProcess(), image + G_FREE_A, 5);
    FlushInstructionCache(GetCurrentProcess(), image + G_FREE_B, 5);
#endif
    fr_on = 1;
    printf("LBP3: FREERING: the last %d game frees (0x%x, 0x%x) kept for the fault report (LBP3_FREERING=0 off)%c", FR_N, G_FREE_A, G_FREE_B, 10);
}
/* Fault report (probe.c, crash handler: plain reads of our own statics): blocks freed lately that contain addr (a block's size is not
 * kept: a free at most 0x2000 bytes below addr counts). The newest few, with the guest caller and how many frees ago. */
int runtime_lbp3_free_lookup(uint64_t addr, char *out, size_t size) {
    if (!out || !size) return 0;
    out[0] = 0;
    if (!fr_on) return -1;
    if (!addr) return 0;
    const uint64_t now = fr_seq;
    int n = 0, found = 0;
    for (uint64_t k = 0; k < FR_N && k < now && found < 3; ++k) {
        const uint64_t i = now - 1 - k;
        const FrEntry *e = &fr_ring[i & (FR_N - 1)];
        if (e->seq != i + 1) continue;
        if (addr < e->ptr || addr - e->ptr >= 0x2000) continue;
        const uint64_t ret = e->ret, gi = (uint64_t)(uintptr_t)fr_image;
        const int w = snprintf(out + n, size - (size_t)n, "%sfreed block %llx (+0x%llx) %llu frees ago by guest 0x%llx", found ? "; " : "",
                               (unsigned long long)e->ptr, (unsigned long long)(addr - e->ptr), (unsigned long long)k,
                               (unsigned long long)(ret >= gi && ret - gi < 0x20000000ull ? ret - gi : ret));
        if (w < 0 || (size_t)(n + w) >= size) break;
        n += w; ++found;
    }
    return n;
}
void runtime_lbp3_60fps_install(unsigned char *image, uint64_t size) {
    fr_install(image, size); /* lbppc: FREERING, every mode */
    /* lbppc (merge step X2): the Discord status reads where the player is (runtime_lbp3_place) in every session,
     * 60 fps or not, online too: reads only, no hook. Only on the image these addresses are for (code bytes checked). */
    {
        static const unsigned char flip_rate[] = {0xbe, 0x01, 0x00, 0x00, 0x00};
        if (size > D_GAME + 8 && size > FLIP_RATE_SITE + sizeof(flip_rate) && size > G_RENDER_PREP &&
            !memcmp(image + FLIP_RATE_SITE, flip_rate, sizeof(flip_rate)) && image[G_RENDER_PREP] == 0x55 &&
            image[G_SET_CAMERA] == 0x48)
            place_g = image;
    }
    /* lbppc (merge steps S1/X1, online guard): since 0.2.0 an online session (signed in to shadNet, or BB_ONLINE=1)
     * installs the 60 fps passes as offline (Ethan's co-op test at 60 fps: "works like a charm"). M-R17 (Ethan): the
     * free camera runs online too (its Pause never does: lbp3_sim_step_hook); the Create mouse too since 0.2.0-beta1
     * (LBPPC_MOUSE_ONLINE=0: offline, runtime_lbp3_mouse.c); teleport offline unless LBPPC_TELEPORT_ONLINE=1
     * (tp_online_blocked);
     * LBPPC_MOUSE_FREECAM_OFFLINE_ONLY=1 makes run.py (scripts/frame_rate_env.py) set LBPPC_FREECAM=0 online, the rule
     * before. LBPPC_60FPS_ONLINE=0 brings back the whole guard: nothing of this file online. */
    {
        const char *npid = getenv("BB_SHADNET_NPID"), *online = getenv("BB_ONLINE"), *opt_out = getenv("LBPPC_60FPS_ONLINE");
        if (((npid && *npid) || (online && online[0] == '1')) && opt_out && !strcmp(opt_out, "0")) {
            if (getenv("LBP3_60FPS") || getenv("LBP3_FREECAM"))
                printf("LBP3 60fps: online session: 60 fps mode, free camera, teleport and Create mouse stay off (LBPPC_60FPS_ONLINE=0)%c", 10);
            mode = 0;
            return;
        }
    }
    const char *env = getenv("LBP3_60FPS");
    mode = env ? atoi(env) : 0;
    if (mode <= 0) { mode = 0; fc_install_standalone(image, size); return; }
    if (mode > 23) mode = 3;
    { /* lbp3: F119: the frame rate limit (lbp3.ini frame_rate_limit; F94's LBP3_60FPS_RATE env is an override of it, gpu/shim/lbp3_settings.cpp).
       * Live (the menu's change applies within a pass) when this session can go above 60: the display runs above 61 Hz, VSync is off, or the limit
       * is above 60 now. LBP3_F119_LIVE=0: as before F119 (the limit at startup only; the 60 fixed path unpatched at 60). */
        const double hz = lbp3gpu_display_refresh_hz();
        const double target = fr_target_now();
        const char *lv = getenv("LBP3_F119_LIVE");
        fr_vr_ok = mode >= 19;
        fr_live = fr_vr_ok && !(lv && *lv == '0') && (hz > 61.0 || !lbp3gpu_vsync() || target > 61.0);
        if (!fr_vr_ok && target > 61.0) printf("LBP3 60fps: F119: limit %.1f needs mode 19..23, stays at 60%c", target, 10);
        const char *fx = getenv("LBP3_60FPS_RATE_FIXED"); /* diagnostics: this many presents per pass, no controller */
        fr_apply(target, 1);
        if (fr_live && !vr_on) fps_n = 2; /* starts at 60 (or below); F96 counters are still patched (f96_counter_sites) */
        if (vr_on && fx && *fx) { const double q = atof(fx) < 2.0 ? 2.0 : atof(fx); vr_fixed = 1; vr_cap = q; if (ceil(q - 1e-6) > fps_n) fps_n = (int)ceil(q - 1e-6); vr_set_q(q); fe_real_t = 1.0f / (float)fps_n; }
        if (vr_on || fr_live) { const char *lg = getenv("LBP3_60FPS_VRLOG"); if (lg && *lg) vr_log = fopen(lg, "w"); }
        printf("LBP3 60fps: F119: frame rate limit %d -> %.2f/s (display %.3f Hz, VSync %d)%s: %s, 2..%d presents per 30 Hz pass%s; see work/research/F119.md%c",
               lbp3gpu_frame_rate_limit(), target, hz, lbp3gpu_vsync(), fr_live ? ", live" : ", fixed for this session",
               vr_on ? "variable rate" : fr_low > 0.0 ? "60 path with single-present passes" : "60 fixed", fps_n, vr_fixed ? "; fixed count (diagnostic)" : "", 10);
    }
    if (mode == 4) {
        printf("LBP3 60fps: test D was removed, running test E\n");
        mode = 5;
    }
    if (mode >= 5) { test_mode = mode; mode = test_mode >= 19 ? 3 : 1; } /* T, U: camera + objects */
    hide_flip = test_mode >= 6 && test_mode <= 18 ? 63 : 0;
    { const char *hv = getenv("LBP3_60FPS_HIDEFLIP"); if (hv && *hv) hide_flip = (int)strtol(hv, NULL, 0); }
    extra_unshown = test_mode == 6 || test_mode == 8 || (test_mode >= 9 && test_mode <= 18);
    if (test_mode == 8) /* I: none of the render-only calls before the flip */
        for (int id = MID_WORLD_DEFERRED; id < MID_SCENE_WAIT; ++id)
            if (!(MID_LOGIC & (1u << id))) extra_skip |= 1u << (id + 1);
    if (test_mode >= 9 && test_mode <= 18) extra_skip |= 1u << EX_PREP; /* J..S: no RenderPrep */
    if (test_mode == 10) extra_skip |= 1u << 14; /* K: J without the players render */
    if (test_mode == 11) extra_skip |= 1u << 15; /* L: J without the frontend/UI render */
    if (test_mode == 12) extra_skip |= (1u << 5) | (1u << 7) | (1u << 8) | (1u << 10) | (1u << 11); /* M: no scene setup */
    if (test_mode == 13) extra_skip |= (1u << 12) | (1u << 16); /* N: no scene draw / generated meshes */
    if (test_mode == 14) extra_skip |= (1u << 18) | (1u << 19) | (1u << 20); /* O: no post-flip calls */
    if (test_mode == 15) extra_skip |= 1u << 8;  /* P: J without thing render lists */
    if (test_mode == 16) extra_skip |= 1u << 7;  /* Q: J without culling */
    if (test_mode == 17) extra_skip |= 1u << 12; /* R: J without scene draw */
    if (test_mode == 18) extra_skip |= 1u << 16; /* S: J without generated meshes */
    /* lbp3: B3-MANGLE CULL (LBP3_B3MANGLE_CULL=0 off, default on): no culling (#7, 0x1a8c70) in the extra frames. The culling walks the
     * things in view and asks each for its render data; that is where scenery whose animation is "one step per look" steps (Manglewood:
     * the prize-bubble icons' bounce, the bells' glints, the blinking background lights and neon, the bokeh). With it in every present
     * those ran at presents/s / 30 times the PS4 pace: 2x at 60, ~4x at Auto (measured, B3_MANGLE.md). Without it the extra frame keeps
     * the empty visible list that #18 (0x1a8c50) left: its only reader, 0x1944b0 in the scene draw, sends the visible things nothing,
     * and the draws themselves do not use the list (no tile missing in the extra frames, B3_MANGLE.md), so those things step once per
     * pass as at 30 fps and the extra frames show the last real step. */
    if (test_mode >= 19) { const char *cv = getenv("LBP3_B3MANGLE_CULL"); if (!(cv && *cv == '0')) { extra_skip |= 1u << 7; b3m_cull = 1; }
                           printf("LBP3 60fps: B3-MANGLE CULL: %s (LBP3_B3MANGLE_CULL=0 off)%c", b3m_cull ? "no culling in the extra frames: look-driven scenery animation steps once per pass" : "off", 10); }
    if (b3m_cull) { const char *sv = getenv("LBP3_B5CULL_SCENELIST"); b5_scene = !(sv && *sv == '0'); } /* lbp3: B5-CULL (hooks below) */
    g = image;
    static const unsigned char flip_rate[] = {0xbe, 0x01, 0x00, 0x00, 0x00};
    uint64_t target = 0;
    int ok = size > D_RENDER_CAMERA + 8 && !memcmp(g + FLIP_RATE_SITE, flip_rate, sizeof(flip_rate)) &&
             rel32_target(RENDER_PREP_CALL, &target) && target == G_RENDER_PREP &&
             rel32_target(MAIN_FLIP_CALL, &target) && target == G_FLIP &&
             !memcmp(g + 0xb898, "\x49\x8b\x7d\x00", 4) && g[G_SET_CAMERA] == 0x48 && g[G_RENDER_PREP] == 0x55 &&
             rel32_target(AFTER_PREDICT_CALL, &target) && target == G_INPUT_PREVIEW &&
             rel32_target(NUM_PREDICTED_CALL, &target) && target == G_NUM_PREDICTED;
    for (size_t i = 0; ok && i < sizeof(extra_skip_calls) / sizeof(extra_skip_calls[0]); ++i)
        ok = rel32_target(extra_skip_calls[i].site, &target) && target == extra_skip_calls[i].target;
    for (size_t i = 0; ok && i < sizeof(flip_calls) / sizeof(flip_calls[0]); ++i)
        ok = rel32_target(flip_calls[i], &target) && target == G_FLIP;
    if (!ok) {
        printf("LBP3 60fps: unavailable (code bytes differ from CUSA00473 v1.28)\n");
        mode = 0;
        return;
    }
    const char *v;
    if ((v = getenv("LBP3_60FPS_MID")) && *v) {
        if (!strcmp(v, "all")) mid_mask = MID_ALL;
        else if (!strcmp(v, "render")) mid_mask = MID_RENDER;
        else mid_mask = (unsigned)strtoul(v, NULL, 0) & MID_ALL;
    }
    if ((v = getenv("LBP3_60FPS_SKIP")) && *v) extra_skip_parse(v);
    if ((v = getenv("LBP3_60FPS_PROBE_CALL")) && *v) {
        char *end;
        probe_from = probe_to = (int)strtol(v, &end, 10);
        if (*end == '-') probe_to = (int)strtol(end + 1, NULL, 10);
        printf("LBP3 60fps: write probe brackets extra-pass calls %d..%d\n", probe_from, probe_to);
    }
    if ((v = getenv("LBP3_60FPS_BONEDUMP")) && *v) {
        char path[512];
        snprintf(path, sizeof(path), "%s", v);
        char *comma = strchr(path, ',');
        double secs = 0;
        bonedump_left = 12;
        if (comma) { *comma = 0; secs = atof(comma + 1); const char *c2 = strchr(comma + 1, ','); if (c2) bonedump_left = atoi(c2 + 1); }
        bonedump = fopen(path, "wb");
        bonedump_at = now_ms() + secs * 1000.0;
        printf("LBP3 60fps: bone dump to %s at +%.0f s, %d presents\n", path, secs, bonedump_left);
    }
    /* T and U hold the per-draw clocks; LBP3_60FPS_HOLD=0/1 forces it off/on in any mode (A/B) */
    hold_clocks = test_mode >= 19 && test_mode <= 23;
    /* U: the extra frame's objects go halfway toward the next real frame's predicted state */
    pred_comp = test_mode >= 20 && test_mode <= 23;
    /* V: the Popit/UI clocks too (ui_hold); LBP3_60FPS_UIHOLD=0/1 A/B */
    ui_hold = test_mode >= 21 && test_mode <= 23;
    /* W: skewed bases (non-uniformly scaled spinning things) interpolated linearly; LBP3_60FPS_SKEWFIX=0/1 A/B */
    skew_check = test_mode == 22 || test_mode == 23;
    /* X: creature poses extrapolated half a step in the extra frame; LBP3_60FPS_POSE=0/1 A/B */
    pose_interp = test_mode == 23;
    if ((v = getenv("LBP3_60FPS_POSE")) && *v) pose_interp = *v != '0';
    if ((v = getenv("LBP3_60FPS_POSE_T")) && *v) pose_t = (float)atof(v);
    if ((v = getenv("LBP3_60FPS_POSE_TEST")) && *v) pose_test = atoi(v);
    if ((v = getenv("LBP3_60FPS_POSE_MAXDEG")) && *v) pose_max_deg = (float)atof(v);
    if ((v = getenv("LBP3_60FPS_POSE_LOG")) && *v) pose_log = fopen(v, "w");
    if ((v = getenv("LBP3_60FPS_POSE_ROOTDBG")) && *v) pose_root_dbg = atoi(v);
    if ((v = getenv("LBP3_60FPS_LAYERDBG")) && *v) layer_dbg = fopen(v, "w");
    if ((v = getenv("LBP3_60FPS_F89DBG")) && *v) f89_dbg = fopen(v, "w"); /* lbp3: F89DBG */
    if ((v = getenv("LBP3_60FPS_SMOOTHPROBE")) && *v) { /* <file>,<from s> */
        char path[512]; snprintf(path, sizeof(path), "%s", v); char *c = strchr(path, ',');
        sp_from = now_ms() + (c ? atof(c + 1) * 1000.0 : 0.0); if (c) *c = 0;
        sp_out = fopen(path, "w");
    }
    if ((v = getenv("LBP3_60FPS_EYEDBG")) && *v) { /* F50 diagnostics: <file>[,<from s>[,<to s>]] */
        char path[512]; snprintf(path, sizeof(path), "%s", v);
        char *c1 = strchr(path, ','); eye_dbg_from = 0; eye_dbg_to = 1e30;
        if (c1) { *c1++ = 0; eye_dbg_from = atof(c1) * 1000.0; char *c2 = strchr(c1, ','); if (c2) eye_dbg_to = atof(c2 + 1) * 1000.0; }
        eye_dbg_from += now_ms(); eye_dbg_to += now_ms();
        eye_dbg = fopen(path, "w");
        if (eye_dbg) setvbuf(eye_dbg, NULL, _IOFBF, 1 << 22);
        printf("LBP3 60fps: EYEDBG to %s (%s)\n", path, eye_dbg ? "open" : "failed");
    }
    if ((v = getenv("LBP3_OFFJUMP")) && *v) { /* F52b diagnostics: <file>[,<from s>[,<to s>]] */
        char path[512]; snprintf(path, sizeof(path), "%s", v);
        char *c1 = strchr(path, ','); oj_from = 0; oj_to = 1e30;
        if (c1) { *c1++ = 0; oj_from = atof(c1) * 1000.0; char *c2 = strchr(c1, ','); if (c2) oj_to = atof(c2 + 1) * 1000.0; }
        oj_t0 = now_ms(); oj_from += oj_t0; oj_to += oj_t0;
        oj_tab = calloc(65536, sizeof(OffJ));
        { const char *tr = getenv("LBP3_OFFJUMP_TRACK"); while (tr && *tr && oj_ntrack < 8) { char *end; oj_track[oj_ntrack++] = strtoull(tr, &end, 16); tr = *end == ',' ? end + 1 : NULL; } }
        { const char *tb = getenv("LBP3_OFFJUMP_TRACKBA"); if (tb && *tb) oj_track_ba = (float)atof(tb); }
        oj_log = oj_tab ? fopen(path, "w") : NULL;
        if (oj_log) setvbuf(oj_log, NULL, _IOFBF, 96u << 20); /* written at the window end on a thread: D: writes stalled the main thread > 8 s */
        printf("LBP3: OFFJUMP to %s (%s) from %.0f ms\n", path, oj_log ? "open" : "failed", oj_from);
    }
    if ((v = getenv("LBP3_60FPS_OBJLOG")) && *v) { /* F41 diagnostics: <file>[,<from s>[,<to s>]] */
        char path[512]; snprintf(path, sizeof(path), "%s", v);
        char *c1 = strchr(path, ','); obj_log_from = 0; obj_log_to = 1e30;
        if (c1) { *c1++ = 0; obj_log_from = atof(c1) * 1000.0; char *c2 = strchr(c1, ','); if (c2) obj_log_to = atof(c2 + 1) * 1000.0; }
        obj_log_from += now_ms(); obj_log_to += now_ms();
        obj_log = fopen(path, "w");
        if (obj_log) setvbuf(obj_log, NULL, _IOFBF, 1 << 22);
        obj_snap_trigger = getenv("LBP3_60FPS_OBJSNAP");
        { const char *r = getenv("LBP3_60FPS_OBJRAW"); if (r && *r) obj_raw = strtoull(r, NULL, 16); }
        obj_log_trig = getenv("LBP3_60FPS_OBJLOG_TRIG"); /* F88c */
        if (obj_log_trig && *obj_log_trig) obj_log_from = obj_log_to = 0; else obj_log_trig = NULL;
        { const char *al = getenv("LBP3_60FPS_OBJLOG_ALL"); obj_log_all = al && *al == '1'; }
        printf("LBP3 60fps: OBJLOG to %s (%s) from %.0f ms\n", path, obj_log ? "open" : "failed", obj_log_from);
    }
    if ((v = getenv("LBP3_60FPS_SACKDBG")) && *v) {
        sack_dbg = fopen(v, "wb");
        if (sack_dbg) setvbuf(sack_dbg, NULL, _IOFBF, 1 << 22);
        printf("LBP3 60fps: SACKDBG to %s (%s)\n", v, sack_dbg ? "open" : "failed");
    }
    layer_fix = test_mode == 23;
    if ((v = getenv("LBP3_60FPS_LAYERFIX")) && *v) layer_fix = *v != '0';
    layer_clamp = 1;
    if ((v = getenv("LBP3_60FPS_LAYERCLAMP")) && *v) layer_clamp = *v != '0';
    if ((v = getenv("LBP3_60FPS_SKEWFIX")) && *v) skew_check = *v != '0';
    ui_spring_blend = ui_hold; /* UIHOLD=2 (F28) is the default where V holds the UI */
    if ((v = getenv("LBP3_60FPS_UIHOLD")) && *v) { ui_hold = *v != '0'; ui_spring_blend = *v == '2'; }
    if ((v = getenv("LBP3_60FPS_PREDCOMP")) && *v) pred_comp = *v != '0';
    /* F32 PLAYERFIX: the extra frame runs the predicted step (its result = the real frame's player state) */
    player_fix = test_mode == 23;
    if ((v = getenv("LBP3_60FPS_PLAYERFIX")) && *v) player_fix = *v != '0';
    if ((v = getenv("LBP3_60FPS_F89A")) && *v) sync_path = *v != '0'; /* lbp3: F89a SYNCPATH, default off */
    if ((v = getenv("LBP3_60FPS_F89C")) && *v) tween30 = *v != '0'; /* lbp3: F89c TWEEN30, default off */
    if ((v = getenv("LBP3_60FPS_F89A_ENTER")) && *v) sp_enter = (float)atof(v);
    if ((v = getenv("LBP3_60FPS_F89A_EXIT")) && *v) sp_exit = (float)atof(v);
    if ((v = getenv("LBP3_60FPS_F89A_DBG")) && *v) sp_dbg = *v != '0';
    if ((v = getenv("LBP3_60FPS_F89A_GRAB")) && *v) sp_grab = *v != '0'; /* lbp3: F89a round 2, default on with F89A */
    if ((v = getenv("LBP3_60FPS_F89A_GRAB_K")) && *v) sp_grab_k = (float)atof(v);
    if ((v = getenv("LBP3_60FPS_F89A_GRAB_LAG")) && *v) sp_grab_lag = (float)atof(v);
    if ((v = getenv("LBP3_60FPS_ALTPRED")) && *v) alt_pred = atoi(v);
    if ((v = getenv("LBP3_60FPS_ALTROWS")) && *v) alt_rows = *v != '0'; /* lbp3: F97 */
    if ((v = getenv("LBP3_60FPS_SYNCJOIN")) && *v) sync_join = *v != '0'; /* lbp3: F99 */
    if ((v = getenv("LBP3_60FPS_SYNCJOIN_NEAR")) && *v) sj_near = (float)atof(v); /* lbp3: F99: distance to a player (u) inside which nothing joins */
    if ((v = getenv("LBP3_60FPS_ALTDBG")) && *v) alt_dbg = *v != '0';
    if ((v = getenv("LBP3_60FPS_ALTTEST")) && *v) alt_test = atoi(v);
    bone_fix = test_mode == 23; /* F50: default on in mode 23 */
    if ((v = getenv("LBP3_60FPS_BONETHINGS")) && *v) bone_fix = *v != '0';
    eye_blink_fix = bone_fix;
    if ((v = getenv("LBP3_60FPS_BONEREL")) && *v) bone_rel = *v != '0';
    if ((v = getenv("LBP3_60FPS_BONESCHEME")) && *v) bone_scheme = *v != '0';
    if ((v = getenv("LBP3_60FPS_BONESTALE")) && *v) bone_stale = *v != '0'; /* F88c, default 0 */
    if ((v = getenv("LBP3_60FPS_BONESTALE_U")) && *v) bone_stale_u = (float)atof(v);
    if ((v = getenv("LBP3_60FPS_BONESTALE_HALF")) && *v) bone_stale_half = *v != '0'; /* F88c round 3, default 1 */
    if ((v = getenv("LBP3_60FPS_BONESTALE_HALF_U")) && *v) bone_stale_half_u = (float)atof(v);
    bone_stale_dbg = (v = getenv("LBP3_60FPS_BONESTALE_DBG")) && *v == '1';
    if (bone_stale_dbg && strchr(v, ',')) bone_stale_dbg_x = (float)atof(strchr(v, ',') + 1);
    if ((v = getenv("LBP3_60FPS_BONECHAIN")) && *v) bone_chain = *v != '0';
    if ((v = getenv("LBP3_60FPS_EYEBLINK")) && *v) eye_blink_fix = *v != '0';
    smooth_fix = test_mode == 23; /* F41: default on in mode 23 */
    if ((v = getenv("LBP3_60FPS_SMOOTHFIX")) && *v) smooth_fix = *v != '0';
    if ((v = getenv("LBP3_60FPS_HOLD")) && *v) hold_clocks = *v != '0';
    if ((v = getenv("LBP3_60FPS_HOLDMASK")) && *v) hold_mask = (int)strtol(v, NULL, 0);
    if ((v = getenv("LBP3_B4BLINK_PHASE")) && *v == '0') b4b_phase = 0;
    if ((v = getenv("LBP3_60FPS_CUT")) && *v) cut_distance = (float)atof(v);
    if ((v = getenv("LBP3_60FPS_DBG")) && *v) { const int b = atoi(v); dbg_mid_prep = b & 1; dbg_mid_flip = (b >> 1) & 1; }
    if ((v = getenv("LBP3_60FPS_BLUR")) && *v) blur = atoi(v) != 0;
    if ((v = getenv("LBP3_60FPS_MEMQ")) && *v) memq = atoi(v); /* F65 */
    if ((v = getenv("LBP3_60FPS_PSAMPLE")) && *v) ps_sample_ms = atoi(v); /* F65 diagnostic */
    if ((v = getenv("LBP3_60FPS_ADAPT")) && *v) adapt = atoi(v); /* 0 off, 1 F05 (two passes > 40 ms -> 1..8 s), 2 F05 + hitches ignored, 3 F34 catch-up (default) */
    if ((v = getenv("LBP3_60FPS_ADAPT_WINDOW")) && *v) { /* F34: late passes among the last 30 that fall back */
        adapt_window_late = atoi(v);
        if (adapt_window_late < 1) adapt_window_late = 1;
        if (adapt_window_late > ADAPT_WINDOW) adapt_window_late = ADAPT_WINDOW;
    }
    if ((v = getenv("LBP3_60FPS_ADAPT_HITCH")) && *v) adapt_hitch_ms = atof(v);
    if ((v = getenv("LBP3_60FPS_VRHITCH")) && *v) vr_hitch_ms = atof(v); /* lbppc F120 (a), 0 off */
    if ((v = getenv("LBP3_60FPS_VRRELEASE")) && *v) vr_release = atoi(v) != 0; /* lbppc F120 (b) */
    if ((v = getenv("LBP3_60FPS_ADAPT_FALLBACK")) && *v) adapt_fallback_passes = atoi(v);
    if ((v = getenv("LBP3_60FPS_LOG")) && *v) log_stats = atoi(v) != 0;
    if ((v = getenv("LBP3_60FPS_OBJECTS")) && *v) obj_lerp = strcmp(v, "pal") != 0;
    if ((v = getenv("LBP3_60FPS_OBJCUT")) && *v) obj_cut = (float)atof(v);
    if ((v = getenv("LBP3_60FPS_OBJDBG")) && *v) {
        obj_dbg = (float)atof(v);
        const char *c = strchr(v, ',');
        obj_dbg_from = now_ms() + (c ? atof(c + 1) * 1000.0 : 0.0);
    }
    if ((v = getenv("LBP3_60FPS_PREVIEW")) && *v) skip_preview = atoi(v) == 0;
    animfix = !((v = getenv("LBP3_60FPS_ANIMFIX")) && *v == '0');
    wobble_fix = !((v = getenv("LBP3_60FPS_WOBBLE")) && *v == '0');
    page_log = (v = getenv("LBP3_60FPS_PAGELOG")) && *v == '1';
    if ((v = getenv("LBP3_60FPS_TRACE")) && *v) {
        trace = fopen(v, "w");
        if (trace) fprintf(trace, "ms,kind,synced_steps,sim_frame,cam_x,cam_y,cam_z,pl,counter,mirror,zx,zy,zz,blurclr\n");
    }
    set_flip_rate = (SetFlipRateFn)lbp3gpu_resolve("CBiu4mCE1DA#libSceVideoOut");
    if (!set_flip_rate) {
        printf("LBP3 60fps: unavailable (no sceVideoOutSetFlipRate)\n");
        mode = 0;
        return;
    }
    unsigned char *code = alloc_near(0x10000), *data = animfix ? alloc_near(0x10000) : NULL;
    unsigned char *blk = alloc_near(0x10000); /* RWX: phase byte, call counters, entry stubs */
    if (!code || !blk || (animfix && !data)) {
        printf("LBP3 60fps: unavailable (no memory within reach of the image)\n");
        mode = 0;
        return;
    }
    unsigned char *prep_stub = emit_jump(code, (const void *)lbp3_render_prep_hook);
    unsigned char *main_stub = emit_jump(code + 16, (const void *)lbp3_main_flip);
    unsigned char *paced_stub = emit_jump(code + 32, (const void *)lbp3_paced_flip);
    unsigned char *after_predict_stub = emit_jump(code + 48, (const void *)lbp3_after_predict_hook);
    unsigned char *predicted_stub = emit_jump(code + 80, (const void *)lbp3_num_predicted_hook);
    unsigned char *mesh_stub = emit_jump(code + 96, (const void *)lbp3_mesh_time_hook);
    unsigned char *anim_stub = emit_jump(code + 112, (const void *)lbp3_anim_hook);
    unsigned char *after_frontend_stub = emit_jump(code + 128, (const void *)lbp3_after_frontend_hook);
    unsigned char *end_stage_stub = emit_jump(code + 144, (const void *)lbp3_end_stage_hook);
    unsigned char *fe_step_stub = emit_jump(code + 160, (const void *)lbp3_fe_world_step_hook);
    unsigned char *setpos_stub = emit_jump(code + 176, (const void *)lbp3_script_setpos_hook);
    unsigned char *popit_stub = emit_jump(code + 192, (const void *)lbp3_popit_draw_hook);
    unsigned char *node_anim_stub = emit_jump(code + 224, (const void *)lbp3_node_anim_hook);
    unsigned char *ui_update_stub = emit_jump(code + 256, (const void *)lbp3_ui_update_hook);
    unsigned char *things_stub = emit_jump(code + 272, (const void *)lbp3_things_hook);
    unsigned char *spring_stub = emit_jump(code + 288, (const void *)lbp3_spring_hook);
    unsigned char *sps_tramp = code + 320; /* UISPRING: 14 copied bytes of 0x632a40 + jump back (26 bytes) */
    memcpy(sps_tramp, g + G_SPRING_PRIM, SPRING_PRIM_COPY);
    emit_jump(sps_tramp + SPRING_PRIM_COPY, g + G_SPRING_PRIM + SPRING_PRIM_COPY);
    unsigned char *cursor_stub = emit_jump(code + 352, (const void *)lbp3_cursor_step_hook);
    unsigned char *strip_stub = emit_jump(code + 368, (const void *)lbp3_strip_hook);
    /* lbp3: F92 WHEEL: mov rsi, r15 + jump */
    code[912] = 0x4c; code[913] = 0x89; code[914] = 0xfe; emit_jump(code + 915, (const void *)lbp3_gauge_xf_hook);
    code[936] = 0x4c; code[937] = 0x89; code[938] = 0xf6; emit_jump(code + 939, (const void *)lbp3_xs_hook); /* mov rsi, r14 + jump */
    code[960] = 0x4c; code[961] = 0x89; code[962] = 0xfe; emit_jump(code + 963, (const void *)lbp3_item_xf_hook); /* lbp3: F92 ZOOM */
    unsigned char *scene_stub = emit_jump(code + 384, (const void *)lbp3_scene_hook);              /* POSEDELAY (F38) */
    unsigned char *things_off_stub = emit_jump(code + 400, (const void *)lbp3_things_render_off_hook); /* LAYERDELAY (F38) */
    unsigned char *things_on_stub = emit_jump(code + 416, (const void *)lbp3_things_render_on_hook);
    unsigned char *layer_set_stub = emit_jump(code + 432, (const void *)lbp3_layer_set_hook);
    unsigned char *fe_pose_stub = emit_jump(code + 448, (const void *)lbp3_fe_pose_hook); /* FEANIM (F39) */
    unsigned char *fe_derive_stub = emit_jump(code + 464, (const void *)lbp3_fe_derive_hook); /* FEANIM 'l' (F39) */
    unsigned char *body_upd_stub = emit_jump(code + 480, (const void *)lbp3_body_upd_hook);  /* SMOOTHFIX (F41) */
    unsigned char *body_one_stub = emit_jump(code + 496, (const void *)lbp3_body_one_hook);
    unsigned char *moon_mvp_stub = emit_jump(code + 512, (const void *)lbp3_moon_mvp_hook); /* MOONUI=2 (F42) */
    unsigned char *moon_draw_stub = emit_jump(code + 528, (const void *)lbp3_moon_draw_hook); /* MOONUI=2 size (F42) */
    posew_dbg = (v = getenv("LBP3_60FPS_POSEWDBG")) && *v == '1';
    if (posew_dbg) { /* F56 diagnostics: the pose-locals writer's call sites */
        const void *fns[4] = {(const void *)lbp3_posew0, (const void *)lbp3_posew1, (const void *)lbp3_posew2, (const void *)lbp3_posew3};
        for (int k = 0; k < 4; ++k) {
            uint64_t tg;
            if (rel32_target(posew_sites[k], &tg) && tg == 0x2db030) retarget_call(posew_sites[k], emit_jump(code + 544 + 16 * k, fns[k]));
            else printf("PZP site %x unavailable%c", posew_sites[k], 10);
        }
    }
    unsigned char *prompt_stub = emit_jump(code + 608, (const void *)lbp3_prompt_draw_hook); /* UIPROMPT (F53) */
    unsigned char *eye_stub = emit_jump(code + 640, (const void *)lbp3_eye_update_hook); /* EYEBLINK (F50b) */
    unsigned char *f87_lights_stub = emit_jump(code + 880, (const void *)f87_lights_hook); /* lbp3: F87DBG */
    unsigned char *light_tick_stub = emit_jump(code + 896, (const void *)lbp3_light_tick_hook); /* lbp3: LIGHTTICK (F88a) */
    unsigned char *flicker_stub = emit_jump(code + 1024, (const void *)lbp3_flicker_hook); /* lbp3: F96 FLICKERTICK */
    unsigned char *dwell_stub = emit_jump(code + 1040, (const void *)lbp3_dwell_hook); /* lbp3: F96 DWELL */
    unsigned char *plight_stub = emit_jump(code + 1056, (const void *)lbp3_plight_hook); /* lbp3: F96 PLIGHTTICK */
    unsigned char *tween_stub = emit_jump(code + 1072, (const void *)lbp3_tween_hook); /* lbp3: F96 TWEENTICK */
    unsigned char *trail_tail_stub = emit_jump(code + 704, (const void *)lbp3_trail_tail_hook); /* TRAIL (F67) */
    unsigned char *trail_head_stub = emit_jump(code + 720, (const void *)lbp3_trail_head_hook);
    unsigned char *cursor_set_stub = emit_jump(code + 1088, (const void *)lbp3_cursor_set_hook); /* lbp3: F100 (slot 1088 free: 1072 is the last before it) */
    texclk_stub = emit_jump(code + 1120, (const void *)lbp3_texclock_hook); /* lbp3: B4-BLINK CLOCK (slot 1120 free: 1104 is the last before it) */
    unsigned char *ui_script_stub = emit_jump(code + 1152, (const void *)lbp3_ui_script_hook), *script_store_stub = emit_jump(code + 1168, (const void *)lbp3_script_store_hook); /* lbppc: UISCRIPT */
    unsigned char *tex_frame_stub = emit_jump(code + 1104, (const void *)lbp3_tex_frame_hook); /* lbp3: F101 TEXFRAME (slot 1104 free: 1088 is the last before it) */
    unsigned char *pfx_step_stub = emit_jump(code + 800, (const void *)lbp3_pfx_step_hook); /* PARTICLES (F71) */
    unsigned char *pfx_draw1_stub = emit_jump(code + 816, (const void *)lbp3_pfx_draw1_hook);
    unsigned char *pfx_draw2_stub = emit_jump(code + 832, (const void *)lbp3_pfx_draw2_hook);
    fc_emit_stubs(code); /* FREECAM (R17) */
    unsigned char *comp_stub = code + 240; /* UIMENU: mov rsi, r14 + jump (15 bytes) */
    comp_stub[0] = 0x4c; comp_stub[1] = 0x89; comp_stub[2] = 0xf6;
    emit_jump(comp_stub + 3, (const void *)lbp3_comp_update_hook);
#ifdef _WIN32
    DWORD old;
    VirtualProtect(code, 0x10000, PAGE_EXECUTE_READ, &old);
    FlushInstructionCache(GetCurrentProcess(), code, 0x10000);
#else
    mprotect(code, 0x10000, PROT_READ | PROT_EXEC);
#endif
    ok = retarget_call(RENDER_PREP_CALL, prep_stub) && retarget_call(MAIN_FLIP_CALL, main_stub) &&
         retarget_call(AFTER_PREDICT_CALL, after_predict_stub) &&
         retarget_call(NUM_PREDICTED_CALL, predicted_stub);
    for (size_t i = 0; ok && i < sizeof(flip_calls) / sizeof(flip_calls[0]); ++i)
        ok = retarget_call(flip_calls[i], paced_stub);
    /* CAMFIX: part of every mode with camera interpolation; LBP3_60FPS_CAMFIX=0/1 A/B */
    cam_fix = mode >= 2;
    if ((v = getenv("LBP3_60FPS_CAMFIX")) && *v) cam_fix = *v != '0';
    if ((v = getenv("LBP3_60FPS_CUTREL")) && *v) cut_rel = atoi(v); /* lbp3: F90, default off for the A/B */
    if ((v = getenv("LBP3_60FPS_CUTBLUR")) && *v) cut_blur = *v != '0'; /* lbp3: F90 round 2, default off for the A/B */
    if ((v = getenv("LBP3_60FPS_CUTHIDE")) && *v) cut_hide = atoi(v); /* lbp3: F90 round 2, default off for the A/B */
    if ((v = getenv("LBP3_F117_FIRSTHIDE")) && *v) f117_first_hide = *v != '0';
    printf("LBP3 60fps: F117 FIRSTHIDE: %s (LBP3_F117_FIRSTHIDE=0 off)%c", f117_first_hide ? "the first 60 fps pass's extra frames (no previous real frame: the Pod's cardboard at the end of the intro movie) are drawn but not shown" : "off", 10);
    printf("LBP3 60fps: CUTHIDE: %s (LBP3_60FPS_CUTHIDE)%c", cut_hide >= 2 ? "both frames of a camera-cut pass are drawn but not shown" : cut_hide ? "the extra frame of a camera-cut pass is drawn but not shown" : "off", 10);
    printf("LBP3 60fps: CUTBLUR: %s (LBP3_60FPS_CUTBLUR)%c", cut_blur ? "camera cuts without ClearMotionBlur clear the motion-blur camera for the cut pass" : "off", 10);
    if ((v = getenv("LBP3_60FPS_CUTREL_UNITS")) && *v) cut_rel_units = (float)atof(v);
    if ((v = getenv("LBP3_60FPS_CUTREL_DEG")) && *v) cut_rel_deg = (float)atof(v);
    if ((v = getenv("LBP3_60FPS_CUTREL_RATIO")) && *v) cut_rel_ratio = (float)atof(v);
    printf("LBP3 60fps: CUTREL: %s (LBP3_60FPS_CUTREL=1 camera, 2 camera + objects; > %.0f u or > %.1f deg and > %.1fx the previous step)%c",
           cut_rel ? "camera jumps far beyond the recent motion are cuts (extra frame at the new shot)" : "off", cut_rel_units, cut_rel_deg, cut_rel_ratio, 10);
    camb = 0; /* UNSURE: no measured effect (the extra frame's backdrop draw does not read this block, F57) */
    if ((v = getenv("LBP3_60FPS_CAMB")) && *v) camb = *v != '0';
    if (cam_fix) {
        cam_fix = rel32_target(AFTER_FRONTEND_CALL, &target) && target == G_PLAYER_COLOURS &&
                  rel32_target(END_STAGE_CALL, &target) && target == G_END_RENDER_STAGE &&
                  !memcmp(g + 0xb8c0, "\xff\x51\x28", 3);
        if (cam_fix) ok = retarget_call(AFTER_FRONTEND_CALL, after_frontend_stub) && retarget_call(END_STAGE_CALL, end_stage_stub);
        fe_obj = cam_fix && !((v = getenv("LBP3_60FPS_FEOBJ")) && *v == '0') &&
                 rel32_target(FE_WORLD_STEP_CALL, &target) && target == G_FE_WORLD_STEP;
        if (fe_obj && v && *v == '2') fe_obj = 2;
        fe_anim_dbg = (v = getenv("LBP3_60FPS_FEANIMDBG")) && *v ? atoi(v) : 0;
        if ((v = getenv("LBP3_60FPS_FEANIMN")) && *v) f97_feanimn = atoi(v); /* lbp3: F97 */
        if ((v = getenv("LBP3_60FPS_FEANIM3REV")) && *v) fe_anim3_rev = *v != '0';
        fe_anim3 = (v = getenv("LBP3_60FPS_FEANIM3")) && *v ? atoi(v) : 1; /* 1 = mesh anim time, 2 = also the +0x38 array (diagnostic) */
        fe_anim = fe_obj == 1 && !((v = getenv("LBP3_60FPS_FEANIM")) && *v == '0') && /* default on (F39) */ rel32_target(FE_POSE_CALL, &target) &&
                  target == G_FE_POSE_STEP && !memcmp(g + 0x1c0245, "\x48\x8b\xbb\x90\x00\x00\x00", 7); /* mov rdi,[rbx+0x90]: the pose */
        if (fe_anim) { /* FEANIM=1 = "1ir"; experiments: 1 + flags: t = +500 test, i = blend right after the step, l = after 0x1bfd70,
                          * r = re-derive at 0xbc16, s = scan; "1x" = blend after the frontend update (no effect, kept for A/B) */
            if (!v || !v[0] || !v[1]) v = "1ir";
            fe_anim_test = strchr(v, 't') != NULL; fe_anim_imm = strchr(v, 'i') != NULL; fe_anim_late = strchr(v, 'l') != NULL; fe_anim_rederive = strchr(v, 'r') != NULL;
            fe_anim_scan = strchr(v, 's') != NULL; fe_anim_scan_at = now_ms() + 84000.0;
        }
        if (fe_anim) ok = ok && retarget_call(FE_POSE_CALL, fe_pose_stub);
        { /* F49b PODFOLD: 0x1c0510 entry (cmp qword [rdi+0x20],0; je; vmovss xmm0,[rdi+0x30]) -> lbp3_anim_wake_hook */
            podfold = (v = getenv("LBP3_60FPS_PODFOLD")) && *v ? atoi(v) : 0;
            podfold_dbg = (v = getenv("LBP3_60FPS_PODFOLDDBG")) && *v ? atoi(v) : 0;
            if ((v = getenv("LBP3_60FPS_PFBIS")) && *v) snprintf(pb_dir, sizeof(pb_dir), "%s", v);
            if ((v = getenv("LBP3_60FPS_PODFOLD_T")) && *v) podfold_t = (float)atof(v);
            if ((v = getenv("LBP3_60FPS_PODFOLD_MAX")) && *v) podfold_max = (float)atof(v);
            static const unsigned char wake[] = {0x48, 0x83, 0x7f, 0x20, 0x00, 0x74, 0x36, 0xc5, 0xfa, 0x10, 0x47, 0x30};
            static const unsigned char setw[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53};
            if (podfold_dbg == 3 && !memcmp(g + 0x1c1190, setw, sizeof(setw))) { /* trampoline: 12 bytes + jump back */
                unsigned char *t = alloc_near(0x1000);
                if (t) {
                    memcpy(t, g + 0x1c1190, 12);
                    emit_jump(t + 12, g + 0x1c119c);
                    { DWORD op; VirtualProtect(t, 0x1000, PAGE_EXECUTE_READ, &op); FlushInstructionCache(GetCurrentProcess(), t, 0x1000); }
                    pf_setw_tramp = t;
                    emit_jump(g + 0x1c1190, (const void *)lbp3_setworld_hook);
                    FlushInstructionCache(GetCurrentProcess(), g + 0x1c1190, 12);
                    printf("LBP3 60fps: PODFOLDDBG=3: PPos::SetWorld hooked%c", 10);
                }
            }
            pf_job_dbg = (v = getenv("LBP3_F49B_JOBDBG")) && *v ? atoi(v) : 0;
            if ((v = getenv("LBP3_F49B_SCAN")) && *v) snprintf(pfs_dir, sizeof(pfs_dir), "%s", v);
            if ((v = getenv("LBP3_F49B_HALFB")) && *v) { pfhb_addr = strtoull(v, NULL, 16); pfh_dbg |= strchr(v, ',') != NULL; }
            if ((v = getenv("LBP3_F49B_HALF")) && *v) { pfh_addr = strtoull(v, NULL, 16); pfh_dbg = strchr(v, ',') != NULL; }
            if ((v = getenv("LBP3_F49B_JOBOUT")) && *v) pf_job_out_tag = strtoull(v, NULL, 16);
            if ((v = getenv("LBP3_F49B_JOBDUMP")) && *v) { snprintf(pf_job_dump, sizeof(pf_job_dump), "%s", v); if (!pf_job_dbg) pf_job_dbg = 1; }
            unsigned char *const job = (unsigned char *)SPUADDR(0x16c7960); /* lbppc: module-relative (CLASH.md) */
            if (pf_job_dbg && !memcmp(job, setw, sizeof(setw))) { /* F49b round 3: spu.prx deformation job entry, same prologue */
                unsigned char *t = alloc_near(0x1000);
                if (t) {
                    memcpy(t, job, 12);
                    emit_jump(t + 12, job + 12);
                    { DWORD op; VirtualProtect(t, 0x1000, PAGE_EXECUTE_READ, &op); FlushInstructionCache(GetCurrentProcess(), t, 0x1000); }
                    pf_job_tramp = t;
                    emit_jump(job, (const void *)lbp3_skinjob_hook);
                    FlushInstructionCache(GetCurrentProcess(), job, 12);
                    printf("LBP3 60fps: F49b: deformation job 0x16c7960 hooked (JOBDBG=%d)%c", pf_job_dbg, 10);
                }
            }
            if ((v = getenv("LBP3_F104_JOBS_ON")) && *v) snprintf(f104j_on_file, sizeof(f104j_on_file), "%s", v); /* lbp3: F104 diagnostics */
            { /* lbp3: F107 WINDNOISE: hook the cloth wind noise 0x16cb720 (entry: vmovss xmm3,[rip+..] (4096.0); vaddss xmm0,xmm0,xmm3) */
                const char *e = getenv("LBP3_F107_WINDNOISE");
                f107_wind = e && *e ? atoi(e) : 1;
                f107_wind_count = (e = getenv("LBP3_F107_WINDSTATS")) && *e == '1';
                unsigned char *fn = (unsigned char *)(uintptr_t)SPUADDR(0x16cb720);
                static const unsigned char pro[12] = {0xc5, 0xfa, 0x10, 0x1d, 0x60, 0x02, 0x02, 0x00, 0xc5, 0xfa, 0x58, 0xc3};
                if (f107_wind > 0 && mem_readable((uint64_t)(uintptr_t)fn, 12) && !memcmp(fn, pro, 12)) {
                    unsigned char *t = alloc_near(0x1000);
                    const float k4096 = 4096.0f;
                    if (t && !memcmp(fn + 8 + 0x20260, &k4096, 4)) {
                        const int32_t d = (int32_t)((t + 0x40) - (t + 8));
                        t[0] = 0xc5; t[1] = 0xfa; t[2] = 0x10; t[3] = 0x1d; memcpy(t + 4, &d, 4); /* vmovss xmm3, [rip -> t+0x40] */
                        t[8] = 0xc5; t[9] = 0xfa; t[10] = 0x58; t[11] = 0xc3;                  /* vaddss xmm0, xmm0, xmm3 */
                        emit_jump(t + 12, fn + 12);
                        memcpy(t + 0x40, &k4096, 4);
                        { DWORD op; VirtualProtect(t, 0x1000, PAGE_EXECUTE_READ, &op); FlushInstructionCache(GetCurrentProcess(), t, 0x1000); }
                        f107_noise_tramp = t;
                        { DWORD op; VirtualProtect(fn, 12, PAGE_EXECUTE_READWRITE, &op); emit_jump(fn, (const void *)f107_noise_entry); VirtualProtect(fn, 12, op, &op); }
                        FlushInstructionCache(GetCurrentProcess(), fn, 12);
                        printf("LBP3 F107: cloth wind noise hooked (mode %d: %s)%c", f107_wind, f107_wind == 1 ? "continuous" : f107_wind == 2 ? "off" : "original", 10);
                    } else printf("LBP3 F107: cloth wind noise not hooked (constant)%c", 10);
                } else if (f107_wind > 0) printf("LBP3 F107: cloth wind noise not hooked (prologue differs)%c", 10);
            }
            if ((v = getenv("LBP3_F107_NONOISE")) && *v == '1') f107_nonoise_set(1); /* lbp3: F107 */
            if ((v = getenv("LBP3_F104_DUMP")) && *v) snprintf(f104j_dump_file, sizeof(f104j_dump_file), "%s", v);
            if ((v = getenv("LBP3_F104_DUMPJOBS")) && *v) { f104j_dump_mask = 0; for (const char *q = v; *q;) { const int j = atoi(q); if (j >= 0 && j < 31) f104j_dump_mask |= 1 << j; while (*q && *q != ',') ++q; if (*q) ++q; } }
            /* lbp3: F104: Verlet (3) and Spring (5) hooked only with LBP3_60FPS_F104CLOTH=1..4 (experiments) */
            f104_cloth = (v = getenv("LBP3_60FPS_F104CLOTH")) && *v ? atoi(v) : 0; /* lbp3: F104 experiments, default off (none removed the twitch) */
            if ((v = getenv("LBP3_60FPS_F104CLOTHC")) && *v) f104_cloth_c = atoi(v);
            if ((v = getenv("LBP3_60FPS_F104CLOTHX")) && *v) f104_cloth_x = atoi(v);
            {
                static char jl[128]; const char *ev = getenv("LBP3_F104_JOBS"); f104j_diag = ev && *ev;
                snprintf(jl, sizeof(jl), "%s%s%s", f104_cloth ? "3,5" : "", f104_cloth && ev && *ev ? "," : "", ev ? ev : "");
                v = jl;
                if (f104j_diag) printf("LBP3 60fps: F104 diagnostics: jobs %s, on-file %s, dump %s%c", jl, f104j_on_file, f104j_dump_file, 10);
            }
            if (*v) {
                for (const char *q = v; *q && f104j_n < F104J_MAX;) {
                    const int idx = atoi(q);
                    if (idx >= 0 && idx < 101) {
                        const uint64_t fn = RD64(SPUADDR(0x16f42b0) + 16ull * idx), nm = RD64(SPUADDR(0x16f42b0) + 16ull * idx + 8);
                        const char *name = nm && mem_readable(nm, 4) ? (const char *)(uintptr_t)nm : "?";
                        int dup = 0; for (int k = 0; k < f104j_n; ++k) dup |= RD64(SPUADDR(0x16f42b0) + 16ull * f104j_idx[k]) == fn;
                        if (fn && !dup && mem_readable(fn, 16) && !memcmp((const void *)(uintptr_t)fn, setw, 12)) {
                            unsigned char *t = alloc_near(0x1000);
                            if (t) {
                                memcpy(t, (const void *)(uintptr_t)fn, 12);
                                emit_jump(t + 12, (const void *)(uintptr_t)(fn + 12));
                                { DWORD op; VirtualProtect(t, 0x1000, PAGE_EXECUTE_READ, &op); FlushInstructionCache(GetCurrentProcess(), t, 0x1000); }
                                f104j_tramp[f104j_n] = t; f104j_idx[f104j_n] = idx;
                                { DWORD op; VirtualProtect((void *)(uintptr_t)fn, 12, PAGE_EXECUTE_READWRITE, &op);
                                  emit_jump((unsigned char *)(uintptr_t)fn, f104j_hooks[f104j_n]); VirtualProtect((void *)(uintptr_t)fn, 12, op, &op); }
                                FlushInstructionCache(GetCurrentProcess(), (void *)(uintptr_t)fn, 12);
                                printf("LBP3 60fps: F104: job %d %s at %llx hooked%c", idx, name, (unsigned long long)(fn - (uint64_t)(uintptr_t)g), 10);
                                ++f104j_n;
                            }
                        } else {
                            const unsigned char *b = fn && mem_readable(fn, 16) ? (const unsigned char *)(uintptr_t)fn : NULL;
                            printf("LBP3 60fps: F104: job %d %s at %llx not hooked (prologue/dup) %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x%c", idx, name,
                                   (unsigned long long)(fn ? fn - (uint64_t)(uintptr_t)g : 0), b ? b[0] : 0, b ? b[1] : 0, b ? b[2] : 0, b ? b[3] : 0, b ? b[4] : 0, b ? b[5] : 0,
                                   b ? b[6] : 0, b ? b[7] : 0, b ? b[8] : 0, b ? b[9] : 0, b ? b[10] : 0, b ? b[11] : 0, 10);
                        }
                    }
                    while (*q && *q != ',') ++q;
                    if (*q == ',') ++q;
                }
            }
            { /* F49b round 3 PODFOLD2: SetColour native 0x7e6390 (test rdi,rdi; je; mov r9,[rdi+0x48] ... mov [r9+0x24],ecx; ret) -> lbp3_setcolour_hook */
                static const unsigned char sc0[] = {0x48, 0x85, 0xff, 0x0f, 0x84, 0xd1, 0x00, 0x00, 0x00, 0x4c, 0x8b, 0x4f, 0x48};
                static const unsigned char sc1[] = {0x41, 0x89, 0x49, 0x24, 0xc3};
                podfold2 = (v = getenv("LBP3_60FPS_PODFOLD2")) && *v ? atoi(v) != 0 : 1; /* lbp3: default on, Pod only (Seth OK 2026-11-03) */
                if ((v = getenv("LBP3_60FPS_PODFOLD2_MAX")) && *v) pf2_max = atoi(v);
                pf2_all = (v = getenv("LBP3_60FPS_PODFOLD2_ALL")) && *v ? atoi(v) != 0 : 0; /* F49b round 4 */
                if (podfold2 && !memcmp(g + 0x7e6390, sc0, sizeof(sc0)) && !memcmp(g + 0x7e6466, sc1, sizeof(sc1))) {
                    emit_jump(g + 0x7e6390, (const void *)lbp3_setcolour_hook);
                    FlushInstructionCache(GetCurrentProcess(), g + 0x7e6390, 12);
                } else if (podfold2) { printf("LBP3 60fps: PODFOLD2: 0x7e6390 differs, off%c", 10); podfold2 = 0; }
                printf("LBP3 60fps: PODFOLD2 (F49b): script colour fades (Pod shell fold) %s (LBP3_60FPS_PODFOLD2)%c", podfold2 ? (pf2_all ? "at the half step in the extra frame, every level (PODFOLD2_ALL)" : "at the half step in the extra frame, in the Pod only") : "off", 10);
            }
            if ((podfold || podfold_dbg) && !memcmp(g + G_ANIM_WAKE, wake, sizeof(wake)) && g[0x1c0548] == 0xe9) {
                emit_jump(g + G_ANIM_WAKE, (const void *)lbp3_anim_wake_hook);
                FlushInstructionCache(GetCurrentProcess(), g + G_ANIM_WAKE, 12);
            } else if (podfold || podfold_dbg) { printf("LBP3 60fps: PODFOLD: 0x1c0510 differs, off%c", 10); podfold = podfold_dbg = 0; }
            printf("LBP3 60fps: PODFOLD (F49b): animated mesh positions set by the sim %s (LBP3_60FPS_PODFOLD)%c", podfold ? "at the half step in the extra frame" : "off", 10);
        }
        if ((fe_anim_late || fe_anim_imm) && rel32_target(FE_DERIVE_CALL, &target) && target == G_FE_DERIVE && !memcmp(g + FE_DERIVE_CALL - 3, "\x48\x89\xdf", 3))
            ok = ok && retarget_call(FE_DERIVE_CALL, fe_derive_stub);
        else if (fe_anim_late || fe_anim_imm) fe_anim_late = fe_anim_imm = fe_anim = 0;
        if (fe_obj == 1) printf("LBP3 60fps: FEANIM: frontend-world skeletal animations (Pod globe train, props) %s (LBP3_60FPS_FEANIM=0 off)\n",
                                fe_anim ? "shown in even half steps" : "off");
        reveal_dbg = (v = getenv("LBP3_60FPS_REVEALDBG")) ? atoi(v) : 0;
        reveal_dumpat = (v = getenv("LBP3_60FPS_REVEAL_DUMPAT")) ? atoi(v) : 0;
        if (v && strchr(v, ',')) reveal_dump_nth = atoi(strchr(v, ',') + 1);
        if ((v = getenv("LBP3_60FPS_REVEAL_BACK")) && *v) reveal_back = (float)atof(v);
        if ((v = getenv("LBP3_60FPS_REVEAL_SKIP")) && *v) reveal_skip_item = strtoull(v, NULL, 16);
        if (fe_obj) ok = ok && retarget_call(FE_WORLD_STEP_CALL, fe_step_stub);
        if (fe_obj && rel32_target(SCRIPT_SETPOS_CALL, &target) && target == G_SCRIPT_SETPOS && g[G_PPOS_SET_WORLD] == 0x55)
            ok = ok && retarget_call(SCRIPT_SETPOS_CALL, setpos_stub);
        if (cam_fix) printf("LBP3 60fps: FEOBJ: frontend world things %s (LBP3_60FPS_FEOBJ)\n", fe_obj ? "shown in even half steps" : "off");
        v = getenv("LBP3_60FPS_MOONUI");
        moon_ui = fe_obj != 1 ? 0 : !v || !*v ? 2 : atoi(v); /* 2 (default): marker re-placed; 1: old stopgap; 0: off */
        if (moon_ui == 2) {
            uint64_t t1 = 0;
            if (rel32_target(MOON_MVP_CALL, &t1) && t1 == G_SET_MVP) ok = ok && retarget_call(MOON_MVP_CALL, moon_mvp_stub);
            else { moon_ui = 0; printf("LBP3 60fps: MOONUI: marker call differs, off\n"); }
        }
        moon_dbg = (v = getenv("LBP3_60FPS_MOONDBG")) ? atoi(v) : 0;
        if ((v = getenv("LBP3_60FPS_MOONC")) && *v) moon_marker_c = (float)atof(v);
        moon_scale = moon_ui == 2 && !((v = getenv("LBP3_60FPS_MOONSCALE")) && *v == '0');
        if (moon_ui == 2) {
            uint64_t t1 = 0, t2 = 0;
            if (rel32_target(MOON_DRAW_CALL1, &t1) && t1 == G_MOON_DRAW && rel32_target(MOON_DRAW_CALL2, &t2) && t2 == G_MOON_DRAW)
                ok = ok && retarget_call(MOON_DRAW_CALL1, moon_draw_stub) && retarget_call(MOON_DRAW_CALL2, moon_draw_stub);
            else moon_scale = 0;
            printf("LBP3 60fps: MOONSCALE: My Moon marker slide/grow %s (LBP3_60FPS_MOONSCALE=0 off)\n", moon_scale ? "at the half step in the real frame" : "off");
        }
        prompt_dbg = (v = getenv("LBP3_60FPS_PROMPTDBG")) && *v == '1';
        paced_dbg = (v = getenv("LBP3_60FPS_PACEDDBG")) ? atoi(v) : 0;
        prompt_all = (v = getenv("LBP3_60FPS_PROMPTALL")) && *v == '1';
        ui_prompt = fe_obj == 1 && !((v = getenv("LBP3_60FPS_UIPROMPT")) && *v == '0');
        if (ui_prompt || prompt_dbg) {
            uint64_t t1 = 0, t2 = 0;
            if (rel32_target(PROMPT_CALL1, &t1) && t1 == G_PROMPT_DRAW && rel32_target(PROMPT_CALL2, &t2) && t2 == G_PROMPT_DRAW)
                ok = ok && retarget_call(PROMPT_CALL1, prompt_stub) && retarget_call(PROMPT_CALL2, prompt_stub);
            else ui_prompt = prompt_dbg = 0;
        }
        printf("LBP3 60fps: UIPROMPT: button prompt pop-ins (My Moon Edit/Delete/More) %s (LBP3_60FPS_UIPROMPT)%c", ui_prompt ? "at the half step in the real frame" : "off", 10);
        page_dbg = (v = getenv("LBP3_60FPS_PAGEDBG")) && *v == '1';
        page_dbg_trig = getenv("LBP3_60FPS_PAGEDBG_TRIG");
        f102_dbg = (v = getenv("LBP3_60FPS_F102DBG")) && *v == '1'; /* lbp3: F102 */
        if (moon_dbg == 1 || page_dbg) {
            static const unsigned char sp[] = {0x8b, 0xb7, 0xf8, 0x03, 0x00, 0x00, 0x48, 0x8d, 0x94, 0xf7, 0x68, 0x02, 0x00, 0x00};
            if (!memcmp(g + G_SHADER_PARAM, sp, sizeof(sp))) {
                mvp_tramp = blk + 0x2000; /* RWX (code is read-only by now) */
                memcpy(mvp_tramp, sp, sizeof(sp));
                emit_jump(mvp_tramp + sizeof(sp), g + G_SHADER_PARAM + sizeof(sp));
                emit_jump(g + G_SHADER_PARAM, (const void *)lbp3_shader_param_hook);
                printf("LBP3 60fps: MOONDBG: shader parameter setter hooked\n");
            } else { moon_dbg = 0; printf("LBP3 60fps: MOONDBG: setter bytes differ\n"); }
        }
        if (fe_obj) printf("LBP3 60fps: MOONUI: %s (LBP3_60FPS_MOONUI)\n", moon_ui == 1 ? "1: My Moon pivot not blended (selection marker anchor)" :
               moon_ui == 2 ? "2: My Moon selection marker placed for the pivot's new state in the real frame" : "off");
        fe_obj_log = (v = getenv("LBP3_60FPS_FEOBJLOG")) && *v == '1';
        if ((v = getenv("LBP3_60FPS_FEOBJSKIP")) && *v) {
            const char *q = v;
            while (*q && fe_obj_skip_n < 64) {
                char *end; const unsigned long long x = strtoull(q, &end, 16);
                if (end == q) break;
                fe_obj_skip[fe_obj_skip_n++] = x;
                q = *end == ',' ? end + 1 : end;
            }
            printf("LBP3 60fps: FEOBJSKIP: %d frontend PPos left at the new state\n", fe_obj_skip_n);
        }
        printf("LBP3 60fps: CAMFIX: %s\n", cam_fix ? "frontend cameras (Pod, menus, glides) shown in even half steps"
                                                    : "unavailable (code bytes differ)");
    }
    if (layer_fix) { /* F33: the setter and frame source 0x19d920 uses */
        uint64_t t1 = 0, t2 = 0;
        if (!(rel32_target(0x19d8ef, &t1) && t1 == G_PPOS_FRAME && rel32_target(0x19da2f, &t2) && t2 == G_PPOS_SET_WORLD_L &&
              hold_clocks && (hold_mask & 2))) layer_fix = 0;
    if (layer_fix && layer_clamp) { /* the smoothing clamp of 0x19d920 (+-35 u at 0xe5f120/0xe5f124) */
        const float c = fabsf(FLT(GADDR(0xe5f124)));
        if (c > 1.0f && c < 1000.0f) layer_clamp_lim = c * 0.999f;
        printf("LBP3 60fps: LAYERCLAMP: only clamped layer-depth steps (|step| >= %.2f) are halved in the extra frame (LBP3_60FPS_LAYERCLAMP=0 off)%c", layer_clamp_lim, 10);
    }
        printf("LBP3 60fps: LAYERFIX: %s (LBP3_60FPS_LAYERFIX)\n", layer_fix ? "layer depths at the half step in the extra frame" : "off / unavailable");
    }
    if (!ok) { /* cannot happen after alloc_near; never leave a half-patched loop */
        printf("LBP3 60fps: hook out of range\n");
        exit(1);
    }
#ifdef _WIN32
    DWORD old2;
    VirtualProtect(blk, 0x10000, PAGE_EXECUTE_READWRITE, &old2);
#endif
    call_phase = blk;                                   /* +0: phase byte (1 = extra frame) */
    call_counts = (volatile uint64_t (*)[4])(blk + 64); /* +64: counters */
    /* Calls the extra frame skips, see extra_skip_calls: cmp byte [rip+phase], 1; je skip;
     * jmp [rip+slot]; skip: mov eax, ret; ret. */
    const int skip_calls = !((v = getenv("LBP3_60FPS_GUARDS")) && *v == '0'); /* 0: A/B diagnostics */
    for (size_t i = 0; skip_calls && i < sizeof(extra_skip_calls) / sizeof(extra_skip_calls[0]); ++i) {
        unsigned char *c = blk + 0x800 + i * 32;
        int32_t rel = (int32_t)((intptr_t)call_phase - (intptr_t)(c + 7));
        c[0] = 0x80; c[1] = 0x3d; memcpy(c + 2, &rel, 4); c[6] = 0x01;  /* cmp byte [rip+phase], 1 */
        c[7] = 0x74; c[8] = 0x06;                                       /* je +6 */
        c[9] = 0xff; c[10] = 0x25; rel = 7; memcpy(c + 11, &rel, 4);    /* jmp [rip+7] */
        c[15] = 0xb8; memcpy(c + 16, &extra_skip_calls[i].ret, 4); c[20] = 0xc3; /* mov eax, ret; ret */
        const uint64_t tgt = (uint64_t)(uintptr_t)(g + extra_skip_calls[i].target);
        memcpy(c + 22, &tgt, 8);
        if (!retarget_call(extra_skip_calls[i].site, c)) { printf("LBP3 60fps: hook out of range\n"); exit(1); }
    }
    /* F55 diagnostic: LBP3_60FPS_FLIPSKIP=<hex site>,... : more rel32 calls the extra frame skips (ret 0),
     * same guard stub as above (blk+0xe000, up to 64). Bisects what the extra flip advances. */
    if ((v = getenv("LBP3_60FPS_FLIPSKIP")) && *v) {
        const char *q = v; int n = 0;
        while (*q && n < 64) {
            char *e; const unsigned long site = strtoul(q, &e, 16);
            if (e == q) break;
            uint64_t tg = 0;
            if (rel32_target((uint32_t)site, &tg) && tg) {
                unsigned char *c = blk + 0xe000 + n * 32;
                int32_t rel = (int32_t)((intptr_t)call_phase - (intptr_t)(c + 7));
                c[0] = 0x80; c[1] = 0x3d; memcpy(c + 2, &rel, 4); c[6] = 0x01;
                c[7] = 0x74; c[8] = 0x06;
                c[9] = 0xff; c[10] = 0x25; rel = 7; memcpy(c + 11, &rel, 4);
                const uint32_t r0 = 0; c[15] = 0xb8; memcpy(c + 16, &r0, 4); c[20] = 0xc3;
                const uint64_t tgt = (uint64_t)(uintptr_t)(g + tg);
                memcpy(c + 22, &tgt, 8);
                if (retarget_call((uint32_t)site, c)) { printf("LBP3 60fps: FLIPSKIP extra frame skips call 0x%lx -> 0x%llx\n", site, (unsigned long long)tg); ++n; }
            } else printf("LBP3 60fps: FLIPSKIP 0x%lx is not a rel32 call\n", site);
            q = *e ? e + 1 : e;
        }
    }
    /* lbppc: FLUID60 (see fl_system_call): the fluid system's call, jmp [rip+0] to fl_system_call (blk+0xec00) */
    fl_on = !((v = getenv("LBPPC_60FPS_FLUID")) && *v == '0');
    if (fl_on) {
        unsigned char *c = blk + 0xec00;
        c[0] = 0xff; c[1] = 0x25; const int32_t r0 = 0; memcpy(c + 2, &r0, 4);
        const uint64_t w = (uint64_t)(uintptr_t)fl_system_call; memcpy(c + 6, &w, 8);
        fl_on = fl_code_ok() && retarget_call(FL_SYS_CALL, c);
        printf("LBP3 60fps: FLUID60: %s%c", fl_on ? "the fire, gas and smoke step once per pass; extra frames draw a copy of the last real frame's (LBPPC_60FPS_FLUID=0 off)"
                                                    : "code not as expected: off", 10);
    }
    if (b5_scene) { /* lbp3: B5-CULL SCENELIST: the scene draw's list readers (see b5_gate); all six sites or none */
        uint64_t tg[B5_NSITES];
        int ok = 1;
        for (int k = 0; ok && k < B5_NSITES; ++k) ok = rel32_target(b5_sites[k].site, &tg[k]) && tg[k];
        for (int k = 0; ok && k < B5_NSITES; ++k) {
            unsigned char *c = blk + 0xe800 + k * 32;
            c[0] = 0xff; c[1] = 0x25; const int32_t rel = 0; memcpy(c + 2, &rel, 4); /* jmp [rip+0] */
            const uint64_t w = (uint64_t)(uintptr_t)b5_site_fns[k]; memcpy(c + 6, &w, 8);
            b5_tgt[k] = (uint64_t)(uintptr_t)(g + tg[k]);
            ok = retarget_call(b5_sites[k].site, c);
        }
        if (ok) extra_skip &= ~(1u << 7); /* the extra frame culls again */
        else b5_scene = 0; /* B3's CULL as before */
        printf("LBP3 60fps: B5-CULL SCENELIST: %s (LBP3_B5CULL_SCENELIST=0 off)%c", ok ? "extra frames cull again; only the scene draw's list readers see the list (burning paint drawn, look-driven icons at the pass pace)" : "hook sites not as expected: off (B3 CULL only)", 10);
    }
    /* TV fix (see lbp3_tv_bind_hook): the real-frame path of the decode-start stub notes the
     * video; the four plane binds of 0x4cf20 go through mov [rip+tv_player], r15; jmp [rip+slot]. */
    tv_fix = skip_calls && !((v = getenv("LBP3_TVFIX")) && *v == '0');
    for (size_t i = 0; tv_fix && i < sizeof(tv_bind_calls) / sizeof(tv_bind_calls[0]); ++i)
        tv_fix = rel32_target(tv_bind_calls[i], &target) && target == TV_BIND_FN;
    if (tv_fix) {
        for (size_t i = 0; i < sizeof(extra_skip_calls) / sizeof(extra_skip_calls[0]); ++i)
            if (extra_skip_calls[i].site == TV_DECODE_SITE) {
                const uint64_t hook = (uint64_t)(uintptr_t)lbp3_tv_decode_hook;
                memcpy(blk + 0x800 + i * 32 + 22, &hook, 8);
            }
        unsigned char *c = blk + 0xa00;
        uint64_t *player_slot = (uint64_t *)(blk + 0xa40);
        int32_t rel = (int32_t)((intptr_t)player_slot - (intptr_t)(c + 7));
        c[0] = 0x4c; c[1] = 0x89; c[2] = 0x3d; memcpy(c + 3, &rel, 4);  /* mov [rip+player_slot], r15 */
        c[7] = 0xff; c[8] = 0x25; rel = 0; memcpy(c + 9, &rel, 4);      /* jmp [rip+0] */
        const uint64_t hook = (uint64_t)(uintptr_t)lbp3_tv_bind_hook;
        memcpy(c + 13, &hook, 8);
        tv_player_slot = player_slot;
        for (size_t i = 0; i < sizeof(tv_bind_calls) / sizeof(tv_bind_calls[0]); ++i)
            if (!retarget_call(tv_bind_calls[i], c)) { printf("LBP3 60fps: hook out of range\n"); exit(1); }
        printf("LBP3 60fps: TV videos: the extra frame draws the last finished video frame (LBP3_TVFIX=0 off)\n");
    }
    cam_dbg = (v = getenv("LBP3_60FPS_CAMDBG")) && *v ? atoi(v) : 0;
    /* UIANCHOR: Popit and frontend panels drawn consistently with each present's camera (see lbp3_popit_draw_hook) */
    ui_dbg = (v = getenv("LBP3_60FPS_UIDBG")) && *v ? atoi(v) : 0;
    b5_ppdbg = (v = getenv("LBP3_B5POPIT_DBG")) && *v ? atoi(v) : 0; /* lbp3: B5-POPIT diagnostics */
    /* UI60 (F26): with CAMFIX (needs its frontend window and the 0xbc16 restore) */
    ui60 = cam_fix;
    if ((v = getenv("LBP3_60FPS_UI60")) && *v) ui60 = cam_fix && *v != '0';
    if ((v = getenv("LBP3_60FPS_UI60_CUT")) && *v) ui_node_cut_units = (float)atof(v);
    if ((v = getenv("LBP3_60FPS_UISNAP")) && *v) ui_snap = *v != '0'; /* lbppc: UISNAP */
    if ((v = getenv("LBP3_60FPS_UIGROW")) && *v) ui_grow = *v != '0'; /* lbppc: UIGROW */
    if (ui60) printf("LBP3 60fps: UISNAP: menu items the game shows at once are drawn at once %s (LBP3_60FPS_UISNAP=0 off)%c", ui_snap ? "on" : "OFF", 10);
    node_dbg = (v = getenv("LBP3_60FPS_NODEDBG")) && (*v == '1' || *v == '2');
    node_dbg_watch = node_dbg && *v == '2';
    if (ui60 || node_dbg) {
        static const unsigned char node_set[] = {0xc5, 0xf8, 0x28, 0x06, 0xc5, 0xf8, 0x29, 0x87, 0x90, 0x00, 0x00, 0x00}; /* 0x634270 */
        if (!memcmp(g + G_NODE_SET, node_set, sizeof(node_set)) && (!ui60 || (rel32_target(NODE_ANIM_CALL, &target) && target == G_NODE_ANIM))) {
            emit_jump(g + G_NODE_SET, (const void *)lbp3_node_set_hook);
            static const unsigned char tail_set[] = {0x40, 0x88, 0xb7, 0xf1, 0x04, 0x00, 0x00, 0xc5, 0xf8, 0x29, 0x87, 0x00, 0x05, 0x00, 0x00,
                                                     0xc5, 0xfa, 0x11, 0x8f, 0xf4, 0x04, 0x00, 0x00, 0xc3}; /* 0x6418b0 */
            if (ui60 && !memcmp(g + G_TAIL_SET, tail_set, sizeof(tail_set))) emit_jump(g + G_TAIL_SET, (const void *)lbp3_tail_set_hook);
            else if (ui60) printf("LBP3 60fps: UI60: tail setter bytes differ, tails not interpolated\n");
            if (ui60 && !retarget_call(NODE_ANIM_CALL, node_anim_stub)) {
                printf("LBP3 60fps: hook out of range\n");
                exit(1);
            }
        } else { ui60 = node_dbg = 0; printf("LBP3 60fps: UI60: unavailable (code bytes differ)\n"); }
    }
    if (ui60) printf("LBP3 60fps: UI60: frontend gooey nodes (level-map panel) and the Popit placement shown in even half steps (LBP3_60FPS_UI60=0 off)\n");
    if ((v = getenv("LBP3_60FPS_UISCRIPT")) && *v) ui_script = *v != '0'; /* lbppc: UISCRIPT */
    if ((v = getenv("LBP3_60FPS_UISCROLL")) && *v) ui_scroll = *v != '0'; /* lbppc: UISCROLL */
    if ((v = getenv("LBP3_60FPS_UISWAY")) && *v) ui_sway = *v != '0'; /* lbppc: UISWAY */
    if (ui60) {
        uint64_t a, b;
        if (rel32_target(UI_SCRIPT_CALL, &target) && target == G_UI_SCRIPT_UPDATE && rel32_target(SCRIPT_STORE_CALL_A, &a) && a == G_SCRIPT_STORE &&
            rel32_target(SCRIPT_STORE_CALL_B, &b) && b == G_SCRIPT_STORE && (ui_svars = calloc(UI_SCRIPT_MAX, sizeof(*ui_svars))) &&
            retarget_call(UI_SCRIPT_CALL, ui_script_stub) && retarget_call(SCRIPT_STORE_CALL_A, script_store_stub) && retarget_call(SCRIPT_STORE_CALL_B, script_store_stub))
            printf("LBP3 60fps: UISCRIPT: Pod computer pages (cards, titles, badges) move at the full frame rate %s (LBP3_60FPS_UISCRIPT=0 off)%c", ui_script ? "on" : "OFF", 10);
        else printf("LBP3 60fps: UISCRIPT: unavailable (code bytes differ)%c", 10);
    }
    ui_dialog = ui60 && !((v = getenv("LBP3_60FPS_UIDIALOG")) && *v == '0');
    if (ui_dialog) printf("LBP3 60fps: UIDIALOG: dialog nodes set in phase 0 (save/discard prompt etc.) at the half step in the extra frame (LBP3_60FPS_UIDIALOG=0 off)\n");
    { /* lbp3: F112 SUBMENU: the call 0x5dfba4 -> 0x64a010 (node set) whose return address the node hook whitelists */
        const uint8_t *c = (const uint8_t *)(uintptr_t)GADDR(0x5dfba4); int32_t rel; memcpy(&rel, c + 1, 4);
        f112_sub = ui60 && !((v = getenv("LBP3_F112_SUBMENU")) && *v == '0');
        if (f112_sub && !(c[0] == 0xe8 && 0x5dfba9 + rel == 0x64a010)) { f112_sub = 0; printf("LBP3 60fps: F112 SUBMENU: unavailable (code bytes differ)\n"); }
        f112_keep = !((v = getenv("LBP3_F112_PROMPTKEEP")) && *v == '0');
        printf("LBP3 60fps: F112 PROMPTKEEP: %s%c", f112_keep ? "extra frames keep the real frame's prompt request flags (LBP3_F112_PROMPTKEEP=0 off)" : "off", 10);
        if (f112_sub) printf("LBP3 60fps: F112 SUBMENU: Popit item More! panel open/close (node set 0x5dfba9) on the UI60 scheme (LBP3_F112_SUBMENU=0 off)\n");
    }
    /* UIMENU (F27): gooey component updates (Pod computer menus, pause menu) */
    ui_menu = ui60;
    comp_dbg = (v = getenv("LBP3_60FPS_COMPDBG")) && *v ? atoi(v) : 0;
    if ((v = getenv("LBP3_60FPS_UIMENU")) && *v) ui_menu = ui60 && *v != '0';
    if ((v = getenv("LBP3_60FPS_COMPBOUNDS")) && *v) comp_bounds = *v != '0'; /* lbppc: COMPBOUNDS */
    if ((v = getenv("LBP3_60FPS_TEARDOWN_FLUSH")) && *v) tf_on = *v != '0'; /* lbppc: TEARDOWN */
    if ((v = getenv("LBP3_60FPS_TEARDOWN_FREES")) && *v && strtoull(v, NULL, 0) > 0) tf_mass = strtoull(v, NULL, 0);
    printf("LBP3 60fps: TEARDOWN %s: records of guest objects dropped at a level / world change, loading screen, main-loop pause or %llu game frees in a pass%s "
           "(LBP3_60FPS_TEARDOWN_FLUSH=0 off); COMPBOUNDS: component blends inside the object only %s (LBP3_60FPS_COMPBOUNDS=0 off)%c",
           tf_on ? "on" : "OFF", (unsigned long long)tf_mass, fr_on ? "" : " (frees not counted: FREERING off)", comp_bounds ? "on" : "OFF", 10);
    if (ui_menu) {
        static const unsigned char comp_call[] = {0x48, 0x8b, 0x07, 0x4c, 0x89, 0xf6, 0xff, 0x50, 0x58}; /* mov rax,[rdi]; mov rsi,r14; call [rax+0x58] */
        uint64_t ta = 0, tb = 0;
        if (!memcmp(g + COMP_CALL_SITE, comp_call, sizeof(comp_call)) && rel32_target(UI_UPDATE_CALL_A, &ta) && ta == G_UI_SMOOTH &&
            rel32_target(UI_UPDATE_CALL_B, &tb) && tb == G_UI_SMOOTH) {
            g[COMP_CALL_SITE] = 0xe8;
            for (int i = 5; i < 9; ++i) g[COMP_CALL_SITE + i] = 0x90;
            if (!retarget_call(COMP_CALL_SITE, comp_stub) || !retarget_call(UI_UPDATE_CALL_A, ui_update_stub) ||
                !retarget_call(UI_UPDATE_CALL_B, ui_update_stub)) {
                printf("LBP3 60fps: hook out of range\n");
                exit(1);
            }
            /* UIPOPIT (F28): the window also spans #9 (in-level Popit) */
            ui_popit = 1;
            if ((v = getenv("LBP3_60FPS_UIPOPIT")) && *v) ui_popit = *v != '0';
            uint64_t t9a = 0, t9b = 0;
            if (ui_popit && rel32_target(THINGS_CALL_A, &t9a) && t9a == G_THINGS_EVERY_PASS && rel32_target(THINGS_CALL_B, &t9b) &&
                t9b == G_THINGS_EVERY_PASS) {
                if (!retarget_call(THINGS_CALL_A, things_stub) || !retarget_call(THINGS_CALL_B, things_stub)) {
                    printf("LBP3 60fps: hook out of range\n");
                    exit(1);
                }
                printf("LBP3 60fps: UIPOPIT: in-level Popit gooey animations shown in even half steps (LBP3_60FPS_UIPOPIT=0 off)\n");
                /* lbp3: B6-COLLECT BLEND (default on; LBP3_B6COLLECT_BLEND=0 off, LBP3_B1ANIM_BUBBLE is its old name): the B1-ANIM BUBBLE delay
                 * scheme, measured and completed on real pop-ups (whitelist above, AGE below) */
                b1_bubble = 1;
                if ((v = getenv("LBP3_B1ANIM_BUBBLE")) && *v) b1_bubble = *v != '0';
                if ((v = getenv("LBP3_B6COLLECT_BLEND")) && *v) b1_bubble = *v != '0';
                if ((v = getenv("LBP3_B6COLLECT_AGE")) && *v == '0') b6_age = 0;
                if ((b1_bubble || ((v = getenv("LBP3_B1ANIM_DBG")) && *v >= '1')) && !b6_install_age()) { b6_age = 0; printf("LBP3 60fps: B6COLLECT AGE: unavailable (code differs)%c", 10); }
                printf("LBP3 60fps: B6COLLECT BLEND: collected-item pop-up (CCollectBubble position, scale, soft body, bounds) at the half step %s, AGE (icon turn, fade-out) %s (LBP3_B6COLLECT_BLEND=0 / LBP3_B6COLLECT_AGE=0 off)%c", b1_bubble ? "on" : "off", b1_bubble && b6_age ? "on" : "off", 10);
            } else if (ui_popit) { ui_popit = 0; printf("LBP3 60fps: UIPOPIT: unavailable (call targets differ)\n"); }
            printf("LBP3 60fps: UIMENU: gooey component animations (Pod computer and pause menus) shown in even half steps (LBP3_60FPS_UIMENU=0 off)\n");
        } else { ui_menu = 0; printf("LBP3 60fps: UIMENU: unavailable (code bytes differ)\n"); }
    }
    if (ui_hold) { /* UIHOLD=2 (F28); the hook also counts steps for UIHOLD=1 */
        uint64_t ts = 0;
        ui_spring_blend = ui_spring_blend && cam_fix;
        if (ui_hold && rel32_target(SPRING_CALL, &ts) && ts == G_SPRING_STEP) {
            if (!retarget_call(SPRING_CALL, spring_stub)) { printf("LBP3 60fps: hook out of range\n"); exit(1); }
            if (ui_spring_blend) printf("LBP3 60fps: UIHOLD=2: HUD/Popit springs: real frame as the game, extra frame drawn half a step ahead from the blended input (UIHOLD=1 old hold)\n");
        } else if (ui_hold) { ui_spring_blend = 0; printf("LBP3 60fps: UIHOLD=2 unavailable (call target differs or UIHOLD off)\n"); }
    }
    ui_spring_states = 0; /* F31: off by default (work in progress: the moved words are rewritten after the step, nothing is blended yet) */
    if ((v = getenv("LBP3_60FPS_UISPRING")) && *v) ui_spring_states = ui_menu && *v != '0';
    ui_derived = ui60; /* UIPAGES (F47) */
    if ((v = getenv("LBP3_60FPS_UIDERIVED")) && *v) ui_derived = ui60 && *v != '0'; /* old name (F31) */
    if ((v = getenv("LBP3_60FPS_UIPAGES")) && *v) ui_derived = ui60 && *v != '0';
    f102_comp = ui60 && !((v = getenv("LBP3_60FPS_F102COMP")) && *v == '0'); /* lbp3: F102 */
    printf("LBP3 60fps: F102 COMPCOPY: power-up wheel item size / gauge tween copies blended with their nodes %s (LBP3_60FPS_F102COMP=0 off)%c", f102_comp ? "on" : "off", 10);
    f102_hold = ui60 && !((v = getenv("LBP3_60FPS_F102HOLD")) && *v == '0'); /* lbp3: F102 */
    printf("LBP3 60fps: F102 CLOSEHOLD: power-up wheel close start held for its one-pass jump %s (LBP3_60FPS_F102HOLD=0 off)%c", f102_hold ? "on" : "off", 10);
    if ((v = getenv("LBP3_60FPS_PAGEEASE")) && *v == '0') page_ease = 0;
    if (ui60) printf("LBP3 60fps: UIPAGES: PAGEEASE (a slide that skips its deceleration replays it: sticker page 1 -> 2) %s (LBP3_60FPS_PAGEEASE=0 off)%c", ui_derived && page_ease ? "on" : "off", 10);
    if ((v = getenv("LBP3_60FPS_PAGEZERO")) && *v) { page_zero = *v != '0'; if (atof(v) > 1.0) page_zero_max = (float)atof(v); }
    if (ui60) printf("LBP3 60fps: UIPAGES: PAGEZERO (slide starts from 0, <= %.0f units) %s (LBP3_60FPS_PAGEZERO=0 off)%c", page_zero_max, ui_derived && page_zero ? "on" : "off", 10);
    if (ui60) printf("LBP3 60fps: UIPAGES: gooey node layout (Popit page slide) %s (LBP3_60FPS_UIPAGES=0 off)%c", ui_derived ? "at the half step in the real frame" : "off", 10);
    if ((v = getenv("LBP3_60FPS_UITWEEN")) && *v) ui_tween_counter = *v != '0'; /* F31 A/B */
    if ((v = getenv("LBP3_60FPS_CTRWATCH")) && *v) ctr_watch_at = now_ms() + atof(v) * 1000.0; /* install runs a few s after launch */
    if ((v = getenv("LBP3_60FPS_UIPAGE")) && *v) ui_page_slide = *v != '0'; /* F31 */
    f92_dbg = (v = getenv("LBP3_60FPS_F92DBG")) && (*v == '1' || *v == '2'); /* lbp3: F92 */
    const int f92_xs = f92_dbg && *v == '2';
    if ((v = getenv("LBP3_60FPS_F92WHEEL")) && *v) f92_wheel = *v != '0';
    if (!ui60) f92_wheel = 0;
    if (f92_dbg || f92_wheel) {
        uint64_t t1 = 0;
        if (rel32_target(GAUGE_XF_CALL, &t1) && t1 == G_XF_PUSH) {
            if (!retarget_call(GAUGE_XF_CALL, code + 912)) { printf("LBP3 60fps: hook out of range%c", 10); exit(1); }
            printf("LBP3 60fps: F92 WHEEL: gauge rotation half step %s (LBP3_60FPS_F92WHEEL=0 off)%c", f92_wheel ? "on" : "off", 10);
        } else { f92_wheel = 0; printf("LBP3 60fps: F92 WHEEL: unavailable (code bytes differ)%c", 10); }
    }
    if ((v = getenv("LBP3_60FPS_F92ZOOM")) && *v) f92_zoom = *v != '0';
    if (!ui60) f92_zoom = 0;
    if (f92_dbg || f92_zoom) {
        uint64_t t1 = 0;
        if (rel32_target(ITEM_XF_CALL, &t1) && t1 == G_XF_PUSH) {
            if (!retarget_call(ITEM_XF_CALL, code + 960)) { printf("LBP3 60fps: hook out of range%c", 10); exit(1); }
            printf("LBP3 60fps: F92 ZOOM: Popit item growth half step %s (LBP3_60FPS_F92ZOOM=0 off)%c", f92_zoom ? "on" : "off", 10);
        } else { f92_zoom = 0; printf("LBP3 60fps: F92 ZOOM: unavailable (code bytes differ)%c", 10); }
    }
    if (f92_xs) { uint64_t t2 = 0;
        for (unsigned i = 0; i < sizeof(xs_sites) / sizeof(xs_sites[0]); ++i)
            if (rel32_target(xs_sites[i], &t2) && t2 == G_XF_PUSH && !retarget_call(xs_sites[i], code + 936)) { printf("LBP3 60fps: hook out of range%c", 10); exit(1); }
    }
    if ((v = getenv("LBP3_F115_BADGE")) && *v) f115_badge = *v != '0'; /* lbp3: F115 BADGE */
    if (!ui60) f115_badge = 0;
    f115_dbg = (v = getenv("LBP3_F115_DBG")) && *v == '1';
    b1_dbg = (v = getenv("LBP3_B1ANIM_DBG")) && *v >= '1' ? *v - '0' : 0; b1_dump_trig = getenv("LBP3_PRESENT_DUMP_TRIGGER"); /* lbp3: B1-ANIM diagnostics */
    printf("LBP3 60fps: F115 BADGE: Pod computer \"Loading...\" badge zoom springs (0x13ab970 +0x54/+0x60) at the half step in the real frame %s (LBP3_F115_BADGE=0 off)%c", f115_badge ? "on" : "off", 10);
    if ((v = getenv("LBP3_F115_MVPLOG")) && (*v == '1' || *v == '2') && ((f115_mvp_mode = *v - '0'), (f115_mvp_trig = getenv("LBP3_F115_MVPTRIG")), 1)) printf("LBP3 60fps: F115 MVPLOG: %d modelViewProj commit sites logged%c", f115_install_mvp_log(alloc_near(0x1000)), 10); /* lbp3: F115 diagnostics */
    ui_strip = ui60; /* UISTRIP (F31) */
    strip_dbg = (v = getenv("LBP3_60FPS_STRIPDBG")) && *v == '1';
    if ((v = getenv("LBP3_60FPS_UISTRIP")) && *v) ui_strip = ui60 && *v != '0';
    if (ui_strip) {
        uint64_t ts = 0;
        static const unsigned char k_insn[] = {0xc5, 0xf0, 0x59, 0x0d, 0x28, 0x6c, 0x93, 0x00}; /* vmulps xmm1, xmm1, [rip -> 0xe925f0] */
        strip_k = (float *)(blk + 0xf000);
        const intptr_t rel = (intptr_t)(uintptr_t)strip_k - (intptr_t)(uintptr_t)(g + STRIP_K_INSN + 8);
        int ok = !memcmp(g + STRIP_K_INSN, k_insn, sizeof(k_insn)) && rel == (int32_t)rel;
        for (unsigned i = 0; ok && i < sizeof(strip_calls_sites) / sizeof(strip_calls_sites[0]); ++i) ok = rel32_target(strip_calls_sites[i], &ts) && ts == G_STRIP_PLACE;
        if (ok) {
            for (int i = 0; i < 4; ++i) strip_k[i] = *(const float *)(g + D_STRIP_K);
            const int32_t r32 = (int32_t)rel;
            memcpy(g + STRIP_K_INSN + 4, &r32, 4);
            for (unsigned i = 0; i < sizeof(strip_calls_sites) / sizeof(strip_calls_sites[0]); ++i)
                if (!retarget_call(strip_calls_sites[i], strip_stub)) { printf("LBP3 60fps: hook out of range%c", 10); exit(1); }
            printf("LBP3 60fps: UISTRIP: Popit page strip stepped once per pass, extra frame at the half-pass position (LBP3_60FPS_UISTRIP=0 off)%c", 10);
        } else { ui_strip = 0; printf("LBP3 60fps: UISTRIP: unavailable (code bytes differ)%c", 10); }
    }
    load60 = mode >= 2 && !((v = getenv("LBP3_60FPS_LOAD60")) && *v == '0');
    if (load60) { /* LOAD60 (F54) */
        static const unsigned char i1[] = {0xc5, 0xfa, 0x10, 0x0d, 0xc7, 0xfe, 0xc2, 0x00}, i2[] = {0xc5, 0xfa, 0x10, 0x0d, 0xc1, 0xfe, 0xc2, 0x00};
        float *th = (float *)(blk + 0xf100);
        const intptr_t r1 = (intptr_t)(uintptr_t)&th[0] - (intptr_t)(uintptr_t)(g + LOAD_THRESH_INSN1 + 8);
        const intptr_t r2 = (intptr_t)(uintptr_t)&th[1] - (intptr_t)(uintptr_t)(g + LOAD_THRESH_INSN2 + 8);
        if (!memcmp(g + LOAD_THRESH_INSN1, i1, 8) && !memcmp(g + LOAD_THRESH_INSN2, i2, 8) && r1 == (int32_t)r1 && r2 == (int32_t)r2) {
            const float f = (v = getenv("LBP3_60FPS_LOAD60_K")) && *v ? (float)atof(v) : 0.5f;
            th[0] = *(const float *)(g + 0xe65fa0) * f;
            th[1] = *(const float *)(g + 0xe65fa4) * f;
            const int32_t a1 = (int32_t)r1, a2 = (int32_t)r2;
            memcpy(g + LOAD_THRESH_INSN1 + 4, &a1, 4);
            memcpy(g + LOAD_THRESH_INSN2 + 4, &a2, 4);
            printf("LBP3 60fps: LOAD60: loading screen flips at 60 (thresholds %.1f / %.1f ms; LBP3_60FPS_LOAD60=0 off)%c", th[0], th[1], 10);
            if ((v = getenv("LBP3_60FPS_LOADFADE")) && *v) load_fade = *v != '0'; /* UNSURE (no measurable effect on the boot loading screen): default off */
            if ((v = getenv("LBP3_60FPS_LOADUI")) && *v == '0') load_ui = 0;
            printf("LBP3 60fps: LOADUI: loading-screen UI state stepped once per 30 Hz tick, in-between draws at the half step %s (LBP3_60FPS_LOADUI=0 off)%c", load_ui ? "on" : "off", 10);
            if ((v = getenv("LBP3_60FPS_LOADGAME")) && *v == '0') load_game = 0;
            if ((v = getenv("LBP3_60FPS_LOADGAME_FADE")) && *v == '0') load_game_fade = 0;
            if (load_game && (g[LOAD_FLIP_CALL2] != 0xe8 || g[LOAD_FLIP_CALL2 - 5] != 0xbf || g[LOAD_FLIP_CALL2 - 4] != 1)) load_game = 0; /* mov edi,1; call flip */
            printf("LBP3 60fps: LOADGAME: in-game loading screen (flip 0x739c) at 60, fade %s: %s (LBP3_60FPS_LOADGAME=0 off)%c", load_game_fade ? "30 Hz speed" : "per flip", load_game ? "on" : "off", 10);
            printf("LBP3 60fps: LOADFADE: screen-fade step of loading flips scaled to the 30 Hz rate %s (LBP3_60FPS_LOADFADE=1 on)%c", load_fade ? "on" : "off", 10);
        } else { load60 = 0; printf("LBP3 60fps: LOAD60: unavailable (code bytes differ)%c", 10); }
    }
    ui_cursor = ui_menu; /* UICURSOR (F31) */
    if ((v = getenv("LBP3_60FPS_UICURSOR")) && *v) ui_cursor = ui_menu && *v != '0';
    if ((v = getenv("LBP3_60FPS_CURDBG")) && *v) cur_dbg = *v != '0';
    if (ui_cursor) {
        uint64_t tc = 0;
        static const unsigned char t_add[] = {0xc5, 0xfa, 0x58, 0x83, 0x10, 0x02, 0x00, 0x00}; /* vaddss xmm0, xmm0, [rbx+0x210] (t += 0.25) */
        if (rel32_target(CURSOR_CALL, &tc) && tc == G_CURSOR_EASE && !memcmp(g + 0x6793e6, t_add, sizeof(t_add))) {
            if (!retarget_call(CURSOR_CALL, cursor_stub)) { printf("LBP3 60fps: hook out of range\n"); exit(1); }
            printf("LBP3 60fps: UICURSOR: Popit/menu cursor highlight shown in even half steps (LBP3_60FPS_UICURSOR=0 off)\n");
        } else { ui_cursor = 0; printf("LBP3 60fps: UICURSOR: unavailable (code bytes differ)\n"); }
    }
    if ((v = getenv("LBP3_60FPS_F100DBG")) && *v) f100_dbg = *v != '0'; /* lbp3: F100 */
    if ((v = getenv("LBP3_60FPS_F100CARRY")) && *v) f100_carry = *v != '0';
    if (ui_cursor) printf("LBP3 60fps: F100 CURCARRY: a finished cursor move's carry lasts only the next pass's extra frames %s (LBP3_60FPS_F100CARRY=0 off)%c", f100_carry ? "on" : "off", 10);
    if (f100_dbg) {
        uint64_t ts = 0;
        if (rel32_target(CURSOR_SET_CALL, &ts) && ts == G_CURSOR_SET) {
            if (!retarget_call(CURSOR_SET_CALL, cursor_set_stub)) { printf("LBP3 60fps: hook out of range\n"); exit(1); }
            printf("LBP3 60fps: F100DBG: cursor set target log on%c", 10);
        } else { f100_dbg = 0; printf("LBP3 60fps: F100DBG: unavailable (code bytes differ)%c", 10); }
    }
    ui_trail = ui_cursor; /* TRAIL (F67) */
    if ((v = getenv("LBP3_60FPS_TRAIL")) && *v) ui_trail = ui_cursor && *v != '0';
    if ((v = getenv("LBP3_60FPS_TRAILDBG")) && *v) trail_dbg = *v != '0';
    if (ui_trail || trail_dbg) {
        uint64_t ta = 0, tb = 0;
        if (rel32_target(TRAIL_TAIL_CALL, &ta) && ta == G_CURSOR_TAIL && rel32_target(TRAIL_HEAD_CALL, &tb) && tb == G_CURSOR_EASE) {
            if (!retarget_call(TRAIL_TAIL_CALL, trail_tail_stub) || !retarget_call(TRAIL_HEAD_CALL, trail_head_stub)) { printf("LBP3 60fps: hook out of range\n"); exit(1); }
            printf("LBP3 60fps: TRAIL: cursor highlight trail end = the head drawn one 30 Hz step (2 presents) ago %s (LBP3_60FPS_TRAIL=0 off)%c", ui_trail ? "on" : "off (log only)", 10);
        } else { ui_trail = trail_dbg = 0; printf("LBP3 60fps: TRAIL: unavailable (code bytes differ)%c", 10); }
    }
    if (ui_spring_states) { /* UISPRING (F31) */
        static const unsigned char prim[SPRING_PRIM_COPY] = {0xc5, 0xf8, 0x28, 0x47, 0x10, 0xc5, 0xf8, 0x28, 0x4a, 0x10, 0xc5, 0xf0, 0x5c, 0xc8};
        ui_sps = calloc(SPS_MAX, sizeof(UiSps));
        if (ui_sps && !memcmp(sps_tramp, prim, sizeof(prim))) {
            spring_prim_tramp = sps_tramp;
            emit_jump(g + G_SPRING_PRIM, (const void *)lbp3_spring_state_hook);
            printf("LBP3 60fps: UISPRING: gooey spring states (Popit menu scrolling, cursor, pages) shown in even half steps (LBP3_60FPS_UISPRING=0 off)\n");
        } else { ui_spring_states = 0; printf("LBP3 60fps: UISPRING: unavailable (code bytes differ)\n"); }
    }
    if ((v = getenv("LBP3_60FPS_UIPROBE")) && (*v == '1' || *v == '3' || *v == '4' || *v == '5')) { ui_probe = *v - '0'; probe_from = probe_to = 1000; }
    ui_anchor = mode >= 2;
    if ((v = getenv("LBP3_60FPS_UIANCHOR")) && *v) ui_anchor = *v != '0';
    if (ui_anchor || ui_dbg || ui_probe || ui60) {
        static const unsigned char popit_m_read[] = {0xc4, 0xc1, 0x78, 0x28, 0x84, 0x24, 0xe0, 0x09, 0x00, 0x00}; /* vmovaps xmm0, [r12+0x9e0] */
        if (!(rel32_target(POPIT_DRAW_CALL, &target) && target == G_POPIT_DRAW && g[G_POPIT_DRAW] == 0x55 &&
              !memcmp(g + 0x6e6a11, popit_m_read, sizeof(popit_m_read)))) {
            ui_anchor = ui_dbg = 0;
            printf("LBP3 60fps: UIANCHOR: unavailable (code bytes differ)\n");
        } else if (!retarget_call(POPIT_DRAW_CALL, popit_stub)) {
            printf("LBP3 60fps: hook out of range\n");
            exit(1);
        }
    }
    if (ui_anchor) printf("LBP3 60fps: UIANCHOR: Popit and frontend panels follow each present's camera (LBP3_60FPS_UIANCHOR=0 off)\n");
#ifdef _WIN32
    if ((v = getenv("LBP3_60FPS_FINDF")) && *v && sscanf(v, "%lf,%lf,%lf,%lf,%lf", &findf_value, &findf_tol, &findf_at, &findf_value2, &findf_tol2) >= 3) {
        findf_at = now_ms() + findf_at * 1000.0;
        findf_done = 0;
    }
#endif
    if (cam_dbg && rel32_target(SET_CAMERA_NATIVE_CALL, &target) && target == G_SET_CAMERA) {
        unsigned char *c = blk + 0xb00;
        uint64_t *slot = (uint64_t *)(blk + 0xb40);
        int32_t rel = (int32_t)((intptr_t)slot - (intptr_t)(c + 7));
        c[0] = 0x48; c[1] = 0x89; c[2] = 0x2d; memcpy(c + 3, &rel, 4);  /* mov [rip+slot], rbp */
        c[7] = 0xff; c[8] = 0x25; rel = 0; memcpy(c + 9, &rel, 4);      /* jmp [rip+0] */
        const uint64_t hook = (uint64_t)(uintptr_t)lbp3_set_camera_hook;
        memcpy(c + 13, &hook, 8);
        cam_rbp_slot = slot;
        if (!retarget_call(SET_CAMERA_NATIVE_CALL, c)) { printf("LBP3 60fps: hook out of range\n"); exit(1); }
        printf("LBP3 60fps: CAMDBG: script camera sets logged\n");
    }
    if (hold_clocks) { /* T: the per-draw clocks of #8 and #12 (hold_skip_calls, held_before/after) */
        for (size_t i = 0; hold_clocks && i < sizeof(hold_skip_calls) / sizeof(hold_skip_calls[0]); ++i)
            hold_clocks = rel32_target(hold_skip_calls[i].site, &target) && target == hold_skip_calls[i].target;
        for (size_t i = 0; hold_clocks && i < sizeof(mesh_time_calls) / sizeof(mesh_time_calls[0]); ++i)
            hold_clocks = rel32_target(mesh_time_calls[i], &target) && target == MESH_TIME_FN;
        if (!hold_clocks) printf("LBP3 60fps: T: clock hold unavailable (code bytes differ)\n");
        /* F40 REVEAL: animated mesh times half a step ahead for the whole extra pass (lbp3_mesh_time_hook) */
        reveal_on = 1; /* default on with the T mesh-time hold (modes 19-23) */
        reveal_delay = 1; /* F69: REVEAL=2 (delay scheme) is the default; REVEAL=1 = F40's half step ahead in the extra frame */
        if ((v = getenv("LBP3_60FPS_REVEAL")) && *v) { reveal_on = *v != '0'; reveal_delay = *v == '2'; }
        if (reveal_on && !(hold_clocks && (hold_mask & 8) && mode >= 3 && obj_lerp)) reveal_on = 0;
        if (!reveal_on || !cam_fix) reveal_delay = 0; /* the restore rides on the 0xbc16 hook */
        if ((v = getenv("LBP3_60FPS_REVEALFINISH")) && *v) reveal_finish = *v != '0';
        if (!reveal_delay) reveal_finish = 0;
        if ((v = getenv("LBP3_60FPS_REVEALFX")) && *v) reveal_fx = atoi(v); /* lbp3: F88b round 2; F97: 2 = listed clips only */
        if ((v = getenv("LBP3_60FPS_REVEALFX_KEYS")) && *v) { rfx_nkeys = 0; while (*v && rfx_nkeys < 32) { char *e; const unsigned long x = strtoul(v, &e, 16); if (e == v) break; rfx_keys[rfx_nkeys++] = (uint32_t)x; v = *e ? e + 1 : e; } } /* lbp3: F97 */
        if (!reveal_delay) reveal_fx = 0;
        printf("LBP3 60fps: REVEALFX: %s (LBP3_60FPS_REVEALFX=1 on)%c", reveal_fx ? "frame-locked effect clips (whole-frame rate, no shadow pass bits) keep the game's frame in the real frame" : "off", 10);
        if ((v = getenv("LBP3_60FPS_TEXFRAME")) && *v) tex_frame = *v != '0'; /* lbp3: F101 */
        if ((v = getenv("LBP3_B4PULLEY_BLEND")) && *v) b4p_blend = *v != '0'; /* lbp3: B4-PULLEY */
        if ((v = getenv("LBP3_B4PULLEY_KEYS")) && *v) { b4p_nkeys = 0; for (const char *q = v; *q && b4p_nkeys < 16;) { char *en; const unsigned long k = strtoul(q, &en, 16); if (en == q) break; b4p_keys[b4p_nkeys++] = (uint32_t)k; q = *en ? en + 1 : en; } }
        printf("LBP3 60fps: B4-PULLEY BLEND: %s (LBP3_B4PULLEY_BLEND=0 off; %d clip key(s), first %x)%c", tex_frame && b4p_blend ? "listed flipbook clips (Manglewood pulley card) keep the delayed clip time in their texture frame (not F101 TEXFRAME): they turn every present" : "off", b4p_nkeys, b4p_keys[0], 10);
        if (!reveal_delay) tex_frame = 0;
        if (tex_frame) {
            uint64_t tt = 0;
            if (rel32_target(TEX_FRAME_CALL, &tt) && tt == 0x15f710 && RD32(GADDR(0x15f710)) == 0x8710fac5u) {
                if (!retarget_call(TEX_FRAME_CALL, tex_frame_stub)) { printf("LBP3 60fps: hook out of range%c", 10); exit(1); }
            } else { tex_frame = 0; printf("LBP3 60fps: F101 TEXFRAME: unavailable (code bytes differ)%c", 10); }
        }
        if ((v = getenv("LBP3_B4BLINK_CLOCK")) && *v == '0') b4b_clock = 0; /* lbp3: B4-BLINK CLOCK */
        if (b4b_clock) {
            uint64_t tt = 0;
            /* the call and the store before it: lea rax, [rip -> 0x1202b54] at 0x275d7b */
            if (rel32_target(TEXCLK_CALL, &tt) && tt == G_TEX_PARAMS && RD8(GADDR(0x275d7b)) == 0x48 && RD8(GADDR(0x275d7c)) == 0x8d &&
                (int64_t)0x275d82 + (int32_t)RD32(GADDR(0x275d7e)) == (int64_t)D_RENDER_COUNTER) {
                if (!retarget_call(TEXCLK_CALL, texclk_stub)) { printf("LBP3 60fps: hook out of range%c", 10); exit(1); }
            } else { b4b_clock = 0; printf("LBP3 60fps: B4-BLINK CLOCK: unavailable (code bytes differ)%c", 10); }
        }
        printf("LBP3 60fps: B4-BLINK CLOCK: %s (LBP3_B4BLINK_CLOCK=0 off)%c", b4b_clock ? "material clock (blinking lights, glints, neon) on the 30 Hz mirror, extra frames half a step" : "off", 10);
        printf("LBP3 60fps: F101 TEXFRAME: %s (LBP3_60FPS_TEXFRAME=0 off)%c", tex_frame ? "whole-frame clips' animated texture frames at the game's frame in every present" : "off", 10);
        printf("LBP3 60fps: REVEALFINISH: %s (LBP3_60FPS_REVEALFINISH=0/1)%c", reveal_finish ? "one-shot clips the game stops one step short drawn on to their end" : "off", 10);
        printf("LBP3 60fps: REVEAL: %s (LBP3_60FPS_REVEAL=0/1/2)\n",
               reveal_delay ? "2 = REVEALDELAY (F69): animated mesh times at the midpoint of the game's step in the real frame, the game's own time in the extra frame" :
               reveal_on ? "animated mesh times (intro-level reveal bubbles, scenery) half a step ahead for the whole extra frame, restored after it"
                         : "off (T rule: moved only around the advancing call, animated meshes at 30)");
        /* creatures noted per real frame (X pose history, creature root check): needs the held animation */
        pose_track = hold_clocks && (hold_mask & 1) && rel32_target(ANIM_THUNK_CALL, &target) && target == G_ANIM_UPDATE &&
                     g[ANIM_THUNK_CALL - 5] == 0xbe;
        /* POSEDELAY (F38): needs the pose tracking, PLAYERFIX and the 0xbc16 restore (CAMFIX) */
        pose_delay = test_mode == 23;
        if ((v = getenv("LBP3_60FPS_POSEDELAY")) && *v) pose_delay = atoi(v);
        if ((v = getenv("LBP3_60FPS_POSEDELAY_TEST")) && *v) pose_delay_test = atoi(v);
        pose_mid = 1;
        if ((v = getenv("LBP3_60FPS_POSEMID")) && *v) pose_mid = *v != '0';
        if ((v = getenv("LBP3_60FPS_POSEMID_MAXMOVE")) && *v) pose_mid_move = (float)atof(v);
        if ((v = getenv("LBP3_60FPS_POSEDELAY_MAXDEG")) && *v) pdl_max_deg = (float)atof(v);
        if ((v = getenv("LBP3_60FPS_POSEDELAY_MAXMOVE")) && *v) pdl_max_move = (float)atof(v);
        if (pose_delay < 0 || pose_delay > 2) pose_delay = 1;
        if (pose_delay && !(pose_track && player_fix && cam_fix && mode >= 3 && obj_lerp && rel32_target(SCENE_CALL, &target) && target == G_SCENE)) {
            printf("LBP3 60fps: POSEDELAY: unavailable (needs pose tracking, PLAYERFIX and CAMFIX)\n");
            pose_delay = 0;
        }
        if (pose_delay && !retarget_call(SCENE_CALL, scene_stub)) { printf("LBP3 60fps: hook out of range\n"); exit(1); }
        if (!pose_delay && cam_fix && rel32_target(SCENE_CALL, &target) && target == G_SCENE) retarget_call(SCENE_CALL, scene_stub); /* FREECAM re-apply */
        for (size_t i = 0; hold_clocks && i < sizeof(hold_skip_calls) / sizeof(hold_skip_calls[0]); ++i) {
            unsigned char *c = blk + 0xc00 + i * 32;
            int32_t rel = (int32_t)((intptr_t)call_phase - (intptr_t)(c + 7));
            c[0] = 0x80; c[1] = 0x3d; memcpy(c + 2, &rel, 4); c[6] = 0x01;  /* cmp byte [rip+phase], 1 */
            c[7] = 0x74; c[8] = 0x06;                                       /* je +6 */
            c[9] = 0xff; c[10] = 0x25; rel = 7; memcpy(c + 11, &rel, 4);    /* jmp [rip+7] */
            c[15] = 0xb8; memcpy(c + 16, &hold_skip_calls[i].ret, 4); c[20] = 0xc3; /* mov eax, ret; ret */
            /* bone dump: the 0x2f07a0 calls go through lbp3_anim_hook (creature list) in the real frame */
            uint64_t tgt = (bonedump || pose_track) && hold_skip_calls[i].target == G_ANIM_UPDATE ? (uint64_t)(uintptr_t)anim_stub
                                                                                  : (uint64_t)(uintptr_t)(g + hold_skip_calls[i].target);
            if (pose_delay == 1 && hold_skip_calls[i].site == ANIM_BATCH_CALL) tgt = (uint64_t)(uintptr_t)lbp3_anim_batch_hook; /* F38 */
            memcpy(c + 22, &tgt, 8);
            if ((hold_mask & 1) && !retarget_call(hold_skip_calls[i].site, c)) { printf("LBP3 60fps: hook out of range\n"); exit(1); }
        }
        for (size_t i = 0; hold_clocks && i < sizeof(mesh_time_calls) / sizeof(mesh_time_calls[0]); ++i)
            if (!retarget_call(mesh_time_calls[i], mesh_stub)) { printf("LBP3 60fps: hook out of range\n"); exit(1); }
        /* F71 PARTICLES: CPU particle systems (smoke) at 60 (lbp3_pfx_step_hook / pfx_draw) */
        pfx_on = 1;
        if ((v = getenv("LBP3_60FPS_PARTICLES")) && *v) pfx_on = *v != '0';
        if (pfx_on && !(hold_clocks && mode >= 3 && obj_lerp)) pfx_on = 0;
        if (pfx_on) {
            uint64_t t1 = 0, t2 = 0, t3 = 0, t4 = 0;
            if (!(rel32_target(PFX_STEP_CALL, &t1) && t1 == PFX_STEP_FN && rel32_target(PFX_DRAW1_CALL, &t2) && t2 == PFX_DRAW1_FN &&
                  rel32_target(PFX_DRAW2_CALL1, &t3) && t3 == PFX_DRAW2_FN && rel32_target(PFX_DRAW2_CALL2, &t4) && t4 == PFX_DRAW2_FN)) {
                printf("LBP3 60fps: PARTICLES: unavailable (code bytes differ)\n"); pfx_on = 0;
            } else if (!retarget_call(PFX_STEP_CALL, pfx_step_stub) || !retarget_call(PFX_DRAW1_CALL, pfx_draw1_stub) ||
                       !retarget_call(PFX_DRAW2_CALL1, pfx_draw2_stub) || !retarget_call(PFX_DRAW2_CALL2, pfx_draw2_stub)) {
                printf("LBP3 60fps: hook out of range\n"); exit(1);
            }
        }
        printf("LBP3 60fps: PARTICLES: %s (LBP3_60FPS_PARTICLES=0/1)\n", pfx_on ? "particle systems stepped by the real frame only, the extra frame draws them half a step on (restored after the draw)" : "off (particle systems at 30)");
        if (hold_clocks) printf("LBP3 60fps: T: per-draw clocks held in the extra frame (creature animation, layer depth, "
                                "renderer/UI time, texture phases, mesh animation time)\n");
        if (pose_delay && !(hold_clocks && (hold_mask & 1))) pose_delay = 0; /* the batch hook rides on the hold stub */
    }
    pass_delay_on = player_fix;
    if ((v = getenv("LBP3_60FPS_PASSDELAY")) && *v) pass_delay_on = player_fix && *v != '0';
    if (player_fix) printf("LBP3 60fps: PASSDELAY: single-present passes %s\n", pass_delay_on ? "keep the player's delay (LBP3_60FPS_PASSDELAY=0 off)" : "not delayed");
    /* LAYERDELAY (F38): needs PLAYERFIX (+ its restore) and LAYERFIX's call sites; #8 hooked at the two main-loop calls */
    layer_delay = test_mode == 23;
    if ((v = getenv("LBP3_60FPS_LAYERDELAY")) && *v) layer_delay = *v != '0';
    if (layer_delay) {
        uint64_t t1 = 0, t2 = 0, t3 = 0;
        if (player_fix && cam_fix && hold_clocks && (hold_mask & 2) && mode >= 3 && obj_lerp && rel32_target(LAYER_SET_CALL, &t1) &&
            t1 == G_PPOS_SET_WORLD_L && rel32_target(THINGS_RENDER_OFF_CALL, &t2) && t2 == G_THINGS_OFFLINE &&
            rel32_target(THINGS_RENDER_ON_CALL, &t3) && t3 == G_THINGS_ONLINE) {
            if (!retarget_call(LAYER_SET_CALL, layer_set_stub) || !retarget_call(THINGS_RENDER_OFF_CALL, things_off_stub) ||
                !retarget_call(THINGS_RENDER_ON_CALL, things_on_stub)) { printf("LBP3 60fps: hook out of range\n"); exit(1); }
        } else layer_delay = 0;
        printf("LBP3 60fps: LAYERDELAY: %s (LBP3_60FPS_LAYERDELAY)\n", layer_delay ? "the delayed player's layer depth on the delay of his x/y"
                                                                                           : "unavailable (needs PLAYERFIX, CAMFIX, the T layer hold)");
    }
    thing_layer = layer_delay; /* F46 */
    thing_rot = player_fix && mode >= 3 && obj_lerp;
    if ((v = getenv("LBP3_60FPS_THINGROT")) && *v) thing_rot = player_fix && mode >= 3 && obj_lerp && *v != '0';
    printf("LBP3 60fps: THINGROT: %s (LBP3_60FPS_THINGROT)\n", thing_rot ? "delayed things' orientation after the extra #8 = the delay scheme's" : "off");
    if ((v = getenv("LBP3_60FPS_ROTDBG")) && *v) { rot_dbg = 1; rot_dbg_from = atof(v) * 1000.0 + now_ms(); }
    if ((v = getenv("LBP3_60FPS_THINGLAYER")) && *v) thing_layer = layer_delay && *v != '0';
    if (layer_delay) printf("LBP3 60fps: THINGLAYER: %s (LBP3_60FPS_THINGLAYER)\n", thing_layer ?
                            "delayed things whose layer depth moves with the sim (ice cubes) lerp from the last real frame's depth, up to 256 tracked" : "off");
    if (smooth_fix) {
        uint64_t t1 = 0, t2 = 0, t3 = 0;
        static const unsigned char stamp_inc[] = {0xff, 0x05}; /* inc dword [rip+..] at 0x251908 */
        if (rel32_target(BODY_UPD_CALL1, &t1) && t1 == G_BODY_UPD && rel32_target(BODY_UPD_CALL2, &t2) && t2 == G_BODY_UPD &&
            rel32_target(BODY_ONE_CALL, &t3) && t3 == G_BODY_ONE && !memcmp(g + 0x251908, stamp_inc, 2)) {
            if (!retarget_call(BODY_UPD_CALL1, body_upd_stub) || !retarget_call(BODY_UPD_CALL2, body_upd_stub) ||
                !retarget_call(BODY_ONE_CALL, body_one_stub)) { printf("LBP3 60fps: hook out of range\n"); exit(1); }
        } else smooth_fix = 0;
        if (eye_blink_fix) {
            uint64_t te = 0;
            if (rel32_target(EYE_UPDATE_CALL, &te) && te == G_EYE_UPDATE) { if (!retarget_call(EYE_UPDATE_CALL, eye_stub)) { printf("LBP3 60fps: hook out of range%c", 10); exit(1); } }
            else eye_blink_fix = 0;
        }
        { const char *lv = getenv("LBP3_60FPS_LIGHTTICK"); light_tick = !lv || !*lv || *lv != '0'; } /* lbp3 F88a: default on (Seth OK), =0 off */
        if (light_tick) { /* lbp3: LIGHTTICK (F88a): both call sites and the target's first bytes (mov r9d,[rdi+0x1ac]; inc r9d) */
            static const unsigned char lt_head[] = {0x44, 0x8b, 0x8f, 0xac, 0x01, 0x00, 0x00, 0x41, 0xff, 0xc1};
            uint64_t t1 = 0, t2 = 0;
            if (rel32_target(LIGHT_TICK_CALL1, &t1) && t1 == G_LIGHT_TICK && rel32_target(LIGHT_TICK_CALL2, &t2) && t2 == G_LIGHT_TICK &&
                !memcmp(g + G_LIGHT_TICK, lt_head, sizeof(lt_head))) {
                if (!retarget_call(LIGHT_TICK_CALL1, light_tick_stub) || !retarget_call(LIGHT_TICK_CALL2, light_tick_stub)) { printf("LBP3 60fps: hook out of range%c", 10); exit(1); }
            } else light_tick = 0;
            printf("LBP3 60fps: LIGHTTICK: %s (LBP3_60FPS_LIGHTTICK)%c", light_tick ? "light brightness overrides expire in the extra frame as after the real frame's predicted step" : "unavailable (code differs)", 10);
        }
        { const char *fk = getenv("LBP3_60FPS_TWEENTICK"); if (fk && *fk) f96_tween_tick = atoi(fk);
          if (f96_tween_tick) { uint64_t t1 = 0;
            if (rel32_target(TWEEN_CALL, &t1) && t1 == G_TWEEN_STEP) {
                if (!retarget_call(TWEEN_CALL, tween_stub)) { printf("LBP3 60fps: hook out of range%c", 10); exit(1); }
                printf("LBP3 60fps: F96 TWEENTICK: scene colour tweens %s (LBP3_60FPS_TWEENTICK)%c", f96_tween_tick == 2 ? "once per pass at any rate" : "at the 60 fixed pace above 60", 10);
            } else f96_tween_tick = 0; } }
        { const char *fk = getenv("LBP3_60FPS_PLIGHTTICK"); if (fk && *fk) plight_tick = atoi(fk);
          if (plight_tick) { uint64_t t1 = 0, t2 = 0;
            if (rel32_target(PLIGHT_CALL1, &t1) && t1 == G_PLIGHT_DRAW && rel32_target(PLIGHT_CALL2, &t2) && t2 == G_PLIGHT_DRAW) {
                if (!retarget_call(PLIGHT_CALL1, plight_stub) || !retarget_call(PLIGHT_CALL2, plight_stub)) { printf("LBP3 60fps: hook out of range%c", 10); exit(1); }
            } else plight_tick = 0; } }
        { const char *fk = getenv("LBP3_60FPS_FLICKERTICK"); if (fk && *fk) flicker_tick = atoi(fk);
          if (flicker_tick) { uint64_t t1 = 0, t2 = 0; /* lbp3: F96 */
            if (rel32_target(FLICKER_CALL1, &t1) && t1 == G_FLICKER && rel32_target(FLICKER_CALL2, &t2) && t2 == G_FLICKER) {
                if (!retarget_call(FLICKER_CALL1, flicker_stub) || !retarget_call(FLICKER_CALL2, flicker_stub)) { printf("LBP3 60fps: hook out of range%c", 10); exit(1); }
                printf("LBP3 60fps: F96 FLICKERTICK: light flicker steps once per pass %s (LBP3_60FPS_FLICKERTICK)%c", flicker_tick == 2 ? "at any rate" : "above 60 fixed", 10);
            } else { flicker_tick = 0; printf("LBP3 60fps: F96 FLICKERTICK: unavailable (code differs)%c", 10); } } }
        { const char *fv = getenv("LBP3_60FPS_F87DBG"); if (fv && *fv) f87_dbg = atoi(fv); fv = getenv("LBP3_F88_BURST_MS"); if (fv && *fv) f88_burst_ms = atof(fv); }
        if (f87_dbg) { uint64_t t1 = 0, t2 = 0;
            if (rel32_target(F87_LIGHTS_CALL1, &t1) && t1 == G_F87_LIGHTS && rel32_target(F87_LIGHTS_CALL2, &t2) && t2 == G_F87_LIGHTS) {
                if (!retarget_call(F87_LIGHTS_CALL1, f87_lights_stub) || !retarget_call(F87_LIGHTS_CALL2, f87_lights_stub)) { printf("LBP3 60fps: hook out of range%c", 10); exit(1); }
            } else printf("LBP3 60fps: F87DBG light gather unavailable%c", 10); }
        printf("LBP3 60fps: EYEBLINK: %s (LBP3_60FPS_EYEBLINK)%c", eye_blink_fix ? "creature eye blink/look state stepped once per pass (extra frame: halfway, state put back)" : "off/unavailable", 10);
        printf("LBP3 60fps: BONETHINGS: %s (LBP3_60FPS_BONETHINGS)\n", bone_fix ? "things on bones (eyes, eyelids, Pod controller sticks, props) placed from the last real frame in the extra frame, not at their rest pose" : "off");
        printf("LBP3 60fps: BONESTALE (F88c): %s (LBP3_60FPS_BONESTALE)\n", bone_fix && bone_stale ? "bone things whose sync state stays behind (Hook Hat hook on a rail) placed from the last real frame" : "off");
        if (bone_fix && bone_stale) printf("LBP3 60fps: BONESTALE_HALF (F88c round 3): %s (LBP3_60FPS_BONESTALE_HALF, steps below %.0f u)\n", bone_stale_half ? "stale bone things half a real-frame step on from the last real frame in the extra frame" : "off (last real frame repeated)", bone_stale_half_u);
        printf("LBP3 60fps: SMOOTHFIX: %s (LBP3_60FPS_SMOOTHFIX)\n", smooth_fix ? "body updates get consecutive RenderPrep stamps (physics render easing as at 30 fps)" : "unavailable (code differs)");
    }
    if (ui_hold) { /* V: byte-check the flipbook counter sites (see ui_flipbook_patch) */
        static const unsigned char at_inc[] = {0x41, 0x8b, 0x97, 0xc0, 0x00, 0x00, 0x00, 0xff, 0xc2, 0x41, 0x89, 0x97, 0xc0, 0x00, 0x00, 0x00};
        static const unsigned char at_dec[] = {0x89, 0xd0, 0xff, 0xc9, 0x41, 0x89, 0x8f, 0xc0};
        ui_hold = !memcmp(g + UI_FLIP_INC - 7, at_inc, sizeof(at_inc)) && !memcmp(g + UI_FLIP_DEC - 2, at_dec, sizeof(at_dec));
        if (ui_hold) printf("LBP3 60fps: V: Popit/UI flipbook counters and HUD springs held in the extra frame\n");
        else printf("LBP3 60fps: V: Popit/UI hold unavailable (code bytes differ)\n");
    }
    if (!pose_track) pose_interp = 0, pose_delay = 0;
    if (player_fix) printf("LBP3 60fps: PLAYERFIX: predicted movers (the player) shown half a step late: real frame halfway between "
                           "their last two predicted states, extra frame at the last one (LBP3_60FPS_PLAYERFIX=0 off)\n");
    if (pose_delay) printf("LBP3 60fps: POSEDELAY=%d: the delayed player's pose on the same delay (real frame blended at t=%.2f %s, extra frame "
                           "the last real pose; snap above %.0f deg / %.0f u)%s\n", pose_delay, fe_real_t,
                           pose_delay == 1 ? "after the animation batch" : "at the scene draw", pdl_max_deg, pdl_max_move,
                           pose_delay_test ? "; POSEDELAY_TEST: delayed poses collapsed in the real frame" : "");
    if (pose_interp) printf("LBP3 60fps: X: creature poses extrapolated to t=%.2f in the extra frame (held above %.0f deg per step)%s\n",
                            pose_t, pose_max_deg, pose_test ? "; POSE_TEST diagnostics" : "");
    else if (test_mode == 23) printf("LBP3 60fps: X: pose interpolation off\n");
    if (bonedump || pose_track) {
        if (rel32_target(ANIM_THUNK_CALL, &target) && target == G_ANIM_UPDATE && g[ANIM_THUNK_CALL - 5] == 0xbe) {
            if (!retarget_call(ANIM_THUNK_CALL, anim_stub)) { printf("LBP3 60fps: hook out of range\n"); exit(1); }
        } else printf("LBP3 60fps: creature animation thunk differs (no creature list)\n");
    }
    if (test_mode >= 5) predict_mode = 1; /* E, G, H: no predicted step in the extra frame */
    if ((v = getenv("LBP3_60FPS_PREDICT")) && *v) predict_mode = atoi(v);
    if ((v = getenv("LBP3_60FPS_CALLS")) && *v) { /* diagnostics: call counters per phase */
        {
            unsigned char *st_code = blk + 0x1000;
            for (const char *q = v; *q && ncall_sites < MAX_CALL_SITES;) {
                const uint32_t site = (uint32_t)strtoul(q, (char **)&q, 16);
                if (*q == ',') ++q;
                uint64_t tgt;
                if (!rel32_target(site, &tgt)) { printf("LBP3 calls: %x is not a call\n", site); continue; }
                const unsigned i = ncall_sites++;
                call_sites[i] = site;
                unsigned char *c = st_code + i * 48;
                uint64_t *slot = (uint64_t *)(c + 40);
                *slot = (uint64_t)(uintptr_t)(g + tgt);
                int32_t rel;
                /* movzx r11d, byte [rip+phase] */
                c[0] = 0x44; c[1] = 0x0f; c[2] = 0xb6; c[3] = 0x1d;
                rel = (int32_t)((intptr_t)call_phase - (intptr_t)(c + 8)); memcpy(c + 4, &rel, 4);
                /* lea r10, [rip+counts[i]] */
                c[8] = 0x4c; c[9] = 0x8d; c[10] = 0x15;
                rel = (int32_t)((intptr_t)&call_counts[i][0] - (intptr_t)(c + 15)); memcpy(c + 11, &rel, 4);
                /* lock inc qword [r10+r11*8] */
                c[15] = 0xf0; c[16] = 0x4b; c[17] = 0xff; c[18] = 0x04; c[19] = 0xda;
                /* jmp qword [rip+slot] */
                c[20] = 0xff; c[21] = 0x25;
                rel = (int32_t)((intptr_t)slot - (intptr_t)(c + 26)); memcpy(c + 22, &rel, 4);
                if (!retarget_call(site, c)) { --ncall_sites; printf("LBP3 calls: %x out of reach\n", site); }
            }
#ifdef _WIN32
            FlushInstructionCache(GetCurrentProcess(), blk, 0x10000);
#endif
            printf("LBP3 calls: counting %u call sites\n", ncall_sites);
        }
    }
    /* The game's SetFlipMode(2) keeps setting rate 1; the hooks switch to 0 per pass. */
    unsigned retargeted = 0;
    if (animfix) {
        mirror = (volatile uint32_t *)data;
        *mirror = RD32(GADDR(D_RENDER_COUNTER));
        const char *skv = getenv("LBP3_60FPS_ANIMSKIP"); /* diagnostics: hex mask of anim_sites left on the doubled counter */
        const uint64_t anim_skip = skv && *skv ? strtoull(skv, NULL, 16) : 0;
        for (size_t i = 0; i < sizeof(anim_sites) / sizeof(anim_sites[0]); ++i) {
            const uint64_t a = anim_sites[i];
            if (anim_skip >> i & 1) continue;
            int32_t disp;
            memcpy(&disp, g + a + 3, 4);
            if (!((g[a] == 0x48 || g[a] == 0x4c) && g[a + 1] == 0x8d && (g[a + 2] & 0xc7) == 0x05 &&
                  a + 7 + (int64_t)disp == D_RENDER_COUNTER)) continue;
            const int64_t nd = (int64_t)(uintptr_t)data - (int64_t)(uintptr_t)(g + a + 7);
            if (nd < INT32_MIN || nd > INT32_MAX) continue;
            disp = (int32_t)nd;
            memcpy(g + a + 3, &disp, 4);
            ++retargeted;
        }
        /* lbp3: F89c TWEEN30 (LBP3_60FPS_F89C=0/1, default 0 for the A/B): the gooey tween used by the Create-mode Popit
         * when a big menu (Goodies bag ...) closes back to the Popit's main screen keeps its start frame at obj+0x90 (Start
         * 0x54b490: obj+0x90 = 0x1202b54) and its progress = (0x1202b54 - obj+0x90) / obj+0x44 frames (0x54b430, and inline in
         * the point-set update 0x54c4a0 at 0x54c502), eased by a cubic. 0x1202b54 advances twice per pass at 60 fps (every flip),
         * so the tween ran in half the passes and its last steps were skipped (panel left edge 76 u/pass then 181 at once, no
         * settle; at 30 fps 96/101/172 then -32/+8). All three readers move to the 30 Hz mirror together (the stamp and the age
         * must use one counter; one of them alone gives a third, wrong path). */
        { const char *fk = getenv("LBP3_60FPS_FEDERIVE"); if (fk && *fk) f96_fe_derive = *fk != '0'; }
        { const char *fk = getenv("LBP3_60FPS_FADETICK"); if (fk && *fk) f96_fade_tick = *fk != '0'; }
        f96_counter_sites(g, (uint32_t *)(uintptr_t)data);
        if (f96_tick60_p && !getenv("LBP3_60FPS_F98NODWELLHOOK")) { uint64_t t1 = 0, t2 = 0; /* lbp3: F98 diagnostics: LBP3_60FPS_F98NODWELLHOOK=1 leaves the DWELL calls alone */
            if (rel32_target(DWELL_CALL1, &t1) && t1 == G_DWELL && rel32_target(DWELL_CALL2, &t2) && t2 == G_DWELL) {
                if (!retarget_call(DWELL_CALL1, dwell_stub) || !retarget_call(DWELL_CALL2, dwell_stub)) { printf("LBP3 60fps: hook out of range%c", 10); exit(1); }
            } }
        if (tween30) {
            static const uint32_t tween_sites[3] = {0x54b435, 0x54b490, 0x54c502};
            unsigned ok = 0;
            for (int k = 0; k < 3; ++k) {
                const uint64_t a = tween_sites[k];
                int32_t td; memcpy(&td, g + a + 3, 4);
                if (g[a] == 0x48 && g[a + 1] == 0x8d && g[a + 2] == 0x05 && a + 7 + (int64_t)td == D_RENDER_COUNTER && g[a + 7] == 0x8b && g[a + 8] == 0x00) ++ok;
            }
            if (ok == 3) {
                for (int k = 0; k < 3; ++k) {
                    const uint64_t a = tween_sites[k];
                    const int64_t nd = (int64_t)(uintptr_t)data - (int64_t)(uintptr_t)(g + a + 7);
                    if (nd >= INT32_MIN && nd <= INT32_MAX) { const int32_t d32 = (int32_t)nd; memcpy(g + a + 3, &d32, 4); }
                }
            }
            printf("LBP3 60fps: F89C TWEEN30: gooey tween frame counter %s (LBP3_60FPS_F89C=0 off)%c",
                   ok == 3 ? "on the 30 Hz mirror (0x54b435/0x54b490/0x54c502)" : "unchanged (bytes differ)", 10);
        }
        /* WOBBLE (F55): lea rax, [rip -> 0x1202b54]; test byte [rax], 1 */
        int32_t wd; memcpy(&wd, g + WOBBLE_SITE + 3, 4);
        const unsigned char *wt = g + WOBBLE_SITE + 7;
        if (wobble_fix && g[WOBBLE_SITE] == 0x48 && g[WOBBLE_SITE + 1] == 0x8d && g[WOBBLE_SITE + 2] == 0x05 &&
            WOBBLE_SITE + 7 + (int64_t)wd == D_RENDER_COUNTER && wt[0] == 0xf6 && wt[1] == 0x00 && wt[2] == 0x01) {
            wobble = (volatile uint32_t *)(data + 64);
            *wobble = *mirror;
            const int64_t nd = (int64_t)(uintptr_t)(data + 64) - (int64_t)(uintptr_t)(g + WOBBLE_SITE + 7);
            if (nd >= INT32_MIN && nd <= INT32_MAX) { wd = (int32_t)nd; memcpy(g + WOBBLE_SITE + 3, &wd, 4); }
            else wobble = NULL;
        }
        printf("LBP3 60fps: WOBBLE: Popit/widget sketch wobble %s (LBP3_60FPS_WOBBLE=0 off)%c",
               wobble ? "new offset only in real frames of odd passes (15 Hz as at 30 fps)" : "unchanged (off or bytes differ)", 10);
        { /* LIGHTPARITY (F73, lbp3: ported for F88b, LBP3_60FPS_LIGHTPARITY=1 on, default 0 here). 0x42dd60 (called per frame from the scene render
           * 0x43ac80 at 0x43ac98, both frames) picks a ping-pong pair of render targets by bit 0 of the render counter
           * 0x1202b54: cur = RT[0x1c + 16*b] -> 0x132fdf0 (read later in the frame by DownsampleBoundaries 0x439390), other =
           * RT[0x1c + 16*(1-b)] -> 0x132fe54 (0x451f60 -> 0x450480 renders boundary/lighting data into it when its thing lists
           * have entries, for the NEXT frame to read). The counter advances per flip, so with the extra flip real frames always
           * read one target and extra frames the other; whenever one frame type does not refresh its "other" target, the other
           * frame type reads stale data -> a lighting difference between real and extra presents (candidate for Seth's level-1
           * light under the picnic table that strobes every present, F73; not reproduced by the agent). The pair is chosen by
           * the 30 Hz mirror instead (one value per main-loop pass): both presents of a pass read the target the previous pass
           * wrote, as at 30 fps. Only the RT pair: the CPU buffer pick (cmov on dl at 0x42dd71) and the GPU label (0x42de90) keep
           * the real counter. Patch: 0x42dd9c `shl edx,4; and edx,0x10` (c1 e2 04 83 e2 10) -> jmp stub
           * `mov edx,[mirror]; shl edx,4; and edx,0x10; jmp 0x42dda2` at blk+0xdc0. */
            enum { LP_LEA = 0x42dd67, LP_SITE = 0x42dd9c, LP_BACK = 0x42dda2 };
            const char *lv = getenv("LBP3_60FPS_LIGHTPARITY");
            const int lp_on = lv && *lv && *lv != '0';
            static const unsigned char lp_orig[6] = {0xc1, 0xe2, 0x04, 0x83, 0xe2, 0x10};
            int lp_done = 0;
            int32_t ld0; memcpy(&ld0, g + LP_LEA + 3, 4);
            if (lp_on && !memcmp(g + LP_SITE, lp_orig, 6) && g[LP_LEA] == 0x4c && g[LP_LEA + 1] == 0x8d && g[LP_LEA + 2] == 0x35 &&
                LP_LEA + 7 + (int64_t)ld0 == D_RENDER_COUNTER) {
                unsigned char *c = blk + 0xdc0;
                const int64_t r1 = (int64_t)(uintptr_t)mirror - (int64_t)(uintptr_t)(c + 6);
                const int64_t r2 = (int64_t)(uintptr_t)(g + LP_BACK) - (int64_t)(uintptr_t)(c + 17);
                const int64_t r3 = (int64_t)(uintptr_t)c - (int64_t)(uintptr_t)(g + LP_SITE + 5);
                if (r1 >= INT32_MIN && r1 <= INT32_MAX && r2 >= INT32_MIN && r2 <= INT32_MAX && r3 >= INT32_MIN && r3 <= INT32_MAX) {
                    int32_t r;
                    c[0] = 0x8b; c[1] = 0x15; r = (int32_t)r1; memcpy(c + 2, &r, 4);       /* mov edx, [rip+mirror] */
                    memcpy(c + 6, lp_orig, 6);                                             /* shl edx,4; and edx,0x10 */
                    c[12] = 0xe9; r = (int32_t)r2; memcpy(c + 13, &r, 4);                  /* jmp 0x42dda2 */
                    g[LP_SITE] = 0xe9; r = (int32_t)r3; memcpy(g + LP_SITE + 1, &r, 4); g[LP_SITE + 5] = 0x90;
                    lp_done = 1;
                }
            }
            printf("LBP3 60fps: LIGHTPARITY: scene ping-pong render targets (0x42dd60) %s (LBP3_60FPS_LIGHTPARITY=1 on)%c",
                   lp_done ? "chosen once per pass (30 Hz mirror): both presents read the same target" :
                   lp_on ? "unchanged (bytes differ)" : "off (render counter parity, alternates per present)", 10);
        }
        { /* RING60 (F63): lea rax,[rip -> mirror] (retargeted above) at 0x54acd3; vmulss xmm0,xmm0,[rip -> 0xe91d84] at 0x54ace5 */
            const char *rv = getenv("LBP3_60FPS_RING60");
            if (rv && *rv == '0') ring60 = 0;
            int32_t ld, md; memcpy(&ld, g + RING_SITE + 3, 4); memcpy(&md, g + RING_MUL + 4, 4);
            const unsigned char *mi = g + RING_MUL;
            if (ring60 && g[RING_SITE] == 0x48 && g[RING_SITE + 1] == 0x8d && g[RING_SITE + 2] == 0x05 &&
                g + RING_SITE + 7 + (int64_t)ld == (unsigned char *)(uintptr_t)mirror &&
                mi[0] == 0xc5 && mi[1] == 0xfa && mi[2] == 0x59 && mi[3] == 0x05 && RING_MUL + 8 + (int64_t)md == RING_CONST) {
                ring_fine = (volatile uint32_t *)(data + 128);
                float *k = (float *)(data + 192);
                *k = *(const float *)(g + RING_CONST) * 0.5f;
                *ring_fine = *mirror * 2u;
                const int64_t n1 = (int64_t)(uintptr_t)(data + 128) - (int64_t)(uintptr_t)(g + RING_SITE + 7);
                const int64_t n2 = (int64_t)(uintptr_t)(data + 192) - (int64_t)(uintptr_t)(g + RING_MUL + 8);
                if (n1 >= INT32_MIN && n1 <= INT32_MAX && n2 >= INT32_MIN && n2 <= INT32_MAX) {
                    ld = (int32_t)n1; md = (int32_t)n2;
                    memcpy(g + RING_SITE + 3, &ld, 4); memcpy(g + RING_MUL + 4, &md, 4);
                } else ring_fine = NULL;
            }
            printf("LBP3 60fps: RING60: loading ring %s (LBP3_60FPS_RING60=0 off)%c",
                   ring_fine ? "on a half-tick counter at half the angle step (new angle every present)" : "unchanged (off or bytes differ)", 10);
        }
    }
    { /* FREECAM (R17): needs the CAMFIX hooks (real frame); LBP3_FREECAM=0 off */
        const char *fv = getenv("LBP3_FREECAM");
        if (cam_fix && !(fv && *fv == '0')) fc_install_sites(code, "with the 60 fps hooks");
    }
    lbp3_probe_init(image, size);
    static const char *names[] = {"", "duplicate frames (plumbing)", "camera interpolation",
                                  "camera + object interpolation", "",
                                  "test E: duplicate, no prediction in the extra frame",
                                  "test G: render twice, flip once (extra frame not presented, 30 fps)",
                                  "test H: E + every per-flip counter at 30 Hz (extra flip hidden)",
                                  "test I: G, extra render prep only (no render-only calls before the flip)",
                                  "test J: G, extra render-only calls only (no RenderPrep)",
                                  "test K: J without the players render (extra-call index 14)",
                                  "test L: J without the frontend/UI render (extra-call index 15)",
                                  "test M: J without scene setup (extra calls 5, 7, 8, 10, 11)",
                                  "test N: J without scene draw + generated meshes (extra calls 12, 16)",
                                  "test O: J without post-flip calls (extra calls 18, 19, 20)",
                                  "test P: J without thing render lists (extra call 8)",
                                  "test Q: J without culling (extra call 7)",
                                  "test R: J without scene draw (extra call 12)",
                                  "test S: J without generated meshes (extra call 16)",
                                  "test T: C, no prediction in the extra frame, per-draw clocks held there",
                                  "U: T + objects interpolated toward the next real frame's predicted state (smooth Sackboy movement)",
                                  "V: U + Popit/UI animation clocks held in the extra frame",
                                  "W: V + skewed (non-uniformly scaled) things interpolated linearly (intro globe)",
                                  "X: W + creature poses extrapolated half a step in the extra frame (limbs at 60)"};
    printf("LBP3 60fps: mode %d, %s; extra-frame calls 0x%x; flip rate per pass; %zu other flip sites at 30 Hz; "
           "%u/%zu animation counter readers at 30 Hz; cut %.0f units%s\n",
           test_mode ? test_mode : mode, names[test_mode ? test_mode : mode], mid_mask, sizeof(flip_calls) / sizeof(flip_calls[0]), retargeted,
           sizeof(anim_sites) / sizeof(anim_sites[0]), cut_distance, trace ? "; trace on" : "");
    printf("LBP3 60fps: extra pass calls in order (skip mask 0x%x; LBP3_60FPS_SKIP=<index|0xaddr,...>):\n", extra_skip);
    for (int i = 0; i < EX_COUNT; ++i)
        printf("LBP3 60fps:   %2d %-4s 0x%06x %s\n", i, extra_runs(i) ? "run" : (extra_skip & (1u << i)) ? "skip" : "off",
               extra_calls[i].addr, extra_calls[i].what);
    fflush(stdout);
}

#ifdef _WIN32
/* LBP3_DISCORD_FIND=<text> (diagnostics): when a level loads, every committed readable region of the
 * process is searched for <text> (UTF-8 and UTF-16LE), then for 8-byte pointers to the first hits:
 * which structure holds a level's displayed name. Runs on the Discord thread (seconds). */
static void discord_find(const char *text) {
    unsigned char pat[2][128]; size_t len[2];
    len[0] = strlen(text) < 64 ? strlen(text) : 63;
    memcpy(pat[0], text, len[0]);
    for (size_t i = 0; i < len[0]; ++i) { pat[1][2 * i] = (unsigned char)text[i]; pat[1][2 * i + 1] = 0; }
    len[1] = 2 * len[0];
    uint64_t hits[16]; unsigned nhits = 0;
    for (int pass = 0; pass < 2; ++pass) {
        unsigned printed = 0;
        for (uint64_t a = 0x1000000000ull; a < 0x7ff000000000ull;) { /* the guest's memory (heap at 0x10xxxxxxxx), not the host's */
            MEMORY_BASIC_INFORMATION mbi;
            if (!VirtualQuery((const void *)(uintptr_t)a, &mbi, sizeof(mbi))) break;
            const uint64_t base = (uint64_t)(uintptr_t)mbi.BaseAddress, size = mbi.RegionSize;
            a = base + size;
            if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) || !mbi.Protect) continue;
            const unsigned char *p = (const unsigned char *)(uintptr_t)base;
            if (pass == 0) {
                for (int k = 0; k < 2; ++k)
                    for (uint64_t i = 0; i + len[k] <= size && printed < 40; ++i) {
                        if (p[i] != pat[k][0] || memcmp(p + i, pat[k], len[k])) continue;
                        printf("DISCORDFIND %s at %llx (region %llx type %lx)\n", k ? "utf16" : "utf8",
                               (unsigned long long)(base + i), (unsigned long long)base, (unsigned long)mbi.Type);
                        if (nhits < 16) hits[nhits++] = base + i;
                        ++printed;
                    }
            } else {
                for (uint64_t i = 0; i + 8 <= size && printed < 60; i += 8) {
                    const uint64_t q = *(const uint64_t *)(p + i);
                    for (unsigned h = 0; h < nhits; ++h) {
                        if (q < hits[h] - 0x40 || q > hits[h]) continue; /* the string or a header before it */
                        printf("DISCORDFIND pointer at %llx -> %llx (hit %llx, -%llx)\n", (unsigned long long)(base + i),
                               (unsigned long long)q, (unsigned long long)hits[h], (unsigned long long)(hits[h] - q));
                        ++printed;
                    }
                }
            }
        }
        if (!nhits) break;
    }
    fflush(stdout);
}
#endif

/* B1-MISC: what the loaded level is, from the CURRENT slot (CGame+0x2f8 LevelSlotTag, first word = slot type, 0-based
 * LEVEL_TYPE_* order: 0 developer, 1 user on server, 2 user stored locally, 3 local group, 4 developer group, 5 Pod,
 * 6 fake, 7 remote moon, 8 DLC level, 9 DLC pack, 10 playlist, 11..13 developer adventure level / planet / area,
 * 14..18 user adventure planet published / local, level, area, 19 remote-moon adventure planet). Measured 2026-11-13:
 * Pod 5 (CGame+0x4f5 CurrentLevelIsPod 1), Ziggurat Go Loco from the map 11, new moon level in Create and Play mode 2. */
enum { SK_UNKNOWN, SK_POD, SK_STORY, SK_MOON, SK_COMMUNITY, SK_ADVENTURE };
static int lbp3_slot_kind(uint64_t game) {
    if (!mem_readable(game + 0x2f8, 8) || !mem_readable(game + 0x4f0, 8)) return SK_UNKNOWN;
    const uint32_t type = RD32(game + 0x2f8);
    if (type == 5 || RD8(game + 0x4f5)) return SK_POD;
    switch (type) {
    case 0: case 4: case 8: case 11: case 12: case 13: return SK_STORY;
    case 2: case 3: return SK_MOON;
    case 1: case 7: case 10: return SK_COMMUNITY;
    case 14: case 15: case 16: case 17: case 18: case 19: return SK_ADVENTURE;
    default: return SK_UNKNOWN;
    }
}
/* ---- Discord status (src/runtime_discord.c): where the player is, read from any thread ----
 * First version from known fields: player+0xb08 UI word (R16c: 0x1 playing, 0x80 Popit, 0x400 Popit
 * closing, 0x4000 pause menu), the local player count (game+0x3c8) and the loaded level (game+0x70,
 * world_of). Every pointer is checked before it is read (this runs beside the game's threads).
 * LBP3_DISCORD_DEBUG=1 logs the raw values whenever they change (for finding the Pod / level / Create
 * signals). */
void runtime_lbp3_place(char *details, size_t details_size, char *state, size_t state_size) {
    details[0] = state[0] = 0;
    /* A Bink movie is open (runtime_file.c): the intro, the Pod intro, a tutorial video or the logos. No
     * level is loaded meanwhile, so this comes first (it read "Loading" before). */
    char movie[128];
    if (runtime_file_open_movie(movie, sizeof(movie))) {
        if (strstr(movie, "intro_live_action")) snprintf(details, details_size, "Watching the intro");
        else if (strstr(movie, "tutorial") || strstr(movie, "narrator") || strstr(movie, "how_to"))
            snprintf(details, details_size, "Watching a tutorial video");
        else if (!strncmp(movie, "sce", 3) || strstr(movie, "sumo")) snprintf(details, details_size, "Starting up");
        else snprintf(details, details_size, "Watching a cutscene");
        return;
    }
    /* lbppc (merge X2): place_g, the image checked at install in every mode (g is set only when hooks install). */
    if (!place_g) return; /* not LittleBigPlanet 3 1.28: just "Playing" */
    const uintptr_t game_at = (uintptr_t)(place_g + D_GAME);
    const uint64_t game = mem_readable((uint64_t)game_at, 8) ? RD64(game_at) : 0;
    if (!game || !mem_readable(game + 0x70, 8) || !mem_readable(game + 0x3c0, 16)) {
        snprintf(details, details_size, "Starting up");
        return;
    }
    const uint64_t level = RD64(game + 0x70);
    const int loaded = level && mem_readable(level + 0x40, 0x30) && (RD8(level + 0x45) & 0xfe) == 4;
    const uint64_t players = RD64(game + 0x3c0);
    const uint32_t np = RD32(game + 0x3c8);
    const uint32_t ui = np && players && mem_readable(players + 0xb08, 4) ? RD32(players + 0xb08) : 0;
    /* game+0x398: the current level's name as the pause menu shows it, UTF-16 (found with
     * LBP3_DISCORD_FIND=Introduction: the only exact pointer to it from the CGame). */
    char name[128];
    lbp3_level_name(game, name, sizeof(name)); /* lbp3: shared with F86 TELEPORT's level key */
    static int debug = -1;
    if (debug < 0) { const char *v = getenv("LBP3_DISCORD_DEBUG"); debug = v && *v == '1'; }
    { /* LBP3_DISCORD_SNAP=<file> (diagnostics): when <file> exists, the CGame (0x2000 bytes) and player 1's block
       * (0x13f0) are written to <file>.<n>.bin and <file> is deleted: compare two moments (Create / Play mode). */
        static const char *snap = (const char *)1;
        if (snap == (const char *)1) snap = getenv("LBP3_DISCORD_SNAP");
        FILE *trigger = snap ? fopen(snap, "rb") : NULL;
        if (trigger) {
            fclose(trigger);
            remove(snap);
            static int count;
            char path[600];
            snprintf(path, sizeof(path), "%s.%d.bin", snap, ++count);
            FILE *out = fopen(path, "wb");
            if (out && mem_readable(game, 0x2000)) fwrite((const void *)(uintptr_t)game, 1, 0x2000, out);
            if (out && players && mem_readable(players, 0x13f0)) fwrite((const void *)(uintptr_t)players, 1, 0x13f0, out);
            if (out) fclose(out);
            printf("DISCORDDBG snapshot %s (game %llx players %llx level %llx)\n", path, (unsigned long long)game,
                   (unsigned long long)players, (unsigned long long)level);
        }
    }
    if (debug) {
        static uint64_t last_level; static uint32_t last_ui, last_np; static int last_loaded = -1;
        static char last_name[128];
        /* Create / Play mode candidates (snapshot diff in a moon level, 2026-10-25). */
        const uint32_t m48 = RD32(game + 0x48), m108 = RD32(game + 0x108), m328 = RD32(game + 0x328),
                       m558 = RD32(game + 0x558), m55c = RD32(game + 0x55c);
        static uint32_t last_modes[5 + 17];
        uint32_t modes[5 + 17] = {m48, m108, m328, m558, m55c};
        /* B1-MISC: CGame reflection (0xc58180): +0x2f8 LevelSlotTag, +0x308 PreviousLevelSlotTag, +0x318 PrimaryLevelSlotTag,
         * +0x328 PreviousPrimaryLevelSlotTag (16 bytes each), +0x4f5 CurrentLevelIsPod, +0x108 PlayOrEditMode */
        if (mem_readable(game + 0x2f8, 0x40)) memcpy(modes + 5, (const void *)(uintptr_t)(game + 0x2f8), 0x40);
        modes[21] = mem_readable(game + 0x4f0, 8) ? RD8(game + 0x4f5) : 0xff;
        if (level != last_level || ui != last_ui || np != last_np || loaded != last_loaded || strcmp(name, last_name) ||
            memcmp(modes, last_modes, sizeof(modes))) {
            memcpy(last_modes, modes, sizeof(modes));
            printf("DISCORDDBG level %llx guid %u loaded %d players %u ui %08x name '%s' modes 48=%u 108=%u 328=%u 558=%u 55c=%u "
                   "tags cur %x:%x:%x:%x prev %x:%x:%x:%x prim %x:%x:%x:%x prevprim %x:%x:%x:%x ispod %u\n",
                   (unsigned long long)level, loaded ? RD32(level + 0x24) : 0, loaded, np, ui, name, m48, m108, m328, m558, m55c,
                   modes[5], modes[6], modes[7], modes[8], modes[9], modes[10], modes[11], modes[12], modes[13], modes[14],
                   modes[15], modes[16], modes[17], modes[18], modes[19], modes[20], modes[21]);
#ifdef _WIN32
            if (loaded && level != last_level && getenv("LBP3_DISCORD_FIND") && RD64(level + 0x20) >> 32) {
                printf("DISCORDDBG game %llx; searching for '%s'\n", (unsigned long long)game, getenv("LBP3_DISCORD_FIND"));
                discord_find(getenv("LBP3_DISCORD_FIND"));
            }
#endif
            last_level = level; last_ui = ui; last_np = np; last_loaded = loaded;
            snprintf(last_name, sizeof(last_name), "%s", name);
        }
    }
    if (!loaded) {
        snprintf(details, details_size, "Loading");
        return;
    }
    /* Where. B1-MISC (2026-11-13): game+0x328 is NOT a mode: the CGame reflection (0xc58180) names +0x2f8 LevelSlotTag,
     * +0x308 PreviousLevelSlotTag, +0x318 PrimaryLevelSlotTag, +0x328 PreviousPrimaryLevelSlotTag. Its first word is the
     * PREVIOUS level's slot type, so "On their moon" (11 = a story level before) showed in the Pod after a story level
     * and in any level entered from a story level; "Playtesting" (2) in the Pod after a moon level. Now the CURRENT
     * slot type (game+0x2f8, lbp3_slot_kind) decides; LBP3_B1MISC_PLACE=0 = the old rule. game+0x108 PlayOrEditMode
     * is 1 only while creating. game+0x398 keeps the last story level's name: shown for story slots only. */
    static int place_new = -1;
    if (place_new < 0) { const char *v = getenv("LBP3_B1MISC_PLACE"); place_new = !(v && *v == '0'); }
    const uint32_t mode = RD32(game + 0x328);
    if (place_new) {
        const int kind = lbp3_slot_kind(game);
        if (kind == SK_POD) snprintf(details, details_size, "In the Pod");
        else if (RD32(game + 0x108) == 1) snprintf(details, details_size, "Creating a custom level");
        else if (kind == SK_STORY && name[0]) snprintf(details, details_size, "Playing %s", name);
        else if (kind == SK_STORY) snprintf(details, details_size, "Playing a story level");
        else if (kind == SK_MOON) snprintf(details, details_size, "Playtesting a custom level");
        else if (kind == SK_COMMUNITY) snprintf(details, details_size, "Playing a community level");
        else if (kind == SK_ADVENTURE) snprintf(details, details_size, "Playing a custom adventure");
        else snprintf(details, details_size, "Playing a level");
    }
    else if (RD32(game + 0x108) == 1) snprintf(details, details_size, "Creating a custom level");
    else if (mode == 0) snprintf(details, details_size, "In the Pod");
    else if (mode == 11) snprintf(details, details_size, "On their moon");
    else if (mode == 2) snprintf(details, details_size, "Playtesting a custom level");
    else if (mode == 5 && name[0]) snprintf(details, details_size, "Playing %s", name);
    else snprintf(details, details_size, "Playing a level");
    /* The second line only when it adds something. */
    const char *doing = ui & 0x4000 ? "Paused" : ui & 0x480 ? "In the Popit" : "";
    if (np > 1 && np <= 4) snprintf(state, state_size, "%s%s%u players", doing, doing[0] ? ", " : "", np);
    else snprintf(state, state_size, "%s", doing);
}

/* ---- lbp3: PT4-REPORT: where the player is, for the bug report's context.json (gpu/shim/lbp3_bug_report.cpp) ----
 * Any thread, as runtime_lbp3_place: every pointer is checked. Writes JSON members (no braces) into out. */
static void report_json_text(char *out, size_t size, const char *text) {
    size_t n = 0;
    if (size < 3) { if (size) out[0] = 0; return; }
    out[n++] = '"';
    for (const char *p = text; *p && n + 3 < size; ++p) {
        const unsigned char c = (unsigned char)*p;
        if (c == '"' || c == 92) { out[n++] = 92; out[n++] = (char)c; }
        else out[n++] = c < 0x20 ? ' ' : (char)c;
    }
    out[n++] = '"';
    out[n] = 0;
}
int runtime_lbp3_report_context(char *out, size_t size) {
    char details[160], state[96], movie[128], name[128], j_details[200], j_state[120], j_movie[160], j_name[200], j_kind[48];
    runtime_lbp3_place(details, sizeof(details), state, sizeof(state));
    if (!runtime_file_open_movie(movie, sizeof(movie))) movie[0] = 0;
    report_json_text(j_details, sizeof(j_details), details);
    report_json_text(j_state, sizeof(j_state), state);
    report_json_text(j_movie, sizeof(j_movie), movie);
    int n = snprintf(out, size, "\"place\": %s, \"place_detail\": %s, \"movie\": %s", j_details, j_state, j_movie);
    const uint64_t game = g && mem_readable((uint64_t)(uintptr_t)GADDR(D_GAME), 8) ? RD64(GADDR(D_GAME)) : 0;
    if (!game || !mem_readable(game + 0x70, 8) || !mem_readable(game + 0x3c0, 16) || !mem_readable(game + 0x328, 8) || !mem_readable(game + 0x2f8, 8) ||
        !mem_readable(game + 0x108, 8) || n < 0 || (size_t)n >= size)
        return n;
    const uint64_t level = RD64(game + 0x70);
    const int loaded = level && mem_readable(level + 0x40, 0x30) && (RD8(level + 0x45) & 0xfe) == 4;
    const uint32_t id = level && mem_readable(level + 0x20, 8) ? RD32(level + 0x24) : 0;
    const uint32_t mode = RD32(game + 0x328), creating = RD32(game + 0x108) == 1;
    const uint64_t players = RD64(game + 0x3c0);
    const uint32_t np = RD32(game + 0x3c8);
    const uint32_t ui = np && players && mem_readable(players + 0xb08, 4) ? RD32(players + 0xb08) : 0;
    lbp3_level_name(game, name, sizeof(name));
    /* game+0x398 keeps the last story level's name: only a story level (not creating) is named (R: Discord status).
     * B1-MISC: the kind comes from the current slot type (lbp3_slot_kind; game+0x328 is the PREVIOUS level's slot);
     * LBP3_B1MISC_PLACE=0 = the old rule. */
    static int kind_new = -1;
    if (kind_new < 0) { const char *v = getenv("LBP3_B1MISC_PLACE"); kind_new = !(v && *v == '0'); }
    const int sk = lbp3_slot_kind(game);
    const uint32_t slot_type = RD32(game + 0x2f8);
    const int story = kind_new ? sk == SK_STORY && !creating && name[0] : mode == 5 && !creating && name[0];
    report_json_text(j_name, sizeof(j_name), story ? name : "");
    if (kind_new)
        report_json_text(j_kind, sizeof(j_kind), !loaded ? "loading" : sk == SK_POD ? "pod" : creating ? "create"
                                                 : sk == SK_STORY ? "story" : sk == SK_MOON ? "custom level (moon, play mode)"
                                                 : sk == SK_COMMUNITY ? "community level" : sk == SK_ADVENTURE ? "custom adventure"
                                                                                           : "unknown");
    else
        report_json_text(j_kind, sizeof(j_kind), !loaded ? "loading" : creating ? "create" : !id ? "pod" : mode == 5 ? "story"
                                                 : mode == 11 ? "my moon" : mode == 2 ? "custom level (playtest from the moon)"
                                                                           : "custom / community level");
    n += snprintf(out + n, size - (size_t)n,
                  ", \"loaded\": %d, \"mode\": %u, \"slot_type\": %u, \"creating\": %u, \"level_id\": %u, \"level_name\": %s, \"level_kind\": %s, "
                  "\"ui_flags\": \"0x%x\", \"paused\": %d, \"popit\": %d, \"local_players\": %u",
                  loaded, mode, slot_type, creating, id, j_name, j_kind, ui, (ui & 0x4000) != 0, (ui & 0x480) != 0, np);
    if (n < 0 || (size_t)n >= size) return n;
    const uint64_t cam = mem_readable((uint64_t)(uintptr_t)GADDR(D_RENDER_CAMERA), 8) ? RD64(GADDR(D_RENDER_CAMERA)) : 0;
    if (cam && mem_readable(cam + CAM_TO_WORLD, 64)) {
        const float *m = (const float *)(uintptr_t)(cam + CAM_TO_WORLD);
        n += snprintf(out + n, size - (size_t)n, ", \"camera\": {\"x\": %.2f, \"y\": %.2f, \"z\": %.2f, \"forward\": [%.4f, %.4f, %.4f]}",
                      m[12], m[13], m[14], m[8], m[9], m[10]);
    }
    if (n >= 0 && (size_t)n < size)
        n += snprintf(out + n, size - (size_t)n, ", \"freecam\": {\"on\": %d, \"x\": %.2f, \"y\": %.2f, \"z\": %.2f, \"yaw\": %.4f, \"pitch\": %.4f}",
                      fc.on, fc.pos[0], fc.pos[1], fc.pos[2], fc.yaw, fc.pitch);
    return n;
}
/* One line for the fault report (probe.c fatal_exception): which part of the 60 fps pass was running. Tickets #122/#137
 * faulted under the scene draw at a level exit; this tells an extra frame (our replay) from the game's own frame.
 * Reads plain statics only (no guest memory): safe in the crash handler. */
int runtime_lbp3_fault_context(char *out, size_t size) {
    if (!out || !size) return 0;
    out[0] = 0;
    if (!call_phase) return 0; /* the 60 fps mode is not installed */
    const unsigned phase = *call_phase;
    return snprintf(out, size, "60fps: phase %u (%s), in extra frame %d, pass %u, %u passes since the world changed; %llu game frees this pass, "
                    "TEARDOWN flushes %u (last at pass %u)", phase,
                    phase == 1 ? "extra frame" : phase == 2 ? "real frame" : "logic / outside the render", in_extra_frame,
                    pose_pass, obj_pass - reveal_world_pass0, (unsigned long long)(fr_seq - fr_pass_start), tf_flushes, tf_drop_pass);
}
#else /* !_WIN32: lbppc (merge step S1) */
void runtime_lbp3_60fps_install(unsigned char *image, uint64_t size) {
    (void)image; (void)size;
    if (getenv("LBP3_60FPS") || getenv("LBP3_FREECAM")) printf("LBP3 60fps: not in the Linux build yet (nothing installed)\n");
}
void runtime_lbp3_place(char *details, size_t details_size, char *state, size_t state_size) {
    if (details && details_size) details[0] = 0;
    if (state && state_size) state[0] = 0;
}
int runtime_lbp3_report_context(char *out, size_t size) {
    if (out && size) out[0] = 0;
    return 0;
}
int runtime_lbp3_fault_context(char *out, size_t size) {
    if (out && size) out[0] = 0;
    return 0;
}
int runtime_lbp3_free_lookup(uint64_t addr, char *out, size_t size) {
    (void)addr;
    if (out && size) out[0] = 0;
    return -1;
}
#endif
