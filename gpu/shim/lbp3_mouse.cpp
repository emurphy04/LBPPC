// SPDX-License-Identifier: GPL-2.0-or-later
// lbp3: LittleBigPlanet 3 native mouse in Create mode (see lbp3_mouse.h).

#include "lbp3_mouse.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <atomic>
#include <mutex>
#include <SDL3/SDL.h>
#include "../lbp3gpu.h"
#include "bbport_chat.h"
#include "lbp3_freecam.h"
#include "lbp3_overlay.h"
#include "lbp3_settings.h"

namespace Lbp3Mouse {
namespace {
std::mutex mutex;
float pos_u = 0.5f, pos_v = 0.5f, wheel = 0.0f, delta_u = 0.0f, delta_v = 0.0f;
unsigned seq = 0, buttons = 0, clicks = 0;
bool inside = false, focus = true, known = false, relative = false;
std::atomic<int> want_relative{0};

void SetPos(SDL_Window* window, float x, float y) {
    int w = 0, h = 0;
    if (!window || !SDL_GetWindowSize(window, &w, &h) || w <= 0 || h <= 0) {
        return;
    }
    pos_u = x / float(w);
    pos_v = y / float(h);
    known = true;
    ++seq;
}
} // namespace

void HandleEvent(SDL_Window* window, const SDL_Event& event) {
    std::scoped_lock lock{mutex};
    switch (event.type) {
    case SDL_EVENT_MOUSE_MOTION: {
        inside = true;
        SetPos(window, event.motion.x, event.motion.y);
        int w = 0, h = 0;
        if (window && SDL_GetWindowSize(window, &w, &h) && w > 0 && h > 0) {
            delta_u += event.motion.xrel / float(w);
            delta_v += event.motion.yrel / float(h);
        }
        break;
    }
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP: {
        const unsigned bit = 1u << (event.button.button - 1);
        if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
            buttons |= bit;
            clicks |= bit; // a click shorter than one poll still reaches the game once
            inside = true;
            SetPos(window, event.button.x, event.button.y);
        } else {
            buttons &= ~bit;
        }
        break;
    }
    case SDL_EVENT_MOUSE_WHEEL:
        wheel += event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -event.wheel.y : event.wheel.y;
        break;
    case SDL_EVENT_WINDOW_MOUSE_ENTER:
        inside = true;
        break;
    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
        inside = false;
        buttons = 0;
        break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        focus = false;
        buttons = 0;
        break;
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
        focus = true;
        break;
    default:
        break;
    }
}

/* mouse_glide=<dx>,<dy>,<ms> (tests): smooth motion, pushed as relative motion events every event-loop pass */
float glide_vx = 0.0f, glide_vy = 0.0f, glide_fx = 0.0f, glide_fy = 0.0f;
Uint64 glide_end = 0, glide_last = 0;

void Tick(SDL_Window* window) {
    if (glide_end && window) {
        const Uint64 now = SDL_GetTicks();
        const Uint64 t = now < glide_end ? now : glide_end;
        const float dt = float(t - glide_last);
        glide_last = t;
        glide_fx += glide_vx * dt;
        glide_fy += glide_vy * dt;
        const float sx = std::floor(glide_fx), sy = std::floor(glide_fy);
        if (sx != 0.0f || sy != 0.0f) {
            glide_fx -= sx; glide_fy -= sy;
            int w = 0, h = 0;
            SDL_GetWindowSize(window, &w, &h);
            SDL_Event e{};
            e.type = SDL_EVENT_MOUSE_MOTION;
            e.motion.windowID = SDL_GetWindowID(window);
            {
                std::scoped_lock lock{mutex};
                e.motion.x = pos_u * float(w) + sx;
                e.motion.y = pos_v * float(h) + sy;
            }
            e.motion.xrel = sx;
            e.motion.yrel = sy;
            SDL_PushEvent(&e);
        }
        if (now >= glide_end) glide_end = 0;
    }
    const auto& fc = Lbp3Freecam::Get();
    if (!window || (fc.active && !fc.lock)) { // the free camera owns relative mode (RMB look)
        relative = false;
        return;
    }
    const bool want = want_relative.load() && !Lbp3Overlay::CapturesInput() && !BbChat::Captures() && focus;
    if (want != relative) {
        SDL_SetWindowRelativeMouseMode(window, want);
        relative = want;
    }
}

