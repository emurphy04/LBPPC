// bbport: SDL3 window for the Vulkan swapchain (X11 or Wayland).
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <array>
#include <SDL3/SDL.h>
#include "common/assert.h"
#include "common/logging/log.h"
#include "sdl_window.h"
#include <string>
#include <vector>
#include <sys/stat.h>
#include "bbport_bug_report.h" // lbp3 (merge M-R8): F12 bug report
#include "bbport_overlay.h"
#include "bbport_invite.h"
#include "bbport_settings.h"
#include "lbp3_display.h"  // lbp3 (merge M-R8): the Display page's monitor list
#include "lbp3_drawdiff.h" // lbp3 (merge M-R8): F10 effect capture
#include "lbp3_freecam.h" // lbp3 (merge M-R6): LittleBigPlanet 3 PC's free camera, teleport and Create mouse
#include "lbp3_mouse.h"
#include "lbp3_record.h" // lbp3 (merge M-R7): F9 video recording
#include "lbp3_teleport.h"
#include "lbp3_window_fit.h" // lbp3 (merge M-R9): window sizes that fit the work area

extern "C" void runtime_restart(void); // LBPPC-Game (probe.c): the menu's Apply and restart

namespace Frontend {

namespace {
// lbp3 (merge M-R9): the window's HWND for Lbp3WindowFit (null elsewhere: the fit is then unknown).
void* NativeHandle(SDL_Window* window) {
#ifdef _WIN32
    return SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
#else
    (void)window;
    return nullptr;
#endif
}

// lbp3 (merge M-R6; LittleBigPlanet 3 PC window.cpp PollMenuFile): LBPPC_MENU_FILE (LBP3_MENU_FILE) names a file of
// menu commands, read again whenever it changes (tests and scripted launches; never on in a player's start):
// "open" / "close" / "toggle" (the menu), "save" (write lbppc.ini), "tab=<page>", "key_press=<SDL key name>", their
// teleport_* / freecam_* / mouse_* commands, or a lbppc.ini line "key=value" applied live as if chosen in the menu
// (BbSettings::Apply; display_mode= and window_size= change the window). Each command is logged ("Menu file: ...").
void PollMenuFile(SDL_Window* window) {
    static const char* path = std::getenv("LBPPC_MENU_FILE");
    if (!path || !*path) {
        return;
    }
    static Uint64 last_check = 0;
    static long long last_stamp = -1;
    const Uint64 now = SDL_GetTicks();
    if (now - last_check < 50) {
        return;
    }
    last_check = now;
    struct stat st{};
    if (stat(path, &st) != 0) {
        return;
    }
    const long long stamp = (long long)st.st_mtime * 1000003LL + (long long)st.st_size;
    if (stamp == last_stamp) {
        return;
    }
    // merge M-R11: commands written before this process started (the one before a menu restart wrote "restart")
    // are not run again.
    static const time_t started = time(nullptr);
    const bool stale = last_stamp == -1 && st.st_mtime + 1 < started;
    last_stamp = stamp;
    if (stale) {
        return;
    }
    FILE* file = std::fopen(path, "r");
    if (!file) {
        return;
    }
    char line[256];
    while (std::fgets(line, sizeof(line), file)) {
        std::string text{line};
        text.erase(text.find_last_not_of(" \t\r\n") + 1);
        if (text.empty() || text[0] == '#') {
            continue;
        }
        if (text == "open" || text == "close" || text == "toggle") {
            BbOverlay::SetMenuOpen(text == "open" ? 1 : text == "close" ? 0 : -1);
        } else if (text == "save") {
            BbSettings::Save();
        } else if (text == "restart") { // merge M-R11: the menu's Apply and restart (run.py starts the game again)
            std::printf("Menu file: restart\n");
            std::fflush(stdout);
            std::fclose(file);
            // The command is used up: the restarted game reads this file again and must not restart once more.
            if (FILE* done = std::fopen(path, "w")) {
                std::fputs("# restart done\n", done);
                std::fclose(done);
            }
            BbSettings::Save();
            runtime_restart();
            return;
        } else if (text.rfind("tab=", 0) == 0) {
            BbOverlay::ShowTab(text.substr(4));
        } else if (text.rfind("key_press=", 0) == 0) {
            const SDL_Keycode key = SDL_GetKeyFromName(text.c_str() + 10);
            if (key == SDLK_UNKNOWN) {
                std::printf("Menu file: unknown key in '%s'\n", text.c_str());
                continue;
            }
            SDL_Event e{};
            e.type = SDL_EVENT_KEY_DOWN;
            e.key.windowID = SDL_GetWindowID(window);
            e.key.key = key;
            e.key.scancode = SDL_GetScancodeFromKey(key, nullptr);
            e.key.down = true;
            SDL_PushEvent(&e);
            e.type = SDL_EVENT_KEY_UP;
            e.key.down = false;
            SDL_PushEvent(&e);
        } else if (Lbp3Teleport::MenuCommand(text) || Lbp3Freecam::MenuCommand(text) ||
                   Lbp3Mouse::MenuCommand(window, text)) {
        } else if (const auto eq = text.find('='); eq != std::string::npos) {
            if (!BbSettings::Apply(text.substr(0, eq), text.substr(eq + 1))) {
                std::printf("Menu file: unknown key in '%s'\n", text.c_str());
                continue;
            }
        } else {
            std::printf("Menu file: unknown command '%s'\n", text.c_str());
            continue;
        }
        std::printf("Menu file: %s\n", text.c_str());
    }
    std::fclose(file);
    std::fflush(stdout);
}

// lbp3 (merge M-R8; LittleBigPlanet 3 PC window.cpp): monitors in menu order, the primary first, then SDL's order.
std::vector<SDL_DisplayID> MonitorIds() {
    std::vector<SDL_DisplayID> ids;
    int count = 0;
    SDL_DisplayID* list = SDL_GetDisplays(&count);
    const SDL_DisplayID primary = SDL_GetPrimaryDisplay();
    if (primary) {
        ids.push_back(primary);
    }
    for (int i = 0; list && i < count; ++i) {
        if (list[i] != primary) {
            ids.push_back(list[i]);
        }
    }
    SDL_free(list);
    return ids;
}

int MonitorIndex(SDL_DisplayID id) {
    const auto ids = MonitorIds();
    const auto it = std::find(ids.begin(), ids.end(), id);
    return it == ids.end() ? 0 : int(it - ids.begin());
}

int Millihertz(float hz) {
    return int(std::lround(double(hz) * 1000.0));
}

// lbp3 (merge M-R8; their PublishDisplays; merge M-R9 with their window-fit sizes): the monitor list for the menu's
// Display page (names, sizes, the biggest window that fits, exclusive modes) and where the window is.
void PublishDisplays(SDL_Window* window) {
    Lbp3Display::State state;
    const SDL_DisplayID primary = SDL_GetPrimaryDisplay();
    for (const SDL_DisplayID id : MonitorIds()) {
        Lbp3Display::Monitor m;
        const char* name = SDL_GetDisplayName(id);
        m.name = name ? name : "Display";
        SDL_Rect bounds{}, usable{};
        SDL_GetDisplayBounds(id, &bounds);
        SDL_GetDisplayUsableBounds(id, &usable);
        m.primary = id == primary;
        const SDL_DisplayMode* desktop = SDL_GetDesktopDisplayMode(id);
        m.x = bounds.x;
        m.y = bounds.y;
        m.width = desktop ? desktop->w : bounds.w;
        m.height = desktop ? desktop->h : bounds.h;
        const float density = desktop && bounds.w > 0 ? float(desktop->w) / float(bounds.w) : 1.0f;
        m.usable_width = int(usable.w * density);
        m.usable_height = int(usable.h * density);
        { // lbp3: PT3B-CLAMP (merge M-R9): the biggest windowed size here, for the menu's window size list
            const Lbp3Options::Size fit = Lbp3WindowFit::ForPoint(int((bounds.x + bounds.w / 2) * density),
                                                                  int((bounds.y + bounds.h / 2) * density));
            m.fit_width = fit.w, m.fit_height = fit.h;
        }
        m.refresh_mhz = desktop ? Millihertz(desktop->refresh_rate) : 0;
        int count = 0;
        SDL_DisplayMode** modes = SDL_GetFullscreenDisplayModes(id, &count);
        for (int i = 0; modes && i < count; ++i) {
            const SDL_DisplayMode* mode = modes[i];
            if (mode->pixel_density != 1.0f) {
                continue;
            }
            const Lbp3Display::Mode entry{mode->w, mode->h, Millihertz(mode->refresh_rate)};
            const bool dup = std::any_of(m.modes.begin(), m.modes.end(), [&](const Lbp3Display::Mode& e) {
                return e.width == entry.width && e.height == entry.height &&
                       std::abs(e.refresh_mhz - entry.refresh_mhz) < 500;
            });
            if (!dup) {
                m.modes.push_back(entry);
            }
        }
        SDL_free(modes);
        state.monitors.push_back(std::move(m));
    }
    const SDL_DisplayID current = SDL_GetDisplayForWindow(window);
    state.window_monitor = MonitorIndex(current);
    SDL_GetWindowSizeInPixels(window, &state.window_width, &state.window_height);
    if (const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(current)) {
        state.mode_width = mode->w;
        state.mode_height = mode->h;
        state.mode_refresh_mhz = Millihertz(mode->refresh_rate);
    }
    Lbp3Display::Publish(std::move(state));
}

// lbppc: Alt+Enter goes back and forth between windowed and this fullscreen mode: 1 borderless, 2 exclusive. The one the
// game started in, or the one chosen in the menu last.
int g_fullscreen_choice = 1;
// lbppc: where the window was and its size in pixels the last time it left windowed mode, so going back puts it there
// again (Alt+Enter or the menu). Not kept when it was on another monitor or the menu chose another size meanwhile.
struct WindowedPlace {
    bool valid = false, maximized = false;
    SDL_DisplayID display = 0;
    int x = 0, y = 0, width = 0, height = 0;
} g_windowed_place;

// lbp3 (merge M-R6; their Display tab, window.cpp ApplyDisplay): the menu's window mode and windowed size, live.
// merge M-R8: and the monitor and exclusive fullscreen mode (their ApplyDisplay's rules: off fullscreen before a move,
// centred on the chosen monitor; the closest exclusive mode SDL has, else the desktop's).
void ApplyDisplay(SDL_Window* window) {
    static unsigned applied = 0;
    auto& s = BbSettings::Get();
    const unsigned request = s.display_request.load();
    if (request == applied) {
        return;
    }
    applied = request;
    const int mode = std::clamp(s.display_mode.load(), 0, 2);
    const auto ids = MonitorIds();
    const SDL_DisplayID display = s.monitor >= 0 && !ids.empty()
                                      ? ids[std::clamp(s.monitor.load(), 0, int(ids.size()) - 1)]
                                      : SDL_GetDisplayForWindow(window);
    const bool display_changes = display && SDL_GetDisplayForWindow(window) != display;
    if (mode != 0 && !(SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN)) { // lbppc: leaving windowed mode
        auto& place = g_windowed_place;
        place.maximized = (SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED) != 0;
        place.display = SDL_GetDisplayForWindow(window);
        place.valid = SDL_GetWindowPosition(window, &place.x, &place.y);
        if (!place.maximized) { // a size dragged by hand counts (a maximized window gets its old size back first)
            SDL_GetWindowSizeInPixels(window, &place.width, &place.height);
            if (place.width > 0 && place.height > 0) {
                s.windowed_width = place.width;
                s.windowed_height = place.height;
            }
        }
        place.width = s.windowed_width;
        place.height = s.windowed_height;
    }
    if ((SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) && (mode == 0 || display_changes)) {
        SDL_SetWindowFullscreen(window, false);
        SDL_SyncWindow(window);
    }
    if (display_changes) {
        SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED_DISPLAY(display), SDL_WINDOWPOS_CENTERED_DISPLAY(display));
        SDL_SyncWindow(window);
    }
    bool ok = true;
    if (mode == 0) {
        ok = SDL_SetWindowFullscreen(window, false);
        if (SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED) {
            SDL_RestoreWindow(window);
        }
        int w = s.windowed_width, h = s.windowed_height;
        if (w <= 0 || h <= 0) { // merge M-R9: started fullscreen, no size chosen: their default (then fitted)
            w = 1920, h = 1080;
        }
        if (ok) {
            // lbp3: PT3B-CLAMP (merge M-R9; their ApplyDisplay): the size is in pixels; window coordinates may differ
            // (display scaling). No bigger than the monitor's work area minus the window frame at its DPI
            // (Lbp3WindowFit): Windows would keep a monitor-sized window inside the work area itself.
            SDL_SyncWindow(window);
            int lw = 0, lh = 0, pw = 0, ph = 0;
            SDL_GetWindowSize(window, &lw, &lh);
            SDL_GetWindowSizeInPixels(window, &pw, &ph);
            const float scale = lw > 0 && pw > 0 ? float(pw) / float(lw) : 1.0f;
            const Lbp3Options::Size fit = Lbp3WindowFit::ForWindow(NativeHandle(window));
            SDL_Rect usable{};
            if (fit.w > 0 && fit.h > 0) {
                const Lbp3Options::Size opens = Lbp3Options::FitWindow({w, h}, fit);
                if (opens.w != w || opens.h != h) {
                    std::printf("Window: %dx%d does not fit this screen (work area minus the window frame); "
                                "opening at %dx%d\n", w, h, opens.w, opens.h);
                }
                w = opens.w, h = opens.h;
            } else if (display && SDL_GetDisplayUsableBounds(display, &usable) && usable.w > 0 && usable.h > 0) {
                w = std::min(w, int(usable.w * scale)); // room for the title bar and borders
                h = std::min(h, int((usable.h - 40) * scale));
            }
            ok = SDL_SetWindowSize(window, std::max(1, int(std::lround(w / scale))),
                                   std::max(1, int(std::lround(h / scale))));
            SDL_SyncWindow(window);
            SDL_GetWindowSizeInPixels(window, &pw, &ph); // one correction (rounding, the scale changed)
            if ((pw != w || ph != h) && pw > 0 && ph > 0) {
                SDL_GetWindowSize(window, &lw, &lh);
                SDL_SetWindowSize(window, std::max(1, int(std::lround(double(lw) * w / pw))),
                                  std::max(1, int(std::lround(double(lh) * h / ph))));
                SDL_SyncWindow(window);
            }
            // lbppc: back where it was before fullscreen, when that is still this monitor and size. A maximized window
            // is maximized again (its place before that isn't known: centred, as before, for when it's restored).
            auto& place = g_windowed_place;
            const bool back = place.valid && place.display == SDL_GetDisplayForWindow(window) &&
                              place.width == s.windowed_width && place.height == s.windowed_height;
            const bool maximize = back && place.maximized;
            if (back && !maximize) {
                SDL_SetWindowPosition(window, place.x, place.y);
                SDL_SyncWindow(window);
            }
            place.valid = false;
            // Centred in the work area, title bar included (SDL centres the client area).
            if (!(back && !maximize) && !Lbp3WindowFit::CenterInWorkArea(NativeHandle(window))) {
                SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED_DISPLAY(display),
                                      SDL_WINDOWPOS_CENTERED_DISPLAY(display));
            }
            if (maximize) {
                SDL_MaximizeWindow(window);
                SDL_SyncWindow(window);
            }
            // The size the window really has is the windowed size from now on (as dragging its edge).
            SDL_GetWindowSizeInPixels(window, &pw, &ph);
            if (pw > 0 && ph > 0 && !maximize) {
                s.windowed_width = pw;
                s.windowed_height = ph;
            }
        }
    } else {
        SDL_DisplayMode chosen{};
        const SDL_DisplayMode* exclusive = nullptr;
        if (mode == 2) {
            if (s.fullscreen_width > 0 && s.fullscreen_height > 0 &&
                SDL_GetClosestFullscreenDisplayMode(display, s.fullscreen_width, s.fullscreen_height,
                                                    s.fullscreen_refresh_mhz / 1000.0f, false, &chosen)) {
                exclusive = &chosen;
            } else {
                exclusive = SDL_GetDesktopDisplayMode(display);
            }
            if (exclusive) {
                std::printf("Window: exclusive mode %dx%d@%.2f\n", exclusive->w, exclusive->h,
                            double(exclusive->refresh_rate));
            }
        }
        ok = SDL_SetWindowFullscreenMode(window, exclusive) && SDL_SetWindowFullscreen(window, true);
    }
    SDL_SyncWindow(window);
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(window, &w, &h);
    static constexpr const char* names[] = {"windowed", "borderless", "exclusive fullscreen"};
    std::printf("Window: %s %dx%d, monitor %d (menu)%s%s\n", names[mode], w, h,
                MonitorIndex(SDL_GetDisplayForWindow(window)) + 1, ok ? "" : ": ", ok ? "" : SDL_GetError());
    std::fflush(stdout);
    if (ok) {
        s.display_applied = mode;
        if (mode != 0) {
            g_fullscreen_choice = mode;
        }
    }
    PublishDisplays(window);
}

