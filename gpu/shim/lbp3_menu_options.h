// SPDX-License-Identifier: GPL-2.0-or-later
// lbp3: PT3-GFX (playtest 3): ONE source for the names, option lists, labels and hints of the settings that both the
// in-game F1 menu (gpu/shim/lbp3_overlay.cpp) and the launcher (launcher/native/lbp3_launcher.cpp) show, so the two can
// never drift apart again. Plain C++ (std only): no settings, no Vulkan, no ImGui; the launcher links it on its own.
//
// Settings covered (lbp3.ini keys unchanged):
//   Frame rate limit          frame_rate_limit (30 original, 31..1000, 0 Match display, -1 Unlimited)
//   VSync                     vsync
//   Anti-aliasing / Upscaling upscaler (off, fsr3, fsr4, fsr411, dlss, xess)
//   Render resolution         preset (0 Native .. 4 Ultra Performance) with a temporal method;
//                             render_scale (1, 1.5, 2, WxH) with Off
//   DLSS model                dlss_model (labels exactly as F113)
//   Display scaling           fsr1 + scale_nearest + integer_scale (+ rcas / rcas_strength for Sharp)
//
// The render-size arithmetic here is the one scripts/graphics_options.py does at start (render_plan): keep them equal.
#pragma once

#include <string>
#include <vector>