bool MenuCommand(SDL_Window* window, const std::string& text) {
    const auto eq = text.find('=');
    const std::string key = text.substr(0, eq);
    const std::string value = eq == std::string::npos ? "" : text.substr(eq + 1);
    if (key.compare(0, 6, "mouse_") != 0 || !window) {
        return false;
    }
    int w = 0, h = 0;
    SDL_GetWindowSize(window, &w, &h);
    SDL_Event e{};
    const SDL_WindowID id = SDL_GetWindowID(window);
    if (key == "mouse_move") {
        float u = 0.5f, v = 0.5f;
        if (std::sscanf(value.c_str(), "%f%*[,;/ ]%f", &u, &v) != 2) {
            return false;
        }
        e.type = SDL_EVENT_MOUSE_MOTION;
        e.motion.windowID = id;
        e.motion.x = u * float(w);
        e.motion.y = v * float(h);
        {
            std::scoped_lock lock{mutex};
            e.motion.xrel = e.motion.x - pos_u * float(w);
            e.motion.yrel = e.motion.y - pos_v * float(h);
        }
    } else if (key == "mouse_down" || key == "mouse_up") {
        e.type = key == "mouse_down" ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
        e.button.windowID = id;
        e.button.button = Uint8(std::atoi(value.c_str()));
        e.button.down = key == "mouse_down";
        e.button.clicks = 1;
        std::scoped_lock lock{mutex};
        e.button.x = pos_u * float(w);
        e.button.y = pos_v * float(h);
    } else if (key == "mouse_glide") {
        float dx = 0, dy = 0, ms = 0;
        if (std::sscanf(value.c_str(), "%f%*[,;/ ]%f%*[,;/ ]%f", &dx, &dy, &ms) != 3 || ms <= 0.0f) {
            return false;
        }
        glide_vx = dx / ms; glide_vy = dy / ms; glide_fx = glide_fy = 0.0f;
        glide_last = SDL_GetTicks();
        glide_end = glide_last + Uint64(ms);
        return true;
    } else if (key == "mouse_rel") { // relative motion in pixels (as a captured mouse reports it)
        float dx = 0, dy = 0;
        if (std::sscanf(value.c_str(), "%f%*[,;/ ]%f", &dx, &dy) != 2) {
            return false;
        }
        e.type = SDL_EVENT_MOUSE_MOTION;
        e.motion.windowID = id;
        std::scoped_lock lock{mutex};
        e.motion.x = pos_u * float(w) + dx;
        e.motion.y = pos_v * float(h) + dy;
        e.motion.xrel = dx;
        e.motion.yrel = dy;
    } else if (key == "mouse_wheel") {
        e.type = SDL_EVENT_MOUSE_WHEEL;
        e.wheel.windowID = id;
        e.wheel.y = std::strtof(value.c_str(), nullptr);
        e.wheel.direction = SDL_MOUSEWHEEL_NORMAL;
    } else {
        return false;
    }
    SDL_PushEvent(&e);
    return true;
}

} // namespace Lbp3Mouse

extern "C" void lbp3gpu_mouse_want_relative(int on) {
    Lbp3Mouse::want_relative = on;
}

extern "C" int lbp3gpu_mouse_poll(Lbp3MouseInput* out) {
    const auto& s = Lbp3Settings::Get();
    const auto& fc = Lbp3Freecam::Get();
    std::scoped_lock lock{Lbp3Mouse::mutex};
    out->enabled = s.mouse_create;
    out->buttons_enabled = s.mouse_create_buttons;
    out->menus_enabled = s.mouse_create_menus;
    out->captured = Lbp3Overlay::CapturesInput() || BbChat::Captures() || (fc.active && !fc.lock);
    out->inside = Lbp3Mouse::inside && Lbp3Mouse::known;
    out->focus = Lbp3Mouse::focus;
    out->u = Lbp3Mouse::pos_u;
    out->v = Lbp3Mouse::pos_v;
    out->seq = Lbp3Mouse::seq;
    out->buttons = Lbp3Mouse::buttons | Lbp3Mouse::clicks;
    Lbp3Mouse::clicks = 0;
    out->wheel = Lbp3Mouse::wheel;
    Lbp3Mouse::wheel = 0.0f;
    out->du = Lbp3Mouse::delta_u;
    out->dv = Lbp3Mouse::delta_v;
    Lbp3Mouse::delta_u = Lbp3Mouse::delta_v = 0.0f;
    out->speed = s.mouse_create_speed;
    out->relative = Lbp3Mouse::relative;
    return out->enabled;
}
