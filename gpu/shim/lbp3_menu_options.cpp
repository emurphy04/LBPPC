// SPDX-License-Identifier: GPL-2.0-or-later
// lbp3: PT3-GFX: shared setting names, lists and hints for the F1 menu and the launcher (lbp3_menu_options.h).
#include "lbp3_menu_options.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace Lbp3Options {

std::string SizeText(Size s) {
    return std::to_string(s.w) + " x " + std::to_string(s.h);
}

std::string HzText(double hz) {
    char text[32];
    const double r1 = std::round(hz * 10.0) / 10.0;
    if (std::fabs(hz - std::round(hz)) < 0.005) {
        std::snprintf(text, sizeof(text), "%d Hz", int(std::lround(hz)));
    } else if (std::fabs(hz - r1) < 0.005) {
        std::snprintf(text, sizeof(text), "%.1f Hz", hz);
    } else {
        std::snprintf(text, sizeof(text), "%.2f Hz", hz);
    }
    return text;
}

std::string ShortHint(const char* text) {
    const std::string note(text ? text : "");
    const size_t stop = note.find(". ");
    return stop == std::string::npos ? note : note.substr(0, stop + 1);
}

// ---- Frame rate limit ----

const char* const FrameRateHelp =
    "The most frames per second the game shows. 30 (original) is the game as it was on PS4. Higher limits look "
    "smoother, and the game's speed and controls stay the same. With VSync on, the game never goes above your "
    "monitor's refresh rate.";
const char* const CustomLimitHelp = "Type a number from 31 to 1000 and press Enter.";
const char* const FrameGenerationHelp =
    "Turns 30 fps into 60 by adding generated frames. Controls feel a little slower, and menus and movies stay at 30. "
    "Works best with VSync on.";

std::vector<int> FrameRateCommonRates(double display_hz, bool vsync) {
    static const int common[] = {72, 75, 90, 100, 120, 144, 165, 170, 180, 200, 240, 280, 300, 360};
    const int own = int(std::floor(display_hz + 0.05)); // 59.94 -> 59, 143.9 -> 143, 165.0 -> 165
    std::vector<int> rates{60};
    for (const int r : common) {
        if (r < own || (!vsync && r > own)) {
            rates.push_back(r);
        }
    }
    if (own > 60) {
        rates.push_back(own);
    }
    std::sort(rates.begin(), rates.end());
    rates.erase(std::unique(rates.begin(), rates.end()), rates.end());
    return rates;
}

std::vector<Option> FrameRateOptions(double display_hz, bool vsync) {
    std::vector<Option> options;
    options.push_back({"30 (original)", 30});
    const int own = int(std::floor(display_hz + 0.05));
    for (const int rate : FrameRateCommonRates(display_hz, vsync)) {
        options.push_back({rate == own ? std::to_string(rate) + " (your display)" : std::to_string(rate), rate});
    }
    options.push_back({"Match display (" + HzText(display_hz) + ")", 0});
    options.push_back({vsync ? "Unlimited (VSync caps it at " + std::to_string(int(std::lround(display_hz))) + ")"
                             : std::string("Unlimited"),
                       -1});
    options.push_back({"Custom...", FrameRateCustom});
    return options;
}

int FrameRateIndex(const std::vector<Option>& options, int limit) {
    for (int i = 0; i < int(options.size()); ++i) {
        if (options[i].value == limit) {
            return i;
        }
    }
    return int(options.size()) - 1; // Custom...
}

std::string FrameRatePreview(const std::vector<Option>& options, int limit) {
    const int i = FrameRateIndex(options, limit);
    if (options[i].value == FrameRateCustom) {
        return "Custom (" + std::to_string(limit) + ")";
    }
    return options[i].label;
}

// ---- Anti-aliasing / Upscaling ----

const char* const MethodHelp =
    "Smooths edges, and can draw the game smaller and scale it up to run faster. FSR 3.1 works on any graphics card. "
    "DLSS needs an NVIDIA RTX card and NVIDIA's DLSS file, which you add in the launcher's Settings. Choices that "
    "don't work on this PC are greyed out; point at one to see why.";

const std::vector<int>& Methods() {
    static const std::vector<int> methods{Off, Fsr3, Dlss, Fsr4, Fsr411, Xess};
    return methods;
}

