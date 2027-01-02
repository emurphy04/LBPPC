// lbppc (M-R13, settings overlay design steps 4-6 and 9): the in-game menu's row table (gpu/shim/bbport_menu_rows.cpp):
// every row's words fit (labels up to 34 characters, descriptions 20 to 200), each row on exactly one of the seven
// pages, the states the design's table C asks for; the pages older builds saved and the old page names; the counter
// while the Counter page is open; the stepper and the focus rule. And the menu look's one-time move to the LBPPC look
// (bbport_settings.cpp, menu_style_seen). Synthetic data only.
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include "bbport_menu_rows.h"
#include "bbport_settings.h"

namespace R = MenuRows;

static void SetEnv(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value);
#else
    if (*value) setenv(name, value, 1); else unsetenv(name);
#endif
}

static std::string Read(const char* path) {
    std::ifstream in(path);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
}

static void Table() {
    int on_page[R::PageCount] = {};
    for (int i = 0; i < R::RowCount; ++i) {
        const R::Row& row = R::All()[i];
        assert(row.id == i); // the table is in Id order
        assert(&R::Get(R::Id(i)) == &row);
        const size_t label = std::strlen(row.label), description = std::strlen(row.description);
        if (label == 0 || label > size_t(R::MaxLabel) || description < size_t(R::MinDescription) ||
            description > size_t(R::MaxDescription)) {
            std::printf("row %d \"%s\": label %zu, description %zu characters\n", i, row.label, label, description);
            assert(false);
        }
        assert(row.page >= 0 && row.page < R::PageCount); // one page each (a row has one page field)
        ++on_page[row.page];
        assert(row.status != nullptr);
        const R::Status status = row.status(R::Values{});
        assert(status.text.size() <= size_t(R::MaxDescription));
    }
    for (int page = 0; page < R::PageCount; ++page) {
        assert(on_page[page] > 0); // no empty page
    }
}

