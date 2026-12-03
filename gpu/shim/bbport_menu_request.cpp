// SPDX-License-Identifier: GPL-2.0-or-later
// lbppc (M-R13): see bbport_menu_request.h.
#include "bbport_menu_request.h"

#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <mutex>

namespace BbMenuRequest {

namespace {

std::atomic<bool> ready{false};
std::atomic<int> waiting{None};
std::atomic<const char*> waiting_source{nullptr};
std::atomic<bool> logged_dropped{false};
std::mutex openers_mutex;
std::string ready_openers; // under openers_mutex

bool SameText(const char* a, const char* b) {
    for (; *a && *b; ++a, ++b) {
        if (std::tolower(static_cast<unsigned char>(*a)) != std::tolower(static_cast<unsigned char>(*b))) {
            return false;
        }
    }
    return *a == *b;
}

} // namespace

void SetReady(const std::string& openers) {
    {
        std::scoped_lock lock{openers_mutex};
        ready_openers = openers;
    }
    ready = true;
}

bool Ready() {
    return ready;
}

bool Request(int open, const char* source) {
    if (!ready) {
        if (!logged_dropped.exchange(true)) {
            std::printf("Menu: a request to %s it came before the menu was ready (dropped)\n",
                        open > 0 ? "open" : open == 0 ? "close" : "toggle");
            std::fflush(stdout);
        }
        return false;
    }
    const int value = open > 0 ? 1 : open == 0 ? 0 : -1;
    waiting_source = source;
    if (value < 0) {
        // A toggle on top of a waiting toggle cancels it; on top of open / close it flips that.
        int expected = waiting.load();
        while (!waiting.compare_exchange_weak(expected, expected == -1 ? None
                                                        : expected == None ? -1
                                                                           : 1 - expected)) {
        }
        return true;
    }
    waiting = value;
    return true;
}

bool Waiting() {
    return waiting.load() != None;
}

int Take(bool open_now, const char** source) {
    const int value = waiting.exchange(None);
    const char* from = waiting_source.exchange(nullptr);
    if (source) {
        *source = from;
    }
    if (value == None) {
        return None;
    }
    return value < 0 ? (open_now ? 0 : 1) : value;
}

std::string Openers() {
    if (ready) {
        std::scoped_lock lock{openers_mutex};
        return ready_openers;
    }
    // As the overlay reads them (bbport_overlay.cpp MenuKey / MenuPadCombo), without SDL's key names.
    std::string text;
    const char* key = std::getenv("BB_MENU_KEY");
    if (!key || !*key) {
        text = "Insert";
    } else if (!SameText(key, "none")) {
        text = key;
        text[0] = char(std::toupper(static_cast<unsigned char>(text[0])));
    }
    const char* pad = std::getenv("BB_MENU_PAD");
    if (!pad || !SameText(pad, "off")) {
        text += text.empty() ? "" : " / ";
        text += pad && SameText(pad, "back+start") ? "Select+Start" : "L3+R3";
    }
    return text;
}

void ResetForTest() {
    ready = false;
    waiting = None;
    waiting_source = nullptr;
    logged_dropped = false;
    std::scoped_lock lock{openers_mutex};
    ready_openers.clear();
}

} // namespace BbMenuRequest
