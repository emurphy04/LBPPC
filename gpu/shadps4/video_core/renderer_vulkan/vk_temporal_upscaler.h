// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: temporal upscaling of Bloodborne's HDR scene color (docs/upscaler.md). BB_UPSCALER=fsr3
// runs FSR 3.1 (FireBurn/FSR-Vulkan, native Vulkan) on the scene color right before the
// post-processing combine pass, with the scene depth and camera motion vectors, and writes the
// result back so the game's own post, tonemap and UI continue unchanged (Native AA preset).
//
// Guest targets stay at 1920x1080. Host scene targets use output/preset dimensions,
// resized at frame boundaries. At 1080p HDR reconstruction precedes post; other outputs
// reconstruct tonemapped scene proxies before output-size UI/display composition.
// BB_RENDER_RES retains the older startup-patched guest-resolution path.

#pragma once

#include <array>
#include <chrono>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"
#include "video_core/renderer_vulkan/vk_dlss.h"
#include "video_core/renderer_vulkan/vk_fsr4.h"
#include "video_core/texture_cache/image.h"

struct FfxVkPortableUpscaleContext;

namespace VideoCore {
class TextureCache;
}

namespace Vulkan {

class Instance;
class Scheduler;
class Runtime;
class CameraMotion;
class SceneTargets;
class FrameGenerator;

class TemporalUpscaler {
public:
    TemporalUpscaler(const Instance& instance, Scheduler& scheduler,
                     VideoCore::TextureCache& texture_cache, Runtime& runtime,
                     CameraMotion& camera_motion, SceneTargets& scene_targets);
    ~TemporalUpscaler();

    [[nodiscard]] bool Enabled() const noexcept {
        return enabled;
    }

    /// bbport: frame generation (the Presenter's): its depth and motion vectors are taken at
    /// the upscaler's trigger, the picture before the UI at the frame's first UI draw.
    void SetFrameGenerator(FrameGenerator* generator) noexcept {
        frame_generator = generator;
    }

    /// A draw into a full-size RGBA16F target with the scene depth: the scene color.
    void OnSceneColor(VideoCore::ImageId color);

    /// A blended (transparent) draw into the scene color that is not a full-screen pass: the
    /// first one of a frame snapshots the opaque scene for the reactive mask.
    void OnBlendedSceneDraw();

    /// A full-screen pass into the scene color: after a snapshot, the reactive mask is taken
    /// before it (the fog composite rewrites every pixel).
    void OnSceneComposite();

    /// Before a compute dispatch: the post-processing combine shader triggers the upscale.
    void OnDispatch(u64 cs_hash);

    /// Start of a frame in the command stream (display pass).
    bool OnFrameStart();

    /// lbppc: frame generation's inputs for a game without the upscaler's trigger (LBP3): the
    /// scene depth and motion vectors now, and the picture before the UI from `color`.
    void CaptureFrameGenNow();
    void CaptureHudlessNow(VideoCore::ImageId color);
    bool RasterScaling() const;
    /// bbport: LOD bias for scene materials, log2(render / output) while a reduced scene is
    /// upscaled (0 at native size, for TAA and without an upscaler).
    [[nodiscard]] float SceneMipBias() const;
    /// bbport: the state RedirectColor/RedirectDepth/RasterScaling depend on, for memoizing a
    /// draw's render state (Rasterizer::BeginRendering).
    [[nodiscard]] u64 RedirectState() const noexcept {
        return u64(ui_phase) | u64(display_redirect) << 1 | u64(done_this_frame) << 2 | u64(sr_tail) << 3 |
               u64(ui_color.index) << 8 | u64(ui_depth.index) << 36;
    }


    /// This frame's sub-pixel jitter in pixels (screen x right, y down); zero when off and after
    /// the upscale (post and UI are not jittered).
    [[nodiscard]] std::array<float, 2> Jitter() const noexcept {
        // lbp3: F108: in super resolution the scene ends at the trigger pixel shader too (sr_captured).
        return done_this_frame || sr_captured ? std::array<float, 2>{} : jitter;
    }

