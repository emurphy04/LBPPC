// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: user settings changed at run time from the in-game menu (bbport_overlay.h) and kept
// in lbppc.ini (BB_CONFIG overrides the path). Environment variables override the file at
// start. Readers load the atomics every frame; writers are the menu and Load().

#pragma once

#include <atomic>
#include <cstdio>
#include <mutex>
#include <string>

namespace BbSettings {

// Values are stored by lbppc.ini readers of older builds: never renumber. LittleBigPlanet 3 PC's XeSS (their
// UpscalerXess = 6, our UpscalerFsr412) takes 7 here when step G3 brings its bridge (docs/merge/G1-NOTES.md).
enum Upscaler : int { UpscalerOff = 0, UpscalerFsr3 = 1, UpscalerFsr4 = 2, UpscalerFsr411 = 3,
                      UpscalerTaa = 4, UpscalerDlss = 5, UpscalerFsr412 = 6, UpscalerCount };
/// FSR 4 v07 or FSR 4.1.1: the same inputs, settings and placement in the frame.
inline bool IsFsr4(int upscaler) {
    return upscaler == UpscalerFsr4 || upscaler == UpscalerFsr411 || upscaler == UpscalerFsr412;
}
/// Every FSR 4.1 provider delegates RCAS to the host, independently of other providers.
inline bool UsesHostSharpen(int upscaler, bool active) {
    return active && (upscaler == UpscalerFsr411 || upscaler == UpscalerFsr412);
}
enum Preset : int { NativeAA = 0, Quality, Balanced, Performance, UltraPerformance, PresetCount };
enum DebugView : int { DebugNone = 0, DebugReactive = 1, DebugMotion = 2, DebugViewCount };
/// Frame generation (vk_frame_generation.h): frames generated between two of the game's.
enum FrameGen : int { FrameGenOff = 0, FrameGenFsr3 = 1, FrameGenDlss = 2, FrameGenFsr401 = 3,
                      FrameGenFsr402 = 4, FrameGenCount };
inline bool IsMlFrameGen(int provider) {
    return provider == FrameGenFsr401 || provider == FrameGenFsr402;
}
enum Fsr411Backend : int { Fsr411Vulkan = 0, Fsr411Dx12 = 1 };
/// lbp3 (merge M-R8): Values::menu_style.
/// merge M-R9: MenuStyleSheet = their page layout too (blueprint sheet, sidebar with sticker tags, switches).
/// M-R13: MenuStyleStitched = the LBPPC look (the launcher's night felt, lime stitching, cardboard tags), the default;
/// MenuStyleLbppc (0) is listed as "Plain". The stored numbers are never renumbered.
enum MenuStyle : int {
    MenuStyleLbppc = 0, MenuStyleLbp3 = 1, MenuStyleCraft = 2, MenuStyleSheet = 3, MenuStyleStitched = 4, MenuStyleCount
};

/// Output resolutions: the upscaler's output and the UI host targets. The 16:9 ones change
/// live; the ultrawide ones need the startup patch (patches.py ultrawide_writes, run.py).
inline constexpr int OutputWidths[] = {1280, 1920, 2560, 3840, 2560, 3440, 3840, 5120, 3840, 5120};
inline constexpr int OutputHeights[] = {720, 1080, 1440, 2160, 1080, 1440, 1600, 2160, 1080, 1440};
inline constexpr int OutputCount = 10;
inline constexpr int OutputDefault = 1; ///< 1920x1080, the game's own size
/// Wider than 16:9: camera and HUD patched at startup.
inline bool Ultrawide(int output) {
    return OutputWidths[output] * 9 > OutputHeights[output] * 16;
}

struct Values {
    /// lbppc (0.2.0, M-R13): LittleBigPlanet 3's Upscaler choice and quality (lbppc.ini upscaling / upscaling_quality,
    /// LbpUpscaling::Choice / QualityMode in lbppc_upscaling.h; -1 = no line: as before 0.2.0). run.py applies them at
    /// start (scripts/upscaling_env.py); the menu changes them (FSR 3.1 / FSR 4 / DLSS switch live, `upscaler`).
    std::atomic<int> upscaling{-1}, upscaling_quality{-1};
    int startup_upscaling = -1, startup_upscaling_quality = -1;
    std::atomic<int> upscaler{UpscalerFsr3};
    std::atomic<int> preset{NativeAA};
    std::atomic<bool> sharpen{true};
    std::atomic<float> sharpness{0.3f};
    /// lbppc (0.2.0-beta2, Ethan): DLSS's own Sharpness (the host sharpener after DLSS, 0..2; lbppc.ini dlss_sharpness),
    /// 0.50 by default: measured in motion, each +0.30 keeps ~6 % more detail with no loss of stability (G1-NOTES
    /// "Smear in motion"). FSR 3.1 / FSR 4 / TAA keep `sharpness` (0.30). SharpnessFor picks the one in use.
    std::atomic<float> dlss_sharpness{0.5f};
    std::atomic<bool> jitter{true};
    std::atomic<bool> reactive{false};
    std::atomic<bool> object_motion{true};
    /// Shared launcher/overlay preference; the renderer applies it at a frame boundary.
    std::atomic<int> fsr411_backend{Fsr411Vulkan};
    std::atomic<int> fsr41_version{UpscalerFsr412};
    std::atomic<int> active_fsr411_backend{Fsr411Vulkan};
    int ActiveFsr411Backend() const { return active_fsr411_backend.load(); }
    std::atomic<bool> fsr41_backend_supported[2][2]{};
    /// FSR41 UI status codes shared with the launcher (bbport_fsr41.py).
    std::atomic<int> fsr41_status[2][2]{{5, 5}, {5, 5}};
    bool FsrMethodSupported(int version, int method) const {
        return fsr41_backend_supported[version == UpscalerFsr412][method].load();
    }
    std::atomic<const char*> fsr4_method_problem{nullptr};
    std::atomic<bool> object_motion_cache{false};
    /// UI visibility only; saved compatibility selections remain visible.
    std::atomic<bool> fsr_compatibility_options{false};
    std::atomic<float> reactive_scale{1.0f};
    std::atomic<float> reactive_threshold{0.2f};
    std::atomic<float> reactive_max{0.9f};
    std::atomic<int> debug_view{DebugNone};
    /// The FPS overlay's readouts, one toggle each (lbppc.ini: show_fps, show_frame_times,
    /// show_latency, show_vram, show_gpu, show_cpu, show_ram, show_fps_graph).
    std::atomic<bool> show_fps{false};
    std::atomic<bool> show_frame_times{false};
    std::atomic<bool> show_latency{false}; ///< render latency (vk_low_latency.cpp), not frame time
    /// The counter's values green / amber / red by how they stand (lbppc.ini counter_colors=1),
    /// or all in plain grey (0).
    std::atomic<bool> counter_colors{true};
    std::atomic<bool> show_vram{false};
    std::atomic<bool> show_gpu{false};
    std::atomic<bool> show_cpu{false};
    std::atomic<bool> show_ram{false};
    std::atomic<bool> show_fps_graph{false};
    /// lbp3 (merge M-R7; their perf overlay's "Upscaler" and "RAM (game / total)" items): the upscaler in use and the
    /// PC's total memory. lbppc.ini show_upscaling, show_ram_total; off by default.
    std::atomic<bool> show_upscaler{false};
    std::atomic<bool> show_ram_total{false};
    /// lbp3 (merge M-R9; their lbp3_perf_stats.cpp sampler, its own thread at 2 Hz, started only when one of these is
    /// on or bug_report is): VRAM as the driver reports it (VK_EXT_memory_budget: in use / budget now, their VRAM
    /// item) and the GPU's 3D engines summed for this process (their GPU item; LBPPC's GPU row is the busiest
    /// engine). lbppc.ini show_vram_driver, show_gpu_3d; off by default.
    std::atomic<bool> show_vram_driver{false};
    std::atomic<bool> show_gpu_3d{false};
    /// lbppc: the graph plots the game's own frames (its flips: 30 a second in LBP3) instead of every
    /// presented image, generated ones included, which hide the game's stutter (lbppc.ini graph_game_frames).
    std::atomic<bool> graph_game_frames{true};
    /// Silence the game while its window does not have focus (bbgpu_audio_muted).
    std::atomic<bool> mute_unfocused{false};
    // FSR 4 checks (menu): the provider's auto exposure, the jitter sign it is given.
    std::atomic<bool> fsr4_auto_exposure{true};
    std::atomic<bool> fsr4_invert_jitter{false};
    std::atomic<int> active_render_width{1920}, active_render_height{1080};
    std::atomic<int> output_res{OutputDefault}; ///< index into OutputWidths
    /// Sharp UI: menus and HUD drawn at the output's size (patches.py ui_viewport at start). Set in
    /// the launcher; kept here so the menu's Save does not drop it.
    std::atomic<bool> sharp_ui{false};
    /// Why FSR 4 cannot run (assets, device features), or null. Set by the renderer.
    std::atomic<const char*> fsr4_problem{nullptr};
    std::atomic<bool> fsr4_supported{false}, fsr411_supported{false};
    std::atomic<const char*> fsr411_problem{nullptr};
    /// DLSS (bbport_dlss.dll, NVIDIA RTX) is ready, or why not (null before the device exists).
    std::atomic<bool> dlss_supported{false};
    std::atomic<const char*> dlss_problem{nullptr};
    /// Frame generation and the frames per game frame (2x with FSR 3.1, up to 4x with DLSS on
    /// RTX 50). dlssg_max_multiplier: 1 without DLSS Frame Generation.
    std::atomic<int> frame_gen{FrameGenOff};
    /// Session fallback is separate from the saved ML-FG selection.
    std::atomic<int> fg401_fallback{-1};
    std::atomic<int> fg401_fallback_source{-1};
    int ActiveFrameGen() const {
        const int selected = frame_gen.load();
        const int fallback = fg401_fallback.load();
        return IsMlFrameGen(selected) && fg401_fallback_source.load() == selected && fallback >= 0
                   ? fallback : selected;
    }
    std::atomic<int> frame_gen_multiplier{2};
    /// lbp3 F113 (merge G3): DLSS model, NVSDK_NGX_DLSS_Hint_Render_Preset (5 E, 6 F, 10 J, 11 K, 12 L, 13 M);
    /// 0 = DLSS 4.5 (M, L at Ultra Performance; the default since 0.2.0-beta2), 1 = NVIDIA's choice (K, as before).
    /// lbppc_upscaling.h DlssPreset. lbppc.ini dlss_model; LBPPC_F113_DLSS_MODEL (a number or letter) overrides.
    std::atomic<int> dlss_model{0};
    /// At most the frames the display shows between two of the game's (an uncapped game then
    /// gets fewer generated frames); off: the multiplier as chosen.
    std::atomic<bool> frame_gen_fit_display{false};
    std::atomic<bool> fg401_supported{false};
    std::atomic<const char*> fg401_problem{nullptr};
    std::atomic<bool> fg402_supported{false};
    std::atomic<const char*> fg402_problem{nullptr};
    bool MlFgSupported(int provider) const {
        return provider == FrameGenFsr402 ? fg402_supported.load() : fg401_supported.load();
    }
    const char* MlFgProblem(int provider) const {
        return provider == FrameGenFsr402 ? fg402_problem.load() : fg401_problem.load();
    }
    std::atomic<bool> frame_gen_hdr{false};
    std::atomic<int> dlssg_max_multiplier{1};
    std::atomic<const char*> frame_gen_problem{nullptr};
    /// Generated frames per game frame the display has room for now (0: paused), and its
    /// refresh rate (the presenter's measure, for the menu).
    std::atomic<int> frame_gen_now{0};
    std::atomic<int> frame_gen_display_hz{0};
    /// The game's own frame rate (presenter, game frames only), shown beside the total when
    /// frame generation adds frames.
    std::atomic<float> game_fps{0.0f};
    /// The time from the game starting a frame to its present, smoothed (vk_low_latency.cpp),
    /// and the low latency mode: 0 off, 1 Reflex, 2 Reflex + Boost, 3 Anti-Lag 2,
    /// 4 pacing only.
    std::atomic<float> latency_ms{0.0f};
    std::atomic<int> latency_mode{0};
    /// The game's frame rate cap frame generation needs (VideoOut applies it), 0 for none: with
    /// FIFO presentation (V-Sync; AMD has no Mailbox) at most refresh / (generated + 1), or each
    /// extra frame waits for the display and generation pauses.
    std::atomic<int> frame_gen_flip_limit{0};
    /// Why this GPU runs without object motion vectors whatever the setting says (vk_object_motion.cpp:
    /// RX 6000 and older, under 6 GB of VRAM), nullptr when the setting decides.
    std::atomic<const char*> object_motion_unavailable{nullptr};
    /// lbp3 (merge step G1; LittleBigPlanet 3 PC lbp3_settings.h): F105 the game's bloom (default on). Off: the
    /// final composite reads a zeroed bloom image. Not in lbppc.ini yet (step G2).
    std::atomic<bool> bloom{true};
    /// lbppc: V-Sync (lbppc.ini vsync, the menu's Display page; live: the swapchain is recreated with the new present
    /// mode). On: Mailbox (no tearing, as before this setting), Off: Immediate. PresentMode() has the rules that win.
    std::atomic<bool> vsync{true};
    /// lbppc: Create mode's limits (the thermometer) in percent of the game's own: CreateLimitNormal or CreateLimitMore.
    /// lbppc.ini create_limit; src/probe.c reads it once at the start (level_limits_install), so a change waits for a
    /// restart. Offline only.
    std::atomic<int> create_limit{100};
    /// lbp3: pipelines compiled on their async compiler (vk_async_compiler.h). lbppc.ini async_shaders.
    std::atomic<bool> async_shaders{true};