static void States() {
    R::Values v;
    // Frame rate: live in a session that started above 30; started at 30: after a restart; held at 30 online.
    assert(R::StatusOf(R::FrameRate, v).state == R::State::Live);
    v.started_at_30 = true;
    assert(R::StatusOf(R::FrameRate, v).state == R::State::AfterRestart);
    assert(R::StatusOf(R::CustomLimit, v).state == R::State::AfterRestart);
    v.started_at_30 = false;
    v.frame_rate_restart = true;
    assert(R::StatusOf(R::FrameRate, v).state == R::State::AfterRestart);
    assert(R::RestartNote(v) == "Frame rate: after a restart");
    v.frame_rate_fixed_online = true;
    const R::Status online = R::StatusOf(R::FrameRate, v);
    assert(online.state == R::State::Greyed && online.text.find("30 online") == 0);
    assert(R::RestartNote(v).empty());
    v = R::Values{};
    // Multiplier: greyed without DLSS frame generation above 2x.
    assert(R::StatusOf(R::Multiplier, v).state == R::State::Greyed);
    v.frame_gen = 1; // FSR 3.1
    v.dlssg_max_multiplier = 4;
    assert(R::StatusOf(R::Multiplier, v).state == R::State::Greyed);
    v.frame_gen = 2; // DLSS
    assert(R::StatusOf(R::Multiplier, v).state == R::State::Live);
    v.dlssg_max_multiplier = 2; // RTX 40
    assert(R::StatusOf(R::Multiplier, v).state == R::State::Greyed);
    // Fit to display: greyed while frame generation is off.
    v.frame_gen = 0;
    assert(R::StatusOf(R::FitDisplay, v).state == R::State::Greyed);
    v.frame_gen = 1;
    assert(R::StatusOf(R::FitDisplay, v).state == R::State::Live);
    // Frame generation: DLSS's requirement named only when the card has no DLSS frame generation.
    v.dlssg_max_multiplier = 1;
    assert(R::StatusOf(R::FrameGen, v).text.find("RTX 40 or 50") != std::string::npos);
    // Mouse in Create: after a restart without the hooks, live with them, off online.
    v = R::Values{};
    v.mouse_create = true;
    assert(R::StatusOf(R::MouseCreate, v).state == R::State::AfterRestart);
    assert(R::RestartNote(v) == "Mouse in Create mode: after a restart");
    v.create_hooks = true;
    assert(R::StatusOf(R::MouseCreate, v).state == R::State::Live && R::RestartNote(v).empty());
    // 0.2.0-beta1 (Ethan): the free camera and the Create mouse online too, the mouse with a note; LBPPC_MOUSE_ONLINE=0
    // greys the mouse online; teleport offline only unless LBPPC_TELEPORT_ONLINE=1; LBPPC_MOUSE_FREECAM_OFFLINE_ONLY=1
    // greys all three.
    v.online = true;
    assert(R::StatusOf(R::FreeCamera, v).state == R::State::Live);
    assert(R::StatusOf(R::MouseCreate, v).state == R::State::Live);
    assert(R::StatusOf(R::MouseCreateSpeed, v).text == "Online: new, tell us if co-op goes out of step.");
    assert(R::StatusOf(R::Teleport, v).state == R::State::Greyed);
    v.online = false;
    assert(R::StatusOf(R::MouseCreate, v).text == "Applies at once.");
    assert(R::StatusOf(R::Teleport, v).state == R::State::Live);
    v.online = true;
    v.mouse_online = false; // LBPPC_MOUSE_ONLINE=0
    assert(R::StatusOf(R::MouseCreateSpeed, v).state == R::State::Greyed);
    assert(R::StatusOf(R::FreeCamera, v).state == R::State::Live);
    v.create_hooks = false;
    assert(R::RestartNote(v).empty()); // offline only: nothing waits for a restart
    v.create_hooks = true;
    v.mouse_online = true;
    v.teleport_online = true; // LBPPC_TELEPORT_ONLINE=1, a co-op test
    assert(R::StatusOf(R::MouseCreateSpeed, v).state == R::State::Live);
    assert(R::StatusOf(R::Teleport, v).state == R::State::Live);
    assert(R::StatusOf(R::Teleport, v).text == "Online: new, tell us if co-op goes out of step.");
    v.mouse_freecam_offline_only = true;
    assert(R::StatusOf(R::FreeCamera, v).state == R::State::Greyed);
    assert(R::StatusOf(R::MouseCreateSpeed, v).state == R::State::Greyed);
    assert(R::StatusOf(R::Teleport, v).state == R::State::Greyed);
    v.create_hooks = false;
    assert(R::RestartNote(v).empty()); // off online: nothing waits for a restart
    v.online = false;
    assert(R::RestartNote(v) == "Mouse in Create mode: after a restart");
    // Trophies: LBPPC_TROPHIES=0 greys the switch, with the reason.
    v = R::Values{};
    assert(R::StatusOf(R::Trophies, v).state == R::State::Live);
    v.trophies_forced_off = true;
    const R::Status trophies = R::StatusOf(R::Trophies, v);
    assert(trophies.state == R::State::Greyed && trophies.text.find("LBPPC_TROPHIES=0") != std::string::npos);
    // Trophy pop-ups: beside the trophy list; Automatic says what it does now; greyed with trophies off or the variable.
    assert(R::StatusOf(R::TrophyPopups, v).state == R::State::Greyed);
    v.trophies_forced_off = false;
    assert(R::Get(R::TrophyPopups).page == R::PageGame && R::StatusOf(R::TrophyPopups, v).state == R::State::Live);
    assert(R::StatusOf(R::TrophyPopups, v).text.find("Now off") != std::string::npos);
    v.trophy_key_fits = true;
    assert(R::StatusOf(R::TrophyPopups, v).text.find("Now on") != std::string::npos);
    v.trophy_popups = BbSettings::TrophyPopupsOff;
    assert(R::StatusOf(R::TrophyPopups, v).text == "Applies at once.");
    v.trophies_on = false;
    assert(R::StatusOf(R::TrophyPopups, v).state == R::State::Greyed);
    v.trophies_on = v.trophy_popups_fixed = true;
    assert(R::StatusOf(R::TrophyPopups, v).text.find("LBPPC_TROPHY_POPUP") != std::string::npos);
    // Local co-op: live; a tester's LBPPC_LOCAL_PLAYERS greys it, with the reason.
    assert(R::Get(R::LocalCoop).page == R::PageControls && R::StatusOf(R::LocalCoop, v).state == R::State::Live);
    v.local_players_fixed = true;
    assert(R::StatusOf(R::LocalCoop, v).state == R::State::Greyed);
    assert(R::StatusOf(R::LocalCoop, v).text.find("LBPPC_LOCAL_PLAYERS") != std::string::npos);
    // The rest of table C.
    v = R::Values{};
    assert(R::StatusOf(R::DisplayMode, v).state == R::State::ThisSession);
    assert(R::StatusOf(R::SaveChooser, v).state == R::State::NextUse);
    assert(R::StatusOf(R::RecordingSettings, v).state == R::State::NextUse);
    v.recording_active = true;
    assert(R::StatusOf(R::RecordingSettings, v).state == R::State::Greyed);
    assert(R::StatusOf(R::FreeCamera, v).text == "Not on in this session.");
    v.motion_sensors_off = true;
    assert(R::StatusOf(R::MotionSensitivity, v).state == R::State::Greyed);
    // V-Sync: live on the Display page; greyed with the reason while VRR or BB_PRESENT_MODE decides.
    assert(R::Get(R::VSync).page == R::PageDisplay && R::StatusOf(R::VSync, v).state == R::State::Live);
    v.vsync_fixed = "Set for this session by BB_PRESENT_MODE.";
    assert(R::StatusOf(R::VSync, v).state == R::State::Greyed);
    assert(R::StatusOf(R::VSync, v).text.find("BB_PRESENT_MODE") != std::string::npos);
    assert(R::StatusOf(R::BugReport, v).text.find("nothing is sent") != std::string::npos);
    v = R::Values{};
    v.frame_rate_restart = v.other_restart = true;
    assert(R::RestartNote(v) == "Frame rate: after a restart; Upscaling: after a restart");
    assert(std::string(R::StateName(R::State::AfterRestart)) == "After a restart");
}

