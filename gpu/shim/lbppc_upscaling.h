// SPDX-License-Identifier: GPL-2.0-or-later
// lbppc (0.2.0, M-R13): the player's Upscaler choice for LittleBigPlanet 3, shared by the GPU layer, the in-game
// menu and (mirrored in scripts/upscaling_env.py, checked by tests/test_upscaling_env.py) the launcher and run.py.
//
// lbppc.ini `upscaling` = off | fsr1 | fsr3 | fsr4 | dlss and `upscaling_quality` = native | quality | balanced |
// performance. The launcher's Resolution is the OUTPUT size (window, display buffers, the game's UI); with a temporal
// upscaler the scene renders at output / scale (LBPPC_RENDER_RES) and the upscaler fills the output-size display
// buffers (LBPPC_OUTPUT_RES), the UI drawn over that at output size. FSR 1 keeps 0.1.x's meaning: the game renders at
// the Resolution and FSR 1 scales the finished picture to the window. No `upscaling` line: the default for this PC,
// which run.py picks (0.2.0-beta2: DLSS on NVIDIA RTX, FSR 4 where it runs on an AMD Radeon RX 9000, else Off;
// scripts/upscaling_env.py default_choice) and hands over as LBPPC_UPSCALING; the line stays absent until a choice.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string_view>

#include "../fg401_dx12/fg401_support.h" // IsRx9000 (header-only, no Windows calls)