    /// lbp3 F119 (merge S2; LittleBigPlanet 3 PC lbp3_settings.h): THE frame rate setting, lbppc.ini frame_rate_limit:
    /// 30 = the original game (no extra frames), 31..1000 a cap in presents per second (60, FrameRateDefault, when the
    /// file has no line: LBPPC's default since 0.2.0), FrameRateMatchDisplay (0) the monitor's refresh rate,
    /// FrameRateUnlimited (-1) no cap (VSync on: the refresh rate).
    /// Anything but 30 at start makes run.py install their 60 fps hooks (LBPPC_60FPS); then the limit changes live.
    /// LBPPC_FRAME_RATE_LIMIT overrides it for a session (run.py sets it: a tester's value, the slow-PC rule, or 30
    /// online with LBPPC_60FPS_ONLINE=0).
    std::atomic<int> frame_rate_limit{60};
    int startup_frame_rate_limit = 60;
    /// Set by the runtime (src/runtime_lbp3_60fps.c): Lbp3FpsStatus, and whether a rate change applies at once.
    std::atomic<int> lbp3_60fps_status{0};
    std::atomic<bool> frame_rate_live{false};
    /// lbppc (merge M-R6, proposal behind LBPPC_60FPS_SLOW_PC=1): this PC could not keep the game's own 30 steps a
    /// second with the extra frames on (lbp3_frame_rate.cpp): 30 for the rest of the session.
    std::atomic<bool> slow_pc_30{false};
    /// Set by VideoOut: the guest's average flip interval in milliseconds.
    std::atomic<float> guest_flip_ms{33.3f};