static void Pages() {
    // Older builds' menu_tab (ten pages) to the page that holds their rows now.
    // 0 (also the default: never opened) opens Frame rate, where a first open lands.
    assert(BbSettings::Get().menu_tab == 0);
    const int old_to_new[10] = {R::PageFrameRate, R::PageFrameRate, R::PageDisplay,  R::PageCapture, R::PageControls,
                                R::PageCounter,  R::PageControls,  R::PageGame,     R::PageCapture, R::PageAbout};
    for (int old = 0; old < 10; ++old) {
        assert(R::PageFromSaved(old) == old_to_new[old]);
    }
    for (int page = 0; page < R::PageCount; ++page) {
        assert(R::PageFromSaved(R::SavedFromPage(page)) == page);
        assert(R::SavedFromPage(page) >= 10); // never read back as an old page
        assert(R::PageFromName(R::PageKey(page)) == page && R::PageFromName(R::PageName(page)) == page);
        assert(R::PageFromName(std::to_string(page)) == page);
    }
    assert(R::PageFromSaved(-1) == R::PageFrameRate && R::PageFromSaved(99) == R::PageFrameRate); // first open
    // The menu file's old names still work.
    assert(R::PageFromName("picture") == R::PageDisplay && R::PageFromName("camera") == R::PageCapture);
    assert(R::PageFromName("players") == R::PageControls && R::PageFromName("trophies") == R::PageGame);
    assert(R::PageFromName("recording") == R::PageCapture && R::PageFromName("Trophies") == R::PageGame);
    assert(R::PageFromName("nonsense") == -1 && R::PageFromName("7") == -1);
    assert(std::string(R::PageName(R::PageGame)) == "Game" && std::string(R::PageKey(R::PageCapture)) == "capture");
    // M-R17: the Counter page is "Stats" for players; its key and the old name still open it.
    assert(std::string(R::PageName(R::PageCounter)) == "Stats" && std::string(R::PageKey(R::PageCounter)) == "counter");
    assert(R::PageFromName("stats") == R::PageCounter && R::PageFromName("Counter") == R::PageCounter);
    // M-R17: the About page reads as one project made by its team, as equals.
    std::string about;
    for (int i = 0; i < R::AboutCount(); ++i) {
        about += R::About(i).text;
    }
    assert(about.find("Ethan, sethlikepie and Emre_exe") != std::string::npos);
    for (const char* word : {"merge", "their port", "co-owner", "port by", "other PC port"}) {
        assert(about.find(word) == std::string::npos);
    }
    assert(about.find("GPL 3.0 or later") != std::string::npos);
    // The rows of each old page are on the page it maps to.
    assert(R::Get(R::Bloom).page == R::PageFromName("picture"));
    assert(R::Get(R::FreeCamera).page == R::PageFromName("camera"));
    assert(R::Get(R::PlayerController).page == R::PageFromName("players"));
    assert(R::Get(R::Trophies).page == R::PageFromName("trophies"));
    assert(R::Get(R::Recording).page == R::PageFromName("recording"));
    // The counter: shown with the menu closed, and on the Counter page only while it is open.
    assert(R::CounterShown(false, R::PageFrameRate) && R::CounterShown(true, R::PageCounter));
    assert(!R::CounterShown(true, R::PageFrameRate) && !R::CounterShown(true, R::PageAbout));
}