    // lbppc (0.2.0, M-R13): LittleBigPlanet 3 through the LBP3 scene profile (SceneProfile::UpscaleProfile, run.py
    // sets it with a temporal upscaler), ported from LittleBigPlanet 3 PC's upscaler (sethlikepie, GPL-2.0-or-later):
    // native-resolution anti-aliasing before the post composite (their profile path, F51 RESOLVEDCOPY) and F108/F109
    // super resolution at the display pass with F114 UI depth and F116 alpha. Inputs: the profile's scene colour
    // and depth, LBPPC's camera (LbpCamera) and object motion. Their F51 STABLEDEPTH and F61 OVERLAYAA (both off by
    // default in their tree) stay out. docs/merge/G1-NOTES.md "Temporal upscalers (M-R12)".
    /// Before a draw (the profile): the trigger pixel shader runs the native AA, or notes the SR inputs.
    void OnPixelShader(u64 ps_hash);
    /// A game profile (scene_profile.h) drives the inputs, not the Bloodborne detection.
    [[nodiscard]] bool Profile() const noexcept {
        return profile;
    }
    /// lbp3: F108: the jitter of a scene-depth draw into `color` with `depth`. In super resolution the upscale runs
    /// at the display pass, so the overlays the game draws into the scene colour with the scene depth after the
    /// trigger (level badges, the keyhole ring) keep the jitter (LBPPC_SR_OVERLAYJITTER=0: none).
    [[nodiscard]] std::array<float, 2> JitterFor(VideoCore::ImageId color, VideoCore::ImageId depth) const noexcept {
        if (sr_captured && !done_this_frame) {
            static const bool on = [] {
                const char* v = std::getenv("LBPPC_SR_OVERLAYJITTER");
                return !(v && v[0] == '0');
            }();
            return on && color == sr_scene_color && depth == sr_scene_depth ? jitter : std::array<float, 2>{};
        }
        return Jitter();
    }
    /// The upscaler has run this frame (later draws are post / UI).
    [[nodiscard]] bool Resolved() const noexcept {
        return done_this_frame;
    }
    /// lbp3: F108: the scene colour noted at the trigger pixel shader this frame (none before it).
    [[nodiscard]] VideoCore::ImageId SrSceneColor() const noexcept {
        return sr_captured ? sr_scene_color : sr_tail ? sr_source : VideoCore::ImageId{};
    }
    /// LBPPC_SR_UI_AFTER: the frame's tail is being drawn at the output size.
    [[nodiscard]] bool SrTail() const noexcept {
        return sr_tail;
    }
    /// LBPPC_SR_UI_SWITCH's "cam=N" (diagnostics): overrides LBPPC_LBP_CAMERA_SIZE at run time (-1: not set).
    [[nodiscard]] int SwLbpCameraSize() const noexcept {
        return sw_camera;
    }
    /// Reads LBPPC_SR_UI_SWITCH (diagnostics; each frame start, and each display draw while no frame starts).
    void ReadSrUiSwitch();
    bool StableDepth(VideoCore::ImageId, vk::ImageView&) const {
        return false;
    }
    static bool StableDepthOn() {
        return false;
    }
    /// F51 RESOLVEDCOPY: a draw of pixel shader `ps_hash` into `color` (the LBP3 SMAA blend pass names the image
    /// holding a copy of the anti-aliased scene; the native AA writes the resolved scene there too).
    void OnResolveTarget(u64 ps_hash, VideoCore::ImageId color);
    static bool ResolvedCopyOn();
    static u32 OverlayAAMode() {
        return 0;
    }
    void OnPostDraw(VideoCore::ImageId, VideoCore::ImageId) {}
    /// lbp3: F108: the display pass draw starts: the upscaler runs on this frame's scene colour (render size) into
    /// an output-size image, and the display pass samples that image instead of the scene colour.
    void OnDisplayPass();
    /// lbp3: F108: any draw or dispatch after the display pass reads the scene colour again.
    void EndDisplayRedirect() noexcept {
        sr_redirect = false;
    }
    /// lbp3: F109 (LBPPC_F109_SRDISPLAY=0 off): the redirect lasts for every display-buffer draw of the display pass.
    static bool SrDisplayOn();
    /// An F108 super-resolution session (the render size below the display buffers' output size).
    [[nodiscard]] bool SuperResolution() const noexcept {
        return sr_session;
    }
    /// lbp3: F114 (LBPPC_F114_UIDEPTH=0 off).
    static bool SrDisplayDepthOn();
    /// lbppc (0.2.1, UI after the upscale): LittleBigPlanet 3 draws part of its UI (the Pod's menus and planets,
    /// level badges, prompts: the frame's tail after the scene, from the game's ClearStuffWhileWaitingForMLAA marker)
    /// into the render-size scene colour before the display pass, so in super resolution that UI went through the
    /// temporal upscaler at the render size, with the scene's motion vectors under it (smeared text with DLSS). With
    /// LBPPC_SR_UI_AFTER on (default; =0: as 0.2.0) the upscale runs before the tail's first draw into the scene
    /// colour, and the tail draws into the output-size upscaled image (and an output-size copy of the scene depth)
    /// without jitter: UI at the output's pixels, not accumulated over frames. (The Pod's and the map's menu text is
    /// drawn with the scene depth test: keeping depth-tested tail draws in the upscaled scene measured as bad as 0.2.0.)
    static bool SrUiAfterOn();
    /// lbppc: this frame's camera and scene depth are taken (Rasterizer::LbpEndScene): the motion vectors are final.
    void OnCameraTaken() noexcept {
        camera_taken = true;
    }
    /// lbppc (LBPPC_SR_UI_AFTER): a draw into the colour target at `address` starts the frame's tail: run the
    /// upscale first (OnSrTail).
    [[nodiscard]] bool SrTailStarts(VAddr address) const noexcept {
        return sr_tail_possible && sr_captured && !done_this_frame && camera_taken && address == sr_scene_address;
    }
    void OnSrTail();
    /// lbppc (TWOSCENES, LBPPC_SR_UI_TWO_SCENES=0 off): the game draws a second scene in this frame (the first frame of
    /// a fade between two menu backdrops). The tail so far goes back into the game's scene, which the game now keeps as
    /// the old picture; the second scene is then drawn into the game's own targets and upscaled at the display pass with
    /// its UI, as with LBPPC_SR_UI_AFTER=0, for this frame only.
    void EndSrTailEarly();
    static bool SrTwoScenesOn();