    /// lbp3 (merge M-R6; LittleBigPlanet 3 PC lbp3_settings.h): LBP3's own mouse in Create mode (src/runtime_lbp3_mouse.c,
    /// gpu/shim/lbp3_mouse.cpp): the Popit cursor follows the pointer, mouse buttons / wheel act as pad buttons in Create,
    /// the Popit menus can be pointed at. Their hooks run only with LBPPC_FREECAM=1 or the 60 fps hooks. lbppc.ini
    /// mouse_create, mouse_create_buttons, mouse_create_menus, mouse_create_speed. On by default since 0.2.0-beta2
    /// (Ethan; theirs on too), offline and online (scripts/frame_rate_env.py MOUSE_CREATE_DEFAULT).
    std::atomic<bool> mouse_create{true};
    std::atomic<bool> mouse_create_buttons{true};
    std::atomic<bool> mouse_create_menus{true};
    std::atomic<float> mouse_create_speed{1.0f};
    /// lbppc: the menu's "Fire and wind" sliders (lbppc.ini fire_*; read by lbppc_fluid_cpu.cpp, which writes them into
    /// the game's own fluid settings). Each multiplies the game's value, 1 = as the game has it; fire_wind is a push
    /// to the right (+) or left (-), 1 = as strong as gravity. fire_tuning off: all as the game has them.
    /// The defaults (FireDefaults) are not the game's 1: with those, flames here grow to three times a burning ball's
    /// height and more. They were tuned by eye in the game.
    struct FireDefaults {
        static constexpr float speed = 0.60f, wind = 0.0f, rise = 0.40f, cooling = 1.01f, length = 0.90f,
                               amount = 0.60f, brightness = 1.0f;
    };
    std::atomic<bool> fire_tuning{true};
    std::atomic<float> fire_speed{FireDefaults::speed}, fire_wind{FireDefaults::wind}, fire_rise{FireDefaults::rise},
        fire_cooling{FireDefaults::cooling}, fire_length{FireDefaults::length}, fire_amount{FireDefaults::amount},
        fire_brightness{FireDefaults::brightness};
    /// lbppc (rexyness/LBPPC#11): the on-screen keyboard's word suggestions (osk_overlay.h), from the English word list
    /// and the words the player has used (lbppc.ini word_suggestions; on by default). Its last place, as fractions of
    /// the room it has to move in (lbppc.ini osk_place_x, osk_place_y; -1: never moved, centred), written when a moved
    /// keyboard closes.
    std::atomic<bool> word_suggestions{true};
    std::atomic<float> osk_place_x{-1.0f}, osk_place_y{-1.0f};
    /// lbp3 (merge M-R6): trophies recorded (src/runtime_trophies.c; lbppc.ini trophies, LBPPC_TROPHIES=0 for a session).
    std::atomic<bool> trophies{true};
    /// lbp3 (merge M-R7): their video recording (lbp3_record.h; F9, the menu's Recording page). lbppc.ini recording,
    /// off by default: F9 does nothing until the page turns it on. Their record_* keys are lbppc.ini lines too.
    std::atomic<bool> recording{false};
    /// lbp3 (merge M-R7): the menu's 60-fps start-up rule for slow PCs (LBPPC_60FPS_SLOW_START=1, off by default):
    /// set by Load when the last 60-fps session on this PC stepped the game under 25 times a second, so this session
    /// starts at 30 (lbp3_frame_rate.cpp writes the measurement, <user>/frame_rate_history.txt).
    std::atomic<bool> slow_start_30{false};
    /// lbp3 (merge M-R6): the in-game menu's last page (lbppc.ini menu_tab). M-R13: MenuRows::SavedBase + the page of
    /// seven; 0..9 from older builds are mapped (MenuRows::PageFromSaved; 0, the default, opens Frame rate).
    std::atomic<int> menu_tab{0};
    /// lbp3 (merge M-R8): the menu's look (lbppc.ini menu_style): MenuStyleLbppc (plain ImGui), MenuStyleLbp3
    /// (LittleBigPlanet 3 PC's: Inter, Tabler icons, dark with orange, lbp3_ui_style.h), MenuStyleCraft (their craft
    /// colours on the same fonts), MenuStyleSheet (their sidebar layout); M-R13: MenuStyleStitched (the LBPPC look, the
    /// default). Live.
    std::atomic<int> menu_style{MenuStyleStitched};
    /// M-R13 (lbppc.ini menu_style_seen): the newest look this file has seen. Load moves a file on look 0 that has not
    /// seen MenuStyleStitched to it, once (design decision 2); a player who then picks Plain keeps it.
    std::atomic<int> menu_style_seen{0};
    /// lbp3 (merge M-R8; their overlay_*): the counter's corner (0 top left, 1 top right, 2 bottom left, 3 bottom
    /// right), text size and background opacity in percent, layout (0 one line, 1 one item per line). The defaults are
    /// LBPPC's counter as it was: top right, 100 %, 50 %, one item per line. lbppc.ini overlay_corner, overlay_scale,
    /// overlay_opacity, overlay_layout (their names and meanings, so an imported lbp3.ini line means the same).
    std::atomic<int> overlay_corner{1}, overlay_scale{100}, overlay_opacity{50}, overlay_layout{1};
    /// lbp3 (merge M-R8): Discord status from the game (src/runtime_discord.c; their "discord" switch). LBPPC default
    /// off, as LBPPC_DISCORD_IN_GAME (which turns it on for a session too). lbppc.ini discord_in_game; live.
    std::atomic<bool> discord_in_game{false};
    /// lbp3 (merge M-R8; their Controllers tab, src/runtime_pad.c): controllers keep working while the window is in
    /// the background (LBPPC's behaviour: on), the motion sensors' sensitivity (1 = as read), the player the keyboard
    /// and mouse drive (1 = player 1, LBPPC's; 0 none; 2-4 a local player of LBPPC_LOCAL_PLAYERS), and each player's
    /// controller ("auto" = LBPPC's assignment, "none", or "GUID|name|k": the k-th connected pad with that GUID).
    /// lbppc.ini pad_background, gyro_sensitivity, keyboard_player, player1_pad .. player4_pad.
    std::atomic<bool> pad_background{true};
    /// lbppc: local co-op, players joining with their own controller (src/runtime_pad.c). lbppc.ini local_coop, on
    /// without a line; live. The menu changes it through SetLocalCoop. A tester's LBPPC_LOCAL_PLAYERS wins over it.
    std::atomic<bool> local_coop{true};
    std::atomic<float> gyro_sensitivity{1.0f};
    std::atomic<int> keyboard_player{1};
    mutable std::mutex players_mutex;
    std::string player_pad[4]{"auto", "auto", "auto", "auto"};
    std::atomic<unsigned> player_pad_version{0}; ///< counts player_pad changes
    /// lbp3 (merge M-R8; their recording of frame generation): generated frames go into a video recording too
    /// (lbp3_record.h; the window-size picture then). lbppc.ini record_generated, off by default.
    std::atomic<bool> record_generated{false};
    /// lbp3 (merge M-R8): F10 effect capture (their drawdiff tool, lbp3_drawdiff.h): off by default; on, F10 writes
    /// the next presents' draw lists, timings and small pictures under <user>/captures. lbppc.ini effect_capture.
    std::atomic<bool> effect_capture{false};
    /// lbp3 (merge M-R8): F12 bug report (bbport_bug_report.h; the About page's button works either way): off by
    /// default (F12 is Steam's screenshot key); it only writes a local file the player chooses to send; report_picture: the report has a picture of the game only when this is on (off by
    /// default). lbppc.ini bug_report, report_picture.
    std::atomic<bool> bug_report{false};
    std::atomic<bool> report_picture{false};
    /// lbp3 (merge M-R8; their Display tab): the monitor (index in the list lbp3_display.h publishes, primary first)
    /// and exclusive fullscreen mode (0 x 0 = the desktop mode; refresh in millihertz) the menu chose, applied with
    /// display_request by the window thread. Not written to lbppc.ini, as display_mode.
    std::atomic<int> monitor{-1}; ///< -1: where the window is
    std::atomic<int> fullscreen_width{0}, fullscreen_height{0}, fullscreen_refresh_mhz{0};
    /// lbp3 (merge M-R8): the save-list chooser with pictures (their SaveDataDialog list): off by default (LBPPC's
    /// save dialog answers at once, as before). lbppc.ini save_chooser; LBPPC_SAVE_CHOOSER=1 for a session.
    std::atomic<bool> save_chooser{false};
    /// lbp3 (merge M-R6; their Display tab): the window, changed live by the menu, applied by the window thread
    /// (window.cpp). DisplayMode as their Lbp3Graphics: 0 windowed, 1 borderless, 2 exclusive fullscreen; windowed size
    /// in pixels (0: as opened). Not written to lbppc.ini: the launcher's Display and Resolution choose the start.
    /// display_request counts menu changes; the window thread applies the values when it moves.
    std::atomic<int> display_mode{0};
    std::atomic<int> windowed_width{0}, windowed_height{0};
    std::atomic<unsigned> display_request{0};
    /// Set by the window thread: what it applied last (the menu shows it).
    std::atomic<int> display_applied{0};

