// SPDX-License-Identifier: GPL-2.0-or-later
// lbp3: PT3B-CLAMP: see lbp3_window_fit.h.
#include "lbp3_window_fit.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <algorithm>
#include <string>
#include <vector>
#endif

namespace Lbp3WindowFit {

#ifdef _WIN32
namespace {

using Size = Lbp3Options::Size;

// The frame of a normal resizable window (SDL's style: caption, system menu, min/max boxes, sizing border).
constexpr DWORD WindowStyle = WS_OVERLAPPEDWINDOW;

template <typename F>
F Proc(const char* dll, const char* name) {
    HMODULE module = GetModuleHandleA(dll);
    if (!module) {
        module = LoadLibraryA(dll);
    }
    return module ? reinterpret_cast<F>(reinterpret_cast<void*>(GetProcAddress(module, name))) : nullptr;
}

// Physical pixels whatever this process's DPI awareness (the launcher, the game and run.py all agree).
struct PixelScope {
    using SetContext = HANDLE(WINAPI*)(HANDLE);
    SetContext set = Proc<SetContext>("user32.dll", "SetThreadDpiAwarenessContext");
    HANDLE old = set ? set(reinterpret_cast<HANDLE>(-4)) : nullptr; // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
    ~PixelScope() {
        if (set && old) {
            set(old);
        }
    }
};

Size ForMonitor(HMONITOR monitor) {
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (!monitor || !GetMonitorInfoW(monitor, &info)) {
        return {};
    }
    UINT dpi_x = 96, dpi_y = 96;
    using GetDpi = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
    if (const auto get_dpi = Proc<GetDpi>("shcore.dll", "GetDpiForMonitor");
        !get_dpi || get_dpi(monitor, 0 /* MDT_EFFECTIVE_DPI */, &dpi_x, &dpi_y) != S_OK) {
        dpi_y = 96;
    }
    RECT frame{0, 0, 0, 0};
    using Adjust = BOOL(WINAPI*)(LPRECT, DWORD, BOOL, DWORD, UINT);
    if (const auto adjust = Proc<Adjust>("user32.dll", "AdjustWindowRectExForDpi");
        !adjust || !adjust(&frame, WindowStyle, FALSE, 0, dpi_y)) {
        frame = RECT{0, 0, 0, 0};
        AdjustWindowRectEx(&frame, WindowStyle, FALSE, 0);
    }
    const RECT& work = info.rcWork;
    return Lbp3Options::WindowFit({int(work.right - work.left), int(work.bottom - work.top)},
                                  {int(frame.right - frame.left), int(frame.bottom - frame.top)});
}

struct Find {
    std::wstring device;
    HMONITOR monitor = nullptr;
};

BOOL CALLBACK FindMonitor(HMONITOR monitor, HDC, LPRECT, LPARAM data) {
    auto* find = reinterpret_cast<Find*>(data);
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (GetMonitorInfoW(monitor, &info) && find->device == info.szDevice) {
        find->monitor = monitor;
        return FALSE;
    }
    return TRUE;
}

} // namespace

Size ForMonitorIndex(int index) {
    PixelScope pixels;
    std::vector<std::wstring> names;
    std::wstring primary;
    DISPLAY_DEVICEW dev{};
    dev.cb = sizeof(dev);
    for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &dev, 0); ++i, dev.cb = sizeof(dev)) {
        if (!(dev.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)) continue;
        if (dev.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) primary = dev.DeviceName;
        else names.push_back(dev.DeviceName);
    }
    if (!primary.empty()) names.insert(names.begin(), primary);
    Find find;
    if (index >= 0 && index < int(names.size())) {
        find.device = names[index];
        EnumDisplayMonitors(nullptr, nullptr, FindMonitor, reinterpret_cast<LPARAM>(&find));
    }
    // An index that names no monitor: the primary one (as the game and run.py do).
    return ForMonitor(find.monitor ? find.monitor : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY));
}

Size ForPoint(int x, int y) {
    PixelScope pixels;
    return ForMonitor(MonitorFromPoint(POINT{x, y}, MONITOR_DEFAULTTONEAREST));
}

Size ForWindow(void* hwnd) {
    PixelScope pixels;
    return hwnd ? ForMonitor(MonitorFromWindow(static_cast<HWND>(hwnd), MONITOR_DEFAULTTONEAREST)) : Size{};
}

bool CenterInWorkArea(void* hwnd) {
    PixelScope pixels;
    const HWND window = static_cast<HWND>(hwnd);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    RECT outer{};
    if (!window || !GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &info) ||
        !GetWindowRect(window, &outer)) {
        return false;
    }
    const RECT& work = info.rcWork;
    const LONG x = work.left + std::max<LONG>(0, ((work.right - work.left) - (outer.right - outer.left)) / 2);
    const LONG y = work.top + std::max<LONG>(0, ((work.bottom - work.top) - (outer.bottom - outer.top)) / 2);
    return SetWindowPos(window, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE) != FALSE;
}
#else
Lbp3Options::Size ForWindow(void*) {
    return {};
}
bool CenterInWorkArea(void*) {
    return false;
}
Lbp3Options::Size ForMonitorIndex(int) {
    return {};
}
Lbp3Options::Size ForPoint(int, int) {
    return {};
}
#endif

} // namespace Lbp3WindowFit
