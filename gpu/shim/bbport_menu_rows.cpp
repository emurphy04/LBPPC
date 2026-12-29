// SPDX-License-Identifier: GPL-2.0-or-later
// lbppc (M-R13): see bbport_menu_rows.h. The (check) rows of the design's table C were confirmed by their readers:
// player_pad_version, keyboard_player, pad_background and gyro_sensitivity are read by runtime_pad.c on every sample
// (lbp3_api_union.cpp), discord_in_game by runtime_discord.c each update, the recording's settings when a recording
// starts (lbp3_record.cpp; the page greys them while one runs): live, live, live, live, live, next recording.
#include "bbport_menu_rows.h"

#include <cstdlib>
#include <cstring>

namespace MenuRows {

namespace {

// M-R17 (Ethan): the Counter page is "Stats" for players; its key stays "counter" (the menu file's tab=, the log,
// lbppc.ini menu_tab numbers), and "stats" names it too (PageFromName).
constexpr const char* PageNames[PageCount] = {"Frame rate", "Display", "Controls", "Stats",
                                              "Game",       "Capture", "About"};
constexpr const char* PageKeys[PageCount] = {"frame_rate", "display", "controls", "counter", "game", "capture", "about"};

// Older builds' ten pages (menu_tab 0..9) and the page that now holds their rows.
struct OldPage {
    const char* key;
    const char* name;
    int page;
};
// menu_tab 0 is also the default (a menu never opened, or left on Picture, which held one switch for players): the
// saved number opens Frame rate, where a first open lands (PageFromSaved); the name "picture" opens Display.
constexpr int OldPictureSaved = PageFrameRate;
constexpr OldPage OldPages[] = {
    {"picture", "Picture", PageDisplay},     {"frame_rate", "Frame rate", PageFrameRate},
    {"display", "Display", PageDisplay},     {"camera", "Camera", PageCapture},
    {"controls", "Controls", PageControls},  {"counter", "Counter", PageCounter},
    {"players", "Players", PageControls},    {"trophies", "Trophies", PageGame},
    {"recording", "Recording", PageCapture}, {"about", "About", PageAbout},
};

Status Live(const Values&) {
    return {State::Live, "Applies at once."};
}
Status Info(const Values&) {
    return {State::Info, ""};
}

Status FrameRateStatus(const Values& v) {
    if (v.frame_rate_fixed_online) {
        return {State::Greyed, "30 online: online games keep the original rate (LBPPC_60FPS_ONLINE=0)."};
    }
    if (v.frame_rate_restart) {
        return {State::AfterRestart, "After a restart: this session keeps the rate it started with."};
    }
    if (v.started_at_30) {
        return {State::AfterRestart, "This session started at 30: a change from 30 applies after a restart."};
    }
    return {State::Live, "Applies at once."};
}
Status FrameGenStatus(const Values& v) {
    return {State::Live, v.dlssg_max_multiplier > 1 ? "Applies at once. Shows in the game, not in menus."
                                                    : "Applies at once. Shows in the game, not in menus. DLSS needs a "
                                                      "GeForce RTX 40 or 50."};
}
Status MultiplierStatus(const Values& v) {
    if (v.frame_gen != 2 /* BbSettings::FrameGenDlss */ || v.dlssg_max_multiplier <= 2) {
        return {State::Greyed, "2x with FSR 3.1 and RTX 40: more needs DLSS on a GeForce RTX 50."};
    }
    return {State::Live, "Applies at once."};
}
Status FitStatus(const Values& v) {
    if (v.frame_gen == 0) {
        return {State::Greyed, "Only while frame generation is on."};
    }
    return {State::Live, "Applies at once."};
}
Status ThisSession(const Values&) {
    return {State::ThisSession, "For this session. The launcher's Display and Resolution choose how the game starts."};
}
Status DrawnAtStatus(const Values&) {
    return {State::Info, "Resolution is set in the launcher."};
}
Status VsyncStatus(const Values& v) {
    if (v.vsync_fixed) {
        return {State::Greyed, v.vsync_fixed};
    }
    return {State::Live, "Applies at once."};
}
Status MotionStatus(const Values& v) {
    if (v.motion_sensors_off) {
        return {State::Greyed, "Motion sensors are off for this session (LBPPC_MOTION_SENSORS=0)."};
    }
    return {State::Live, "Applies at once."};
}
Status LocalCoopStatus(const Values& v) {
    if (v.local_players_fixed) {
        return {State::Greyed, "Set for this session by LBPPC_LOCAL_PLAYERS (beta.env)."};
    }
    return {State::Live, "Applies at once. Off: players who joined leave."};
}
// M-R17 (Ethan): the free camera works online too; LBPPC_MOUSE_FREECAM_OFFLINE_ONLY=1 keeps it offline only, as
// before 0.2.0.
bool OffOnline(const Values& v) {
    return v.online && v.mouse_freecam_offline_only;
}
// The Create mouse writes the cursor into this PC's game only, which could put lockstep co-op out of step. Online too
// since 0.2.0-beta1 (Ethan), with a note asking to tell us; LBPPC_MOUSE_ONLINE=0 or LBPPC_MOUSE_FREECAM_OFFLINE_ONLY=1
// keep it offline only.
bool MouseOffOnline(const Values& v) {
    return v.online && (v.mouse_freecam_offline_only || !v.mouse_online);
}
const char* const kMouseOnlineNote = "Online: new, tell us if co-op goes out of step.";
Status MouseCreateStatus(const Values& v) {
    if (MouseOffOnline(v)) {
        return {State::Greyed, "Offline only (LBPPC_MOUSE_ONLINE=0 or LBPPC_MOUSE_FREECAM_OFFLINE_ONLY=1)."};
    }
    if (!v.create_hooks) {
        return {State::AfterRestart, "After a restart: the Create hooks go in when the game starts with it on."};
    }
    return {State::Live, v.online ? kMouseOnlineNote : "Applies at once."};
}
Status CounterStatus(const Values&) {
    return {State::Live, "Applies at once; the stats show while this page is open."};
}
Status LatencyStatus(const Values&) {
    return {State::Live, "Applies at once. Shows -- unless low latency (launcher) is on."};
}
Status VramStatus(const Values&) {
    return {State::Live, "Applies at once. Appears a few seconds after the game starts drawing."};
}
Status TrophiesStatus(const Values& v) {
    if (v.trophies_forced_off) {
        return {State::Greyed, "Off for this session (LBPPC_TROPHIES=0)."};
    }
    return {State::Live, "Applies at once."};
}
Status SaveChooserStatus(const Values&) {
    return {State::NextUse, "Used the next time the game asks which save to load."};
}
Status CreateLimitStatus(const Values& v) {
    if (v.create_limit_fixed) {
        return {State::Greyed, "Set for this session by LBPPC_LEVEL_LIMITS (beta.env)."};
    }
    if (v.online) {
        return {State::Greyed, "Normal while online: everyone in a level needs the same limit."};
    }
    return {State::AfterRestart, "After a restart. A level built past the normal limit may not work on a PS4."};
}
Status MuteStatus(const Values&) {
    return {State::Live, "Applies at once: you hear it when you switch to another window."};
}
Status RecordingStatus(const Values&) {
    return {State::Live, "Applies at once. F9 starts and stops."};
}
Status RecordingSettingsStatus(const Values& v) {
    if (v.recording_active) {
        return {State::Greyed, "Used by the next recording: wait until this one stops."};
    }
    return {State::NextUse, "Used by the next recording."};
}
Status CameraStatus(const Values& v) {
    if (OffOnline(v)) {
        return {State::Greyed, "Off online (LBPPC_MOUSE_FREECAM_OFFLINE_ONLY=1)."};
    }
    if (!v.create_hooks) {
        return {State::Greyed, "Not on in this session."};
    }
    return {State::Live, "Applies at once."};
}
// Teleport calls the game's TeleportSackthings on this PC only (not a cursor write like the mouse): offline only for
// now, LBPPC_TELEPORT_ONLINE=1 for a co-op test (src/runtime_lbp3_60fps.c tp_online_blocked).
Status TeleportStatus(const Values& v) {
    if (v.online && (v.mouse_freecam_offline_only || !v.teleport_online)) {
        return {State::Greyed, "Offline for now: online it could put co-op out of step."};
    }
    Status status = CameraStatus(v);
    if (status.state == State::Live && v.online) {
        status.text = kMouseOnlineNote;
    }
    return status;
}
Status ReportStatus(const Values&) {
    return {State::Live, "The report is a file on this PC; nothing is sent."};
}

const Row Rows[RowCount] = {
    // Frame rate
    {FrameRate, PageFrameRate, "Frame rate",
     "How many pictures a second the game draws: 30 is the original. The game still steps 30 times a second, so it "
     "plays at the right speed; the rest are drawn in between.",
     FrameRateStatus},
    {CustomLimit, PageFrameRate, "Custom limit",
     "A frame rate of your own between 31 and 1000, for displays with an unusual refresh rate.", FrameRateStatus},
    {FrameGen, PageFrameRate, "Frame generation",
     "Shows a generated picture between two of the game's: 60 looks like 120. FSR 3.1 works on any graphics card; DLSS "
     "needs a GeForce RTX 40 or 50. Adds a little input latency.",
     FrameGenStatus},
    {Multiplier, PageFrameRate, "Multiplier",
     "How many pictures frame generation shows for each of the game's frames: up to 4 with DLSS on a GeForce RTX 50.",
     MultiplierStatus},
    {FitDisplay, PageFrameRate, "Fit to display refresh",
     "Never more pictures than your display shows: when the game runs faster, fewer are generated and the graphics "
     "card does less.",
     FitStatus},
    // Display
    {DisplayMode, PageDisplay, "Display mode",
     "Windowed, a borderless window that fills the screen, or exclusive fullscreen.", ThisSession},
    {WindowSize, PageDisplay, "Window size",
     "The window's size in windowed mode: the sizes that fit this monitor.", ThisSession},
    {Monitor, PageDisplay, "Monitor", "The monitor the game is shown on.", ThisSession},
    {ExclusiveMode, PageDisplay, "Exclusive mode",
     "Resolution and refresh rate in exclusive fullscreen; the desktop's mode by default.", ThisSession},
    {VSync, PageDisplay, "V-Sync",
     "On: each picture waits for the display, so there is no tearing. Off: pictures are shown at once, with a little "
     "less input latency and some tearing.",
     VsyncStatus},
    {DrawnAt, PageDisplay, "Drawn at",
     "The size the game draws at and the size it is shown at. Upscaling (FSR 1) only works when the first is smaller.",
     DrawnAtStatus},
    {Bloom, PageDisplay, "Bloom",
     "The game's glow around bright parts of the picture. Off: no glow; the rest of the picture is unchanged.", Live},
    {FireTuning, PageDisplay, "Use my fire settings",
     "Off: fire with the game's own values, to compare. The sliders keep theirs. They start at LBPPC's values.", Live},
    {FireSpeed, PageDisplay, "Fire and smoke speed",
     "How fast fire, smoke and gas move. 1.00x is the game's own speed.", Live},
    {FireWind, PageDisplay, "Wind on fire",
     "Pushes flames to the left (below 0) or to the right (above 0). 0 is no wind, as in the game.", Live},
    {FireRise, PageDisplay, "Flame rise",
     "How hard the heat lifts the flames. Lower: calmer and shorter flames. 1.00x is the game's own value.", Live},
    {FireCooling, PageDisplay, "Flame cooling",
     "How fast flames lose their heat as they rise. Higher: they slow down sooner. 1.00x is the game's own value.",
     Live},
    {FireLength, PageDisplay, "Flame length",
     "How long each bit of flame lasts, so how high the fire reaches. 1.00x is the game's own value.", Live},
    {FireAmount, PageDisplay, "Amount of fire",
     "How much flame burning things give off. Lower: thinner, more see-through. 1.00x is the game's own value.", Live},
    {FireBrightness, PageDisplay, "Fire brightness",
     "How strongly the flames are drawn. 1.00x is the game's own value.", Live},
    // Controls
    {LocalCoop, PageControls, "Local co-op",
     "Options / Start or PS / Guide on another controller joins, up to 4 players. Off: one player, and any controller "
     "plays as player 1.",
     LocalCoopStatus},
    {PlayerController, PageControls, "Player controllers",
     "Which controller each local player uses. Automatic: player 1 keeps the first one used, the others join with "
     "theirs.",
     Live},
    {KeyboardPlayer, PageControls, "Keyboard and mouse",
     "The player the keyboard and mouse belong to (player 1 by default).", Live},
    {PadBackground, PageControls, "Controllers in the background",
     "Controllers keep working while the game's window is not the one in use.", Live},
    {MotionSensitivity, PageControls, "Motion sensitivity",
     "How fast tilting a controller with motion sensors turns things in the game. Off at the left end.",
     MotionStatus},
    {ButtonMapping, PageControls, "Button mapping",
     "Choose the controller button or key for each of the game's buttons. Saved to input.ini.", Live},
    {ResetMapping, PageControls, "Reset buttons",
     "Puts the controller's or the keyboard's buttons back the way LBPPC sets them.", Live},
    {MouseCreate, PageControls, "Mouse in Create mode",
     "The Popit cursor follows the mouse pointer in Create mode.", MouseCreateStatus},
    {MouseCreateButtons, PageControls, "Mouse buttons and wheel in Create",
     "Mouse buttons and the wheel act as controller buttons in Create mode.", MouseCreateStatus},
    {MouseCreateMenus, PageControls, "Point at the Popit menus",
     "The mouse pointer also chooses entries in the Popit menus.", MouseCreateStatus},
    {MouseCreateSpeed, PageControls, "Cursor speed", "How fast the Popit cursor follows the mouse.",
     MouseCreateStatus},
    {WordSuggestions, PageControls, "Word suggestions",
     "The on-screen keyboard suggests words as you type: common English words and the ones you have used.", Live},
    // Counter
    {ShowFps, PageCounter, "FPS", "The pictures shown each second, in a corner of the screen.", CounterStatus},
    {ShowFrameTimes, PageCounter, "Frame times", "The time each frame takes, in milliseconds.", CounterStatus},
    {ShowLatency, PageCounter, "Render latency",
     "The time from the game starting a frame to it reaching the screen, with the low latency mode in use.",
     LatencyStatus},
    {ShowVram, PageCounter, "VRAM", "The graphics card's memory in use.", VramStatus},
    {ShowGpu, PageCounter, "GPU usage", "How busy the graphics card is (its busiest engine).", CounterStatus},
    {ShowCpu, PageCounter, "CPU usage", "How busy the processor is with the game.", CounterStatus},
    {ShowRam, PageCounter, "RAM usage", "The system memory the game uses, and what is left.", CounterStatus},
    {ShowGraph, PageCounter, "Frame time graph",
     "A graph of the last frames' times: stutter shows as spikes.", CounterStatus},
    {ShowUpscaler, PageCounter, "Upscaler", "The upscaler in use and the resolution it draws at.", CounterStatus},
    {GraphGameFrames, PageCounter, "Graph the game's own frames",
     "With frame generation on: the graph shows the game's own frames rather than every picture shown.",
     CounterStatus},
    {ShowRamTotal, PageCounter, "PC's total RAM", "Adds the PC's total memory to the RAM line.", CounterStatus},
    {ShowVramDriver, PageCounter, "VRAM (driver)",
     "Video memory in use and the budget the driver gives the game now. Sampled twice a second.", CounterStatus},
    {ShowGpu3d, PageCounter, "GPU 3D engine",
     "This game's share of the graphics card's 3D engines. Sampled twice a second.", CounterStatus},
    {CounterColors, PageCounter, "Colour-coded values",
     "Green, amber or red values by how well the game keeps up. Off: plain grey.", CounterStatus},
    {CounterCorner, PageCounter, "Corner", "The corner of the screen the stats sit in.", CounterStatus},
    {CounterSize, PageCounter, "Text size", "The stats' text size, from half to three times.", CounterStatus},
    {CounterOpacity, PageCounter, "Background opacity", "How dark the stats' background is; 0% is none.",
     CounterStatus},
    {CounterLayout, PageCounter, "Layout",
     "One line (the values side by side; no graph) or one item per line.", CounterStatus},
    // Game
    {Trophies, PageGame, "Trophies",
     "Trophies unlock as you play, with a notice in the corner. Off: nothing is recorded from now on.",
     TrophiesStatus},
    {TrophyList, PageGame, "Trophy list", "Your trophies with their pictures, grades and unlock dates.", Info},
    {SaveChooser, PageGame, "Save list with pictures",
     "When the game asks which save to use, a list with each save's picture. Off: the game's first save, as before.",
     SaveChooserStatus},
    {DiscordInGame, PageGame, "Discord status from the game",
     "Shows where you are (pod, level, Create) on your Discord profile. Needs the Discord app running.", Live},
    {MuteBackground, PageGame, "Mute in the background",
     "Silences the game while its window is not the one in use.", MuteStatus},
    {CreateLimit, PageGame, "Create mode limit",
     "How full a level can get before the thermometer stops you. 150%: half as much again.", CreateLimitStatus},
    {MenuLook, PageGame, "Menu look",
     "The look of this menu and the stats: LBPPC's, the blueprint look, or plain.", Live},
    // Capture
    {Recording, PageCapture, "Video recording (F9)",
     "Records the game's picture and sound to a video file with your PC's video encoder. This menu and the stats "
     "are not recorded.",
     RecordingStatus},
    {RecordingSettings, PageCapture, "Video settings",
     "Size, frame rate, codec, quality, file type, sound and folder of the videos.", RecordingSettingsStatus},
    {RecordingInputs, PageCapture, "Controller inputs",
     "Saves the controller's inputs and chapter markers next to the video.", RecordingSettingsStatus},
    {FreeCamera, PageCapture, "Free camera (F7)",
     "Fly the camera anywhere for screenshots and videos, and hide the HUD (F6).", CameraStatus},
    {Teleport, PageCapture, "Teleport",
     "Four places per level to send Sackboy back to (F2 to F5; Shift saves).", TeleportStatus},
    {EffectCapture, PageCapture, "Effect capture (F10)",
     "For finding drawing bugs: F10 saves the next frames' draw lists and small pictures of them on this PC.", Live},
    {BugReport, PageCapture, "Save a bug report",
     "One zip in out/reports: where you are, frame rate, controllers and settings. You choose whether to share it.",
     ReportStatus},
    {BugReportKey, PageCapture, "F12 saves a bug report",
     "F12 in the game saves the same report, with the last 30 seconds of controller input.", ReportStatus},
    {ReportPicture, PageCapture, "Picture of the game in the report",
     "Adds a picture of the game to the report. Off: no picture in it.", ReportStatus},
    // About
    {Version, PageAbout, "Version", "The version of LBPPC, its team, what it is built with and its licence.", Info},
};

} // namespace

const char* PageName(int page) {
    return page >= 0 && page < PageCount ? PageNames[page] : "";
}
const char* PageKey(int page) {
    return page >= 0 && page < PageCount ? PageKeys[page] : "";
}

int SavedFromPage(int page) {
    return SavedBase + (page >= 0 && page < PageCount ? page : 0);
}

int PageFromSaved(int menu_tab) {
    if (menu_tab >= SavedBase && menu_tab < SavedBase + PageCount) {
        return menu_tab - SavedBase;
    }
    if (menu_tab == 0) {
        return OldPictureSaved;
    }
    if (menu_tab > 0 && menu_tab < int(sizeof(OldPages) / sizeof(*OldPages))) {
        return OldPages[menu_tab].page;
    }
    return PageFrameRate;
}

int PageFromName(const std::string& name) {
    for (int page = 0; page < PageCount; ++page) {
        if (name == PageKeys[page] || name == PageNames[page] || name == std::to_string(page)) {
            return page;
        }
    }
    for (const OldPage& old : OldPages) {
        if (name == old.key || name == old.name) {
            return old.page;
        }
    }
    if (name == "stats") {
        return PageCounter;
    }
    return -1;
}

bool CounterShown(bool menu_open, int page) {
    return !menu_open || page == PageCounter;
}

int StepIndex(int current, int count, int step) {
    if (count <= 0) {
        return 0;
    }
    const int next = current + (step > 0 ? 1 : step < 0 ? -1 : 0);
    return next < 0 ? 0 : next >= count ? count - 1 : next;
}

bool FocusRule::Update(bool open, int page) {
    const bool focus = open && (!was_open || page != last_page);
    was_open = open;
    last_page = open ? page : -1;
    return focus;
}

const Row& Get(Id id) {
    return Rows[id >= 0 && id < RowCount ? id : 0];
}

const Row* All() {
    return Rows;
}

Status StatusOf(Id id, const Values& values) {
    return Get(id).status(values);
}

std::string RestartNote(const Values& values) {
    std::string note;
    const auto add = [&](const char* text) {
        note += note.empty() ? "" : "; ";
        note += text;
    };
    if (values.frame_rate_restart && !values.frame_rate_fixed_online) {
        add("Frame rate: after a restart");
    }
    if (values.mouse_create && !values.create_hooks && !MouseOffOnline(values)) {
        add("Mouse in Create mode: after a restart");
    }
    if (values.create_limit_restart && !values.create_limit_fixed && !values.online) {
        add("Create mode limit: after a restart");
    }
    if (values.other_restart) {
        add("Upscaling: after a restart");
    }
    return note;
}

namespace {
// Upstream credits and licences stay as the licences ask (README, LICENSE, the launcher's About page list them all).
constexpr AboutBlock AboutBlocks[] = {
    {nullptr, "A PC port of LittleBigPlanet 3 (PS4) that runs natively. Free and unofficial.", false},
    {"Team",
     "LBPPC is made and owned together by its team, as equals: Ethan, sethlikepie and Emre_exe. Thank you to everyone "
     "who tests the betas and reports bugs.",
     false},
    {"Built with",
     "shadPS4 (GPL 2.0 or later) and its LittleBigPlanet 3 work by sgdc3; the Bloodborne PC port (bbport) and its "
     "contributors; gow3_pc by FelipePrado0; Dear ImGui (MIT); SDL 3 (zlib); FFmpeg (GPL); AMD FidelityFX FSR (MIT); "
     "NVIDIA DLSS SDK; DejaVu Sans (Bitstream Vera license); Inter, Fredoka and Patrick Hand (SIL Open Font License "
     "1.1) and Tabler Icons (MIT) for this menu. The full list is in the README and the launcher's About page.",
     true},
    // M-R17: LICENSE is the GPL 3.0 (the menu said 2.0); files under GPL 2.0 or later or MIT keep their own lines.
    {"Licence",
     "Free software under the GNU GPL 3.0 or later (LICENSE). Some files are under the GPL 2.0 or later or the MIT "
     "licence, as their own notices say.",
     true},
    {nullptr,
     "Not affiliated with Sony Interactive Entertainment, Media Molecule or Sumo Digital. You need your own copy of "
     "the game.",
     true},
};
} // namespace

int AboutCount() {
    return int(sizeof(AboutBlocks) / sizeof(*AboutBlocks));
}
const AboutBlock& About(int index) {
    return AboutBlocks[index >= 0 && index < AboutCount() ? index : 0];
}

const char* StateName(State state) {
    switch (state) {
    case State::Live: return "Applies at once";
    case State::AfterRestart: return "After a restart";
    case State::ThisSession: return "This session only";
    case State::NextUse: return "Next time it is used";
    case State::Info: return "Information";
    case State::Greyed: return "Not available now";
    }
    return "";
}

} // namespace MenuRows