static void Controller() {
    assert(R::StepIndex(0, 3, -1) == 0 && R::StepIndex(0, 3, 1) == 1 && R::StepIndex(2, 3, 1) == 2);
    assert(R::StepIndex(1, 3, 0) == 1 && R::StepIndex(5, 0, 1) == 0);
    R::FocusRule focus;
    assert(!focus.Update(false, 0));
    assert(focus.Update(true, 3));   // opened
    assert(!focus.Update(true, 3));  // the same page: the player's focus stays
    assert(focus.Update(true, 4));   // R1
    assert(!focus.Update(false, 4)); // closed
    assert(focus.Update(true, 4));   // opened again
}

static void MenuLookMove() {
    namespace S = BbSettings;
    const char* path = "menu-rows-test.ini";
    SetEnv("BB_CONFIG", path);
    auto& v = S::Get();
    // An existing install on look 0 (every Save wrote menu_style=): moves to the LBPPC look once.
    std::ofstream(path) << "menu_style=0\nshow_fps=1\n";
    S::Load();
    assert(v.menu_style == S::MenuStyleStitched);
    S::Save();
    assert(Read(path).find("menu_style=4\n") != std::string::npos);
    assert(Read(path).find("menu_style_seen=4\n") != std::string::npos);
    S::Load(); // a second start changes nothing
    assert(v.menu_style == S::MenuStyleStitched);
    // Then the player picks Plain: Plain stays.
    v.menu_style = S::MenuStyleLbppc;
    S::Save();
    S::Load();
    assert(v.menu_style == S::MenuStyleLbppc);
    S::Load();
    assert(v.menu_style == S::MenuStyleLbppc);
    // A player on another look keeps it.
    std::ofstream(path) << "menu_style=3\n";
    S::Load();
    assert(v.menu_style == S::MenuStyleSheet);
    std::ofstream(path) << "menu_style=1\n";
    S::Load();
    assert(v.menu_style == S::MenuStyleLbp3);
    // A new install (no file): the LBPPC look.
    std::remove(path);
    v.menu_style = S::MenuStyleStitched;
    S::Load();
    assert(v.menu_style == S::MenuStyleStitched);
    std::remove(path);
}