    // Scaled presets.

    /// After identifying this draw's targets, before drawing any UI pixels. Menus use
    /// spatial background copy and native UI, without needing scene depth or FSR history.
    void OnDraw(u64 vs_hash, VideoCore::ImageId color, VideoCore::ImageId depth,
                bool native_viewport);

    /// A pass's first color target: the last render-size RGBA8 target before the UI is the
    /// game's finished frame.
    void OnColorTarget(VideoCore::ImageId color);

    struct Target {
        vk::ImageView view;
        vk::ImageLayout layout;
        u32 width, height;
        bool native_ui = false;
    };
    /// Render target redirection (UI passes, display pass): false when not redirected.
    /// `view` is the game's view of the image: redirected views mirror its format (sRGB) and,
    /// for sampling, its channel swizzle.
    bool RedirectColor(VideoCore::ImageId color, const VideoCore::ImageViewInfo& view,
                       Target& target);
    /// `tail_ok`: the pass's colour is redirected too, or it has none (LBPPC_SR_UI_AFTER's tail).
    bool RedirectDepth(VideoCore::ImageId depth, Target& target, bool tail_ok = true);
    /// lbp3 F114 UIDEPTH: in a super-resolution session the game draws UI into the output-size display buffer with
    /// the render-size scene depth bound; `target` gets an output-size nearest copy of `depth` (refreshed once per
    /// display pass), layout General. False when not applicable.
    bool SrDisplayDepth(VideoCore::ImageId depth, u32 out_w, u32 out_h, Target& target);
    /// A sampled image replaced by the upscaled frame (the display pass).
    bool RedirectSampled(VideoCore::ImageId image, const VideoCore::ImageViewInfo& info,
                         vk::ImageView& view, vk::ImageLayout& layout);
    /// Whether RedirectSampled would replace `image` (it may record a barrier then).
    [[nodiscard]] bool RedirectsSampled(VideoCore::ImageId image) const {
        return (display_redirect && image == ui_color) || (sr_redirect && image == sr_source);
    }