namespace Lbp3Options {

/// One entry of a list. `value` is what is stored (see each list); `reason` is why it can't be chosen (greyed).
struct Option {
    std::string label;
    int value = 0;
    bool available = true;
    const char* reason = nullptr;
};

struct Size {
    int w = 0, h = 0;
    bool operator==(const Size& o) const { return w == o.w && h == o.h; }
    bool operator!=(const Size& o) const { return !(*this == o); }
};
/// "1704 x 960"
std::string SizeText(Size s);
/// "165 Hz", "59.94 Hz", "143.9 Hz"
std::string HzText(double hz);
/// A hint's first sentence (up to the first ". "): what a row shows under its name; the whole hint is the tooltip.
std::string ShortHint(const char* text);

// ---- Frame rate limit (lbp3.ini frame_rate_limit) -------------------------------------------------------------------
inline constexpr const char* FrameRateName = "Frame rate"; // merge M-R11: the launcher's and the page's name too
extern const char* const FrameRateHelp;
inline constexpr const char* CustomLimitName = "Custom limit";
extern const char* const CustomLimitHelp;
/// The "Custom..." entry's value (never stored).
inline constexpr int FrameRateCustom = -1000;
/// 60, the common rates below the display's (72, 75, 90, 100, 120, 144, 165, 170, 180, 200, 240, 280, 300, 360), the
/// display's own (rounded down: 143.9 -> 143); with VSync off also the common ones above it.
std::vector<int> FrameRateCommonRates(double display_hz, bool vsync);
/// "30 (original)", the common rates ("165 (your display)"), "Match display (165 Hz)", "Unlimited" (with VSync on:
/// "Unlimited (VSync caps it at 165)"), "Custom...".
std::vector<Option> FrameRateOptions(double display_hz, bool vsync);
/// The entry showing `limit`: its own, else the Custom entry.
int FrameRateIndex(const std::vector<Option>& options, int limit);
/// The closed list's text: the entry's label, or "Custom (72)".
std::string FrameRatePreview(const std::vector<Option>& options, int limit);

// ---- Display mode (lbp3.ini display_mode; the names are Lbp3Graphics::DisplayModeNames) ---------------------------
inline constexpr const char* DisplayModeName = "Display mode";
inline constexpr const char* DisplayModeHelp =
    "Borderless switches fastest with Alt+Tab. Exclusive fullscreen can use another resolution or refresh rate.";

// ---- VSync -----------------------------------------------------------------------------------------------------------
inline constexpr const char* VSyncName = "VSync";
inline constexpr const char* VSyncHelp = "Stops tearing, but adds a little input delay.";

// ---- Latency (lbp3.ini reflex / anti_lag, live; lbp3_reflex.h). Shown only when the GPU and driver support it ---------
inline constexpr const char* ReflexName = "NVIDIA Reflex";
inline constexpr const char* const ReflexLabels[] = {"Off", "On", "On + Boost"};
inline constexpr int ReflexCount = 3;
inline constexpr const char* ReflexHelp = "Lowers input delay. Boost also keeps the GPU clock up, which uses more power.";
inline constexpr const char* AntiLagName = "AMD Anti-Lag 2";
inline constexpr const char* const AntiLagLabels[] = {"Off", "On"};
inline constexpr int AntiLagCount = 2;
inline constexpr const char* AntiLagHelp = "Lowers input delay.";

// ---- Frame generation (FSR 3), only with Frame rate limit 30 (original) ---------------------------------------------
inline constexpr const char* FrameGenerationName = "Frame generation (FSR 3)";
extern const char* const FrameGenerationHelp;

// ---- Anti-aliasing / Upscaling (lbp3.ini upscaler=) ------------------------------------------------------------------
/// lbp3.ini upscaler values (the same numbers as Lbp3Settings::Upscaler).
enum Upscaler : int { Off = 0, Fsr3 = 1, Fsr4 = 2, Fsr411 = 3, Taa = 4, Dlss = 5, Xess = 6 };
inline constexpr const char* MethodName = "Anti-aliasing / Upscaling";
extern const char* const MethodHelp;
/// The order the list shows: Off, FSR 3.1, DLSS, FSR 4, FSR 4.1.1, XeSS. Each caller shows only the MethodListed ones.
const std::vector<int>& Methods();
/// lbp3: PT4C-DLSS: whether the F1 and launcher lists show a method at all. Off, FSR 3.1 and DLSS always (DLSS is
/// greyed with the "how to add NVIDIA's file" reason until it is added). FSR 4, FSR 4.1.1 and XeSS only when their
/// files are present (`files_present`: a development build): a release never ships them and a player has no way to
/// add them, so they are left out instead of greyed. An lbp3.ini that still picks one falls back to FSR 3.1 at start.
bool MethodListed(int upscaler, bool files_present);
/// "Off", "FSR 3.1", "DLSS", "FSR 4", "FSR 4.1.1", "XeSS" (legacy taa: "Off").
const char* MethodLabel(int upscaler);
/// FSR 3.1 / FSR 4 / DLSS / XeSS: temporal anti-aliasing with a render resolution of its own (lbp3.ini preset).
bool Temporal(int upscaler);
/// Player-facing reasons a method is greyed out (the game's own detection gives more of them; the launcher only knows
/// these).
/// lbp3: PT4C-DLSS: the precise DLSS cases (the game's F120 detection uses the same words).
inline constexpr const char* DlssRuntimeMissing = "needs NVIDIA's DLSS file. Add it in the launcher, under Settings.";
inline constexpr const char* DlssNeedsRtx = "needs an NVIDIA RTX graphics card";
inline constexpr const char* DlssBridgeMissing =
    "a file of the port is missing (bin\\lbp3_dlss.dll). Reinstall the port or unpack it again.";
inline constexpr const char* Fsr4Missing = "FSR 4 isn't included in this build";
inline constexpr const char* Fsr411Missing = "FSR 4.1.1 isn't included in this build";
inline constexpr const char* XessMissing = "XeSS isn't included in this build";

// ---- Render resolution -----------------------------------------------------------------------------------------------
inline constexpr const char* RenderName = "Render resolution";
extern const char* const RenderHelpTemporal;
extern const char* const RenderHelpOff;
/// Preset values (lbp3.ini preset) and render scales (lbp3.ini render_scale: 1, 1.5, 2, custom WxH).
enum Preset : int { Native = 0, Quality, Balanced, Performance, UltraPerformance, PresetCount };
enum Scale : int { Scale100 = 0, Scale150, Scale200, ScaleCustom, ScaleCount };
/// The game's own size (PS4): the base of render_scale.
inline constexpr Size GameSize{1920, 1080};

/// What a choice renders and shows. `display` is the size of the game's display buffers (where the HUD is drawn); the
/// window then scales that to its own size (Display scaling) when they differ.
struct Plan {
    Size render;              ///< the 3D scene
    Size display;             ///< the display buffers / HUD
    bool super_resolution = false; ///< render < display (temporal upscaling, F108)
    bool output_at_render = false; ///< display buffers at the render size (patches.py --output-at-render-res)
};
/// `out`: the output size (lbp3.ini upscale_output, or Auto: the window when windowed, else the screen mode).
/// Temporal method: Native renders at `out` when it is larger than 1920 x 1080 (true DLAA / native AA, the HUD at
/// `out` too), else at 1920 x 1080; Quality .. Ultra Performance render that share of `out` per side and upscale to
/// it. Off: render_scale of 1920 x 1080; render_output keeps the display buffers at that size.
Plan MakePlan(int upscaler, int preset, int render_scale, Size custom, bool render_output, Size out);
/// The list for the method: temporal -> values Native .. UltraPerformance; Off -> Scale100 .. ScaleCustom. Labels with
/// the real pixel sizes: "Quality (67%): 1704 x 960 -> 2560 x 1440", "DLAA: 2560 x 1440", "150%: 2880 x 1620 ->
/// 2560 x 1440". `window`: the size the image is shown at in the end (the arrow's right side).
std::vector<Option> RenderOptions(int upscaler, Size out, Size custom, bool render_output, Size window);
/// "DLAA (100%)" / "Native (100%)", "Quality (67%)", ... ; Off: "100%", "150%", "200%", "Custom".
std::string RenderChoiceName(int upscaler, int choice);
/// "render -> shown" for a plan ("2560 x 1440" when they are equal).
std::string PlanText(const Plan& plan, Size window);

// ---- DLSS model (lbp3.ini dlss_model; labels exactly as F113) -------------------------------------------------------
inline constexpr const char* DlssModelName = "DLSS model";
extern const char* const DlssModelHelp;
inline constexpr int DlssModelCount = 8;
extern const int DlssModelValues[DlssModelCount];
extern const char* const DlssModelLabels[DlssModelCount];

// ---- Sharpness (the temporal method's own sharpening: sharpen / sharpness) -------------------------------------------
inline constexpr const char* SharpnessName = "Sharpness";
inline constexpr const char* SharpnessHelp = "Sharpens the image.";

// ---- Display scaling (lbp3.ini fsr1, scale_nearest, integer_scale; rcas / rcas_strength with Sharp) ------------------
inline constexpr const char* ScalingName = "Display scaling";
extern const char* const ScalingHelp;
enum Scaling : int { Smooth = 0, Sharp, PixelPerfect, Pixelated, ScalingCount };
extern const char* const ScalingLabels[ScalingCount];
extern const char* const ScalingHints[ScalingCount];
/// Old keys -> the choice: integer_scale -> Pixel-perfect; else fsr1 -> Sharp; else scale_nearest -> Pixelated; else
/// Smooth.
int ScalingFromKeys(bool fsr1, bool nearest, bool integer);
void ScalingToKeys(int scaling, bool& fsr1, bool& nearest, bool& integer);
inline constexpr const char* ScalingSharpenName = "Display sharpening";
inline constexpr const char* ScalingSharpenHelp = "Sharpens the picture after it is scaled.";

// ---- Window size (lbp3.ini window_size, Display mode Windowed) -- lbp3: PT3B-CLAMP ----------------------------------
// Windows keeps a window inside the monitor's work area (without the task bar) with its title bar and frame, so a
// window as big as the monitor gets a smaller client area than asked for. The game opens the window at
// FitWindow(window_size, fit), run.py plans the render / output sizes for that same size
// (scripts/graphics_options.py window_fit: keep them equal), and the lists offer nothing bigger than `fit`.
inline constexpr const char* WindowSizeName = "Resolution";
inline constexpr const char* WindowSizeHelp = "The window's size. You can also drag its edge.";
/// Common window sizes (16:9).
inline constexpr Size WindowPresets[] = {{1280, 720}, {1600, 900}, {1920, 1080}, {2560, 1440}, {3200, 1800}, {3840, 2160}};
/// The biggest window client size on a monitor: its work area minus the window frame (both in pixels, at the
/// monitor's DPI), rounded down to a multiple of 8 wide and an even height (the render-size rounding, so Native
/// renders at exactly the window's size). {0, 0} when unknown.
Size WindowFit(Size work_area, Size frame);
/// The client size a window of `want` really gets: `want` limited to `fit` per side (unchanged when fit is unknown).
Size FitWindow(Size want, Size fit);
/// The window size list: the presets that fit, then "Fits the screen (W x H)" (= fit) when that is bigger than the
/// biggest preset that fits and not a preset itself. `current` (lbp3.ini window_size) selects its entry; one that
/// doesn't fit selects the size it opens at; another size gets its own "W x H (custom)" entry at the end.
struct WindowSizeList {
    std::vector<std::string> labels;
    std::vector<Size> sizes;
    int current = 0;
};
WindowSizeList WindowSizeOptions(Size fit, Size current);

} // namespace Lbp3Options