// lbppc: V-Sync (lbppc.ini vsync): the present mode it asks for, what wins over it, and the file's line.
static void Vsync() {
    namespace S = BbSettings;
    const char* path = "menu-rows-vsync.ini";
    SetEnv("BB_CONFIG", path);
    SetEnv("BB_VRR", "");
    SetEnv("BB_PRESENT_MODE", "");
    auto& v = S::Get();
    std::remove(path);
    S::Load();
    assert(v.vsync && S::PresentMode() == "Mailbox" && S::VsyncOn() && S::VsyncFixed() == nullptr); // as before
    v.vsync = false;
    assert(S::PresentMode() == "Immediate" && !S::VsyncOn());
    S::Save();
    assert(Read(path).find("vsync=0\n") != std::string::npos);
    v.vsync = true;
    S::Load();
    assert(!v.vsync);
    SetEnv("BB_PRESENT_MODE", "Fifo"); // a session override wins, and greys the switch
    assert(S::PresentMode() == "Fifo" && S::VsyncOn() && S::VsyncFixed() != nullptr);
    SetEnv("BB_PRESENT_MODE", "");
    SetEnv("BB_VRR", "1"); // VRR needs V-Sync
    assert(S::PresentMode() == "Fifo" && S::VsyncOn() && std::strstr(S::VsyncFixed(), "VRR") != nullptr);
    SetEnv("BB_VRR", "");
    v.vsync = true;
    std::remove(path);
}

// lbppc: Create mode limit (lbppc.ini create_limit): normal without a line, only the two choices, kept by a Save, a change
// waits for a restart, greyed online and with LBPPC_LEVEL_LIMITS.
static void CreateLimit() {
    namespace S = BbSettings;
    const char* path = "menu-rows-create-limit.ini";
    SetEnv("BB_CONFIG", path);
    auto& v = S::Get();
    std::remove(path);
    S::Load();
    assert(v.create_limit == 100 && v.startup_create_limit == 100 && !S::CreateLimitNeedsRestart());
    v.create_limit = S::CreateLimitMore;
    assert(S::CreateLimitNeedsRestart() && v.startup_create_limit == 100);
    S::Save();
    assert(Read(path).find("create_limit=150\n") != std::string::npos);
    S::Load();
    assert(v.create_limit == 150 && v.startup_create_limit == 150 && !S::CreateLimitNeedsRestart());
    for (const auto& [text, limit] : {std::pair{"400", 150}, {"149", 100}, {"0", 100}, {"-5", 100}, {"x", 100}}) {
        std::ofstream(path) << "create_limit=" << text << "\n";
        S::Load();
        assert(v.create_limit == limit);
    }
    std::remove(path);
    v.create_limit = 100;
    v.startup_create_limit = 100;

    R::Values r;
    assert(R::StatusOf(R::CreateLimit, r).state == R::State::AfterRestart && R::RestartNote(r).empty());
    r.create_limit_restart = true;
    assert(R::RestartNote(r).find("Create mode limit") != std::string::npos);
    r.online = true;
    assert(R::StatusOf(R::CreateLimit, r).state == R::State::Greyed && R::RestartNote(r).empty());
    r.online = false;
    r.create_limit_fixed = true;
    assert(R::StatusOf(R::CreateLimit, r).text.find("LBPPC_LEVEL_LIMITS") != std::string::npos);
}

int main() {
    Table();
    States();
    Pages();
    Controller();
    MenuLookMove();
    Vsync();
    CreateLimit();
    std::printf("menu-rows-test: all passed\n");
    return 0;
}