// lbppc: Alt+Enter (either Alt, Enter or keypad Enter), as in RPCS3: windowed to fullscreen in the mode chosen (borderless
// unless the game started in exclusive fullscreen or the menu chose it) and back. Applied as a menu change (the menu's
// Display mode follows); like the menu's, only for this session: lbppc.ini and the launcher keep the player's choice.
void ToggleFullscreen() {
    auto& s = BbSettings::Get();
    const int mode = s.display_applied != 0 ? 0 : g_fullscreen_choice;
    std::printf("Window: Alt+Enter, %s\n", mode == 0 ? "windowed" : mode == 2 ? "exclusive fullscreen" : "borderless");
    std::fflush(stdout);
    s.display_mode = mode;
    ++s.display_request;
}

bool IsEnter(SDL_Scancode scancode) {
    return scancode == SDL_SCANCODE_RETURN || scancode == SDL_SCANCODE_KP_ENTER;
}

// MOU-007: each wheel step keeps its direction's bit set for 33 ms (shadPS4's pulse length,
// ported so a config's mouse_movement_params tuning carries over); consecutive steps extend
// it rather than stacking. One expiry timestamp per direction, window-thread only.
constexpr uint32_t kWheelPulseMs = 33;
std::array<uint64_t, 4> g_wheel_expiry_ms{}; // index: WHEEL_UP=0, DOWN=1, LEFT=2, RIGHT=3
} // namespace

