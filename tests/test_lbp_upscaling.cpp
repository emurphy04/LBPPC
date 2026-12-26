// lbppc (0.2.0, M-R13): the Upscaler choice (gpu/shim/lbppc_upscaling.h) and its lbppc.ini keys (bbport_settings.cpp):
// mode scale factors and render sizes, the jitter sequence and its cycle length, availability and fallbacks, what
// needs a restart, the settings round trip. Synthetic data only. ninja -C <build> lbp-upscaling-test, then run it.
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include "bbport_settings.h"
#include "lbppc_upscaling.h"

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

int main() {
    namespace U = LbpUpscaling;

    // Keys and names: every choice and quality parses back; unknown text is -1.
    for (int c = 0; c < U::ChoiceCount; ++c) assert(U::ParseChoice(U::ChoiceKeys[c]) == c);
    for (int q = 0; q < U::QualityCount; ++q) assert(U::ParseQuality(U::QualityKeys[q]) == q);
    // 0.2.0-beta2 (Ethan): Quality when no quality was chosen (scripts/upscaling_env.py DEFAULT_QUALITY); at
    // 1920x1080 the scene draws at 1280x720.
    static_assert(U::DefaultQuality == U::Quality);
    assert((U::RenderSize({1920, 1080}, U::DefaultQuality) == U::Size{1280, 720}));
    assert(U::ParseChoice("xess") == -1 && U::ParseChoice("") == -1 && U::ParseQuality("ultra") == -1);
    assert(U::Temporal(U::Fsr3) && U::Temporal(U::Fsr4) && U::Temporal(U::Dlss));
    assert(!U::Temporal(U::Off) && !U::Temporal(U::Fsr1));

    // Mode scale factors: the usual DLSS / FSR numbers, the same as BbSettings::PresetScale (FSR 4's model choice).
    const float scales[] = {1.0f, 1.5f, 1.7f, 2.0f};
    for (int q = 0; q < U::QualityCount; ++q) {
        assert(U::QualityScales[q] == scales[q]);
        assert(BbSettings::PresetScale(q) == scales[q]);
    }

    // Render sizes: even, the output's aspect, below the output, at least 640x360.
    const std::pair<U::Size, U::Size> expected[] = {
        {U::RenderSize({3840, 2160}, U::Native), {3840, 2160}},
        {U::RenderSize({3840, 2160}, U::Quality), {2560, 1440}},
        {U::RenderSize({3840, 2160}, U::Balanced), {2258, 1270}},
        {U::RenderSize({3840, 2160}, U::Performance), {1920, 1080}},
        {U::RenderSize({2560, 1440}, U::Quality), {1706, 960}},
        {U::RenderSize({1920, 1080}, U::Quality), {1280, 720}},
        {U::RenderSize({1920, 1080}, U::Performance), {960, 540}},
        {U::RenderSize({1280, 720}, U::Performance), {640, 360}},
        {U::RenderSize({1024, 576}, U::Performance), {640, 360}}, // 512x288 grown to the floor, aspect kept
    };
    for (const auto& [got, want] : expected) {
        if (!(got == want)) std::printf("render size %ux%u, expected %ux%u\n", got.width, got.height, want.width, want.height);
        assert(got == want);
    }
    for (U::Size out : {U::Size{1920, 1080}, U::Size{2560, 1440}, U::Size{3440, 1440}, U::Size{3840, 2160}}) {
        for (int q = 0; q < U::QualityCount; ++q) {
            const U::Size r = U::RenderSize(out, q);
            assert(r.width % 2 == 0 && r.height % 2 == 0 && r.width <= out.width && r.height <= out.height);
            assert(r.width >= 640 && r.height >= 360);
            const double aspect_out = double(out.width) / out.height, aspect = double(r.width) / r.height;
            assert(std::fabs(aspect - aspect_out) < 0.01 * aspect_out); // src/probe.c LBPPC_OUTPUT_RES's rule
        }
    }

    // Jitter: Halton(2, 3) centred on 0, inside half a pixel, phase 1 = (0, -1/6), no repeats in a cycle, the mean
    // over a full 8-phase cycle near 0 (no drift of the picture).
    assert(U::Jitter(1)[0] == 0.0f && std::fabs(U::Jitter(1)[1] - (1.0f / 3.0f - 0.5f)) < 1e-6f);
    assert(std::fabs(U::Jitter(2)[0] - (0.25f - 0.5f)) < 1e-6f && std::fabs(U::Jitter(2)[1] - (2.0f / 3.0f - 0.5f)) < 1e-6f);
    for (std::uint32_t phases : {8u, 18u, 32u, 128u}) {
        std::set<std::pair<float, float>> seen;
        double sx = 0.0, sy = 0.0;
        for (std::uint32_t i = 1; i <= phases; ++i) {
            const auto j = U::Jitter(i);
            assert(j[0] >= -0.5f && j[0] < 0.5f && j[1] >= -0.5f && j[1] < 0.5f);
            assert(seen.emplace(j[0], j[1]).second);
            sx += j[0];
            sy += j[1];
        }
        assert(std::fabs(sx / phases) < 0.07 && std::fabs(sy / phases) < 0.07);
    }
    // Cycle length: 8 x (output / render)^2, 8..256.
    assert(U::JitterPhases(1920, 1920) == 8 && U::JitterPhases(1280, 1920) == 18 && U::JitterPhases(960, 1920) == 32);
    assert(U::JitterPhases(1920, 3840) == 32 && U::JitterPhases(100, 3840) == 256 && U::JitterPhases(0, 1920) == 8);

    // Availability: FSR 1 and Off always; FSR 4 / DLSS greyed with their reasons; fallbacks as the GPU layer did.
    U::Support none{.fsr3 = true, .fsr4 = false, .dlss = false};
    assert(!U::Unavailable(U::Off, none) && !U::Unavailable(U::Fsr1, none) && !U::Unavailable(U::Fsr3, none));
    assert(std::strstr(U::Unavailable(U::Fsr4, none), "Radeon RX 9000"));
    // #127: an RX 9000 without FSR 4 is told to update its driver; every other GPU keeps the GPU requirement.
    assert(!std::strcmp(U::Fsr4Reason(0x1002, "AMD Radeon RX 9070 XT"), U::Fsr4NeedsDriver));
    assert(!std::strcmp(U::Fsr4Reason(0x1002, "AMD Radeon RX 9060 XT"), U::Fsr4NeedsDriver));
    assert(!std::strcmp(U::Fsr4Reason(0x1002, "AMD Radeon RX 7900 XTX"), U::Fsr4NeedsRx9000));
    assert(!std::strcmp(U::Fsr4Reason(0x10de, "NVIDIA GeForce RTX 4090"), U::Fsr4NeedsRx9000));
    assert(!std::strcmp(U::Fsr4Reason(0x8086, "Intel(R) HD Graphics 620"), U::Fsr4NeedsRx9000));
    assert(std::strstr(U::Fsr4NeedsDriver, "update the AMD driver"));
    {
        U::Support rx9070 = none;
        rx9070.fsr4_reason = U::Fsr4Reason(0x1002, "AMD Radeon RX 9070 XT");
        assert(!std::strcmp(U::Unavailable(U::Fsr4, rx9070), U::Fsr4NeedsDriver));
        assert(U::Effective(U::Fsr4, rx9070) == U::Fsr3);
    }
    assert(std::strstr(U::Unavailable(U::Dlss, none), "NVIDIA RTX"));
    none.dlss_reason = "the DLSS files are not installed";
    assert(!std::strcmp(U::Unavailable(U::Dlss, none), "the DLSS files are not installed"));
    assert(U::Effective(U::Fsr4, none) == U::Fsr3 && U::Effective(U::Dlss, none) == U::Fsr3);
    assert(U::Effective(U::Fsr1, none) == U::Fsr1 && U::Effective(-1, none) == U::Off && U::Effective(99, none) == U::Off);
    const U::Support rtx{.fsr3 = true, .fsr4 = false, .dlss = true};
    assert(U::Effective(U::Dlss, rtx) == U::Dlss && U::Effective(U::Fsr4, rtx) == U::Fsr3);
    const U::Support radeon{.fsr3 = true, .fsr4 = true, .dlss = false};
    assert(U::Effective(U::Fsr4, radeon) == U::Fsr4 && U::Effective(U::Dlss, radeon) == U::Fsr3);
    const U::Support old_driver{.fsr3 = false, .fsr4 = true, .dlss = true};
    assert(U::Unavailable(U::Fsr4, old_driver) && U::Unavailable(U::Dlss, old_driver)); // all run through FSR 3's path
    assert(U::Effective(U::Dlss, old_driver) == U::Off && U::Effective(U::Fsr1, old_driver) == U::Fsr1);

    // Restarts: between the temporal ones at the same quality it switches live; anything else waits.
    assert(!U::NeedsRestart(U::Fsr3, U::Quality, U::Dlss, U::Quality));
    assert(!U::NeedsRestart(U::Dlss, U::Balanced, U::Fsr4, U::Balanced));
    assert(U::NeedsRestart(U::Fsr3, U::Quality, U::Fsr3, U::Performance));
    assert(U::NeedsRestart(U::Off, U::Quality, U::Fsr3, U::Quality));
    assert(U::NeedsRestart(U::Fsr3, U::Quality, U::Fsr1, U::Quality));
    assert(U::NeedsRestart(U::Off, U::Quality, U::Fsr1, U::Quality));
    assert(!U::NeedsRestart(U::Fsr1, U::Native, U::Fsr1, U::Quality)); // quality only means something when temporal

    // Settings round trip (lbppc.ini upscaling / upscaling_quality): absent = -1 (as before 0.2.0, nothing written),
    // read and written back, the session's choice from run.py's LBPPC_UPSCALING.
    const char* path = "lbp-upscaling-test.ini";
    SetEnv("BB_CONFIG", path);
    SetEnv("BB_UPSCALER", "");
    SetEnv("LBPPC_UPSCALING", "");
    auto& v = BbSettings::Get();
    std::ofstream(path) << "# empty\n";
    BbSettings::Load();
    assert(v.upscaling == -1 && v.upscaling_quality == -1 && v.startup_upscaling == -1);
    BbSettings::Save();
    std::string text = Read(path);
    assert(text.find("\nupscaling=") == std::string::npos && text.find("upscaling_quality=") == std::string::npos);
    std::ofstream(path) << "upscaling=dlss\nupscaling_quality=balanced\nsome_future_key=7\n";
    BbSettings::Load();
    assert(v.upscaling == U::Dlss && v.upscaling_quality == U::Balanced);
    assert(v.startup_upscaling == U::Dlss && v.startup_upscaling_quality == U::Balanced);
    v.upscaling = U::Fsr4;
    v.upscaling_quality = U::Performance;
    BbSettings::Save();
    text = Read(path);
    assert(text.find("\nupscaling=fsr4\n") != std::string::npos);
    assert(text.find("\nupscaling_quality=performance\n") != std::string::npos);
    assert(text.find("\nsome_future_key=7\n") != std::string::npos);
    assert(text.find("upscaling=dlss") == std::string::npos);
    SetEnv("LBPPC_UPSCALING", "fsr3"); // run.py's session (e.g. a tester's beta.env) is the startup choice
    BbSettings::Load();
    assert(v.upscaling == U::Fsr4 && v.startup_upscaling == U::Fsr3);
    SetEnv("LBPPC_UPSCALING", "");

    // DLSS model (lbppc.ini dlss_model): 0 = DLSS 4.5 (M at DLAA .. Performance, L at Ultra Performance), 1 = NVIDIA's
    // own choice (0: K at DLAA / Quality / Balanced), else the preset itself; the file keeps 1 and drops unknowns.
    for (int quality = 0; quality <= 3; ++quality) {
        assert(U::DlssPreset(U::DlssModel45, quality) == 13u);
        assert(U::DlssPreset(U::DlssModelNvidia, quality) == 0u);
    }
    assert(U::DlssPreset(U::DlssModel45, 4) == 12u);
    assert(U::DlssPreset(11, 0) == 11u && U::DlssPreset(13, 4) == 13u && U::DlssPreset(5, 1) == 5u);
    assert(std::string(U::DlssPresetName(13)).find("DLSS 4.5") != std::string::npos);
    std::ofstream(path) << "dlss_model=1\n";
    BbSettings::Load();
    assert(v.dlss_model == 1);
    std::ofstream(path) << "dlss_model=3\n";
    BbSettings::Load();
    assert(v.dlss_model == 0);
    std::remove(path);
    std::printf("lbp-upscaling-test: all passed\n");
    return 0;
}