    /// Startup settings for the explicit BB_RENDER_RES compatibility patch only.
    int startup_create_limit = 100; ///< lbppc: the session's create_limit
    int startup_preset = NativeAA;
    int startup_upscaler = UpscalerFsr3;
    bool startup_object_motion = true;
    int startup_fsr411_backend = Fsr411Vulkan;
    bool startup_object_motion_cache = false;
    int startup_output_res = OutputDefault;
};

/// lbp3 F119: frame_rate_limit values and their status (LittleBigPlanet 3 PC lbp3_settings.h).
enum Lbp3FpsStatus { Lbp3FpsNotInstalled, Lbp3FpsActive, Lbp3FpsFallback, Lbp3FpsWaiting, Lbp3FpsOff };
inline constexpr int FrameRateOriginal = 30, FrameRateMatchDisplay = 0, FrameRateUnlimited = -1, FrameRateMax = 1000;
/// frame_rate_limit when lbppc.ini has no line (since 0.2.0; scripts/frame_rate_env.py DEFAULT_LIMIT). An explicit
/// frame_rate_limit=30 stays 30.
inline constexpr int FrameRateDefault = 60;
/// A frame_rate_limit value as stored: 30, 31..1000, 0 or -1 (below 30 -> 30, above 1000 -> 1000, other negatives -> -1).
inline int NormalizeFrameRateLimit(int limit) {
    return limit == 0 ? 0 : limit < 0 ? -1 : limit < 30 ? 30 : limit > FrameRateMax ? FrameRateMax : limit;
}

Values& Get();

/// merge M-R11: LBPPC_60FPS_WITH_FG=0: LittleBigPlanet 3 PC's rule, frame generation or the extra frames, never both.
/// Otherwise (the default) both run together.
bool NeverBoth();
/// lbp3 F119: the limit in effect: 30 when the session started at 30 (no hooks), after the slow-PC rule, or (NeverBoth)
/// while frame generation is on.
int FrameRateLimit();
/// The 60 fps hooks were installed at start (run.py: LBPPC_60FPS set, offline) and the limit is above 30.
bool ExtraFramesWanted();
/// lbp3 F119 (merge M-R6; their rule): what the menu and the menu file's frame_rate_limit= call: sets the limit and,
/// for any value but 30, turns frame generation off (never both). The new value is saved (a session override is not).
void SetFrameRateLimit(int limit);
/// lbppc: the menu's (and the menu file's local_coop=) "Local co-op". The next Save writes the line, once: every other
/// Save keeps the file's own line, so the launcher's change while the game runs is not undone by an older value.
void SetLocalCoop(bool on);
/// lbp3 (merge M-R7; lbp3_frame_rate.cpp): the menu's frame rate row was used in a session the 60-fps start-up rule
/// started at 30 (slow_start_30): the measurement is removed so the next start uses the player's choice.
void ForgetSlowStart();
/// The limit cannot change in this session: online with LBPPC_60FPS_ONLINE=0 (30 there; the rule before 0.2.0).
bool FrameRateOnline();
/// lbppc: the present mode the swapchain asks for: "Fifo" with VRR (BB_VRR=1, which needs V-Sync), BB_PRESENT_MODE when
/// set (a session override: Mailbox, Fifo or Immediate), otherwise lbppc.ini vsync (on: "Mailbox", off: "Immediate").
std::string PresentMode();
/// Why the V-Sync switch cannot change in this session (VRR, BB_PRESENT_MODE), or nullptr when it can.
const char* VsyncFixed();
/// lbppc: the two create_limit choices. 150% is what the game's collision step has room for (src/probe.c,
/// METER_MAX_SHAPES); other values in the file: 150 and up is 150, the rest normal.
constexpr int CreateLimitNormal = 100, CreateLimitMore = 150;
/// create_limit was changed since the start: it applies after a restart.
bool CreateLimitNeedsRestart();
/// Whether the picture waits for the display (every present mode but Immediate).
bool VsyncOn();
/// lbp3 (merge M-R6): lbppc.ini trophies, unless LBPPC_TROPHIES=0 turned them off for this session.
bool TrophiesOn();
bool FrameRateNeedsRestart();
/// lbp3 (merge M-R6): one lbppc.ini line applied live, as the menu would (menu file LBPPC_MENU_FILE, tests). False:
/// a key this file does not know. frame_gen / frame_rate_limit keep the never-both rule.
bool Apply(const std::string& key, const std::string& value);

/// Reads the file, then the environment overrides. Called once at start.
void Load();
/// lbp3 (merge M-R7): another module's lbppc.ini keys (their lbp3_record.cpp record_* keys): `set` gets every line
/// this file does not know (true: taken), `save` writes that module's lines. Call before Load (a static initializer).
void RegisterKeys(bool (*set)(const std::string& key, const std::string& value), void (*save)(FILE* file));
/// Checks the loaded choice before the first frame; unsupported FSR 4 uses FSR 3.1.
void ConfigureUpscalerSupport(bool fsr4, bool fsr411, const char* fsr411_problem = nullptr);
/// After device creation: DLSS availability; a DLSS setting falls back to FSR 3.1 without it.
void ConfigureDlssSupport(bool available, const char* problem);
void ConfigureFg401Support(bool available, const char* problem, int provider = FrameGenFsr401);
void SelectFrameGen(int provider);
void FrameGenFailure(int provider, const char* problem);
/// Startup-patched scene dimensions cannot change until run.sh prepares a new image.
bool FixedRenderSession();
int RenderPreset();
bool ResolutionNeedsRestart();
/// The cache keeps its startup behavior; provider changes apply live.
bool FsrSettingsNeedRestart();
/// Writes the file (menu changes).
void Save();

/// lbppc (0.2.0-beta2): the Sharpness for the upscaler that runs: DLSS's own (dlss_sharpness, 0.50 by default) or the
/// shared one (sharpness, 0.30) for every other upscaler.
inline float SharpnessFor(const Values& v, bool dlss) {
    return dlss ? v.dlss_sharpness.load() : v.sharpness.load();
}

/// Render resolution divisor of a preset (1.0 native, 1.5 quality, ...).
float PresetScale(int preset);
const char* PresetName(int preset);
const char* UpscalerName(int upscaler);
const char* FrameGenName(int frame_gen);

} // namespace BbSettings

// lbp3 (merge step G1): the vendored gpu/shadps4 from LittleBigPlanet 3 PC spells it Lbp3Settings.
namespace Lbp3Settings = BbSettings;