WindowSDL::WindowSDL(s32 width_, s32 height_, const char* title) : width{width_}, height{height_} {
    // Gamepads are sampled by runtime_pad.c; their events are pumped here with the window's.
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        UNREACHABLE_MSG("Failed to initialize SDL video: {}", SDL_GetError());
    }
    // BB_FULLSCREEN=1: fullscreen at the desktop's display mode (borderless). BB_WINDOW_MODE=
    // fullscreen makes it exclusive: the window takes the display mode itself (RafaelHGOliveira,
    // PR #68). Windowed or borderless otherwise.
    const char* fullscreen = std::getenv("BB_FULLSCREEN");
    const char* mode = std::getenv("BB_WINDOW_MODE");
    const bool exclusive = mode && !std::strcmp(mode, "fullscreen");
    const bool full = exclusive || (mode ? !std::strcmp(mode, "borderless") : fullscreen && fullscreen[0] == '1');
    // A window larger than the screen's free area (taskbar excluded) is made smaller, keeping
    // its aspect: the title bar stays reachable.
    // lbp3: PT3B-CLAMP (merge M-R9): the free area is the work area minus the window frame at the monitor's DPI
    // (Lbp3WindowFit, in pixels, turned into window coordinates); the usable area less 40 for the title bar where
    // that is unknown (not Windows), as before.
    if (!full && width_ > 0 && height_ > 0) {
        const SDL_DisplayID primary = SDL_GetPrimaryDisplay();
        double room_w = 0.0, room_h = 0.0;
        const Lbp3Options::Size fit = Lbp3WindowFit::ForMonitorIndex(0);
        const SDL_DisplayMode* desktop = SDL_GetDesktopDisplayMode(primary);
        SDL_Rect bounds{}, usable{};
        if (fit.w > 0 && fit.h > 0 && desktop && SDL_GetDisplayBounds(primary, &bounds) && bounds.w > 0) {
            const double density = double(desktop->w) / double(bounds.w);
            room_w = fit.w / density;
            room_h = fit.h / density;
        } else if (SDL_GetDisplayUsableBounds(primary, &usable) && usable.w > 0 && usable.h > 0) {
            room_w = usable.w;
            room_h = usable.h - 40;
        }
        if (room_w > 0.0 && room_h > 0.0) {
            const double scale = std::min({1.0, room_w / width_, room_h / height_});
            if (scale < 1.0) {
                std::printf("Window: %dx%d does not fit this screen (work area minus the window frame); opening at "
                            "%dx%d\n", width_, height_, std::max(640, int(width_ * scale)),
                            std::max(360, int(height_ * scale)));
            }
            width_ = std::max(640, int(width_ * scale));
            height_ = std::max(360, int(height_ * scale));
        }
    }
    SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, title);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, SDL_WINDOWPOS_CENTERED);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, SDL_WINDOWPOS_CENTERED);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, width_);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, height_);
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_RESIZABLE_BOOLEAN, true);
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_VULKAN_BOOLEAN, true);
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_FULLSCREEN_BOOLEAN, full);
    base_title = title;
    window = SDL_CreateWindowWithProperties(props);
    SDL_DestroyProperties(props);
    ASSERT_MSG(window, "Failed to create window: {}", SDL_GetError());
    if (exclusive) {
        // A window in fullscreen state is borderless until it is given a display mode.
        const SDL_DisplayMode* desktop = SDL_GetDesktopDisplayMode(SDL_GetDisplayForWindow(window));
        if (desktop && SDL_SetWindowFullscreenMode(window, desktop)) {
            std::printf("Window: exclusive fullscreen, %dx%d @ %.0f Hz\n", desktop->w, desktop->h,
                        double(desktop->refresh_rate));
        } else {
            std::printf("Window: exclusive fullscreen unavailable, borderless instead: %s\n", SDL_GetError());
        }
    }

    // lbppc: the logo on the title bar and taskbar button: LBPPC_ICON names a 128x128 RGBA file (run.py).
    if (const char* icon = std::getenv("LBPPC_ICON"); icon && *icon) {
        if (std::FILE* f = std::fopen(icon, "rb")) {
            static std::array<unsigned char, 128 * 128 * 4> pixels;
            const bool whole = std::fread(pixels.data(), 1, pixels.size(), f) == pixels.size();
            std::fclose(f);
            SDL_Surface* surface =
                whole ? SDL_CreateSurfaceFrom(128, 128, SDL_PIXELFORMAT_ABGR8888, pixels.data(), 128 * 4) : nullptr;
            if (surface) {
                SDL_SetWindowIcon(window, surface);
                SDL_DestroySurface(surface);
            }
        }
    }

    const char* driver = SDL_GetCurrentVideoDriver();
    const SDL_PropertiesID wp = SDL_GetWindowProperties(window);