    /// Presenter: the output-size display buffer standing in for the guest one at `address`.
    struct Display {
        vk::Image image;
        vk::Format format;
        u32 width, height;
    };
    bool DisplayOverride(VAddr address, Display& display);

private:
    /// bbport: views of guest images the upscaler reads, kept across frames: FSR 4 registers
    /// images by view in a registry of eight (a new view per frame filled it at Native AA).
    vk::ImageView CachedView(const VideoCore::Image& image, vk::Format format,
                             vk::ImageAspectFlags aspect);
    struct ViewEntry {
        vk::Image image;
        u64 uid = 0;
        vk::Format format{};
        vk::ImageAspectFlags aspect{};
        vk::ImageView view;
        u64 last_use = 0;
    };
    std::array<ViewEntry, 6> view_cache{};
    u64 view_uses = 0;

    void Run();
    /// The scene depth and the motion vectors for frame generation (also with the upscaler off).
    void CaptureFrameGen();
    /// The UI target before the first UI draw (frame generation's picture without UI):
    /// `color` (a texture cache image) at 1080p, the port's output-size UI image otherwise.
    void CaptureHudless(VideoCore::ImageId color);
    void CaptureHudlessUi();
    void RunScaled();
    void RunUiOnly(VideoCore::ImageId color, VideoCore::ImageId depth);
    void EnsureUiResources(u32 width, u32 height, vk::Format color, vk::Format depth);
    void PrepareUiDepth(VideoCore::ImageId depth);
    /// Render size below the scaled-preset output size (the resolution patch is on).
    [[nodiscard]] bool Scaled() const;
    /// A target of the patched render size: the game allocates it with aligned dimensions
    /// (a 1916x1078 scene in 1916x1080 targets).
    [[nodiscard]] bool RenderTarget(u32 w, u32 h) const {
        if (!scaled_session) return w == 1920 && h == 1080;
        return w >= render_width && h >= render_height && w < render_width + 8 &&
               h < render_height + 8;
    }
    /// The scene's size inside a `w` x `h` render target: the game's viewport.
    [[nodiscard]] std::array<u32, 2> SceneSize(u32 w, u32 h) const;
    // The scene color is drawn into a reduced SceneTargets proxy (live presets).
    [[nodiscard]] bool ReducedScene(const VideoCore::Image& color) const;
    /// Available and switched on (menu setting, toggle 1 << 24).
    [[nodiscard]] bool Active() const;
    [[nodiscard]] bool ReactiveOn() const;
    bool EnsureResources(u32 width, u32 height, u32 out_width, u32 out_height, bool hdr);
    void CreatePipelines();
    /// Records the reactive mask pass; false when there is no snapshot this frame.
    bool RecordReactive(vk::ImageView color_view);
    /// FSR 4 is selected, possible in this session (not BB_RENDER_RES) and has not failed.
    [[nodiscard]] bool UseFsr4() const;
    /// bbport: DLSS selected and the bridge is ready (NVIDIA RTX, bbport_dlss.dll).
    [[nodiscard]] bool UseDlss() const;
    /// Records DLSS into `cmdbuf` (output in General). `hdr`: linear scene color input.
    bool RecordDlss(vk::CommandBuffer cmdbuf, const Dlss::Resource& color,
                    const Dlss::Resource& depth, u32 w, u32 h, u32 ow, u32 oh, float frame_ms,
                    bool hdr);
    /// Records FSR 4 and returns its actual output when requested; FSR 3 takes over on failure.
    bool RecordFsr4(vk::CommandBuffer &cmdbuf, Fsr4Upscaler::Image color, Fsr4Upscaler::Image depth,
                    u32 w, u32 h, u32 ow, u32 oh, float frame_ms, bool hdr = true,
                    Fsr4Upscaler::Image *produced = nullptr);
    void RecordTaa(vk::CommandBuffer cmdbuf, vk::ImageView color, vk::ImageView depth);
    /// Host RCAS for the Windows FSR 4.1.1 providers: read FP16 directly into a separate FP16 image.
    /// Returns false when the existing sharpening path applies. Called from scaled SDR composition.
    bool DirectSharpen(vk::CommandBuffer cmdbuf, Fsr4Upscaler::Image& produced);
    /// Sharpness above 1 for FSR 3/4 (their RCAS stops at 1): one more RCAS pass over the target
    /// (output_image, or the 8-bit UI image with ldr) in General layout after the upscaler.
    void ExtraSharpen(vk::CommandBuffer cmdbuf, vk::Image target, bool ldr, u32 w, u32 h,
                      vk::ImageView supplied_view = {});

