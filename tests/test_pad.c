#define _GNU_SOURCE
#include <assert.h>
#include <unistd.h>
#include "../src/runtime_pad.c"
#ifdef _WIN32
static int setenv(const char *name, const char *value, int overwrite) { (void)overwrite; return _putenv_s(name,value); }
static int unsetenv(const char *name) { return _putenv_s(name,""); }
#endif

static int capture;
/* Video recording input log (gpu/shim/lbp3_record_input.cpp, merge M-R7): never recording here. */
int lbp3_record_inputs_wanted(void) { return 0; }
void lbp3_record_pad(const Lbp3PadRecord *record) { (void)record; }
int lbp3_record_marker_button(void) { return -1; }
int lbp3_record_marker_scancode(void) { return 0; }
int lbp3_record_marker_swallow(void) { return 0; }
void lbp3_record_marker(int player) { (void)player; }
void bbgpu_input_note_read(void) {}
void bbgpu_mouse_frame(BbMouseFrame *out) { memset(out,0,sizeof(*out)); }
int bbgpu_overlay_captures_input(void) { return capture; }
/* The menu's Players page (merge M-R8): LBPPC's defaults (every player "auto", keyboard player 1, background on). */
int lbp3gpu_pad_background(void) { return 1; }
static int stub_local_coop=1; /* the "Local co-op" switch */
int lbp3gpu_local_coop(void) { return stub_local_coop; }
float lbp3gpu_gyro_sensitivity(void) { return 1.0f; }
static int stub_keyboard_player=1;
int lbp3gpu_keyboard_player(void) { return stub_keyboard_player; }
int lbp3gpu_player_pad(int player, char *out, uint64_t size) { (void)player; (void)out; (void)size; return 0; }
unsigned lbp3gpu_player_pad_version(void) { return 0; }
/* Local players' logins (runtime_services.c): the last state per user. */
static int logged_in[5];
void runtime_user_login(int32_t user, int login) { if (user>=0 && user<5) logged_in[user]=login; }
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *name) {
    (void)table; (void)count; (void)name;
    return 0;
}
/* T4's mouse/hotkey API lives in the GPU library (gpu/shim/bbgpu.cpp), not linked into this
 * C-only test; stubbed as "no mouse, nothing to reload" so runtime_pad.c's calls into it are
 * harmless here. T5 will need a controllable stub instead, to test the mouse-to-stick path. */
/* Controlled by the tests below via stub_mouse (T5): BbMouseInput as the window thread would
 * report it. Zero/not captured by default, matching "mouse_enable off" (MOU-001/MOU-013). */
static BbMouseInput stub_mouse;
void bbgpu_mouse_take(BbMouseInput *out) {
    if (!out) return;
    *out=stub_mouse;
    stub_mouse.dx=stub_mouse.dy=0.0f; /* MOU-008: motion is drained on every take, like the real one */
}
void bbgpu_input_configure(int mouse_mode_available, int32_t toggle_scancode, int32_t reload_scancode) {
    (void)mouse_mode_available; (void)toggle_scancode; (void)reload_scancode;
}
/* T6: controlled by the tests via stub_reload_requested, draining to 0 on read like the real
 * one (bbgpu_input_reload_requested's own doc comment: "1 once ... then clears back to 0"). */
static int stub_reload_requested;
int bbgpu_input_reload_requested(void) {
    int r=stub_reload_requested;
    stub_reload_requested=0;
    return r;
}

static void inject(const char *path, const char *tokens) {
    FILE *f=fopen(path,"w");
    assert(f);
    fputs(tokens,f);
    fclose(f);
    usleep(25000);
}

/* T2/T3: the binding-evaluation logic itself, with a HostState built directly (SDL's `dummy`
 * video driver cannot deliver real key presses, so this is the only deterministic way to
 * exercise a *held* key/button/axis -- test_custom_binding_config below only proves a custom
 * input.ini loads without crashing, not that a binding fires). */
static void test_binding_evaluation(void) {
    InputConfig cfg;
    input_config_parse(&cfg,
        "cross = j\n"
        "cross = a\n"           /* two bindings on the same output: either fires it (MIX-002) */
        "axis_left_x_minus = a\n"
        "axis_left_x_plus = d\n"
        "analog_deadzone = leftjoystick, 10, 100\n"
        "leftjoystick_halfmode = lctrl\n");
    assert(cfg.warnings==0);

    bool keys[SDL_SCANCODE_COUNT]={0};
    HostState host={keys,NULL,0,0,0,0,{0},0};

    /* MIX-002: cross has two bindings (j, a); holding either fires it, holding neither doesn't. */
    assert(!button_output_held(&host,&cfg,OUT_CROSS));
    keys[SDL_SCANCODE_J]=true;
    assert(button_output_held(&host,&cfg,OUT_CROSS));
    keys[SDL_SCANCODE_J]=false; keys[SDL_SCANCODE_A]=true;
    assert(button_output_held(&host,&cfg,OUT_CROSS));
    keys[SDL_SCANCODE_A]=false;

    /* DZN-001: below inner (10), the stick is 0; a is also axis_left_x_minus, so it is a full
     * -127 contribution before the deadzone, which must then clamp it to -127 (well above 100,
     * the outer bound) -- i.e. a full key press always saturates past any sane deadzone. */
    int lx=apply_deadzone(axis_output_value(&host,&cfg,OUT_AXIS_LEFT_X_MINUS,-1)
                          +axis_output_value(&host,&cfg,OUT_AXIS_LEFT_X_PLUS,1),10,100);
    assert(lx==0); /* a released: no contribution at all */
    keys[SDL_SCANCODE_A]=true;
    lx=apply_deadzone(axis_output_value(&host,&cfg,OUT_AXIS_LEFT_X_MINUS,-1)
                      +axis_output_value(&host,&cfg,OUT_AXIS_LEFT_X_PLUS,1),10,100);
    assert(lx==-127);
    keys[SDL_SCANCODE_A]=false;

    /* DZN-001 ramp, exact value: deadzone(60,10,100) = 127*(60-10)/(100-10) = 70. */
    assert(apply_deadzone(60,10,100)==70);
    assert(apply_deadzone(-60,10,100)==-70);
    assert(apply_deadzone(10,10,100)==0);   /* at inner: still 0 */
    assert(apply_deadzone(100,10,100)==127); /* at outer: fully saturated */

    /* HLF-001: halfmode is just another button output; the halving itself happens in
     * sample_host, so here we only confirm the binding resolves. */
    keys[SDL_SCANCODE_LCTRL]=true;
    assert(button_output_held(&host,&cfg,OUT_LEFTJOYSTICK_HALFMODE));
    keys[SDL_SCANCODE_LCTRL]=false;
    assert(!button_output_held(&host,&cfg,OUT_LEFTJOYSTICK_HALFMODE));

    puts("PASS: binding evaluation (remap OR, deadzone ramp and saturation, halfmode binding)");
}

/* Combos: all inputs held, and a held combo takes its inputs from the bindings on fewer of
 * them (shadPS4): Shift + left click is r2 only, not also r1 (left click) or circle (Shift). */
/* Alt+Enter switches the window (upstream issue 20): that Enter isn't Options until it is released, whichever key
 * goes up first; a plain Enter still is, and Alt alone changes nothing. */
static void test_alt_enter_hidden(void) {
    InputConfig cfg;
    input_config_parse(&cfg,"options = enter\n");
    assert(cfg.warnings==0);
    bool keys[SDL_SCANCODE_COUNT]={0};
    HostState host={keys,NULL,0,0,0,0,{0},0};
    keys[SDL_SCANCODE_RETURN]=true; alt_enter_update(keys);
    assert(button_output_held(&host,&cfg,OUT_OPTIONS)); /* plain Enter: Options */
    keys[SDL_SCANCODE_RETURN]=false; alt_enter_update(keys);
    keys[SDL_SCANCODE_LALT]=true; alt_enter_update(keys);
    keys[SDL_SCANCODE_RETURN]=true; alt_enter_update(keys);
    assert(!button_output_held(&host,&cfg,OUT_OPTIONS)); /* Alt+Enter */
    keys[SDL_SCANCODE_LALT]=false; alt_enter_update(keys);
    assert(!button_output_held(&host,&cfg,OUT_OPTIONS)); /* Alt up first: still hidden */
    keys[SDL_SCANCODE_RETURN]=false; alt_enter_update(keys);
    keys[SDL_SCANCODE_RETURN]=true; alt_enter_update(keys);
    assert(button_output_held(&host,&cfg,OUT_OPTIONS)); /* the next plain press is the game's again */
    keys[SDL_SCANCODE_RETURN]=false; alt_enter_update(keys);
    keys[SDL_SCANCODE_RETURN]=true; alt_enter_update(keys);
    keys[SDL_SCANCODE_RALT]=true; alt_enter_update(keys);
    assert(button_output_held(&host,&cfg,OUT_OPTIONS)); /* Alt after Enter: Enter stays held */
    keys[SDL_SCANCODE_RETURN]=keys[SDL_SCANCODE_RALT]=false; alt_enter_update(keys);
    puts("PASS: Alt+Enter is the window's, not Options, until Enter is released");
}