#ifdef _WIN32
    if (driver && !std::strcmp(driver, "windows")) {
        window_info.type = WindowSystemType::Windows;
        window_info.render_surface = SDL_GetPointerProperty(wp, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
        on_hdr_display = SDL_GetBooleanProperty(wp, SDL_PROP_WINDOW_HDR_ENABLED_BOOLEAN, false);
    } else
#endif
    if (driver && !std::strcmp(driver, "x11")) {
        window_info.type = WindowSystemType::X11;
        window_info.display_connection = SDL_GetPointerProperty(wp, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, nullptr);
        window_info.render_surface = reinterpret_cast<void*>(SDL_GetNumberProperty(wp, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0));
    } else if (driver && !std::strcmp(driver, "wayland")) {
        window_info.type = WindowSystemType::Wayland;
        window_info.display_connection = SDL_GetPointerProperty(wp, SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER, nullptr);
        window_info.render_surface = SDL_GetPointerProperty(wp, SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr);
    } else {
        UNREACHABLE_MSG("Unsupported SDL video driver {}", driver ? driver : "(none)");
    }
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(window, &w, &h);
    width = w;
    height = h;
    LOG_INFO(Frontend, "Window {}x{} on {}", w, h, driver);
    { // lbp3 (merge M-R6): the menu's Display rows start from what the launcher opened
        auto& s = BbSettings::Get();
        s.display_mode = exclusive ? 2 : full ? 1 : 0;
        g_fullscreen_choice = exclusive ? 2 : 1;
        s.display_applied = s.display_mode.load();
        if (!full) {
            // merge M-R9: centred in the work area, title bar included (Lbp3WindowFit; SDL centred the client area),
            // and the windowed size in pixels (the Display page's sizes; ApplyDisplay converts).
            Lbp3WindowFit::CenterInWorkArea(NativeHandle(window));
            int pw = 0, ph = 0;
            SDL_GetWindowSizeInPixels(window, &pw, &ph);
            s.windowed_width = pw;
            s.windowed_height = ph;
        }
    }
    if (on_hdr_display) {
        std::printf("Display: HDR on in Windows\n");
    }
}