    const Instance& instance;
    Scheduler& scheduler;
    VideoCore::TextureCache& texture_cache;
    Runtime& runtime;
    CameraMotion& camera_motion;
    SceneTargets& scene_targets;
    int applied_preset = -1;
    int applied_upscaler = -1;
    int applied_fsr_backend = -1;
    bool dispatched_last_frame = false;
    bool last_active = false, last_jitter = false;


    bool enabled = false;
    bool failed = false;
    FrameGenerator* frame_generator = nullptr;
    bool frame_gen_captured = false; ///< this frame's depth and motion are taken
    bool hudless_pending = false;    ///< the UI started; its picture is taken at its next draw
    u64 trigger_hash = 0x9a9cf8a9;
    VideoCore::ImageId scene_color{};
    bool done_this_frame = false;
    u32 preset_file_frames = 0; ///< BB_PRESET_FILE polling
    int applied_output = -1;
    bool snapshot_taken = false;
    bool opaque_valid = false;
    bool mask_ready = false;
    std::array<float, 2> jitter{};
    u32 jitter_index = 0;
    bool reset = true;
    u64 frame_id = 0;
    std::chrono::steady_clock::time_point last_frame{};

    u32 width = 0, height = 0;             ///< render size
    u32 out_width = 0, out_height = 0;     ///< output size of the context
    bool context_hdr = true;
    u32 target_width = 1920, target_height = 1080; ///< output size of scaled presets
    u64 ui_trigger_vs = 0x34e8a281;
    VideoCore::ImageId ldr_target{};
    VideoCore::ImageId ui_color{}, ui_depth{};
    bool ui_phase = false;         ///< from the upscale to the next display pass
    bool display_redirect = false; ///< the display pass of an upscaled frame
    bool ui_read_barrier = false;
    VideoCore::UniqueImage ui_image;
    VideoCore::UniqueImage ui_depth_image;
    vk::UniqueImageView ui_view;
    vk::UniqueImageView ui_depth_view;
    bool depth_blit = false;
    bool scaled_session = false;
    u32 ui_width = 0, ui_height = 0;
    u32 render_width = 0, render_height = 0;
    vk::Format ui_format = vk::Format::eUndefined;
    vk::Format ui_depth_format = vk::Format::eUndefined;
    /// Views of the port's images in the formats/swizzles the game's views use.
    struct MirrorView {
        vk::Format format;
        vk::ComponentMapping mapping;
        vk::UniqueImageView view;
    };
    vk::ImageView Mirror(vk::Image image, std::vector<MirrorView>& views, vk::Format format,
                         vk::ComponentMapping mapping);
    std::vector<MirrorView> ui_views;
    struct DisplayImage {
        VideoCore::UniqueImage image;
        std::vector<MirrorView> views;
        vk::Format format{};
        u32 width = 0, height = 0;
        bool valid = false;
    };
    std::mutex display_mutex;
    std::unordered_map<VAddr, DisplayImage> displays;
    FfxVkPortableUpscaleContext* context = nullptr;
    bool resources_ready = false; ///< images below match width/height/out size
    bool resources_fsr4 = false;  ///< made for FSR 4 (no FSR 3 context)
    bool resources_taa = false;
    std::unique_ptr<Fsr4Upscaler> fsr4;
    bool fsr4_failed = false;
    bool dlss_failed = false;
    VideoCore::UniqueImage motion_image;
    VideoCore::UniqueImage output_image;
    vk::UniqueImageView motion_view;
    vk::UniqueImageView output_view;
    VideoCore::UniqueImage opaque_image;   ///< scene color before the blended draws
    VideoCore::UniqueImage reactive_image; ///< R8 reactive mask
    vk::UniqueImageView opaque_view;
    vk::UniqueImageView reactive_view;
    vk::UniqueDescriptorSetLayout reactive_desc_layout;
    vk::UniquePipelineLayout reactive_pipeline_layout;
    vk::UniquePipeline reactive_pipeline;
    vk::UniqueDescriptorSetLayout merge_desc_layout;
    vk::UniquePipelineLayout merge_pipeline_layout;
    vk::UniquePipeline merge_pipeline;
    std::array<VideoCore::UniqueImage, 2> taa_history;
    std::array<vk::UniqueImageView, 2> taa_history_views;
    u32 taa_next = 0;
    vk::UniqueSampler taa_sampler;
    vk::UniqueDescriptorSetLayout taa_desc_layout;
    vk::UniquePipelineLayout taa_pipeline_layout;
    vk::UniquePipeline taa_pipeline;
    vk::UniqueDescriptorSetLayout taa_sharpen_desc_layout;
    vk::UniquePipelineLayout taa_sharpen_pipeline_layout;
    vk::UniquePipeline taa_sharpen_pipeline;
    vk::UniquePipeline taa_sharpen_ldr_pipeline;
    vk::UniquePipeline taa_sharpen_direct_pipeline;
    VideoCore::UniqueImage direct_sharpen_image;
    vk::UniqueImageView direct_sharpen_view;
    u32 direct_sharpen_width = 0, direct_sharpen_height = 0;
    // ExtraSharpen: a copy of the upscaled frame (RCAS reads neighbours) and the target views.
    VideoCore::UniqueImage extra_sharpen_image;
    vk::UniqueImageView extra_sharpen_view;
    u32 extra_sharpen_width = 0, extra_sharpen_height = 0;
    vk::UniqueImageView ui_storage_view;