bool MethodListed(int upscaler, bool files_present) {
    switch (upscaler) {
    case Fsr4:
    case Fsr411:
    case Xess: return files_present;
    default: return true;
    }
}

const char* MethodLabel(int upscaler) {
    switch (upscaler) {
    case Fsr3: return "FSR 3.1";
    case Fsr4: return "FSR 4";
    case Fsr411: return "FSR 4.1.1";
    case Dlss: return "DLSS";
    case Xess: return "XeSS";
    default: return "Off";
    }
}

bool Temporal(int upscaler) {
    return upscaler == Fsr3 || upscaler == Fsr4 || upscaler == Fsr411 || upscaler == Dlss || upscaler == Xess;
}

// ---- Render resolution ----

const char* const RenderHelpTemporal =
    "How big the game draws the 3D scene. Native draws it at full size. Quality to Ultra Performance draw it smaller "
    "and scale it up, which runs faster but looks a little softer. The HUD always stays sharp.";
const char* const RenderHelpOff =
    "How big the game draws the 3D scene, compared with the PS4's 1920 x 1080. Above 100% looks sharper but needs "
    "a stronger graphics card.";

namespace {

// Python's round() (ties to even) of x: scripts/graphics_options.py rounds the same sizes.
long RoundEven(double x) {
    const double f = std::floor(x);
    const double d = x - f;
    if (d > 0.5) return long(f) + 1;
    if (d < 0.5) return long(f);
    return (long(f) % 2 == 0) ? long(f) : long(f) + 1;
}

constexpr double Ratios[PresetCount] = {1.0, 2.0 / 3.0, 0.58, 0.5, 1.0 / 3.0};

Size ScaleSize(int scale, Size custom) {
    switch (scale) {
    case Scale150: return {2880, 1620};
    case Scale200: return {3840, 2160};
    case ScaleCustom: return custom.w > 0 && custom.h > 0 ? custom : Size{2560, 1440};
    default: return GameSize;
    }
}

} // namespace

Plan MakePlan(int upscaler, int preset, int render_scale, Size custom, bool render_output, Size out) {
    Plan p;
    if (out.w <= 0 || out.h <= 0) {
        out = GameSize;
    }
    if (Temporal(upscaler)) {
        preset = std::clamp(preset, 0, PresetCount - 1);
        if (preset == Native) {
            // The output size when it is bigger than the game's own (width a multiple of 8, even height: patches.py).
            const Size n{std::min(out.w / 8 * 8, 7680), std::min(out.h / 2 * 2, 4320)};
            const bool bigger = n.w >= GameSize.w && n.h >= GameSize.h && n != GameSize;
            p.render = p.display = bigger ? n : GameSize;
            p.output_at_render = bigger;
            return p;
        }
        const double r = Ratios[preset];
        p.render = {int(std::max(640L, RoundEven(out.w * r / 8) * 8)), int(std::max(360L, RoundEven(out.h * r / 2) * 2))};
        p.display = out;
        p.super_resolution = p.render.w < out.w || p.render.h < out.h;
        if (!p.super_resolution) {
            p.render = p.display = GameSize;
        }
        return p;
    }
    p.render = ScaleSize(std::clamp(render_scale, 0, ScaleCount - 1), custom);
    p.output_at_render = render_output && p.render != GameSize;
    p.display = p.output_at_render ? p.render : GameSize;
    return p;
}

std::string RenderChoiceName(int upscaler, int choice) {
    if (Temporal(upscaler)) {
        static const char* const names[PresetCount] = {nullptr, "Quality (67%)", "Balanced (58%)",
                                                       "Performance (50%)", "Ultra Performance (33%)"};
        if (choice <= Native || choice >= PresetCount) {
            return upscaler == Dlss ? "DLAA (100%)" : "Native (100%)";
        }
        return names[choice];
    }
    static const char* const scales[ScaleCount] = {"100%", "150%", "200%", "Custom"};
    return scales[std::clamp(choice, 0, ScaleCount - 1)];
}

std::string PlanText(const Plan& plan, Size window) {
    if (window.w <= 0 || window.h <= 0) {
        window = plan.display;
    }
    if (plan.render == window) {
        return SizeText(plan.render);
    }
    return SizeText(plan.render) + " -> " + SizeText(window);
}