WindowSDL::~WindowSDL() {
    SDL_DestroyWindow(window);
}

void WindowSDL::BeginTextInput(const std::string& initial, const std::string& prompt) {
    std::scoped_lock lock{text_mutex};
    text = initial;
    text_prompt = prompt;
    text_state = 0;
    text_requested = true;
}

void WindowSDL::FinishTextInput(bool accept) {
    std::scoped_lock lock{text_mutex};
    if (!text_active && !text_requested) return;
    text_requested = false;
    text_state = accept ? 1 : 2;
    text_stop_requested = true;
}

int WindowSDL::PollTextInput(std::string& out) {
    std::scoped_lock lock{text_mutex};
    out = text;
    return text_state;
}

void WindowSDL::UpdateTextTitle() {
    const std::string title = text_active ? base_title + " \u2014 " + text_prompt + ": " + text + "_  (Enter = OK, Esc = cancel)"
                                          : base_title;
    SDL_SetWindowTitle(window, title.c_str());
    BbOverlay::SetTextEntry(text_active, text_prompt, text);
}

bool WindowSDL::PollEvents() {
    {
        std::scoped_lock lock{text_mutex};
        if (text_requested) { // SDL text input must be toggled from the window thread
            text_requested = false;
            text_active = true;
            SDL_StartTextInput(window);
            UpdateTextTitle();
        }
        if (text_stop_requested) { // FinishTextInput from the pad reader
            text_stop_requested = false;
            text_active = false;
            SDL_StopTextInput(window);
            UpdateTextTitle();
        }
    }
    if (!text_active) {
        BbOverlay::UpdateTextInput(window);
    }
    PollMenuFile(window);   // lbp3 (merge M-R6)
    ApplyDisplay(window);
    { // lbp3 (merge M-R8): the Display page's monitor list, at the start and every 2 s (monitors come and go)
        static Uint64 published = 0;
        const Uint64 now = SDL_GetTicks();
        if (published == 0 || now - published >= 2000) {
            published = now;
            PublishDisplays(window);
        }
    }
    if (BbOverlay::TakeInputReload()) { // lbp3 (merge M-R7): the menu's button mapping wrote input.ini (as F8)
        reload_requested.store(true, std::memory_order_relaxed);
    }
    Lbp3Mouse::Tick(window); // LBP3 mouse in Create (their R18): only while the runtime asks for it
    SDL_Event event;
    bool pad_used = false, mouse_used = false; // the cursor follows them too (UpdateCursor)
    // Mouse input counts once the batch is read, and only when no controller was in use during it:
    // a mapping program moves the mouse while a stick is pushed, and its events can come before
    // the controller's in the same batch.
    bool mouse_seen = false, pad_busy = pads.InUse(), pad_turning = pads.SticksPushed(BbPadUse::Turning);
    while (SDL_PollEvent(&event)) {
        // The cursor follows the device that was used last: a click, the wheel or a real mouse
        // movement, or a controller button or a stick or trigger pushed past half.
        switch (event.type) {
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_WHEEL:
            mouse_seen = true;
            break;
        case SDL_EVENT_MOUSE_MOTION:
            if (std::abs(event.motion.xrel) + std::abs(event.motion.yrel) >= 3.0f) {
                mouse_seen = true;
                // Without a mouse device (SDL id 0: SendInput) while a stick turns: a mapping
                // program's. Said once; the launcher explains it after the game (bbport_help).
                static bool said;
                if (!said && event.motion.which == 0 && pad_turning) {
                    said = true;
                    std::printf("Input: mouse motion from Steam's Desktop Layout (or another program) while the "
                                "controller is used: ignored. Its key presses still reach the game: turn Steam "
                                "Input off for this game or the Desktop Layout off in Steam's controller settings\n");
                }
            }
            break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
            pad_used = true;
            pads.Button(event.gbutton.which, event.gbutton.button, true);
            pad_busy = true;
            break;
        case SDL_EVENT_GAMEPAD_BUTTON_UP:
            pads.Button(event.gbutton.which, event.gbutton.button, false);
            break;
        case SDL_EVENT_GAMEPAD_REMOVED:
            pads.Removed(event.gdevice.which);
            break;
        case SDL_EVENT_GAMEPAD_ADDED:
            std::printf("Input: controller %s: %s\n", SDL_GetGamepadNameForID(event.gdevice.which),
                        SDL_GetGamepadStringForType(SDL_GetGamepadTypeForID(event.gdevice.which)));
            break;
        case SDL_EVENT_GAMEPAD_AXIS_MOTION:
            if (std::abs(int(event.gaxis.value)) > 16000) {
                pad_used = true;
            }
            pads.Axis(event.gaxis.which, event.gaxis.axis, event.gaxis.value);
            pad_busy = pad_busy || pads.InUse();
            pad_turning = pad_turning || pads.SticksPushed(BbPadUse::Turning);
            break;
        default:
            break;
        }
        // lbppc: Alt+Enter switches between windowed and fullscreen, menu or text box open or not. Neither its Enter
        // (Options by default, OK in menus) nor that Enter's release reach the game or the menu; runtime_pad.c also
        // hides an Enter held with Alt from the game, as the keyboard state already has it before this event is read.
        // Alt itself stays the game's. A held Enter repeats without switching again.
        if (event.type == SDL_EVENT_KEY_DOWN && IsEnter(event.key.scancode) && (event.key.mod & SDL_KMOD_ALT) &&
            !(event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI))) {
            alt_enter_held.fetch_or(event.key.scancode == SDL_SCANCODE_RETURN ? 1 : 2, std::memory_order_relaxed);
            if (!event.key.repeat) {
                ToggleFullscreen();
            }
            continue;
        }
        if ((event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP) && IsEnter(event.key.scancode)) {
            const int bit = event.key.scancode == SDL_SCANCODE_RETURN ? 1 : 2;
            if (alt_enter_held.load(std::memory_order_relaxed) & bit) {
                if (event.type == SDL_EVENT_KEY_UP) {
                    alt_enter_held.fetch_and(~bit, std::memory_order_relaxed);
                }
                continue; // still the Alt+Enter press (its repeats after Alt was let go, then its release)
            }
        }
        // HOT-003: the toggle/reload hotkeys work regardless of the menu or text dialog (F8
        // must reload input.ini even with the menu open), so they are handled before anything
        // else gets a chance to consume the key event. Held-down repeats are ignored the same
        // way the menu's own Insert/Escape toggle already is (!event.key.repeat).
        if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat) {
            const int32_t scancode = static_cast<int32_t>(event.key.scancode);
            if (scancode == toggle_scancode.load(std::memory_order_relaxed) &&
                mouse_mode_available.load(std::memory_order_relaxed)) {
                mouse_mode_on.store(!mouse_mode_on.load(std::memory_order_relaxed), std::memory_order_relaxed);
                continue;
            }
            if (scancode == reload_scancode.load(std::memory_order_relaxed)) {
                reload_requested.store(true, std::memory_order_relaxed);
                continue;
            }
        }
        if (event.type == SDL_EVENT_WINDOW_FOCUS_GAINED) {
            window_focused = true;
        } else if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
            window_focused = false;
        }
        // Mouse motion/buttons/wheel feed the pad only while captured (MOU-002..006); the
        // overlay (menu) gets its own mouse handling below via BbOverlay::HandleEvent and is
        // mutually exclusive with capture (WantsMouseCapture() is false whenever the menu is
        // open), so there is no double consumption of the same event by both paths. Note:
        // mouse_captured_last only updates once per PollEvents call (below the event loop), so
        // a menu-opening event (L3+R3, Insert) followed within the same batch by a mouse event
        // can still see the old captured state for one iteration; accepted as a one-frame
        // edge case rather than re-evaluating capture per event for a cosmetic gain.
        if (mouse_captured_last) {
            // A mapping program's movement and clicks while the controller is in use are the
            // controller's: they would turn the camera a second time and press its buttons twice.
            if (event.type == SDL_EVENT_MOUSE_MOTION && !pad_turning) {
                std::scoped_lock lock{mouse_mutex};
                mouse.dx += event.motion.xrel;
                mouse.dy += event.motion.yrel;
                mouse_totals.dx += event.motion.xrel;
                mouse_totals.dy += event.motion.yrel;
            } else if ((event.type == SDL_EVENT_MOUSE_BUTTON_DOWN && !pad_busy) ||
                       event.type == SDL_EVENT_MOUSE_BUTTON_UP) {
                std::scoped_lock lock{mouse_mutex};
                const uint32_t mask = SDL_BUTTON_MASK(event.button.button);
                if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN) mouse.buttons |= mask;
                else mouse.buttons &= ~mask;
            } else if (event.type == SDL_EVENT_MOUSE_WHEEL && !pad_busy) {
                const uint64_t expiry = SDL_GetTicks() + kWheelPulseMs;
                {
                    std::scoped_lock lock{mouse_mutex};
                    mouse_totals.wheel += event.wheel.y > 0 ? 1 : event.wheel.y < 0 ? -1 : 0;
                }
                if (event.wheel.y > 0) g_wheel_expiry_ms[0] = expiry; // WHEEL_UP
                else if (event.wheel.y < 0) g_wheel_expiry_ms[1] = expiry; // WHEEL_DOWN
                if (event.wheel.x > 0) g_wheel_expiry_ms[3] = expiry; // WHEEL_RIGHT
                else if (event.wheel.x < 0) g_wheel_expiry_ms[2] = expiry; // WHEEL_LEFT
            }
        }
        if (text_active && (event.type == SDL_EVENT_TEXT_INPUT || event.type == SDL_EVENT_KEY_DOWN)) {
            std::scoped_lock lock{text_mutex};
            if (event.type == SDL_EVENT_TEXT_INPUT) {
                text += event.text.text;
            } else if (event.key.key == SDLK_BACKSPACE && !text.empty()) {
                size_t cut = text.size() - 1; // drop one UTF-8 code point
                while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) --cut;
                text.erase(cut);
            } else if (event.key.key == SDLK_RETURN || event.key.key == SDLK_KP_ENTER || event.key.key == SDLK_ESCAPE) {
                text_state = event.key.key == SDLK_ESCAPE ? 2 : 1;
                text_active = false;
                SDL_StopTextInput(window);
            }
            UpdateTextTitle();
            continue;
        }
        // The controller finishes the text dialog too: Cross (A) accepts, Circle (B) cancels.
        if (text_active && event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN &&
            (event.gbutton.button == SDL_GAMEPAD_BUTTON_SOUTH ||
             event.gbutton.button == SDL_GAMEPAD_BUTTON_EAST)) {
            std::scoped_lock lock{text_mutex};
            text_state = event.gbutton.button == SDL_GAMEPAD_BUTTON_SOUTH ? 1 : 2;
            text_active = false;
            SDL_StopTextInput(window);
            UpdateTextTitle();
            continue;
        }
        // An invitation on screen (bbport_invite.h): Cross (A) or Enter joins, Circle (B) or Esc does not.
        if (BbInvite::BoxShown() && !text_active &&
            ((event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat &&
              (event.key.key == SDLK_RETURN || event.key.key == SDLK_KP_ENTER || event.key.key == SDLK_ESCAPE)) ||
             (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN &&
              (event.gbutton.button == SDL_GAMEPAD_BUTTON_SOUTH || event.gbutton.button == SDL_GAMEPAD_BUTTON_EAST)))) {
            BbInvite::Answer(event.type == SDL_EVENT_KEY_DOWN ? event.key.key != SDLK_ESCAPE
                                                             : event.gbutton.button == SDL_GAMEPAD_BUTTON_SOUTH);
            continue;
        }
        Lbp3Mouse::HandleEvent(window, event); // lbp3 (merge M-R6): observes only
        if (BbOverlay::HandleEvent(event)) {
            continue;
        }
        // lbp3 (merge M-R6): LittleBigPlanet 3 PC's teleport (T, F2..F5) and free camera (F6, F7, F8 while it is on,
        // mouse look): only once their runtime hooks report in (LBPPC_FREECAM=1 or the 60 fps hooks); F8 without the
        // free camera stays LBPPC's input.ini reload (handled above).
        if (Lbp3Teleport::HandleEvent(window, event) || Lbp3Freecam::HandleEvent(window, event)) {
            continue;
        }
        // lbp3 (merge M-R7): their F9 starts / stops a video recording, once the menu's Recording page turned it on
        // (lbppc.ini recording=1); otherwise F9 stays the game's.
        if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat && event.key.key == SDLK_F9 &&
            (BbSettings::Get().recording || Lbp3Record::Active())) {
            Lbp3Record::Toggle();
            continue;
        }
        // lbp3 (merge M-R8): their F10 effect capture (drawdiff), only with the Recording page's switch on (lbppc.ini
        // effect_capture=1, off by default); their F12 bug report, only with the About page's switch on (bug_report=1,
        // off by default: F12 is Steam's screenshot key). Otherwise both keys stay the game's.
        if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat && event.key.key == SDLK_F10 &&
            BbSettings::Get().effect_capture) {
            Lbp3DrawDiff::RequestCapture();
            continue;
        }
        if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat && event.key.key == SDLK_F12 &&
            BbSettings::Get().bug_report) {
            BbBugReport::Request("F12");
            continue;
        }
        switch (event.type) {
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        case SDL_EVENT_WINDOW_RESIZED: {
            int w = 0, h = 0;
            SDL_GetWindowSizeInPixels(window, &w, &h);
            width = w;
            height = h;
            break;
        }
#ifdef _WIN32
        // HDR switched in Windows (Win+Alt+B) or the window moved to another display.
        case SDL_EVENT_WINDOW_HDR_STATE_CHANGED:
            on_hdr_display = event.window.data1 != 0;
            break;
#endif
        case SDL_EVENT_QUIT:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            is_open = false;
            break;
        default:
            break;
        }
    }
    if (mouse_seen && !pad_busy) { // a real mouse, not one a mapping program moves with the stick
        mouse_used = true;
    }
    // MOU-004: re-evaluated every PollEvents (not only on the events that could change it),
    // because the menu can also close from the render thread (bbport_overlay.cpp's "Close"
    // button sets menu_open there, not through an SDL event here).
    UpdateMouseCapture();
    UpdateCursor(pad_used, mouse_used);
    return is_open;
}