namespace LbpUpscaling {

enum Choice : int { Off = 0, Fsr1, Fsr3, Fsr4, Dlss, ChoiceCount };
enum QualityMode : int { Native = 0, Quality, Balanced, Performance, QualityCount };

inline constexpr std::array<const char*, ChoiceCount> ChoiceKeys{"off", "fsr1", "fsr3", "fsr4", "dlss"};
inline constexpr std::array<const char*, ChoiceCount> ChoiceNames{"Off", "FSR 1", "FSR 3.1", "FSR 4", "DLSS"};
inline constexpr std::array<const char*, QualityCount> QualityKeys{"native", "quality", "balanced",
                                                                   "performance"};
inline constexpr std::array<const char*, QualityCount> QualityNames{"Native AA", "Quality", "Balanced",
                                                                    "Performance"};
/// Output / render per axis: the usual DLSS / FSR modes (BbSettings::PresetScale 0..3 has the same numbers).
inline constexpr std::array<float, QualityCount> QualityScales{1.0f, 1.5f, 1.7f, 2.0f};
/// No upscaling_quality line: Quality (Ethan, 0.2.0-beta2 final; the first beta2 build had Native AA;
/// scripts/upscaling_env.py DEFAULT_QUALITY). At 1920x1080 the scene draws at 1280x720.
inline constexpr int DefaultQuality = Quality;

/// The three that need the game's motion, depth and jitter (the others scale a finished picture or nothing).
inline constexpr bool Temporal(int choice) {
    return choice == Fsr3 || choice == Fsr4 || choice == Dlss;
}

inline int ParseChoice(std::string_view key) {
    for (int i = 0; i < ChoiceCount; ++i) {
        if (key == ChoiceKeys[i]) return i;
    }
    return -1;
}

inline int ParseQuality(std::string_view key) {
    for (int i = 0; i < QualityCount; ++i) {
        if (key == QualityKeys[i]) return i;
    }
    return -1;
}

struct Size {
    std::uint32_t width = 0, height = 0;
    bool operator==(const Size&) const = default;
};

/// The scene's render size for `output` at `quality`: even sizes (the game's targets), the output's aspect, never
/// below 640x360 (src/probe.c's smallest) nor above the output.
inline Size RenderSize(Size output, int quality) {
    const float scale = QualityScales[std::clamp(quality, 0, QualityCount - 1)];
    const auto even = [scale](std::uint32_t v) {
        return std::uint32_t(std::lround(double(v) / scale / 2.0)) * 2u;
    };
    Size size{even(output.width), even(output.height)};
    if (size.width < 640 || size.height < 360) {
        const double grow = std::max(640.0 / std::max(1u, size.width), 360.0 / std::max(1u, size.height));
        size = {std::uint32_t(std::lround(size.width * grow / 2.0)) * 2u,
                std::uint32_t(std::lround(size.height * grow / 2.0)) * 2u};
    }
    size.width = std::min(size.width, output.width);
    size.height = std::min(size.height, output.height);
    return size;
}

/// Halton(2, 3) sub-pixel jitter of phase `index` (1-based), in render pixels, centred on 0.
inline float Halton(std::uint32_t index, std::uint32_t base) {
    float f = 1.0f, result = 0.0f;
    for (std::uint32_t i = index; i > 0; i /= base) {
        f /= float(base);
        result += f * float(i % base);
    }
    return result;
}

inline std::array<float, 2> Jitter(std::uint32_t index) {
    return {Halton(index, 2) - 0.5f, Halton(index, 3) - 0.5f};
}

/// Phases of the jitter cycle: 8 x (output / render)^2 (NVIDIA's guidance), 8..256.
inline std::uint32_t JitterPhases(std::uint32_t render_width, std::uint32_t output_width) {
    if (!render_width || !output_width) return 8;
    const double ratio = double(output_width) / render_width;
    return std::uint32_t(std::clamp(std::ceil(8.0 * ratio * ratio), 8.0, 256.0));
}

/// lbppc.ini dlss_model (lbp3 F113): 0 = DLSS 4.5, the second-generation transformer (the default: preset M, L at
/// Ultra Performance); 1 = NVIDIA's own choice (preset 0: K, DLSS 4, at DLAA / Quality / Balanced); 5 / 6 = CNN E / F,
/// 10..13 = J / K / L / M. `quality` is Dlss::QualityForScale's 0 DLAA .. 4 Ultra Performance. Returns the
/// NVSDK_NGX_DLSS_Hint_Render_Preset value (0 = NVIDIA's default, 12 = L, 13 = M).
inline constexpr int DlssModel45 = 0, DlssModelNvidia = 1;
inline std::uint32_t DlssPreset(int model, int quality) {
    if (model == DlssModel45) return quality >= 4 ? 12u : 13u;
    if (model == DlssModelNvidia) return 0u;
    return std::uint32_t(std::clamp(model, 0, 15));
}
inline const char* DlssPresetName(std::uint32_t preset) {
    constexpr std::array<const char*, 16> names{
        "NVIDIA's default", "A", "B", "C", "D", "E (CNN)", "F (CNN)", "G", "H", "I", "J (transformer)",
        "K (transformer, DLSS 4)", "L (transformer 2, DLSS 4.5)", "M (transformer 2, DLSS 4.5)", "N", "O"};
    return names[std::min<std::uint32_t>(preset, 15)];
}

/// What this PC can run (the GPU layer fills it at start and writes upscalers.ini for the launcher).
struct Support {
    bool fsr3 = true;            ///< FSR 3.1's Vulkan prerequisites
    bool fsr4 = false;           ///< any FSR 4 route (INT8 model, 4.1.x driver or DX12 bridge)
    bool dlss = false;           ///< NVIDIA RTX with the DLSS files
    const char* fsr3_reason = nullptr;
    const char* fsr4_reason = nullptr;
    const char* dlss_reason = nullptr;
};

/// Why FSR 4 cannot run when no route works (#127). An AMD Radeon RX 9000 then lacks the driver's FSR 4.1.x provider
/// (an older AMD driver): it is told to update the driver, not that it needs the GPU it has. Any other GPU keeps the
/// GPU requirement. launcher/upscaling_choice.py matches both texts (upscalers.ini).
inline constexpr const char* Fsr4NeedsRx9000 = "needs an AMD Radeon RX 9000 GPU";
inline constexpr const char* Fsr4NeedsDriver = "your AMD driver doesn't offer FSR 4: update the AMD driver";
inline const char* Fsr4Reason(std::uint32_t vendor, std::string_view gpu_name) {
    return IsRx9000(vendor, gpu_name) ? Fsr4NeedsDriver : Fsr4NeedsRx9000;
}

/// One line why `choice` cannot run here, or nullptr. FSR 1 and Off always can.
inline const char* Unavailable(int choice, const Support& support) {
    switch (choice) {
    case Fsr3:
        return support.fsr3 ? nullptr : (support.fsr3_reason ? support.fsr3_reason : "your GPU driver lacks what it needs");
    case Fsr4:
        return support.fsr4 && support.fsr3 ? nullptr
               : support.fsr4_reason        ? support.fsr4_reason
                                            : Fsr4NeedsRx9000;
    case Dlss:
        return support.dlss && support.fsr3 ? nullptr
               : support.dlss_reason        ? support.dlss_reason
                                            : "needs an NVIDIA RTX GPU and the DLSS files";
    default:
        return nullptr;
    }
}

/// The choice that runs: an unavailable FSR 4 or DLSS falls back to FSR 3.1 (as the GPU layer always did), FSR 3.1
/// that cannot run to Off.
inline int Effective(int choice, const Support& support) {
    if (choice < 0 || choice >= ChoiceCount) return Off;
    if (!Unavailable(choice, support)) return choice;
    if ((choice == Fsr4 || choice == Dlss) && !Unavailable(Fsr3, support)) return Fsr3;
    return Temporal(choice) ? Off : choice;
}

/// Whether changing from the session's (`start_choice`, `start_quality`) to (`choice`, `quality`) needs a restart:
/// the render and display sizes are set when the game starts. Between FSR 3.1, FSR 4 and DLSS at the same quality it
/// switches live.
inline bool NeedsRestart(int start_choice, int start_quality, int choice, int quality) {
    if (Temporal(start_choice) != Temporal(choice)) return true;
    if (Temporal(choice)) return start_quality != quality;
    return start_choice != choice;
}

} // namespace LbpUpscaling