static void test_combos(void) {
    InputConfig cfg;
    input_config_parse(&cfg,
        "r1 = leftbutton\n"
        "r2 = lshift, leftbutton\n"
        "circle = lshift\n"
        "triangle = lctrl, lshift, leftbutton\n"
        "axis_left_y_minus = w\n"
        "pad_up = lalt, w\n");
    assert(cfg.warnings==0);
    bool keys[SDL_SCANCODE_COUNT]={0};
    HostState host={keys,NULL,0,0,0,0,{0},0};
#define HELD(out) (find_held_combos(&host,&cfg), button_output_held(&host,&cfg,(out)))
#define STICK_Y() (find_held_combos(&host,&cfg), axis_output_value(&host,&cfg,OUT_AXIS_LEFT_Y_MINUS,-1))

    host.mouse_buttons=SDL_BUTTON_MASK(SDL_BUTTON_LEFT);
    assert(HELD(OUT_R1) && !HELD(OUT_R2) && !HELD(OUT_CIRCLE));
    keys[SDL_SCANCODE_LSHIFT]=true;
    assert(HELD(OUT_R2) && !HELD(OUT_R1) && !HELD(OUT_CIRCLE));
    host.mouse_buttons=0;
    assert(HELD(OUT_CIRCLE) && !HELD(OUT_R2) && !HELD(OUT_R1));
    /* Three inputs beat two: Ctrl + Shift + left click is triangle only. */
    keys[SDL_SCANCODE_LCTRL]=true; host.mouse_buttons=SDL_BUTTON_MASK(SDL_BUTTON_LEFT);
    assert(HELD(OUT_TRIANGLE) && !HELD(OUT_R2) && !HELD(OUT_R1) && !HELD(OUT_CIRCLE));
    keys[SDL_SCANCODE_LCTRL]=keys[SDL_SCANCODE_LSHIFT]=false; host.mouse_buttons=0;

    /* A key bound to a stick is taken by a combo too: Alt + W is d-pad up, not forward. */
    keys[SDL_SCANCODE_W]=true;
    assert(STICK_Y()==-127 && !HELD(OUT_PAD_UP));
    keys[SDL_SCANCODE_LALT]=true;
    assert(STICK_Y()==0 && HELD(OUT_PAD_UP));
    keys[SDL_SCANCODE_W]=false;
    assert(!HELD(OUT_PAD_UP)); /* Alt alone is nothing */
#undef HELD
#undef STICK_Y
    puts("PASS: combos (all inputs held, larger combo takes priority, stick keys too)");
}

/* stick_socd and stick_release_delay_ms, with explicit timestamps (microseconds). The A -> D
 * zigzag while sprinting must never hand the game a neutral left stick. */
static void test_socd_and_release_delay(void) {
    AxisPairState s={0,0};
    /* A held, then D pressed while A is still down: D (the latest) wins, no neutral. */
    assert(resolve_axis_pair(&s,-127,0,1,1000)==-127);
    assert(resolve_axis_pair(&s,-127,127,1,2000)==127);
    assert(resolve_axis_pair(&s,0,127,1,3000)==127);   /* A released: still D */
    /* A pressed again on top of D: A wins; release A: back to D. */
    assert(resolve_axis_pair(&s,-127,127,1,4000)==-127);
    assert(resolve_axis_pair(&s,0,127,1,5000)==127);
    /* neutral mode keeps the old sum-and-cancel behavior. */
    AxisPairState n={0,0};
    assert(resolve_axis_pair(&n,-127,0,0,1000)==-127);
    assert(resolve_axis_pair(&n,-127,127,0,2000)==0);
    /* both pressed in the same sample: no "latest" one, they cancel. */
    AxisPairState t={0,0};
    assert(resolve_axis_pair(&t,-127,127,1,1000)==0);

    /* Release delay 60 ms: a 30 ms gap between releasing A and pressing D keeps A's direction,
     * then D replaces it at once; a real stop ends after the delay. */
    StickReleaseState r={0,0,0};
    int x=-127, y=0;
    hold_stick_on_release(&r,&x,&y,60,1000000);
    assert(x==-127);
    x=0; y=0;
    hold_stick_on_release(&r,&x,&y,60,1030000); /* 30 ms after: held */
    assert(x==-127 && y==0);
    x=127; y=0;
    hold_stick_on_release(&r,&x,&y,60,1031000); /* D: immediate */
    assert(x==127);
    x=0; y=0;
    hold_stick_on_release(&r,&x,&y,60,1100000); /* 69 ms after D: stopped */
    assert(x==0 && y==0);
    x=0; y=0;
    hold_stick_on_release(&r,&x,&y,0,1100500); /* delay 0: never held */
    assert(x==0 && y==0);
    x=0; y=-127;
    hold_stick_on_release(&r,&x,&y,0,1101000);
    x=0; y=0;
    hold_stick_on_release(&r,&x,&y,0,1101001);
    assert(x==0 && y==0);
    puts("PASS: stick_socd last-wins and stick_release_delay_ms");
}

/* stick_circular and stick_turn_rate (shape_digital_stick), at 60 FPS samples. */
static void test_digital_stick_shape(void) {
    const uint64_t frame=16667; /* us */
    /* circular: W+A's square corner becomes a full-deflection diagonal on the circle. */
    StickShapeState c={0,0,0};
    int x=-127, y=-127;
    shape_digital_stick(&c,&x,&y,1,0,1000000);
    assert(x==-90 && y==-90);
    /* off and no turn rate: raw values untouched. */
    StickShapeState o={0,0,0};
    x=-127; y=-127;
    shape_digital_stick(&o,&x,&y,0,0,1000000);
    assert(x==-127 && y==-127);

    /* turn rate 900 deg/s: W, then W+A. 15 degrees per frame toward the diagonal, staying at
     * full deflection (never toward neutral), and reaching it after 3 frames. */
    StickShapeState t={0,0,0};
    uint64_t now=1000000;
    x=0; y=-127;
    shape_digital_stick(&t,&x,&y,1,900,now);
    assert(x==0 && y==-127);
    x=-127; y=-127; now+=frame;
    shape_digital_stick(&t,&x,&y,1,900,now);
    assert(x<=-30 && x>=-36 && y<=-120); /* about -105 degrees */
    assert(x*x+y*y>=125*125);
    for (int i=0;i<2;++i) { x=-127; y=-127; now+=frame; shape_digital_stick(&t,&x,&y,1,900,now); }
    assert(x==-90 && y==-90);
    /* reversal: turns as well (a jump of 45 degrees or more ends a sprint), one step per frame,
     * on the circle. */
    x=127; y=127; now+=frame;
    shape_digital_stick(&t,&x,&y,1,900,now);
    assert(!(x==90 && y==90) && x*x+y*y>=125*125 && x*x+y*y<=129*129);
    /* square gate (circular off): the larger axis stays 127 while turning, so a run stays a run. */
    StickShapeState q={0,0,0};
    uint64_t qn=1000000;
    x=0; y=-127;
    shape_digital_stick(&q,&x,&y,0,900,qn);
    x=-127; y=-127; qn+=frame;
    shape_digital_stick(&q,&x,&y,0,900,qn);
    assert((abs(x)==127 || abs(y)==127) && x<0 && x>-127);
    /* analog values pass untouched. */
    StickShapeState a={0,0,0};
    x=-60; y=-40;
    shape_digital_stick(&a,&x,&y,0,900,qn);
    assert(x==-60 && y==-40);
    /* neutral, then a new key: starts at that key's direction, no rotation from the old one. */
    x=0; y=0; now+=frame;
    shape_digital_stick(&t,&x,&y,1,900,now);
    assert(x==0 && y==0);
    x=-127; y=0; now+=frame;
    shape_digital_stick(&t,&x,&y,1,900,now);
    assert(x==-127 && y==0);
    puts("PASS: stick_circular and stick_turn_rate");
}

/* T5: the shadPS4-based mouse formula (CNV-001..003, MOU-009). mouse_to_axis is stateful again
 * (reads/writes smoothed_mouse_stick_x/y), but this time the state is the *output* stick value
 * being lerped toward an unfiltered, instantaneous target -- not a filtered velocity. The raw
 * delta->target formula runs fresh every call (so a flick or the start of a 180 reversal is
 * immediately reflected in the target, with no ramp-up and no reversal-stall risk); only the
 * final value sent to the game is smoothed, which is what damps jitter from noisy per-sample
 * deltas without making the response itself laggy. See the doc comment above mouse_to_axis for
 * the fourth-iteration history (micro-jumps -> degrau -> stall-on-reversal -> "crispy"). Each
 * case below resets that state first (mirroring MOU-005/CNV-002's reset on a capture gap), so
 * the tests are independent of each other and of call order. */
static void reset_mouse_filter(void) { smoothed_mouse_stick_x=smoothed_mouse_stick_y=0.0; }