bool WindowSDL::WantsMouseCapture() const {
    // MOU-003: all of mouse mode on, window focused, menu closed, text dialog inactive.
    // BbOverlay::CapturesInput() already covers both the menu and the text entry box.
    // lbp3 (merge M-R6): the free camera, when flying, owns the mouse (right button looks).
    const auto& freecam = Lbp3Freecam::Get();
    return mouse_mode_on.load(std::memory_order_relaxed) && window_focused && !BbOverlay::CapturesInput() &&
           !(freecam.active && !freecam.lock);
}

void WindowSDL::UpdateMouseCapture() {
    const bool wants = WantsMouseCapture();
    if (wants == mouse_captured_last) {
        return;
    }
    mouse_captured_last = wants;
    SDL_SetWindowRelativeMouseMode(window, wants);
    // Enabling relative mode hides the cursor by itself; disabling it does not document giving
    // it back, so that side is made explicit here (SDL_ShowCursor is a no-op if already shown).
    if (!wants) {
        SDL_ShowCursor();
        cursor_hidden = false;
    }
    {
        // MOU-005/MOU-007: leaving capture drops whatever motion/buttons/wheel accumulated so
        // far -- a button still held when capture ends must never reach the pad as a press.
        std::scoped_lock lock{mouse_mutex};
        mouse.dx = mouse.dy = 0.0f;
        mouse.buttons = 0;
        mouse.wheel = 0;
        mouse.captured = wants;
    }
    if (!wants) {
        g_wheel_expiry_ms.fill(0);
    }
}

