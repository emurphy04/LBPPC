// SPDX-License-Identifier: GPL-2.0-or-later
// lbp3: LittleBigPlanet 3 free camera settings and mouse input (see lbp3_freecam.h).

#include "lbp3_freecam.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <SDL3/SDL.h>
#include "../lbp3gpu.h"
#include "lbp3_overlay.h"

namespace Lbp3Freecam {
namespace {
std::mutex mouse_mutex;
float mouse_dx = 0.0f, mouse_dy = 0.0f, wheel = 0.0f;
bool rmb = false, relative = false;

void SetRelative(SDL_Window* window, bool on) {
    if (relative == on || !window) {
        return;
    }
    SDL_SetWindowRelativeMouseMode(window, on);
    relative = on;
}
} // namespace

/* LBP3_FREECAM_EVTEST=<s> (tests): from <s> seconds after the first poll, real SDL events go through the window's event
 * queue: F7 (on), right mouse button held + mouse motion (look), F8 (lock) and F8 (unlock), F7 (off). Keyboard *state*
 * (WASD) cannot be injected this way. */
void EventTest() {
    static const char* env = std::getenv("LBP3_FREECAM_EVTEST");
    static Uint64 t0 = 0;
    static int step = 0;
    if (!env || !*env || step < 0) {
        return;
    }
    const Uint64 now = SDL_GetTicks();
    if (!t0) {
        t0 = now + Uint64(std::atof(env) * 1000.0);
    }
    if (now < t0) {
        return;
    }
    const Uint64 ms = now - t0;
    auto key = [](SDL_Keycode k) {
        SDL_Event e{};
        e.type = SDL_EVENT_KEY_DOWN;
        e.key.key = k;
        e.key.down = true;
        SDL_PushEvent(&e);
        e.type = SDL_EVENT_KEY_UP;
        e.key.down = false;
        SDL_PushEvent(&e);
    };
    auto button = [](bool down) {
        SDL_Event e{};
        e.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
        e.button.button = SDL_BUTTON_RIGHT;
        e.button.down = down;
        SDL_PushEvent(&e);
    };
    if (step == 0) { key(SDLK_F7); step = 1; std::printf("EVTEST F7\n"); }
    else if (step == 1 && ms > 1500) { button(true); step = 2; std::printf("EVTEST RMB down\n"); }
    else if (step == 2 && ms < 3500) {
        SDL_Event e{};
        e.type = SDL_EVENT_MOUSE_MOTION;
        e.motion.xrel = 4.0f;
        e.motion.yrel = -1.0f;
        SDL_PushEvent(&e);
    } else if (step == 2) { button(false); step = 3; std::printf("EVTEST RMB up\n"); }
    else if (step == 3 && ms > 5000) { key(SDLK_F8); step = 4; std::printf("EVTEST F8 (lock)\n"); }
    else if (step == 4 && ms > 9000) { key(SDLK_F8); step = 5; std::printf("EVTEST F8 (unlock)\n"); }
    else if (step == 5 && ms > 11000) { key(SDLK_F7); step = 6; std::printf("EVTEST F7 (off)\n"); }
    else if (step == 6 && ms > 13000) { key(SDLK_F7); step = -1; std::printf("EVTEST F7 (on again: must fly, not locked)\n"); }
}

State& Get() {
    static State state;
    return state;
}

bool HandleEvent(SDL_Window* window, const SDL_Event& event) {
    State& s = Get();
    if (event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_F6 && !event.key.repeat && s.supported) {
        s.hide_ui = !s.hide_ui; /* F70: with or without the free camera (videos, screenshots) */
        std::printf("Hide HUD / UI: %s (F6)\n", s.hide_ui ? "on" : "off");
        return true;
    }
    if (event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_F7 && !event.key.repeat && s.supported) {
        s.active = !s.active;
        s.lock = false; /* F7 always starts / ends in the flying mode */
        std::printf("Freecam: %s (F7)\n", s.active ? "on" : "off");
        if (!s.active) {
            SetRelative(window, false);
            rmb = false;
        }
        return true;
    }
    if (event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_F8 && !event.key.repeat && s.supported && s.active) {
        s.lock = !s.lock;
        std::printf("Freecam: camera %s (F8)\n", s.lock ? "locked, input to the game" : "free");
        SetRelative(window, false);
        rmb = false;
        return true;
    }
    if (!s.active || s.lock || Lbp3Overlay::CapturesInput()) {
        if (relative) {
            SetRelative(window, false);
            rmb = false;
        }
        return false;
    }
    switch (event.type) {
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (event.button.button == SDL_BUTTON_RIGHT) {
            rmb = event.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
            SetRelative(window, rmb);
        }
        return true;
    case SDL_EVENT_MOUSE_MOTION:
        if (rmb) {
            std::scoped_lock lock{mouse_mutex};
            mouse_dx += event.motion.xrel;
            mouse_dy += event.motion.yrel;
        }
        return true;
    case SDL_EVENT_MOUSE_WHEEL: {
        std::scoped_lock lock{mouse_mutex};
        wheel += event.wheel.y;
        return true;
    }
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        SetRelative(window, false);
        rmb = false;
        return false;
    default:
        return false;
    }
}

bool MenuCommand(const std::string& text) {
    State& s = Get();
    const auto eq = text.find('=');
    const std::string key = text.substr(0, eq);
    const std::string value = eq == std::string::npos ? "" : text.substr(eq + 1);
    if (key == "freecam") {
        s.active = value != "0";
        if (!s.active) {
            s.lock = false;
        }
    } else if (key == "freecam_lock") {
        s.lock = value != "0";
    } else if (key == "freecam_pause") {
        s.pause = value != "0";
    } else if (key == "freecam_hide_ui" || key == "hide_ui") {
        s.hide_ui = value != "0";
    } else if (key == "freecam_pad") {
        s.pad = value != "0";
    } else if (key == "freecam_fov") {
        s.fov = std::strtof(value.c_str(), nullptr);
    } else if (key == "freecam_speed") {
        s.speed = std::strtof(value.c_str(), nullptr);
    } else if (key == "freecam_look") {
        s.look = std::strtof(value.c_str(), nullptr);
    } else if (key == "freecam_reset") {
        ++s.reset;
    } else if (key == "freecam_mouse") {
        float dx = 0, dy = 0;
        if (std::sscanf(value.c_str(), "%f%*[,;/ ]%f", &dx, &dy) != 2) {
            return false;
        }
        std::scoped_lock lock{mouse_mutex};
        mouse_dx += dx;
        mouse_dy += dy;
    } else {
        return false;
    }
    return true;
}

} // namespace Lbp3Freecam