static void test_mouse_to_axis(void) {
    MouseParams mouse={.deadzone_offset=0.5f,.speed=1.0f,.speed_offset=0.125f,.stick=2};
    int x=99, y=99;

    /* CNV-002: no motion -> no contribution. */
    reset_mouse_filter();
    mouse_to_axis(0.0f,0.0f,33.0,&mouse,&x,&y);
    assert(x==0 && y==0);

    /* Steady state: a constant dx=10 at dt=6.67ms (150 FPS), held long enough for the lerp to
     * settle, must converge to the un-filtered linear response for that velocity: magnitude =
     * 10 * (33/6.67) ~= 49.5, speed = 49.5*1+16 ~= 65.5. The lerp changes the *path* to get
     * there, not the destination. */
    reset_mouse_filter();
    for (int i=0;i<60;++i) mouse_to_axis(10.0f,0.0f,6.67,&mouse,&x,&y);
    assert(x>=63 && x<=67 && y==0);

    /* Responsive from a standstill: unlike both earlier designs (hard floor, magnitude ramp),
     * the target here is the plain unfiltered formula, so a single large flick must already
     * equal its own instantaneous target (minus a single lerp step, which still leaves most of
     * it) -- this is what actually fixes "dificuldade ... fazer um 180" / a sluggish start. */
    reset_mouse_filter();
    mouse_to_axis(30.0f,0.0f,6.67,&mouse,&x,&y);
    assert(x>=25 && y==0);

    /* A flick ramps up toward its target while held, then decays (not instantly) once the
     * physical motion stops -- the lerp's memory working as intended, not stuck or jumping. */
    reset_mouse_filter();
    {
        int seq[]={20,20,20,0,0,0,0,0}, out[8];
        for (int i=0;i<8;++i) { mouse_to_axis((float)seq[i],0.0f,6.67,&mouse,&x,&y); out[i]=x; }
        assert(out[2]>out[0]); /* ramps up while flicking */
        assert(out[7]<out[2]); /* decays after the flick stops */
    }

    /* The actual regression test for "ainda sinto dificuldade ... fazer um 180": a fast
     * reversal (the mouse decelerates, passes near zero speed, then accelerates the other way)
     * must cross to the opposite sign and keep moving that way, not stall at the near-zero
     * sample as the earlier, stateless magnitude-ramp formula did, and not amplify noise around
     * that crossing as the later, velocity-filtered formula did. */
    reset_mouse_filter();
    {
        int seq[]={20,20,5,-5,-20,-20}, out[6];
        for (int i=0;i<6;++i) { mouse_to_axis((float)seq[i],0.0f,6.67,&mouse,&x,&y); out[i]=x; }
        assert(out[5]<0);           /* crosses to negative by the end of the reversal */
        assert(out[4]<out[3]);      /* still moving negative, not stalled, right after crossing */
    }

    /* Diagonal motion, steady state: direction preserved via atan2, magnitude clamped to 128
     * then the +/-127 cast. A large deflection saturates both axes toward the 45-degree corner. */
    reset_mouse_filter();
    for (int i=0;i<60;++i) mouse_to_axis(1000.0f,1000.0f,33.0,&mouse,&x,&y);
    assert(x>=89 && x<=91 && y>=89 && y<=91); /* 127/sqrt(2) ~= 89.8 */

    /* Smooth acceleration from rest (a realistic trajectory -- dx ramping 0,1,2,...,10 over ten
     * samples, then holding -- rather than an instantaneous jump to a fixed magnitude): once
     * motion is under way, no sample-to-sample jump should be much larger than the acceleration
     * itself justifies. The very first nonzero sample is excluded -- that one jump (roughly
     * speed_offset's own contribution, faded in near zero magnitude but already near full
     * strength by dx=1) is speed_offset doing its job of giving slow movements an immediate
     * minimum response, not a defect in the smoothing curve. */
    reset_mouse_filter();
    {
        int prev_x=0, prev_set=0, max_jump=0;
        for (int i=0;i<20;++i) {
            float dx=(float)(i<10 ? i : 10);
            mouse_to_axis(dx,0.0f,6.67,&mouse,&x,&y);
            if (prev_set && i>1) {
                int step=x-prev_x;
                if (step>max_jump) max_jump=step;
            }
            prev_x=x; prev_set=1;
        }
        assert(max_jump<=10);
    }

    puts("PASS: mouse_to_axis (output-value lerp: steady state, responsiveness, 180 reversal, saturation)");
}

/* #71 (rotation tool jumps): a mouse moving at a constant speed gives a steady stick value whatever the game's read
 * pattern. The window thread adds motion at ~1 ms pumps and every read drains it; the game reads 2-3 times a frame at
 * irregular times (two reads 0.2-0.3 ms apart, then a long gap). Whole pixels only, as the deltas arrive. The value
 * at every read once settled stays within 12% of the even-reads value: no read takes a burst that jumps the stick. */
static int mouse_read_pattern_spread(const double *offsets_ms, int reads, double px_per_ms, int *lo, int *hi) {
    MouseParams mouse={.deadzone_offset=0.5f,.speed=1.0f,.speed_offset=0.125f,.stick=2};
    reset_mouse_filter();
    double pumped_to=0.0, owed=0.0, last=-1.0;
    int x=0, y=0;
    *lo=1000; *hi=-1000;
    for (int frame=0;frame<200;++frame)
        for (int r=0;r<reads;++r) {
            const double t=frame*33.333+offsets_ms[r];
            while (pumped_to+1.0<=t) { pumped_to+=1.0; owed+=px_per_ms; } /* one pump a millisecond */
            const double dx=floor(owed);
            owed-=dx;
            double dt=last<0 ? 33.0 : t-last;
            if (dt<1.0) dt=1.0; /* as sample_host clamps */
            if (dt>100.0) dt=100.0;
            last=t;
            mouse_to_axis((float)dx,0.0f,dt,&mouse,&x,&y);
            if (frame>=30) { if (x<*lo) *lo=x; if (x>*hi) *hi=x; }
        }
    return x;
}
static void test_mouse_read_pattern(void) {
    static const double even[]={0.0,11.1,22.2}, pair_gap[]={0.0,0.3,16.0}, pair_late[]={0.0,0.2,30.0};
    static const double speeds[]={0.5,2.0};
    for (int s=0;s<2;++s) {
        int lo, hi, elo, ehi;
        mouse_read_pattern_spread(even,3,speeds[s],&elo,&ehi);
        const int steady=(elo+ehi)/2;
        assert(steady>20);
        const double *patterns[]={pair_gap,pair_late};
        for (int p=0;p<2;++p) {
            mouse_read_pattern_spread(patterns[p],3,speeds[s],&lo,&hi);
            assert(lo>=steady*88/100 && hi<=steady*112/100);
        }
    }
    puts("PASS: #71 mouse stick: steady at every read for irregular read patterns (within 12%)");
}

/* T5: mouse buttons and wheel through the full binding path -- bbgpu_mouse_take, captured vs.
 * not, the index-vs-mask distinction (NAM-002/API note) and the wheel's bit layout. */
static void test_mouse_buttons_and_wheel(void) {
    InputConfig cfg;
    input_config_parse(&cfg,
        "r1 = leftbutton\n"
        "r2 = rightbutton\n"
        "pad_up = mousewheelup\n");
    assert(cfg.warnings==0);

    HostState host={NULL,NULL,0,0,0,0,{0},0};
    assert(!button_output_held(&host,&cfg,OUT_R1));

    /* IN_MOUSE_BUTTON stores the SDL_BUTTON_* index (1=left); host.mouse_buttons must be
     * compared as the SDL_BUTTON_MASK() bit, not the raw index -- this is exactly the
     * conversion T4's header warns T5 to apply. */
    host.mouse_buttons=SDL_BUTTON_MASK(SDL_BUTTON_LEFT);
    assert(button_output_held(&host,&cfg,OUT_R1));
    assert(!button_output_held(&host,&cfg,OUT_R2)); /* right not held */
    host.mouse_buttons=SDL_BUTTON_MASK(SDL_BUTTON_RIGHT);
    assert(!button_output_held(&host,&cfg,OUT_R1));
    assert(button_output_held(&host,&cfg,OUT_R2));

    host.mouse_buttons=0;
    host.mouse_wheel=1u<<0; /* WHEEL_UP */
    assert(button_output_held(&host,&cfg,OUT_PAD_UP));
    host.mouse_wheel=1u<<1; /* WHEEL_DOWN: must not fire pad_up */
    assert(!button_output_held(&host,&cfg,OUT_PAD_UP));

    puts("PASS: mouse buttons and wheel (index->mask conversion, wheel bit layout)");
}

/* T5 end to end: a captured mouse moving the right stick through sample_host/pad_read_state,
 * and MOU-006 (mouse bindings are inert while bbgpu_mouse_take reports captured=0). */