std::vector<Option> RenderOptions(int upscaler, Size out, Size custom, bool render_output, Size window) {
    std::vector<Option> options;
    if (Temporal(upscaler)) {
        for (int preset = 0; preset < PresetCount; ++preset) {
            const Plan p = MakePlan(upscaler, preset, 0, custom, false, out);
            options.push_back({RenderChoiceName(upscaler, preset) + ": " + PlanText(p, window), preset});
        }
    } else {
        for (int scale = 0; scale < ScaleCount; ++scale) {
            const Plan p = MakePlan(Off, 0, scale, custom, render_output, out);
            options.push_back({RenderChoiceName(Off, scale) + ": " + PlanText(p, window), scale});
        }
    }
    return options;
}

// ---- DLSS model (F113: labels exactly as they are) ----

const char* const DlssModelHelp =
    "Which version of DLSS to use. The default is DLSS 4.5 (preset M; L at Ultra Performance): sharpest, but it costs "
    "more GPU time than DLSS 4 (K, NVIDIA's own choice). CNN is the older model: faster, but softer and with more "
    "ghosting in motion.";
// lbppc_upscaling.h DlssPreset: 0 = DLSS 4.5 (M / L), 1 = NVIDIA's choice (K), else the preset itself.
const int DlssModelValues[DlssModelCount] = {0, 1, 5, 6, 10, 11, 12, 13};
const char* const DlssModelLabels[DlssModelCount] = {
    "Default (DLSS 4.5: M, L at Ultra Performance)", "NVIDIA's choice (DLSS 4: K)", "CNN, preset E (faster)",
    "CNN, preset F (faster)", "Transformer, preset J", "Transformer, preset K", "Transformer 2, preset L",
    "Transformer 2, preset M"};

// ---- Display scaling ----

const char* const ScalingHelp = "How the picture is stretched when it doesn't match the window's size.";
const char* const ScalingLabels[ScalingCount] = {"Smooth", "Sharp (FSR 1)", "Pixel-perfect", "Pixelated"};
const char* const ScalingHints[ScalingCount] = {
    "Soft, with no artefacts.", "AMD FSR 1: crisper edges when the picture is made bigger.",
    "Only whole sizes (2x, 3x...), with black borders. No blur at all.", "Blocky, and fills the window."};

int ScalingFromKeys(bool fsr1, bool nearest, bool integer) {
    return integer ? PixelPerfect : fsr1 ? Sharp : nearest ? Pixelated : Smooth;
}

void ScalingToKeys(int scaling, bool& fsr1, bool& nearest, bool& integer) {
    fsr1 = scaling == Sharp;
    nearest = scaling == PixelPerfect || scaling == Pixelated;
    integer = scaling == PixelPerfect;
}

// lbp3: PT3B-CLAMP: the windowed size a monitor allows (see the header).
Size WindowFit(Size work_area, Size frame) {
    const int w = (work_area.w - frame.w) / 8 * 8, h = (work_area.h - frame.h) / 2 * 2;
    if (work_area.w <= 0 || work_area.h <= 0 || w < 320 || h < 180) {
        return {};
    }
    return {w, h};
}

Size FitWindow(Size want, Size fit) {
    if (fit.w <= 0 || fit.h <= 0) {
        return want;
    }
    return {std::min(want.w, fit.w), std::min(want.h, fit.h)};
}

WindowSizeList WindowSizeOptions(Size fit, Size current) {
    WindowSizeList list;
    const bool known = fit.w > 0 && fit.h > 0;
    for (const Size& preset : WindowPresets) {
        if (known && (preset.w > fit.w || preset.h > fit.h)) {
            continue; // does not fit the monitor with its task bar and the window's title bar
        }
        list.sizes.push_back(preset);
        list.labels.push_back(SizeText(preset));
    }
    const bool fit_listed = std::find(list.sizes.begin(), list.sizes.end(), fit) != list.sizes.end();
    if (known && !fit_listed) {
        list.sizes.push_back(fit);
        list.labels.push_back("Fits the screen (" + SizeText(fit) + ")");
    }
    const Size opens = FitWindow(current, fit);
    const auto it = std::find(list.sizes.begin(), list.sizes.end(), opens);
    if (it != list.sizes.end()) {
        list.current = int(it - list.sizes.begin());
    } else {
        list.current = int(list.sizes.size());
        list.sizes.push_back(opens);
        list.labels.push_back(SizeText(opens) + " (custom)");
    }
    return list;
}

} // namespace Lbp3Options