    // lbppc (M-R13): the LBP3 profile and F108 super resolution (ported from LittleBigPlanet 3 PC).
    bool profile = false;     ///< SceneProfile::UpscaleProfile()
    u64 trigger_ps = 0;       ///< the pixel shader the native AA runs before (the post composite)
    int lbp_choice = 0;       ///< LbpUpscaling::Choice of this session (LBPPC_UPSCALING)
    /// Something can resolve the sub-pixel jitter this session: the LBP3 profile, or a tester's trigger compute
    /// shader (BB_UPSCALE_BEFORE_CS). Without either (Upscaler Off or FSR 1) the jitter is off
    /// (LBPPC_JITTER_UNRESOLVED=1: on, as before).
    bool jitter_resolvable = true;
    vk::UniquePipeline merge_ldr_pipeline; ///< RGBA8 scene colour (the profile)
    VideoCore::ImageId resolve_copy{};     ///< F51 RESOLVEDCOPY: this frame's SMAA blend target
    /// Camera cut (CUTRESET, their F90): history starts over when the camera jumps.
    void CameraCutReset();
    float cut_last_move = 0.0f, cut_last_turn = 0.0f;
    u32 cut_resets = 0;
    bool sr_session = false;
    u32 sr_render_width = 0, sr_render_height = 0; ///< the patched render size
    u32 sr_out_width = 0, sr_out_height = 0;       ///< the display buffers' (output) size
    bool sr_redirect = false;                      ///< the display pass reads sr_image
    bool sr_captured = false; ///< the scene colour / depth were noted at the trigger pixel shader
    VideoCore::ImageId sr_scene_color{}, sr_scene_depth{};
    VideoCore::ImageId sr_source{}; ///< the scene colour sr_image stands in for
    // lbppc (LBPPC_SR_UI_AFTER): the frame's tail is drawn into sr_image.
    bool camera_taken = false;     ///< Rasterizer::LbpEndScene set this frame's camera
    bool sr_tail_possible = false; ///< the trigger noted a scene colour/depth the tail can be redirected from
    bool sr_tail_upscale = false;  ///< OnSrTail's Run: RecordSrCompose starts the tail, not the display redirect
    bool sr_tail = false;          ///< the upscale ran; draws into sr_source / sr_scene_depth go to the output size
    bool sr_tail_depth = false;    ///< the tail's output-size depth is copied
    /// LBPPC_UI_HUDLESS_DUMP: sr_image (General) as BB_DUMP_DIR/fNNN_<name>_WxH_rgba.raw after the commands so far.
    void DumpSrImage(int index, const char* name);
    VAddr sr_scene_address = 0;    ///< sr_scene_color's guest address
    u64 sr_tails = 0, sr_tail_passes = 0;
    int sr_tail_dump = -1; ///< LBPPC_UI_HUDLESS_DUMP: the dump index of this frame's tail
    /// LBPPC_SR_UI_DEPTH (0 nearest blit of the jittered scene depth, 1 unjittered nearest, 2 colour-guided
    /// unjittered with last frame's choice kept on near-ties, default; 3: 2 without that history) and LBPPC_SR_UI_BACK (bit 0: the tail's depth writes go back into the game's scene depth,
    /// bit 1: its colour into the game's scene colour; default 3). LBPPC_SR_UI_SWITCH=<file> (diagnostics): the file's
    /// "after=A depth=D back=B" (each optional) overrides LBPPC_SR_UI_AFTER and these at run time.
    u32 SrTailDepthMode() const;
    u32 SrTailBack() const;
    bool SrUiAfterNow() const;
    int sw_after = -1, sw_depth = -1, sw_back = -1, sw_camera = -1;
    /// The tail's helpers (sr_tail.comp): the output-size depth (op 0) and the write-backs (op 1, 2, OnDisplayPass).
    bool EnsureSrTailResources(u32 rw, u32 rh);
    void RecordSrTail(vk::CommandBuffer cmdbuf, u32 op, u32 mode, u32 groups_w, u32 groups_h);
    void SrTailWriteBack();
    /// The tail's draws are done: sr_image can be read, and the game's scene gets what the tail drew.
    void FinishSrTail();
    struct SrBuffer {
        VkBuffer buffer{};
        VmaAllocation allocation{};
        VkDeviceSize size = 0;
    };
    SrBuffer sr_pre_depth, sr_post_depth, sr_guest_depth; ///< output, output, render size floats
    void DestroySrBuffers();
    VideoCore::UniqueImage sr_pre_image; ///< sr_image before the tail (RGBA8, output size)
    vk::UniqueImageView sr_pre_view;
    u32 sr_pre_width = 0, sr_pre_height = 0, sr_tail_rw = 0, sr_tail_rh = 0;
    bool sr_pre_valid = false; ///< sr_pre_image holds this frame's upscaled image
    u64 sr_tail_hist_pass = ~0ull - 1; ///< display pass whose tail depth (mode 2) is in sr_pre_depth
    vk::UniqueDescriptorSetLayout sr_tail_desc_layout;
    vk::UniquePipelineLayout sr_tail_pipeline_layout;
    vk::UniquePipeline sr_tail_pipeline;
    u64 sr_tail_backs = 0;
    VideoCore::UniqueImage sr_image;
    vk::UniqueImageView sr_storage_view;
    std::vector<MirrorView> sr_views;
    u32 sr_width = 0, sr_height = 0;
    u64 sr_runs = 0;
    u64 display_passes = 0;
    u64 sr_depth_pass = ~0ull;
    VideoCore::ImageId sr_depth_src{};
    VideoCore::UniqueImage sr_depth_image;
    vk::UniqueImageView sr_depth_view;
    u32 sr_depth_width = 0, sr_depth_height = 0;
    vk::Format sr_depth_format{};
    u64 sr_depth_copies = 0;
    vk::UniqueDescriptorSetLayout sr_desc_layout;
    vk::UniquePipelineLayout sr_pipeline_layout;
    vk::UniquePipeline sr_pipeline;
    /// Composes output_image (RGB) and the scene colour's alpha into sr_image.
    void RecordSrCompose(vk::CommandBuffer cmdbuf, vk::ImageView output, vk::ImageView scene_view, u32 w,
                         u32 h, u32 ow, u32 oh);
    /// The session's choice, resolved against this GPU; writes upscalers.ini for the launcher.
    void ResolveLbpChoice();
};

} // namespace Vulkan