extern "C" int lbp3gpu_freecam_poll(Lbp3FreecamInput* out) {
    auto& s = Lbp3Freecam::Get();
    s.supported = 1;
    if (!s.active) {
        s.lock = false; /* turned off from the menu: the next F7 flies again */
    }
    Lbp3Freecam::EventTest();
    out->active = s.active;
    out->pause = s.pause;
    out->hide_ui = s.hide_ui;
    out->pad = s.pad;
    out->lock = s.lock;
    out->fov = s.fov;
    out->look = s.look;
    out->reset = s.reset;
    out->menu = Lbp3Overlay::CapturesInput();
    {
        std::scoped_lock lock{Lbp3Freecam::mouse_mutex};
        out->mouse_dx = Lbp3Freecam::mouse_dx;
        out->mouse_dy = Lbp3Freecam::mouse_dy;
        out->rmb = Lbp3Freecam::rmb;
        if (Lbp3Freecam::wheel != 0.0f) { // the wheel changes the speed (x1.25 per notch)
            float v = s.speed * std::pow(1.25f, Lbp3Freecam::wheel);
            s.speed = std::clamp(v, 20.0f, 20000.0f);
        }
        Lbp3Freecam::mouse_dx = Lbp3Freecam::mouse_dy = Lbp3Freecam::wheel = 0.0f;
    }
    out->speed = s.speed;
    return out->active;
}

extern "C" void lbp3gpu_freecam_info(float game_fov, float x, float y, float z) {
    auto& s = Lbp3Freecam::Get();
    s.game_fov = game_fov;
    s.pos[0] = x;
    s.pos[1] = y;
    s.pos[2] = z;
}

extern "C" void lbp3gpu_freecam_set_active(int on) {
    Lbp3Freecam::Get().active = on != 0;
}