void WindowSDL::UpdateCursor(bool pad_used, bool mouse_used) {
    // Playing with the controller, the cursor stood in the middle of the game until it was moved
    // away by hand (a player's request: hide it as other games do). It hides on controller input
    // and comes back with the mouse; while the mouse is captured, relative mode hides it anyway.
    if (mouse_captured_last) {
        return;
    }
    if (mouse_used && cursor_hidden) {
        SDL_ShowCursor();
        cursor_hidden = false;
    } else if (pad_used && !mouse_used && !cursor_hidden) {
        SDL_HideCursor();
        cursor_hidden = true;
    }
}

void WindowSDL::TakeMouseInput(MouseInput& out) {
    std::scoped_lock lock{mouse_mutex};
    const uint64_t now = SDL_GetTicks();
    mouse.wheel = 0;
    for (size_t i = 0; i < g_wheel_expiry_ms.size(); ++i) {
        if (g_wheel_expiry_ms[i] > now) mouse.wheel |= (1u << i);
    }
    out = mouse;
    // Motion is drained (MOU-008: a delta is reported once, to the next sample only); held
    // buttons are not -- a button still down stays down across calls until its SDL_EVENT_MOUSE_
    // BUTTON_UP, same as SDL_GetMouseState would report. UpdateMouseCapture() is what clears
    // buttons/wheel on the capture->uncaptured transition (MOU-005/MOU-007), not this function.
    mouse.dx = mouse.dy = 0.0f;
}