static void test_mouse_end_to_end(void) {
    char config_path[]="/tmp/bbport-pad-test-mouse-XXXXXX";
    int fd=mkstemp(config_path);
    assert(fd>=0);
    FILE *f=fdopen(fd,"w");
    assert(f);
    fputs("mouse_to_joystick = right\n"
          "mouse_movement_params = 0.5, 1, 0.125\n"
          "r1 = leftbutton\n",f);
    fclose(f);
    setenv("BB_INPUT_CONFIG",config_path,1);
    free(loaded_config); config_initialized=0; loaded_config=NULL;

    PadData data;
    stub_mouse=(BbMouseInput){.dx=0.0f,.dy=0.0f,.buttons=0,.wheel=0,.captured=0};
    assert(pad_read_state(1,&data)==0);
    assert(data.right_x==128 && data.right_y==128); /* not captured: no contribution */
    assert(!(data.buttons & BTN_R1)); /* MOU-006: mouse button inert while not captured */

    stub_mouse=(BbMouseInput){.dx=50.0f,.dy=0.0f,.buttons=SDL_BUTTON_MASK(SDL_BUTTON_LEFT),.wheel=0,.captured=1};
    assert(pad_read_state(1,&data)==0);
    assert(data.right_x>128); /* captured, moving right: stick deflects positive X */
    assert(data.buttons & BTN_R1); /* captured: mouse button now fires */

    stub_mouse=(BbMouseInput){0};
    unsetenv("BB_INPUT_CONFIG");
    unlink(config_path);
    free(loaded_config); config_initialized=0; loaded_config=NULL;
    puts("PASS: mouse end to end through pad_read_state (captured gate, right-stick deflection)");
}


/* T2: a custom input.ini end to end through pad_read_state -- proves the file is actually
 * found, parsed and wired into sample_host via BB_INPUT_CONFIG, not just that
 * test_binding_evaluation's lower-level calls work in isolation. Keys cannot be held under the
 * dummy driver, so this only checks "loads and produces a neutral, centered read", which is
 * still a real regression guard: a bug in ensure_config_loaded/active_config that crashed, hung,
 * or left stale bindings from the earlier test would show up here. */
static void test_custom_binding_config(void) {
    char config_path[]="/tmp/bbport-pad-test-config-XXXXXX";
    int fd=mkstemp(config_path);
    assert(fd>=0);
    FILE *f=fdopen(fd,"w");
    assert(f);
    fputs("cross = j\n"
          "axis_left_x_minus = a\n"
          "axis_left_x_plus = d\n"
          "analog_deadzone = leftjoystick, 10, 100\n"
          "leftjoystick_halfmode = lctrl\n",f);
    fclose(f);
    setenv("BB_INPUT_CONFIG",config_path,1);
    free(loaded_config); config_initialized=0; loaded_config=NULL; /* force a reload from this path */

    PadData data;
    assert(pad_read_state(1,&data)==0);
    assert(!(data.buttons & BTN_CROSS));
    assert(data.left_x==128 && data.left_y==128);

    unsetenv("BB_INPUT_CONFIG");
    unlink(config_path);
    free(loaded_config); config_initialized=0; loaded_config=NULL; /* restore defaults below */
    puts("PASS: custom input.ini loads end to end through pad_read_state");
}

/* T6/AC-018: editing input.ini and signaling F8 (bbgpu_input_reload_requested) changes the
 * live binding without restarting the process -- the actual behavior "F8 reloads", not just
 * that the two pieces (input_config_load, reload_config_if_requested) exist in isolation. */
static void test_reload_on_f8(void) {
    char config_path[]="/tmp/bbport-pad-test-reload-XXXXXX";
    int fd=mkstemp(config_path);
    assert(fd>=0);
    FILE *f=fdopen(fd,"w");
    assert(f);
    fputs("cross = j\n",f); /* cross NOT bound to space */
    fclose(f);
    setenv("BB_INPUT_CONFIG",config_path,1);
    free(loaded_config); config_initialized=0; loaded_config=NULL;

    PadData data;
    assert(pad_read_state(1,&data)==0); /* loads the file above via ensure_config_loaded */
    bool before_has_space=false;
    for (int i=0;i<loaded_config->table.binding_count[OUT_CROSS];++i) {
        const InputBinding *b=&loaded_config->table.bindings[OUT_CROSS][i];
        if (b->kind==IN_KEY && b->value==SDL_SCANCODE_SPACE) before_has_space=true;
    }
    assert(!before_has_space);

    f=fopen(config_path,"w"); /* edit the file in place, as a player would with F8 */
    assert(f);
    fputs("cross = space\n",f);
    fclose(f);
    stub_reload_requested=1; /* simulate F8: the window thread would set this */
    assert(pad_read_state(1,&data)==0); /* reload_config_if_requested runs at the top of sample() */
    assert(stub_reload_requested==0); /* drained, like the real one (CFG-008) */
    bool after_has_space=false;
    for (int i=0;i<loaded_config->table.binding_count[OUT_CROSS];++i) {
        const InputBinding *b=&loaded_config->table.bindings[OUT_CROSS][i];
        if (b->kind==IN_KEY && b->value==SDL_SCANCODE_SPACE) after_has_space=true;
    }
    assert(after_has_space);

    unsetenv("BB_INPUT_CONFIG");
    unlink(config_path);
    free(loaded_config); config_initialized=0; loaded_config=NULL;
    puts("PASS: F8 reloads input.ini live (AC-018)");
}

/* ---- Console-style local co-op (2026-12-01): LBPPC_LOCAL_PLAYERS unset ---- */
static SDL_JoystickID vpad_attach(const char *name, SDL_Joystick **out) {
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type=SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes=SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons=SDL_GAMEPAD_BUTTON_COUNT;
    desc.button_mask=(1u<<SDL_GAMEPAD_BUTTON_COUNT)-1;
    desc.axis_mask=(1u<<SDL_GAMEPAD_AXIS_COUNT)-1;
    desc.name=name;
    desc.vendor_id=0x1d50;
    desc.product_id=0x6189;
    const SDL_JoystickID id=SDL_AttachVirtualJoystick(&desc);
    assert(id!=0);
    *out=SDL_OpenJoystick(id);
    assert(*out);
    SDL_UpdateJoysticks();
    SDL_UpdateGamepads();
    return id;
}
static void vpad_detach(SDL_JoystickID id, SDL_Joystick *j) {
    SDL_CloseJoystick(j);
    assert(SDL_DetachVirtualJoystick(id));
    SDL_UpdateJoysticks();
    SDL_UpdateGamepads();
}
static void vpad_button(SDL_Joystick *j, SDL_GamepadButton b, int down) {
    assert(SDL_SetJoystickVirtualButton(j,b,down));
    SDL_UpdateJoysticks();
    SDL_UpdateGamepads();
}
/* Reads every handle once (as the game does each frame), `us` apart. */
static void reads_for(int us) {
    PadData d;
    for (int t=0;t<=us;t+=20000) {
        pad_read_state(1,&d);
        for (int h=2;h<=4;++h) if (local[h-1].opened) pad_read_state(h,&d);
        usleep(20000);
    }
}
/* The co-op notice (the overlay's corner notice): how many, and the last one's text. */
static int notices; static char notice_text[128];
void lbp3gpu_notice(const char *title, const char *text) {
    (void)title; ++notices; snprintf(notice_text,sizeof(notice_text),"%s",text);
}
static void vpad_tap(SDL_Joystick *j, SDL_GamepadButton b) {
    vpad_button(j,b,1); reads_for(40000);
    vpad_button(j,b,0); reads_for(140000);
}
static void coop_reset(void) {
    unsetenv("LBPPC_LOCAL_PLAYERS");
    setenv("LBPPC_COOP_GRACE_MS","300",1);
    local_player_count=0;
    memset(local,0,sizeof(local));
    memset(logged_in,0,sizeof(logged_in));
}
/* A controller is plugged in: SDL holds its joystick lock for 0.2 s (the pad lock here, which waits behind it). The
 * game's reads give the last input again, its rumble returns at once, and the new input comes when that is over. */
static void test_controllers_looked_up(SDL_Joystick *joystick) {
    PadData data;
    const uint8_t motors[2]={10,20};
    assert(pad_read_state(1,&data)==0 && !data.buttons);
    assert(SDL_SetJoystickVirtualButton(joystick,SDL_GAMEPAD_BUTTON_SOUTH,true));
    SDL_UpdateJoysticks();
    SDL_UpdateGamepads();
    assert(pad_read_state(1,&data)==0 && (data.buttons & BTN_CROSS));
    pad_wait_ms=8;
    pthread_mutex_lock(&lock);
    const uint64_t last=data.timestamp, start=now_us();
    int reads_done=0;
    while (now_us()-start<200000) {
        assert(pad_read_state(1,&data)==0 && (data.buttons & BTN_CROSS) && data.timestamp>last);
        assert(pad_vibration(1,motors)==0);
        ++reads_done;
        SDL_Delay(1);
    }
    pthread_mutex_unlock(&lock);
    pad_wait_ms=2000;
    assert(reads_done>5); /* the first one waits pad_wait_ms, the others do not */
    assert(SDL_SetJoystickVirtualButton(joystick,SDL_GAMEPAD_BUTTON_SOUTH,false));
    SDL_UpdateJoysticks();
    SDL_UpdateGamepads();
    for (int i=0;i<1000 && (data.buttons & BTN_CROSS);++i) { SDL_Delay(1); assert(pad_read_state(1,&data)==0); }
    assert(!(data.buttons & BTN_CROSS));
    puts("PASS: the game goes on with the last input while SDL looks at the controllers");
}
/* Ethan, two real controllers (2026-12-02): the second one pressed Cross before Start, became player 1's controller, and
 * Start on it then only paused the game. Uses nothing of the fix, so it also builds with the code before it. */
