// SPDX-License-Identifier: GPL-2.0-or-later
// lbppc (M-R13, settings overlay design steps 4-6): every entry of the in-game menu in one table: its page, its label,
// what it does (the description strip, or the "(?)" tooltip in the older looks) and whether it applies at once, after a
// restart, for this session only, the next time it is used, or is greyed out and why. Also the menu's seven pages and
// the mapping from the ten pages older builds saved (lbppc.ini menu_tab). No ImGui here: tests link it alone.
#pragma once

#include <string>

namespace MenuRows {

// ---- pages (design D, "Not bloated: seven pages instead of ten"), the same for every look ----
enum Page : int { PageFrameRate, PageDisplay, PageControls, PageCounter, PageGame, PageCapture, PageAbout, PageCount };
const char* PageName(int page); // "Frame rate"
const char* PageKey(int page);  // "frame_rate" (the menu file's tab=, the log)
/// lbppc.ini menu_tab as saved: SavedBase + page. Older builds saved their page number (0..9, ten pages).
constexpr int SavedBase = 20;
int SavedFromPage(int page);
/// The page a saved menu_tab opens: an older build's page number goes to the page that now holds its rows; 0 (the
/// default, and the old Picture page) and anything unknown to Frame rate (a first open lands there).
int PageFromSaved(int menu_tab);
/// The menu file's tab= and ShowTab: a page's key or name, an old page's key or name ("picture", "camera", "players",
/// "trophies", "recording"), or a page number (of the seven). -1: no such page.
int PageFromName(const std::string& name);

/// The counter is drawn while the menu is closed, and while the menu shows its Counter page (its switches show at once).
bool CounterShown(bool menu_open, int page);

/// The LBPPC look's controller rules (design D, "Controller first"), apart from ImGui:
/// a stepper's next index for left (-1) / right (+1); it stops at the ends (no wrap, so holding a direction is safe).
int StepIndex(int current, int count, int step);
/// Focus goes to the first row when the menu opens and when the page changes; once, until the next change.
struct FocusRule {
    bool was_open = false;
    int last_page = -1;
    /// Called once a frame: true when the first row takes the focus this frame.
    bool Update(bool open, int page);
};
/// Short choices (up to this many values) are steppers in the LBPPC look; longer ones keep the drop-down list.
constexpr int MaxStepperValues = 6;

// ---- rows ----
enum class State {
    Live,         ///< applies at once and is saved
    AfterRestart, ///< saved; this session keeps what it started with
    ThisSession,  ///< applies at once, not saved (by design)
    NextUse,      ///< saved; used the next time (a recording, the save list)
    Info,         ///< information only
    Greyed,       ///< cannot change now; the text says why
};
struct Status {
    State state;
    std::string text; ///< what the strip says under the description
};

/// What the rows' states depend on (the overlay fills it from BbSettings and the session; tests make their own).
struct Values {
    bool frame_rate_fixed_online = false; ///< BbSettings::FrameRateOnline(): the session is held at 30 online
    bool frame_rate_restart = false;      ///< BbSettings::FrameRateNeedsRestart(): a change waits for a restart
    bool started_at_30 = false;           ///< the session started without the extra-frame hooks
    bool online = false;                  ///< an online session (BB_ONLINE, a shadNet sign-in)
    int frame_gen = 0;                    ///< BbSettings::FrameGen*
    int dlssg_max_multiplier = 1;         ///< > 1: DLSS frame generation offered; > 2: more than 2x (RTX 50)
    bool create_hooks = false;            ///< the session has the Create / free camera hooks (Lbp3Freecam supported)
    bool mouse_create = false;            ///< lbppc.ini mouse_create (the hooks go in at the next start when on)
    /// M-R17: LBPPC_MOUSE_FREECAM_OFFLINE_ONLY=1, the rule before 0.2.0: the Create mouse, the free camera and
    /// teleport off online (the free camera is on online by default since 0.2.0, Ethan).
    bool mouse_freecam_offline_only = false;
    /// The Create mouse online too (0.2.0-beta1, Ethan; it writes the cursor into this PC's game only, so co-op could
    /// go out of step: its rows say so online). LBPPC_MOUSE_ONLINE=0 makes it false.
    bool mouse_online = true;
    /// LBPPC_TELEPORT_ONLINE=1 (a co-op test): teleport online too (offline only by default).
    bool teleport_online = false;
    bool trophies_forced_off = false;     ///< LBPPC_TROPHIES=0
    bool trophies_on = true;              ///< the Trophies switch
    bool trophy_popups_fixed = false;     ///< LBPPC_TROPHY_POPUP
    int trophy_popups = 2;                ///< BbSettings::TrophyPopups (2 automatic)
    bool trophy_key_fits = false;         ///< the trophy list has names: a key that opens this game's trophy file
    bool motion_sensors_off = false;      ///< LBPPC_MOTION_SENSORS=0
    const char* vsync_fixed = nullptr;    ///< BbSettings::VsyncFixed(): why V-Sync cannot change (VRR, BB_PRESENT_MODE)
    bool local_players_fixed = false;     ///< LBPPC_LOCAL_PLAYERS is set (a tester's switch; wins over local_coop)
    bool create_limit_fixed = false;      ///< LBPPC_LEVEL_LIMITS is set (a tester's switch; wins over create_limit)
    bool create_limit_restart = false;    ///< BbSettings::CreateLimitNeedsRestart()
    bool recording_active = false;        ///< a video is being recorded
    bool other_restart = false;           ///< another setting waits for a restart (upscaler development rows)
};

enum Id : int {
    FrameRate, CustomLimit, FrameGen, Multiplier, FitDisplay,
    DisplayMode, WindowSize, Monitor, ExclusiveMode, VSync, DrawnAt, Bloom,
    LocalCoop, PlayerController, KeyboardPlayer, PadBackground, MotionSensitivity, ButtonMapping, ResetMapping,
    MouseCreate, MouseCreateButtons, MouseCreateMenus, MouseCreateSpeed, WordSuggestions,
    ShowFps, ShowFrameTimes, ShowLatency, ShowVram, ShowGpu, ShowCpu, ShowRam, ShowGraph, ShowUpscaler,
    GraphGameFrames, ShowRamTotal, ShowVramDriver, ShowGpu3d, CounterColors,
    CounterCorner, CounterSize, CounterOpacity, CounterLayout,
    Trophies, TrophyPopups, TrophyList, SaveChooser, DiscordInGame, MuteBackground, CreateLimit, MenuLook,
    Recording, RecordingSettings, RecordingInputs, FreeCamera, Teleport, EffectCapture,
    BugReport, BugReportKey, ReportPicture,
    Version, RowCount
};

struct Row {
    Id id;
    int page;
    const char* label;       ///< at most 34 characters
    const char* description; ///< 20 to 200 characters: fits three lines of the strip at the narrowest sheet
    Status (*status)(const Values&);
};
constexpr int MaxLabel = 34, MinDescription = 20, MaxDescription = 200;

const Row& Get(Id id);
const Row* All(); ///< RowCount rows, in Id order
Status StatusOf(Id id, const Values& values);
/// The footer's restart note: what is waiting ("Frame rate: after a restart"), empty when nothing is.
std::string RestartNote(const Values& values);
/// The short word for a state ("Applies at once", "After a restart", ...).
const char* StateName(State state);

/// The About page (M-R17, Ethan: one project, made by its team as equals), after the version line: each block a
/// section heading (or null: same section) and a paragraph, dimmed or not. menu-preview lays it out too.
struct AboutBlock {
    const char* heading;
    const char* text;
    bool dim;
};
int AboutCount();
const AboutBlock& About(int index);

} // namespace MenuRows