void WindowSDL::SnapshotMouseFrame() {
    std::scoped_lock lock{mouse_mutex};
    const uint32_t frame = mouse_frame.frame + 1;
    mouse_frame = mouse_totals;
    mouse_frame.frame = frame;
}

WindowSDL::MouseTotals WindowSDL::MouseFrame() {
    std::scoped_lock lock{mouse_mutex};
    return mouse_frame;
}

void WindowSDL::ConfigureInput(bool mouse_mode_available_, int32_t toggle_scancode_, int32_t reload_scancode_) {
    mouse_mode_available.store(mouse_mode_available_, std::memory_order_relaxed);
    toggle_scancode.store(toggle_scancode_, std::memory_order_relaxed);
    reload_scancode.store(reload_scancode_, std::memory_order_relaxed);
    if (!mouse_mode_available_) {
        // MOU-001: without mouse_to_joystick in input.ini, the mode does not exist; turning it
        // off here also covers an F8 reload that removed the line while it was on.
        mouse_mode_on.store(false, std::memory_order_relaxed);
    } else if (!input_configured_once.exchange(true, std::memory_order_relaxed)) {
        // MOU-002: "mode starts on" applies only to the very first load (game startup). A
        // later F8 reload that keeps mouse_to_joystick present must not re-enable a mode the
        // player turned off with the hotkey in between.
        mouse_mode_on.store(true, std::memory_order_relaxed);
    }
}

int WindowSDL::TakeInputReloadRequested() {
    return reload_requested.exchange(false, std::memory_order_relaxed) ? 1 : 0;
}

} // namespace Frontend