static void test_second_pad_presses_cross_first(SDL_Joystick *p1_joystick) {
    PadData data;
    vpad_button(p1_joystick,SDL_GAMEPAD_BUTTON_TOUCHPAD,0);
    assert(SDL_SetJoystickVirtualTouchpad(p1_joystick,0,1,false,0,0,0));
    coop_reset();
    assert(pad_open(2,0,0,NULL)==2);
    reads_for(20000);
    vpad_tap(p1_joystick,SDL_GAMEPAD_BUTTON_SOUTH); /* player 1 plays with its controller */
    SDL_Gamepad *p1=current_gamepad();
    assert(p1 && SDL_GetGamepadJoystick(p1)==p1_joystick);
    SDL_Joystick *jb; SDL_JoystickID b=vpad_attach("coop test B",&jb);
    reads_for(100000);
    vpad_button(jb,SDL_GAMEPAD_BUTTON_SOUTH,1);
    reads_for(140000);
    assert(current_gamepad()==p1);                                           /* fails before the fix */
    assert(pad_read_state(1,&data)==0 && !(data.buttons & BTN_CROSS));
    vpad_button(jb,SDL_GAMEPAD_BUTTON_SOUTH,0);
    reads_for(60000);
    assert(SDL_SetJoystickVirtualAxis(jb,SDL_GAMEPAD_AXIS_LEFTX,30000));
    reads_for(60000);
    assert(current_gamepad()==p1);
    assert(SDL_SetJoystickVirtualAxis(jb,SDL_GAMEPAD_AXIS_LEFTX,0));
    reads_for(60000);
    vpad_button(jb,SDL_GAMEPAD_BUTTON_START,1);
    for (int i=0;i<8;++i) { /* the join press never reaches player 1 (no pause) nor player 2 */
        assert(pad_read_state(1,&data)==0 && !(data.buttons & BTN_OPTIONS));
        assert(pad_read_state(2,&data)==0 && !(data.buttons & BTN_OPTIONS));
        usleep(20000);
    }
    assert(logged_in[2] && local[1].pad && current_gamepad()==p1);
    vpad_button(jb,SDL_GAMEPAD_BUTTON_START,0);
    reads_for(20000);
    vpad_detach(b,jb);
    reads_for(400000);
    assert(!logged_in[2] && pad_close(2)==0);
    puts("PASS: co-op: the second controller presses Cross, moves its stick, then Start: joins as player 2, no pause");
}
#ifndef REGRESSION_ONLY
static void notices_reset(void) { coop_notice_count=0; coop_notice_last=0; notices=0; }
/* Who player 1's controller is, with local co-op on. */
static void test_player1_controller(SDL_Joystick **p1_joystick, SDL_JoystickID *p1_id) {
    PadData data;
    coop_reset();
    reads_for(20000);
    vpad_tap(*p1_joystick,SDL_GAMEPAD_BUTTON_SOUTH);
    SDL_Joystick *jb, *jc, *jd;

    /* The notice: once per connection, not for the join press itself, not with co-op off. */
    notices_reset();
    SDL_JoystickID b=vpad_attach("coop test B",&jb);
    reads_for(60000);
    vpad_tap(jb,SDL_GAMEPAD_BUTTON_SOUTH);
    assert(notices==1 && strstr(notice_text,"join as player 2"));
    coop_notice_last=0;
    vpad_tap(jb,SDL_GAMEPAD_BUTTON_SOUTH);
    assert(notices==1);
    vpad_detach(b,jb);
    b=vpad_attach("coop test B",&jb); /* a new connection, but too soon after the last notice */
    coop_notice_last=now_us();
    reads_for(60000);
    vpad_tap(jb,SDL_GAMEPAD_BUTTON_SOUTH);
    assert(notices==1);
    coop_notice_last=0; /* later, at its next press */
    vpad_tap(jb,SDL_GAMEPAD_BUTTON_SOUTH);
    assert(notices==2);
    vpad_detach(b,jb);
    notices_reset();
    b=vpad_attach("coop test B",&jb);
    reads_for(60000);
    capture=1; /* the menu is open: not in play */
    vpad_tap(jb,SDL_GAMEPAD_BUTTON_SOUTH);
    capture=0;
    reads_for(20000);
    assert(notices==0);
    vpad_tap(jb,SDL_GAMEPAD_BUTTON_START); /* the join press itself: no notice */
    assert(logged_in[2] && notices==0);
    vpad_tap(jb,SDL_GAMEPAD_BUTTON_SOUTH); /* a joined player's: none */
    assert(notices==0);
    local[2].joined=local[3].joined=1; local[2].pad=local[3].pad=local[1].pad; /* full */
    SDL_JoystickID c=vpad_attach("coop test C",&jc);
    reads_for(60000);
    vpad_tap(jc,SDL_GAMEPAD_BUTTON_SOUTH);
    assert(notices==0);
    local[2].joined=local[3].joined=0; local[2].pad=local[3].pad=NULL;
    vpad_detach(c,jc);
    vpad_detach(b,jb);
    reads_for(400000);
    assert(!logged_in[2]);
    stub_local_coop=0;
    b=vpad_attach("coop test B",&jb);
    reads_for(60000);
    vpad_tap(jb,SDL_GAMEPAD_BUTTON_SOUTH);
    assert(notices==0 && SDL_GetGamepadJoystick(current_gamepad())==jb); /* off: player 1 follows, as before */
    vpad_tap(*p1_joystick,SDL_GAMEPAD_BUTTON_SOUTH);
    assert(SDL_GetGamepadJoystick(current_gamepad())==*p1_joystick);
    vpad_detach(b,jb);
    stub_local_coop=1;
    reads_for(20000);
    puts("PASS: player 1: the join notice (once per connection, limited; not for a join, full, off or in the menu)");

    /* A mirror of player 1's controller (DS4Windows, Steam Input): no notice, no player, no takeover; once it is known
     * as one, player 1 keeps control through it when its own controller goes silent. */
    notices_reset();
    b=vpad_attach("coop test B",&jb);
    reads_for(60000);
    for (int i=0;i<6;++i) {
        vpad_button(i&1 ? jb : *p1_joystick,SDL_GAMEPAD_BUTTON_SOUTH,1); /* either one first */
        reads_for(0);
        vpad_button(i&1 ? *p1_joystick : jb,SDL_GAMEPAD_BUTTON_SOUTH,1);
        reads_for(40000);
        vpad_button(*p1_joystick,SDL_GAMEPAD_BUTTON_SOUTH,0);
        vpad_button(jb,SDL_GAMEPAD_BUTTON_SOUTH,0);
        reads_for(140000);
        assert(SDL_GetGamepadJoystick(current_gamepad())==*p1_joystick);
    }
    assert(notices==0 && !logged_in[2]);
    vpad_button(jb,SDL_GAMEPAD_BUTTON_START,1); /* only the mirror still sends: not a guest, player 1 has it */
    reads_for(160000);
    assert(!logged_in[2] && notices==0 && SDL_GetGamepadJoystick(current_gamepad())==jb);
    vpad_button(jb,SDL_GAMEPAD_BUTTON_START,0);
    reads_for(40000);
    vpad_tap(jb,SDL_GAMEPAD_BUTTON_SOUTH);
    vpad_detach(b,jb); /* the mirror (now player 1's) goes: player 1 has the real one again */
    reads_for(20000);
    assert(SDL_GetGamepadJoystick(current_gamepad())==*p1_joystick);
    reads_for(400000);
    puts("PASS: player 1: a mirror is no guest and gets no notice; player 1 keeps control through it");

    /* A friend's controller is no mirror, even when some presses fall together. */
    vpad_tap(*p1_joystick,SDL_GAMEPAD_BUTTON_SOUTH);
    b=vpad_attach("coop test B",&jb);
    reads_for(60000);
    vpad_tap(*p1_joystick,SDL_GAMEPAD_BUTTON_SOUTH); /* a press it does not share */
    for (int i=0;i<8;++i) {
        vpad_button(*p1_joystick,SDL_GAMEPAD_BUTTON_SOUTH,1);
        vpad_button(jb,SDL_GAMEPAD_BUTTON_SOUTH,1);
        reads_for(40000);
        vpad_button(*p1_joystick,SDL_GAMEPAD_BUTTON_SOUTH,0);
        vpad_button(jb,SDL_GAMEPAD_BUTTON_SOUTH,0);
        reads_for(140000);
    }
    vpad_tap(jb,SDL_GAMEPAD_BUTTON_EAST);
    assert(SDL_GetGamepadJoystick(current_gamepad())==*p1_joystick);
    vpad_tap(jb,SDL_GAMEPAD_BUTTON_START);
    assert(logged_in[2]);
    puts("PASS: player 1: presses that fall together do not make a friend's controller a mirror");

    /* Player 1's controller drops (Bluetooth) while another is free, and is back within the grace time: player 1's
     * again, also when the free one was pressed meanwhile. Player 2 stays. */
    c=vpad_attach("coop test C",&jc);
    reads_for(60000);
    vpad_detach(*p1_id,*p1_joystick);
    reads_for(0); /* short: all of this has to fit in the grace time (300 ms here) */
    assert(SDL_GetGamepadJoystick(current_gamepad())==jc && logged_in[2]);
    vpad_button(jc,SDL_GAMEPAD_BUTTON_SOUTH,1);
    reads_for(0);
    vpad_button(jc,SDL_GAMEPAD_BUTTON_SOUTH,0);
    reads_for(0);
    assert(p1_locked() && p1_used_id==SDL_GetGamepadID(gamepad)); /* the lent one was used */
    *p1_id=vpad_attach("bbport test controller",p1_joystick);
    reads_for(20000);
    assert(SDL_GetGamepadJoystick(current_gamepad())==*p1_joystick && logged_in[2]);
    vpad_tap(jc,SDL_GAMEPAD_BUTTON_SOUTH);
    assert(SDL_GetGamepadJoystick(current_gamepad())==*p1_joystick);
    /* Gone for longer (asleep): the free one is only lent to player 1; woken with PS, player 1's own has it again. */
    vpad_detach(*p1_id,*p1_joystick);
    reads_for(400000);
    assert(SDL_GetGamepadJoystick(current_gamepad())==jc);
    *p1_id=vpad_attach("bbport test controller",p1_joystick);
    reads_for(60000);
    vpad_tap(*p1_joystick,SDL_GAMEPAD_BUTTON_GUIDE);
    assert(SDL_GetGamepadJoystick(current_gamepad())==*p1_joystick && !logged_in[3]);
    /* A single player who swaps: unplugs the first, plays on with the other; the first one waits to join then. */
    vpad_detach(*p1_id,*p1_joystick);
    reads_for(400000);
    vpad_tap(jc,SDL_GAMEPAD_BUTTON_SOUTH);
    assert(SDL_GetGamepadJoystick(current_gamepad())==jc);
    *p1_id=vpad_attach("bbport test controller",p1_joystick);
    reads_for(60000);
    vpad_tap(*p1_joystick,SDL_GAMEPAD_BUTTON_SOUTH);
    assert(SDL_GetGamepadJoystick(current_gamepad())==jc);
    vpad_detach(c,jc);
    reads_for(20000);
    assert(SDL_GetGamepadJoystick(current_gamepad())==*p1_joystick);
    vpad_detach(b,jb);
    reads_for(400000);
    assert(!logged_in[2]);
    puts("PASS: player 1: a dropped, sleeping or swapped controller");

    /* A controller that was only assigned (a silent wheel or virtual pad, or a keyboard player's): the one really used
     * takes over with any button, Start too (no ghost player 2); an axis held since it was connected is no use. */
    vpad_detach(*p1_id,*p1_joystick);
    reads_for(400000);
    b=vpad_attach("coop test B",&jb); /* silent, assigned first */
    reads_for(60000);
    assert(SDL_GetGamepadJoystick(current_gamepad())==jb);
    c=vpad_attach("coop test C",&jc);
    assert(SDL_SetJoystickVirtualAxis(jc,SDL_GAMEPAD_AXIS_LEFTY,32767)); /* a wheel's pedal, held from the start */
    SDL_UpdateJoysticks();
    SDL_UpdateGamepads();
    reads_for(100000);
    assert(SDL_GetGamepadJoystick(current_gamepad())==jb);
    *p1_id=vpad_attach("bbport test controller",p1_joystick);
    reads_for(60000);
    vpad_button(*p1_joystick,SDL_GAMEPAD_BUTTON_START,1);
    reads_for(160000);
    assert(SDL_GetGamepadJoystick(current_gamepad())==*p1_joystick && !logged_in[2]);
    assert(pad_read_state(1,&data)==0 && (data.buttons & BTN_OPTIONS));
    vpad_button(*p1_joystick,SDL_GAMEPAD_BUTTON_START,0);
    reads_for(60000);
    puts("PASS: player 1: a controller only assigned gives way to the one used, with Start too");

    /* Players page: player 1's controller chosen by hand, and nobody's ("none"): then the first free one may join. */
    char guid[64];
    SDL_GUIDToString(SDL_GetGamepadGUIDForID(b),guid,sizeof(guid));
    snprintf(pad_choice[0],sizeof(pad_choice[0]),"%s|x|0",guid);
    reads_for(40000);
    SDL_Gamepad *chosen=pad_chosen(0);
    assert(chosen && current_gamepad()==chosen);
    SDL_JoystickID d=vpad_attach("coop test D",&jd);
    reads_for(60000);
    vpad_tap(jd,SDL_GAMEPAD_BUTTON_SOUTH);
    assert(current_gamepad()==chosen);
    vpad_tap(jd,SDL_GAMEPAD_BUTTON_START);
    assert(logged_in[2] && current_gamepad()==chosen);
    strcpy(pad_choice[0],"none");
    reads_for(40000);
    assert(!current_gamepad());
    vpad_tap(*p1_joystick,SDL_GAMEPAD_BUTTON_START);
    assert(!current_gamepad() && logged_in[3]);
    strcpy(pad_choice[0],"auto");
    vpad_detach(d,jd);
    vpad_detach(c,jc);
    vpad_detach(b,jb);
    vpad_detach(*p1_id,*p1_joystick);
    reads_for(400000);
    assert(!logged_in[2] && !logged_in[3] && !current_gamepad());
    *p1_id=vpad_attach("bbport test controller",p1_joystick);
    reads_for(60000);
    puts("PASS: player 1: the Players page's choice and none");
}
#endif
/* `p1_joystick` is player 1's controller (the test controller above). */
static void test_console_joining(SDL_Joystick *p1_joystick) {
    PadData data;
    /* The tests above leave the touchpad click and a finger down: player 1's controller would count as in use for ever
     * and never follow another one, so the checks below would prove nothing. */
    /* (test_second_pad_presses_cross_first let go of both.) */
    assert(gamepad && !pad_in_use(gamepad));
    coop_reset();
    vpad_tap(p1_joystick,SDL_GAMEPAD_BUTTON_SOUTH); /* player 1 uses it: from here on nobody else's takes over */
    assert(coop_dynamic() && local_players()==4);
    /* The game opens users 2-4 when they log in; all three handles exist. */
    assert(pad_open(2,0,0,NULL)==2 && pad_open(3,0,0,NULL)==3 && pad_open(4,0,0,NULL)==4);
    SDL_Gamepad *p1=current_gamepad();
    assert(p1 && SDL_GetGamepadJoystick(p1)==p1_joystick);

    /* A second controller connected: nobody joins until it presses Options/Start. */
    SDL_Joystick *jb; SDL_JoystickID b=vpad_attach("coop test B",&jb);
    reads_for(200000);
    assert(!logged_in[2] && pad_read_state(2,&data)==0 && !data.connected);
    /* Options/Start on it: not player 1's (it does not follow a joining controller); joins after the confirm time. */
    vpad_button(jb,SDL_GAMEPAD_BUTTON_START,1);
    pad_read_state(1,&data);
    assert(current_gamepad()==p1 && !(data.buttons & BTN_OPTIONS) && !logged_in[2]);
    reads_for(140000);
    assert(logged_in[2] && local[1].joined && local[1].pad);
    /* The join press itself is not player 2's first press (no pause menu): hidden until let go. */
    assert(pad_read_state(2,&data)==0 && data.connected && !(data.buttons & BTN_OPTIONS));
    vpad_button(jb,SDL_GAMEPAD_BUTTON_START,0);
    reads_for(0);
    vpad_button(jb,SDL_GAMEPAD_BUTTON_SOUTH,1);
    assert(pad_read_state(2,&data)==0 && (data.buttons & BTN_CROSS));
    assert(pad_read_state(1,&data)==0 && !(data.buttons & BTN_CROSS) && current_gamepad()==p1);
    vpad_button(jb,SDL_GAMEPAD_BUTTON_SOUTH,0);
    puts("PASS: co-op: a further controller joins with Options/Start (user 2 LOGIN), its press hidden, player 1 kept");

    /* A mirrored controller (DS4Windows, Steam Input): player 1's controller presses Options with it -> no join. */
    SDL_Joystick *jc; SDL_JoystickID c=vpad_attach("coop test C",&jc);
    vpad_button(p1_joystick,SDL_GAMEPAD_BUTTON_START,1);
    vpad_button(jc,SDL_GAMEPAD_BUTTON_START,1);
    reads_for(200000);
    assert(!logged_in[3] && !local[2].joined);
    vpad_button(p1_joystick,SDL_GAMEPAD_BUTTON_START,0);
    vpad_button(jc,SDL_GAMEPAD_BUTTON_START,0);
    reads_for(40000);
    /* The same press a moment later than player 1's (the mirror updates a few ms after the real one). */
    vpad_button(jc,SDL_GAMEPAD_BUTTON_START,1);
    reads_for(20000);
    vpad_button(p1_joystick,SDL_GAMEPAD_BUTTON_START,1);
    reads_for(160000);
    assert(!logged_in[3]);
    vpad_button(p1_joystick,SDL_GAMEPAD_BUTTON_START,0);
    vpad_button(jc,SDL_GAMEPAD_BUTTON_START,0);
    reads_for(40000);
    /* Two free controllers pressing together (a mirrored pair nobody has yet): only one joins. */
    SDL_Joystick *jd; SDL_JoystickID dd=vpad_attach("coop test D",&jd);
    vpad_button(jc,SDL_GAMEPAD_BUTTON_START,1);
    vpad_button(jd,SDL_GAMEPAD_BUTTON_START,1);
    reads_for(200000);
    assert(logged_in[3] && !logged_in[4]);
    vpad_button(jc,SDL_GAMEPAD_BUTTON_START,0);
    vpad_button(jd,SDL_GAMEPAD_BUTTON_START,0);
    reads_for(40000);
    /* PS/Guide joins too (the one of C and D that did not join, now on its own). */
    SDL_Joystick *other=local_player_owns(SDL_GetGamepadFromID(c)) ? jd : jc;
    vpad_button(other,SDL_GAMEPAD_BUTTON_GUIDE,1);
    reads_for(160000);
    assert(logged_in[4]);
    vpad_button(other,SDL_GAMEPAD_BUTTON_GUIDE,0);
    puts("PASS: co-op: mirrored presses do not make a player; PS/Guide joins; up to 4 players");

    /* Unplugged: still logged in for the grace time (pad not connected), the same controller back takes it again
     * without a press; gone for longer: LOGOUT. */
    vpad_detach(b,jb);
    reads_for(100000);
    assert(logged_in[2] && pad_read_state(2,&data)==0 && !data.connected);
    b=vpad_attach("coop test B",&jb);
    reads_for(40000);
    assert(logged_in[2] && local[1].pad && pad_read_state(2,&data)==0 && data.connected && !local[1].gone_since);
    vpad_detach(b,jb);
    reads_for(400000);
    assert(!logged_in[2] && !local[1].joined && pad_read_state(2,&data)==0 && !data.connected);
    assert(logged_in[3] && logged_in[4]); /* the others stay */
    /* Plugged in again mid-game: joins as the lowest free player (2) with a press. */
    b=vpad_attach("coop test B",&jb);
    reads_for(100000);
    assert(!logged_in[2]);
    vpad_button(jb,SDL_GAMEPAD_BUTTON_START,1);
    reads_for(160000);
    assert(logged_in[2] && local[1].pad);
    vpad_button(jb,SDL_GAMEPAD_BUTTON_START,0);
    /* All four play: a fifth controller's press finds no free player. */
    SDL_Joystick *je; SDL_JoystickID e=vpad_attach("coop test E",&je);
    vpad_button(je,SDL_GAMEPAD_BUTTON_START,1);
    reads_for(160000);
    assert(!local_player_owns(SDL_GetGamepadFromID(e)) && current_gamepad()==p1);
    vpad_button(je,SDL_GAMEPAD_BUTTON_START,0);
    vpad_detach(e,je);
    puts("PASS: co-op: unplug keeps the player for the grace time, same controller back, then LOGOUT; re-plug joins");

    vpad_detach(b,jb);
    vpad_detach(c,jc);
    vpad_detach(dd,jd);
    reads_for(400000); /* the grace time counts from the read that finds them gone */
    assert(!logged_in[2] && !logged_in[3] && !logged_in[4]);

    /* The "Local co-op" switch off (lbppc.ini local_coop=0): as from the start, Start joins nobody and the controller
     * drives player 1; a player the Players page gave the keyboard leaves it to player 1. */
    stub_local_coop=0;
    stub_keyboard_player=2;
    b=vpad_attach("coop test B",&jb);
    reads_for(40000);
    assert(runtime_pad_player(0,NULL)==1 && keyboard_player()==1 && !logged_in[2]);
    vpad_button(jb,SDL_GAMEPAD_BUTTON_START,1);
    reads_for(160000);
    assert(!logged_in[2] && !local[1].pad && SDL_GetGamepadJoystick(current_gamepad())==jb);
    assert(pad_read_state(1,&data)==0 && (data.buttons & BTN_OPTIONS));
    vpad_button(jb,SDL_GAMEPAD_BUTTON_START,0);
    stub_keyboard_player=1;
    /* Player 1 back on its own controller, then on again: a press held since before does not join, a new one does. */
    vpad_button(p1_joystick,SDL_GAMEPAD_BUTTON_EAST,1);
    reads_for(20000);
    vpad_button(p1_joystick,SDL_GAMEPAD_BUTTON_EAST,0);
    assert(current_gamepad()==p1);
    vpad_button(p1_joystick,SDL_GAMEPAD_BUTTON_EAST,1); /* player 1 busy: it does not follow the held Start */
    vpad_button(jb,SDL_GAMEPAD_BUTTON_START,1);
    reads_for(40000);
    stub_local_coop=1;
    reads_for(160000);
    assert(!logged_in[2] && runtime_pad_player(0,NULL)==4);
    vpad_button(p1_joystick,SDL_GAMEPAD_BUTTON_EAST,0);
    vpad_button(jb,SDL_GAMEPAD_BUTTON_START,0);
    reads_for(20000);
    vpad_button(jb,SDL_GAMEPAD_BUTTON_START,1);
    reads_for(160000);
    assert(logged_in[2] && local[1].pad);
    vpad_button(jb,SDL_GAMEPAD_BUTTON_START,0);
    reads_for(20000);
    /* Off in play: the guest leaves through LOGOUT at once; its controller can drive player 1. */
    stub_local_coop=0;
    reads_for(0);
    assert(!logged_in[2] && !local[1].joined && !local[1].pad);
    assert(pad_read_state(2,&data)==0 && !data.connected);
    vpad_button(jb,SDL_GAMEPAD_BUTTON_SOUTH,1);
    assert(pad_read_state(1,&data)==0 && (data.buttons & BTN_CROSS));
    vpad_button(jb,SDL_GAMEPAD_BUTTON_SOUTH,0);
    /* On again; the guest joins, its controller goes, and off in the grace time: LOGOUT now, and the controller coming
     * back is nobody's until it presses again. */
    vpad_button(p1_joystick,SDL_GAMEPAD_BUTTON_EAST,1);
    reads_for(20000);
    vpad_button(p1_joystick,SDL_GAMEPAD_BUTTON_EAST,0);
    stub_local_coop=1;
    reads_for(20000);
    vpad_button(jb,SDL_GAMEPAD_BUTTON_START,1);
    reads_for(160000);
    assert(logged_in[2]);
    vpad_detach(b,jb);
    reads_for(40000);
    assert(logged_in[2] && local[1].gone_since);
    stub_local_coop=0;
    reads_for(0);
    assert(!logged_in[2] && !local[1].gone_since);
    stub_local_coop=1;
    b=vpad_attach("coop test B",&jb);
    reads_for(100000);
    assert(!logged_in[2] && !local[1].pad);
    vpad_detach(b,jb);
    reads_for(20000);
    for (int h=2;h<=4;++h) assert(pad_close(h)==0);
    puts("PASS: co-op switch: off at start, on, off with a guest and in its grace time, held presses do not join");

    /* LBPPC_LOCAL_PLAYERS wins over the switch: a fixed 2 gives player 2 a controller with local_coop=0. */
    stub_local_coop=0;
    setenv("LBPPC_LOCAL_PLAYERS","2",1);
    local_player_count=0;
    memset(local,0,sizeof(local));
    assert(!coop_dynamic() && !coop_off() && local_players()==2);
    b=vpad_attach("coop test B",&jb);
    reads_for(20000);
    assert(logged_in[2] && local[1].pad);
    vpad_detach(b,jb);
    reads_for(20000);
    assert(!logged_in[2]);
    stub_local_coop=1;
    puts("PASS: co-op switch: LBPPC_LOCAL_PLAYERS wins");

    /* LBPPC_LOCAL_PLAYERS=1 (the tester's switch): one player, a press joins nobody, users 2-4 have no pad. */
    setenv("LBPPC_LOCAL_PLAYERS","1",1);
    local_player_count=0;
    assert(!coop_dynamic() && local_players()==1 && pad_open(2,0,0,NULL)==ERR_INVALID_ARG);
    b=vpad_attach("coop test B",&jb);
    vpad_button(jb,SDL_GAMEPAD_BUTTON_START,1);
    reads_for(160000);
    assert(!logged_in[2] && !local[1].pad); /* (player 1 may follow it, as before) */
    vpad_button(jb,SDL_GAMEPAD_BUTTON_START,0);
    vpad_detach(b,jb);
    reads_for(20000);
    puts("PASS: co-op: LBPPC_LOCAL_PLAYERS=1 keeps one player");
}

int main(void) {
    pad_wait_ms=2000;
    test_binding_evaluation();
    test_alt_enter_hidden();
    test_combos();
    test_socd_and_release_delay();
    test_digital_stick_shape();
    test_mouse_to_axis();
    test_mouse_read_pattern();
    test_mouse_buttons_and_wheel();

    char path[]="/tmp/bbport-pad-test-XXXXXX";
    int fd=mkstemp(path);
    assert(fd>=0);
    close(fd);
    setenv("BB_PAD_FILE",path,1);
    setenv("SDL_VIDEODRIVER","dummy",1);
    setenv("LBPPC_LOCAL_PLAYERS","2",1); /* player 2 gets a second controller (merge step I1) */
    /* Only the virtual test controller is a gamepad, whatever is plugged in. */
    SDL_SetHint(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT,"0x1d50/0x6189");
    assert(SDL_Init(SDL_INIT_VIDEO|SDL_INIT_GAMEPAD));
    assert(pad_init()==0 && pad_open(1,0,0,NULL)==1);
    test_custom_binding_config();
    test_reload_on_f8();
    test_mouse_end_to_end();
    PadData data;
    inject(path,"cross l3 touchpad_left");
    assert(pad_read_state(1,&data)==0);
    assert((data.buttons & (BTN_CROSS|BTN_L3|BTN_TOUCHPAD))==(BTN_CROSS|BTN_L3|BTN_TOUCHPAD));
    /* A new touch gets a new id (1..127), as from a DualShock 4: the game ignores id 0. */
    assert(data.touch_count==1 && data.touches[0].x==480 && data.touches[0].y==471 && data.touches[0].id==1);
    inject(path,"touchpad_right");
    assert(pad_read_state(1,&data)==0 && data.touch_count==1 && data.touches[0].x==1440 && data.touches[0].id==1);
    inject(path,"");
    assert(pad_read_state(1,&data)==0 && data.buttons==0 && data.touch_count==0);

    SDL_VirtualJoystickTouchpadDesc touch={.nfingers=2};
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type=SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes=SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons=SDL_GAMEPAD_BUTTON_COUNT;
    desc.button_mask=(1u<<SDL_GAMEPAD_BUTTON_COUNT)-1;
    desc.axis_mask=(1u<<SDL_GAMEPAD_AXIS_COUNT)-1;
    desc.name="bbport test controller";
    desc.vendor_id=0x1d50;
    desc.product_id=0x6189;
    desc.ntouchpads=1;
    desc.touchpads=&touch;
    SDL_JoystickID id=SDL_AttachVirtualJoystick(&desc);
    assert(id!=0);
    SDL_Joystick *joystick=SDL_OpenJoystick(id);
    assert(joystick);
    assert(SDL_SetJoystickVirtualTouchpad(joystick,0,0,true,0.75f,0.5f,1.0f));
    assert(SDL_SetJoystickVirtualTouchpad(joystick,0,1,true,0.25f,1.0f,1.0f));
    assert(SDL_SetJoystickVirtualButton(joystick,SDL_GAMEPAD_BUTTON_TOUCHPAD,true));
    SDL_UpdateJoysticks();
    SDL_UpdateGamepads();
    assert(pad_read_state(1,&data)==0);
    assert(gamepad && data.touch_count==2 && (data.buttons & BTN_TOUCHPAD));
    assert(data.touches[0].x==1439 && data.touches[0].y==471 && data.touches[0].id==2);
    assert(data.touches[1].x==480 && data.touches[1].y==942 && data.touches[1].id==3);
    capture=1;
    assert(pad_read_state(1,&data)==0 && data.touch_count==0 && data.buttons==0);
    capture=0;
    assert(SDL_SetJoystickVirtualTouchpad(joystick,0,0,false,0,0,0));
    assert(SDL_SetJoystickVirtualTouchpad(joystick,0,1,false,0,0,0));
    SDL_UpdateJoysticks();
    SDL_UpdateGamepads();
    assert(pad_read_state(1,&data)==0 && data.touch_count==1 && data.touches[0].x==480);
    /* #71 (climbing teleport): a controller stick held still reads the same at every read, however close together or
     * far apart the game's reads are (2-3 a frame, irregular), and the first read after it is let go is centred: no
     * held or replayed deflection that could move Sackboy further after release. */
    assert(SDL_SetJoystickVirtualAxis(joystick,SDL_GAMEPAD_AXIS_LEFTX,20000));
    assert(SDL_SetJoystickVirtualAxis(joystick,SDL_GAMEPAD_AXIS_LEFTY,-12000));
    SDL_UpdateJoysticks();
    SDL_UpdateGamepads();
    {
        static const int gaps_us[]={0,300,16000,1000,0,33000,200,8000};
        PadData first;
        assert(pad_read_state(1,&first)==0 && first.left_x>128 && first.left_y<128);
        for (int i=0;i<40;++i) {
            if (gaps_us[i%8]) usleep(gaps_us[i%8]);
            assert(pad_read_state(1,&data)==0 && data.left_x==first.left_x && data.left_y==first.left_y);
        }
    }
    assert(SDL_SetJoystickVirtualAxis(joystick,SDL_GAMEPAD_AXIS_LEFTX,0));
    assert(SDL_SetJoystickVirtualAxis(joystick,SDL_GAMEPAD_AXIS_LEFTY,0));
    SDL_UpdateJoysticks();
    SDL_UpdateGamepads();
    assert(pad_read_state(1,&data)==0 && data.left_x==128 && data.left_y==128);
    puts("PASS: #71 controller stick: same value at every read, centred on the first read after release");

    /* Local player 2 (LBPPC_LOCAL_PLAYERS=2): its own handle; no controller of its own yet (player 1 has the one). */
    assert(pad_open(2,0,0,NULL)==2 && pad_open(2,0,0,NULL)==ERR_ALREADY_OPENED && pad_open(3,0,0,NULL)==ERR_INVALID_ARG);
    assert(pad_read_state(2,&data)==0 && !data.connected && data.buttons==0 && !logged_in[2]);
    desc.name="bbport test controller 2";
    SDL_JoystickID id2=SDL_AttachVirtualJoystick(&desc);
    assert(id2!=0);
    SDL_Joystick *joystick2=SDL_OpenJoystick(id2);
    assert(joystick2 && SDL_SetJoystickVirtualButton(joystick2,SDL_GAMEPAD_BUTTON_SOUTH,true));
    SDL_UpdateJoysticks();
    SDL_UpdateGamepads();
    assert(pad_read_state(2,&data)==0 && data.connected && (data.buttons & BTN_CROSS) && logged_in[2]);
    assert(pad_read_state(1,&data)==0 && !(data.buttons & BTN_CROSS)); /* player 1 does not follow player 2's pad */
    /* The on-screen keyboard (rexyness/LBPPC#11): while the overlay holds the game's input, the typing player's
     * controller still reads for it, and only its own; the game reads neutral. User 2's dialog is player 2's. */
    capture=1;
    Lbp3KeyboardPad typed;
    assert(runtime_pad_keyboard_read(1,&typed)==1 && (typed.buttons & BTN_CROSS));
    assert(runtime_pad_keyboard_read(0,&typed)==1 && !(typed.buttons & BTN_CROSS));
    assert(runtime_pad_keyboard_read(2,&typed)==0 && typed.buttons==0 && typed.lx==128);
    assert(pad_read_state(2,&data)==0 && !(data.buttons & BTN_CROSS));
    assert(runtime_pad_typing_player(2)==1 && runtime_pad_typing_player(1)==0 && runtime_pad_typing_player(3)==0 &&
           runtime_pad_typing_player(-1)==0);
    inject(path,"r2 rx=255"); /* BB_PAD_FILE reaches player 1's keyboard, sticks too */
    assert(runtime_pad_keyboard_read(0,&typed)==1 && (typed.buttons & BTN_R2) && typed.rx==255);
    inject(path,"");
    assert(runtime_pad_keyboard_read(0,&typed)==1 && !(typed.buttons & BTN_R2) && typed.rx==128);
    capture=0;
    assert(SDL_SetJoystickVirtualButton(joystick2,SDL_GAMEPAD_BUTTON_SOUTH,false));
    SDL_UpdateJoysticks();
    SDL_UpdateGamepads();
    assert(pad_read_state(2,&data)==0 && data.buttons==0); /* let go: the hold after the overlay ends */
    puts("PASS: on-screen keyboard: the typing player's controller under the overlay, BB_PAD_FILE for player 1");
    const uint8_t red[3]={255,0,0};
    assert(pad_light_bar(2,red)==0 && pad_light_bar(4,red)==ERR_INVALID_HANDLE);
    SDL_CloseJoystick(joystick2);
    assert(SDL_DetachVirtualJoystick(id2));
    SDL_UpdateJoysticks();
    SDL_UpdateGamepads();
    assert(pad_read_state(2,&data)==0 && !data.connected && !logged_in[2]);
    assert(pad_close(2)==0 && pad_read_state(2,&data)==ERR_INVALID_HANDLE);
    test_second_pad_presses_cross_first(joystick);
    test_controllers_looked_up(joystick);
#ifdef REGRESSION_ONLY
    return 0;
#else
    test_player1_controller(&joystick,&id);
#endif
    test_console_joining(joystick);
    SDL_CloseJoystick(joystick);
    if (gamepad) SDL_CloseGamepad(gamepad);
    gamepad=NULL;
    assert(SDL_DetachVirtualJoystick(id));
    SDL_Quit();
    unlink(path);
    puts("PASS: pad ABI, debug camera chord, left/right clicks, SDL touch coordinates, overlay capture, local player 2");
}
