- **P1 run locally (not pushed):** `bash build.sh` (rc 0), the workflow's C++ test list (all of its 20 pass; the
  29-test script: 28 + the known shared-graphics-overlay-test), its runtime C tests (mp3, videodec, env-compat,
  trophies: pass), its Python tests (pass). WSL gcc-14 -Werror: runtime_trophies.c, runtime_discord.c,
  runtime_extra.c, runtime_lbp3_60fps.c, probe.c syntax clean; trophies-test passes (needed `_GNU_SOURCE` and
  larger path buffers); runtime_services.c needs SDL3 headers WSL lacks (older than M-R5). Full WSL game build not run.
s = `git show HEAD:<path>` (the step 1 files did not touch gpu/shadps4).

## Done

1. Every gpu/shadps4 path their side changed (`git diff --no-renames d04c7d9 0b07b21`), no renames in this tree:
   - changed by both (57 files): `git merge-file -p` ours(LF) / base / theirs written to the path; 42 had conflicts
     (145 regions), 15 merged clean.
   - changed by them only (109) and added by them (35): their file.
   - deleted by them (19, among them `vk_low_latency.cpp`, the FSR 4.1.x / FSR4VK files, the old FG shaders,
     `bit_array.h`, `range_lock.h`, `video_core/multi_level_page_table.h`): ours kept (PLAN section 3: never accept
     their deletions). Dead ones can be removed later once nothing includes them.
2. `gpu/third_party/sirit`: their `OpNClamp` (+5 lines, sirit upstream fc2b42d) taken: their recompiler needs it.

3. Kept OURS whole for G1 (their versions wait for the step that owns them; listed so nothing is lost):
   - presentation / upscaling / flip (G3, S2): `vk_presenter.*`, `vk_swapchain.*`, `vk_frame_generation.*`,
     `vk_temporal_upscaler.*`, `vk_fsr4.*`, `vk_dlss.*`, `vk_instance.*` (+ their device features ported as
     needed), `host_passes/*`, `core/libraries/videoout/driver.*`, `video_out.cpp`. Reason: their versions
     remove our FSR 4.1.x / FG 4.0.x / DLSS FG / low-latency / Radeon present fallback wiring and need their
     whole shim (settings, Reflex, recording, menu); PLAN rows 1-8 are steps G3 / S2.
   - pipeline subsystem (A4 decides): `vk_pipeline_cache.*`, `vk_pipeline_serialization.*`,
     `vk_graphics_pipeline.*`, `vk_compute_pipeline.cpp`. Reason: their async compiler / BAKEWAIT / warm-up
     pool / binary cache is a different design from our background builds + 8 ms wait (#76) + rebuild once
     (#68) + shader list (players' recordings, launcher "Preparing shaders" lines); PLAN row 12/13 is
     "combine, A/B A4". Their `vk_async_compiler.h`, `vk_warmup_inbox.h` are in the tree, unused.
   - `ui_composition.h` (ours is a superset: Sharp UI, from Awaken's Lantern Engine, GPL-3.0; they removed it).
4. Taken THEIRS whole: `kernel/equeue.cpp` (row 17, shared_ptr lifetime) with our P3.1f handler fix re-applied
   (the timer handler captures the handle, not `this`).
5. Shim (minimum for G1, G2 owns the rest): `bbport_toggles.h` gets their toggle bits (clashing bits: ours keep
   their values; PipelinedCompute = bit 31, FillClear and SmallJitter = 0, i.e. cannot be switched) and
   counters, plus `namespace Lbp3Toggle = BbToggle; namespace Lbp3Stats = BbStats;`; `bbport_settings.h` gets
   `bloom`, `async_shaders` and `namespace Lbp3Settings = BbSettings;`; forwarding headers `lbp3_toggles.h`,
   `lbp3_settings.h`, `lbp3_threads.h`, `lbp3_copy.h`, `lbp3_write_log.h`.
6. Lost with their buffer cache: the bbport arena collector (`RunArenaCollector`, slabs; 4 GB cards
   ErrorOutOfDeviceMemory fix). Their buffer cache has no equivalent. OPEN (for Ethan).

7. All 42 conflicted files resolved (no markers left in gpu/shadps4, gpu/shim). Decisions per file are in
   OURS-GPU.md (ticks). Switches set to OUR behaviour: their fill match + F36/F80/F85 fill paths need
   `LBPPC_FILL_MATCH=1` (TextureCache::TheirFillMatch); their scene-profile camera only with
   `LBPPC_LBP_CAMERA=0` (run.py sets 1); their render-size literals only with `LBP3_RENDER_SIZE`/
   `LBPPC_RENDER_SIZE` (run.py sets neither); our view clamp (#9/#32) on, `LBPPC_VIEW_CLAMP=0` = their F44
   alone (A3); readbacks: their mode lives in their shim (not used), ours unchanged; GPU clock stays 1000 MHz.
8. Env names: their code reads `LBP3_X`. `src/runtime_env_compat.c` now also mirrors every BB_X / LBPPC_X that
   LBP3_X stands for back to LBP3_X (after the M2 mapping), so their code sees run.py's settings.
9. Cache versions: ShaderBinaryVersion 21, ShaderMetaVersion 10, PipelineKeyVersion 8 (above both trees).
10. CMake: their host shaders the core needs, `common/slot_vector.cpp`; `vk_record*.cpp` excluded.
    Shim stubs `lbp3_g1_stubs.cpp` (drawdiff, F83 scan: off) with their headers `lbp3_drawdiff.h`,
    `lbp3_f83_scan.h` copied verbatim.

11. OURS-GPU.md ticked by `tools/merge/tick_hunks.py <repo> docs/merge/G1-OVERRIDES.tsv --write` (measures
    each hunk's added lines in the merged file; the TSV gives the reason where a hunk is not kept as it was).
    Tally of the 351 gpu/shadps4 hunks: kept 294, already in theirs / superseded 36, adapted 20, dropped 1
    (LBPPC_IMAGE_LOG in the removed InsertImage); 134 gpu/shim hunks are step G2.
12. Build-driven fixes so far (first Windows build): their rasterizer's 11 hooks on their upscaler are neutral
    stubs on ours (`vk_temporal_upscaler.h`, their F51/F61/F108/F109 off until G3); our scheduler execution
    queue + WaitExternal (FSR 4.1.x / FG 4.0.x DX12) ported onto their scheduler; `Common::PreciseSleepUntil`,
    `Pipeline::IsValid`, our camera-motion FarPlane / WorldCamera / ClipTransforms restored on their files;
    `vk_common.h` undefines `near`/`far` (our global VK_USE_PLATFORM_WIN32_KHR brings windows.h); their unused
    `WAIT_TIMEOUT` constant removed; spec.fetch_shader_data by value in our serialization; null vertex-table
    check re-done without their removed `UdPointerNull`; BB_EARLY_SUBMIT calls dropped (off by default, gone
    with their draw pipe); `IsMultisampleStorageImageSupported`, `IsFragmentShadingRateSupported` (false: VRS
    off) on our instance; `IsDeferRtRefreshEnabled` in our shim emulator_settings.h; XeSS instance hook out.

13. FINDING: their tree is not a superset of the base. In files their side took from upstream, base (bbport)
    fixes are gone without a conflict, so OURS-GPU.md (our hunks only) does not list them. Scan:
    `python -I <scratchpad>/lost_bbport.py <repo>` (copy in tools/merge/lost_bbport.py). Restored so far:
    SRT walker fault handling + null-pointer path (`flatten_extended_userdata_pass.cpp`, base file + their
    codegen mutex; srt-walker-test), `common/signal_context.*` (base), `Pipeline::IsValid`,
    `PreciseSleepUntil`, driver cache file. STILL LOST (decide before R1): VRAM-full recovery for 4 GB cards
    (image.cpp CreateOrFallback / allocation_failed, buffer.cpp, vk_scene_resolution, texture_cache
    ReclaimMemoryFor / InsertImage), the arena collector (buffer_cache), integrated-GPU heap rule (image.cpp),
    staging VRAM ring idle release, liverpool drain rule comments, RX 570 format fallbacks
    (liverpool_to_vk.cpp, pixel_format.h), avplayer clear races, semaphore device-loss retry, record-chunk
    replacement order (vk_scheduler), region_manager early-out, interpolated-integer pass. Some hits may be
    comment rewording only; each needs a look.

14. Tests: their header tests of the renderer core added to tests/ and gpu/CMakeLists.txt (aliasing,
    blend-rewrite, depth-stencil-state, async-compiler, warmup-inbox, readback-queue, readback-sources,
    wait-diagnostics; page-state does not build against their own page_state.h: their test is stale).
    tests/test_gpu_runtime_stubs.cpp stubs `lbppc_watch_set` / `lbppc_read_trap_set`; test_scene_resolution
    uses their SlotVector names. Build scripts used: tools/merge/build_win.sh, build_tests.sh (paths point at the
    session scratchpad: edit `S=` before reuse).

## G1b (2026-11-23): base (bbport) fixes their tree dropped

Found with `tools/merge/lost_bbport.py` (lost `bbport:` comment lines) plus three scratchpad scans that
caught what that one misses: code after each lost comment present or not, base log/assert strings missing
from the same file, base member defaults turned into bare declarations. Every hit looked at by hand.

**Restored (real losses):**
- 4 GB / VRAM-full recovery: `UniqueImage::TryCreate` (over-budget retry, other-heap retry, heap log),
  `Image::allocation_failed` / `RetryAllocation`, `BB_IMAGE_FAIL_EVERY` (test switch);
  `TextureCache::InsertImage` (all 5 of their `slot_images.Insert` sites go through it) and
  `ReclaimMemoryFor` / `ReclaimMemory` (+ `DeleteImage(id, now)`; victims also skip their readback-busy and
  our NotInBuffer images); scene-proxy retry in `vk_scene_resolution.cpp`; buffer over-budget retry and VMA
  allocation names (`buffer.cpp`).
- Arena collector (G1 item 6, was OPEN): slabs, VRAM reserve on NVIDIA-type arenas, system-memory fallback,
  idle-chunk release (`RunArenaCollector` after the texture GC in `OnSubmit`), `KeepFaultedRange` in the
  fault manager, unbinds flushed at the start of their `SubmitPendingArenaBinds` (their before_submit bind
  kept), migration pinning; `IntervalList::Subtract`; `Backing.offset` comment. Their
  `g_arena_resident_bytes` now goes down on release. Their per-call `allocateMemory` + `Check()` (crash on a
  full card) replaced by `TakeRun`.
- Texture GC: our seconds-based ages (`gc_tick_at_second`, idle 20 s, pressure 5 s), relievable marks
  (`GcRelievable`), GPU-written tiled images kept without using up deletions, emergency pass, kept/dropped
  report, idle-eviction report, once-a-minute `Memory:` line + `BB_VMA_DUMP`, reserve-corrected usage, VRAM
  warning to the player + FPS-counter VRAM readout (`BbOverlay::SetVramUsage`, `vram-warning-test`), 60 %
  pressure mark below 8 GB (kept with upstream's small-card floors: the larger wins), marks in the log.
  Their `ReadbackBusy` skip, `ResolveReadbacks` before a write-back and F68 `LBP3_FRAME_STATS` VRAM line
  kept inside it.
- Integrated-GPU heap rule (`TexturesPreferHost`, `BB_IMAGES_PREFER_HOST`).
- RX 570 format fallback: `SurfaceFormatFallback` (their `SurfaceFormat` is constexpr in the header now; the
  fallback is a non-constexpr call on the miss path only).
- Staging VRAM ring idle release (`keep_vram_blocks`, 600 frames, lowest blocks first) on their
  `unsynchronized` path.
- Depth/colour copy buffer sized to the images again (their fixed 128 MiB floor stayed in VRAM a minute;
  their per-format byte count kept in the max).
- avplayer clear races (`Pop` under the lock, `GetVideoData` / `GetAudioData` null checks).
- PM4 garbage header: rest of the buffer dropped with a warning instead of `UNREACHABLE` (type 0 / bad type).
- Outputless draws skipped (`SkipOutputlessDraw`, `BB_SKIP_EMPTY_DRAWS`; occlusion is still answered with
  fixed values, so it stays valid) in both their draw paths.
- MaybeCpuDirty hash: the same range at marking and at refresh (`MaybeDirtyHash`; theirs compared the whole
  image against its first 8x8 pixels, never equal).
- Shader cache: `BB_CACHE_MAX_MB` prune (2 GB default), `BB_CACHE_DIR`, `BB_CACHE_STATS`, missing blob = miss.
- Object motion: RX 6000-and-older off rule (device loss), under-6-GB off rule, `BB_OBJECT_MOTION_CACHE`
  target cache (+ header fields). The RX 6000 rule had no `bbport:` tag: found by the string scan.
- `BB_CAMERA_LOG`; `ImageInfo` member defaults (`num_samples = 1`, sizes, formats, address).

**Kept theirs (same problem fixed another way):** semaphore device loss (theirs: `GpuFault::Lost` report +
exit, 5 s stuck report); record-chunk replacement (their `next_record` swap = our `RetireChunk`);
region manager early-out and lock-free read-only upload check (upstream `HasEffect` before the lock);
fetch shader parse cache (upstream #5112 decodes directly); page manager watchers (upstream PageOp form);
`Pipeline::IsValid`, `PreciseSleepUntil`, SRT walker (G1). BB_EARLY_SUBMIT stays dropped (off by default).

**Only comments / renames:** liverpool drain rule, `VRAM_RING_IDLE_FRAMES` tag, pixel_format SnormNz,
interpolated-integer pass header, `thread.h`, `vk_pipeline_common.h`, `info.h` null-table (code re-done in
G1), `vk_platform.cpp` DLSS line, `fetch_shader.cpp` include; `vk_dlss` / pipeline cache / videoout driver
strings are our own LBPPC changes, not losses; `bbport_prompts` was replaced by our key prompts at HEAD.

**Tests fixed:** `tests/test_probe_stubs.c` has weak `lbppc_watch_set` / `lbppc_read_trap_set` (the Windows
object-motion-cache, shared-graphics-overlay and scene-resolution tests link the runtime with these stubs;
the externs are the same at HEAD, so this was older than the merge); `test_scene_resolution.cpp` sizes their
SlotVector and sets `num_samples`; `test_fsr_driver.cpp` takes the package folder as an optional third
argument (no vendor package on this PC: package checks skipped, `FSR4VK_PACKAGE_DIR` in build_g1b.sh);
`test_page_state.cpp` rewritten for their `PageState::Update` (PageOp) API, same cases.
`shared-graphics-overlay-test` still fails ("FSR 4.1 Settings" text): gpu/shim overlay untouched by G1, so
this predates the merge; looked at again in G2 (menu merge).

Build: `tools/merge/build_g1b.sh [game|tests|all]` (ninja -j4, refuses under 6 GB free).

## Launch spec for the launch worker (R1, A1 to A4, low-VRAM / iGPU); nothing here was run

Build under test: `out/LBPPC-Game.exe` of this worktree (copied by build_g1b.sh). Game started the usual way
(`python run.py <game folder>`; run.py sets `LBPPC_LBP_CAMERA=1`). Every launch keeps its log; the numbers
come from log lines; pictures are judged by Ethan only (no tool opens a frame or screenshot). Baseline =
0.1.6-beta2 (`5d76962`) with the same route and settings.

| ID | Env (on top of run.py's) | Route | Pass when |
|---|---|---|---|
| R1a | none, 1080p, 30 fps | PLAN 6 R1 route: Pod; Gates of Stitchem Manor movie (no input); Killer Whale Survival sticker pickup; Plants vs Zombots zombie deaths; the #9/#32 lights place; a windy place with particles (#43); Create mode with lines (#74) | no exit; `Image sync` and `Clear:` lines as in the baseline; `Texture cache: view ... clamped` lines present at the lights place; volume download line at the wind place; validation errors 0 (if the layer is on); frame time p50/p99 within 5 % of baseline; `Texture cache: VRAM budget ... marks` line once at start; no `Run out of space`, no `PM4 header ... dropped` |
| R1b | as R1a at 1440p | same | same |
| R1c | Clear shader cache first (launcher) | cold start, then the Pod and one level (#76, #68) | shader list recorded; skipped-pipeline lines as baseline; no wait over 8 ms beyond baseline count |
| A1 | arm 1: none; arm 2 needs their readback mode, which lives in their shim (G2): **not runnable before G2** | flare movie, sticker pickup, windy place | wind volume reaches memory (log) or not; frame time; readback waits by source |
| A2 | arm 1: none (BufferWriteImageSync); arm 2: `LBPPC_FILL_MATCH=1` | flare movie, sticker pickup, zombie deaths | orange-pixel and frame-jump scores (scripts in docs/rendering-fixes.md); GPU ms/frame |
| A3 | arm 1: none (our clamp + their F44); arm 2: `LBPPC_VIEW_CLAMP=0` | #9/#32 lights place | lights present (Ethan's eyes); clamp lines |
| A4 | ours only in G1 (their pipeline subsystem is not wired: A4 waits for the pipeline merge step) | cold cache, same level twice, Pod after 5 boots | skipped draws, waits over 8 ms, p99, baked textures |
| V4 | `BB_GC_BUDGET_MB=3584 BB_ARENA_LIMIT_MB=512 BB_IMAGE_FAIL_EVERY=200 BB_ARENA_DEBUG=1`, 1440p | Pod, then two area changes in a story level, then back to the Pod; 15 min | no `ErrorOutOfDeviceMemory` exit; `GPU: video memory full: ... freed` lines appear and the game goes on; `Game memory: ... released` lines; `Memory:` line each minute, VRAM flat across the area changes; no texture corruption (Ethan) |
| V4r | the 4 GB card if one is at hand (else skip) | as V4, no env | as V4 |
| I1g | `BB_GPU_ID=1` (iGPU repro, Radeon iGPU) | Pod, one level, 10 min | `GPU: device-local memory ... textures in shared system memory` line (if its heap is under 1 GiB); no device loss; `Object motion: off` reason line on RX 6000-and-older; no exit |

Later launches (after the steps in STEPS-NOTES.md; same rules):

| ID | Env | Route | Pass when |
|---|---|---|---|
| S1z | none (mode 0) | Pod, one level, the movie | log has no "LBP3 60fps" / "FREECAM" install lines; R1a's numbers unchanged (the 60 fps file installs nothing) |
| S1o | `LBP3_60FPS=3` while signed in online | start only | "online session: ... stay off" line; nothing installed |
| A8 | `LBPPC_FREECAM=1`; then the menu's Create mouse when the menu step lands | Create mode: place, move, resize, rotate; free camera fly, pause, reset (R / Triangle); teleport after the menu | what works; game input neutral while the camera flies, held buttons not leaking after; then the same in co-op: nothing installed online (guard) |
| F1 | `LBP3_60FPS=3` (offline), limits as PLAN 6 F1 once S2 brings the limiter | pod, manor, airship, the movie; level load and exit | PLAN 6 F1 (60fps statistics line, sim steps 30/s, no fault at load); `check_60fps_sites.py` PASS on that image first |
| R2 | after the menu block | PLAN 6 R2 (every page, each upscaler / FG switched in a level, resolution and display mode live, sign-in, invitation) | PLAN 6 R2; plus `dlss_model` and lbp3.ini import lines; shared-graphics-overlay replacement test |
| A5 | `LBPPC_RENDER_RES=2560x1440` / `3840x2160`, arms: unset / `LBPPC_SHADER_SCALE=theirs`, each with and without `LBPPC_RENDER_RES_EXTRA=1` | PLAN 6 A5 | STEPS-NOTES G4 |
| L1p | `LBPPC_LOCAL_PLAYERS=2`, two controllers | Pod, one local co-op level | player 2 joins with the second controller, light bars set, logout on unplug, player 1 unchanged |
| H1 | `LBPPC_SAMPLE=10` | 2 minutes anywhere | SAMPLE lines every 10 s; no hang_report.txt unless a real stall |

Order: R1a, R1b, R1c, V4, I1g, A2, A3 (A1 and A4 after G2 / the pipeline step). Stop rule: any exit or new
assertion in R1 stops the batch; report the log tail (no pictures).

## Status at the end of the 2026-11-23 run

Done without launches: G1b, L2, L3 (+ sampler), I1, G2 parts 1-2, G3 no-launch parts, G4 no-launch parts, S1, X1, P1
(details: STEPS-NOTES.md). Deferred: the G2 menu / perf / display block (after R1 and the renderer rebase), the XeSS
bridge (needs MSVC + Intel SDK, Ethan to decide). Next: launches R1a-c, V4, I1g, A2, A3 (spec above), then the rebase.

## M-R1 launch run (2026-11-25): fixes made in the tree (uncommitted)

Safety copy first: `out/merge-wip-2026-11-25.patch` (git diff --binary HEAD, 1,266,158 bytes) and the 94 untracked
files in `out/merge-wip-untracked/` (1,539,316 bytes, list in FILELIST.txt). Tools: `out/tools/mdrive.py` (drive2.py
with a tree choice), `batch.py`, `lsum.py`; logs `out/runs/<name>.log`, summaries `out/runs/<batch>.sum`.

- **Boot crash, `LBPPC-Game.exe+0x32b54b` (null read 0x38, GpuCommandProcessor), first launch m-r1c-try1 at 43 s.**
  `TextureCache::DeleteImage` passed a named const lambda to `Scheduler::DeferOperation`; `Common::UniqueFunction`'s
  `template <Functor> UniqueFunction(Functor&&)` then deduces `Functor` as a reference and stores a reference to the
  dead stack frame, so the deferred erase ran with `this == nullptr` (closure address was below rsp). Fix:
  `auto erase` + `DeferOperation(std::move(erase))` (texture_cache.cpp). No other lvalue DeferOperation call exists.
  Not the known +0x4c2b2 IrqController crash.
- **Validation (layer 1.4.363, pod + movie):** 69 messages vs 11 on support beta4. New:
  `VUID-RuntimeSpirv-uniformAndStorageBuffer16BitAccess-06332` (18) + `VkShaderModuleCreateInfo-pCode-08740` (19): the
  merged recompiler puts 16-bit members in uniform blocks and the device never enabled
  `uniformAndStorageBuffer16BitAccess`. Fix: vk_instance.cpp enables it when the device has it. After: 31
  messages; left new vs beta4: `VUID-vkCmdDrawIndexed-Input-07939` (20; vs_in_attr0 at Location 0 not given by
  vkCmdSetVertexInputEXT; valid with vertexAttributeRobustness / maintenance9). Not fixed (needs a look at their fetch
  path).
- Test setup, not code: out/ had no `lbppc_dlss.dll`/`nvngx_dlss*.dll`, so DLSS was off; copied from LBPPC-support/out.

### Results (merge vs support beta4 `399ff60`, same scripted route: pod 40 s, movie 75 s; manor level 60 s; 30 fps; RTX 4090)

Baseline 5d76962 has no build, so beta4 (later than 5d76962) is the comparison. Routes are scripted
(BB_PAD_FILE). Community levels (whale, Zombots, the #9/#32 lights level) and Create mode are not reachable offline
by script: not run.

| ID | Result |
|---|---|
| R1a 1080p | no exit; FPS 30; pacing stddev median 1.8-2.0 ms (beta4 0.8-1.0); p99 median 37.9 ms (beta4 35.1-35.3, +8%: FAIL vs 5 %); latency 15-17 ms (beta4 10.4-10.6); Image sync 6/6, 5/5 equal; Clear: 0/0; view clamped 0/0 (lights place not visited); VRAM budget line once; no Run out of space / PM4 dropped; volume download lines 0 (beta4 21/26; the log only shows sync downloads, so not proven missing) |
| R1b 1440p | no exit; p99 37.8 (beta4 35.5); same counts |
| R1c cold | no exit; 101 slow frames (beta4 55), draws skipped >0 in 22 seconds (beta4 8); shader list not checked |
| picture (numbers only) | pod 10 from the reference (beta4 1.1), map 19 (beta4 1.8); the difference is in the corners, the bottom row and the centre; same with LBP3_FILL_MASKED=0 and LBP3_B1RENDER_ATLAS=1. Frame generation's FinalComp/depth capture lines are missing (support work after 5d76962, not in HEAD either) |
| V4 1440p, limits | 12.5 min, no OOM exit; 5 `GPU: video memory full: ... freed`; VRAM 2063 MiB flat; 0 `Game memory: released` lines |
| I1g BB_GPU_ID=1 | FAIL: exit 0x17 at 31 s, `GPU: game memory binding ErrorUnknown` -> assert buffer_cache.cpp:1431 (vkQueueBindSparse). Repeat (m-i1g2): device lost in vkQueueSubmit at 31 s (exit 0x18), shortly after a
bindSparse (report: out/runs/m-i1g2-gpu_fault_report.txt; it had been written to the worktree root). Support beta4
ran 118 s on the same iGPU without it. `device-local memory ... shared` and `Object motion: off` lines present |
| A2 | arm 1: 13 movie frames, orange max 0.01 %; arm 2 (LBPPC_FILL_MATCH=1): twice the map never opened (screen stays at the pod numbers, jump 2.4), so arm 2 FAILS on the route |
| A3 arm 2 | LBPPC_VIEW_CLAMP=0: no exit, numbers as arm 1; lights need Ethan's eyes in the FNAF level |
| S1z | R1a logs have no LBP3 60fps / FREECAM lines: pass |
| S1o | BB_SHADNET_NPID (local dead server) + LBP3_60FPS=3: the "online session ... stay off" line, nothing installed: pass |
| A8 | LBPPC_FREECAM=1: hooks on ("gooey 15 of 15"), route plays normally; the free camera cannot be turned on without the menu (lbp3gpu_freecam_poll inert) |
| F1 | LBP3_60FPS=3: check_60fps_sites 15 PASS; statistics line every 5 s, 30.0 synced steps/s, no fault at load; 0 extra frames (limit 30, no S2 limiter yet) |
| A5 | 1440p / 4K, ours / theirs, with and without EXTRA: no exit, no new lines; scene render size 2560x1440 applied; EXTRA "5 row pitches, GPU heap 1946 / 2658 MiB". Cache: theirs compiles about 20 new pipelines at each new size, ours 4 (ours reuses 1080p pipelines at 1440p/4K). Stripes / SMAA need Ethan's eyes |
| H1 | LBPPC_SAMPLE=10: sampler line + SAMPLE blocks, no hang_report.txt: pass |
| R2, L1p, V4r | not run (menu block not merged; needs two controllers; no 4 GB card) |

## M-R2 (2026-11-25): Radeon iGPU device loss at ~31 s (I1g), fixed (uncommitted)

**Cause: not the sparse binding.** Their `StageSpecialization::fetch_shader_data` is a plain `FetchShaderData` now
(upstream #5112; ours was `std::optional`), so `GetProgram` hands every stage an engaged optional, empty for stages
without a fetch shader. `RefreshGraphicsStages` kept the last engaged one: on EsGs (geometry) pipelines the Geometry
stage is bound after the Export (vertex) stage and replaced its fetch data with an empty one. The draw then set no
vertex inputs while the vertex shader declares them (`VUID-vkCmdDrawIndexed-Input-07939`, the 20 messages of M-R1;
vs `95fc9845f4fb945c` 6 inputs, `afab4dd4a4c2cf80` 4 inputs, at the pod load). NVIDIA tolerates it; the Radeon iGPU
faulted: the next `vkQueueBindSparse` returned ErrorUnknown (0x17) or the next submit lost the device (0x18).
Evidence: every crash log has those two shaders' first empty-input draws a few lines before it; the binds at the
failure are ordinary (64 KiB blocks, valid slabs, no double binds; same result with the bind done early as beta4 does,
and with the arena in system memory via `BB_ARENA_LIMIT_MB=32`, so neither bind timing nor heap placement); heap 0
(256 MiB device-local) is over budget (~358 MiB) in support beta4 as well, which runs fine.

**Fix:** `vk_pipeline_cache.cpp` `RefreshGraphicsStages`: only the `SwStage::Vertex` stage's fetch data is kept.
Also: `spirv_emit_context.cpp` geometry split no longer lists `gl_InvocationID` in the entry point interface twice
(`VkShaderModuleCreateInfo-pCode-08737`; DefineVariable already adds it; the same duplicate is in LBPPC-support, not
the crash cause, support runs with it). Kept as diagnostics: on a failed bind the binds, slabs, per-heap budgets and
(with `BB_VMA_DUMP`) the allocator statistics are printed (`buffer_cache.cpp`); `vk_rasterizer.cpp` logs once per
pipeline "vertex shader ... has a fetch shader but no vertex inputs" (silent after the fix).

**Numbers** (podmovie route, fresh caches on the iGPU; pod step reads "not reached" only by the picture distance 10.7,
the known merge picture difference): I1g before: 6 of 6 runs ended at 31-37 s. After: 4 runs (m-r2-i1g-a/b with a
re-parse stopgap since removed, c with the root fix, d = final build) 263 s each, no exit, 17.0-17.5 FPS (beta4
15.7), p99 62-63 ms. 4090 R1a (warm cache copy): FPS 30.0, pacing stddev 1.95 ms,
p99 37.9 ms (M-R1: 1.81 / 37.9). 4090 validation pod + movie: 07939 0 (was 20), only `RuntimeSpirv-OpEntryPoint-08743`
4 left (tessellation control reads Location 1 the vertex stage does not write; the iGPU shows it on beta4 too).
Logs: out/runs/m-r2-*.log, batches r2a-r2i.

**Open:** pipeline cache entries written by earlier merge builds may hold geometry modules with the doubled interface
(fresh caches were used here); 08743 is shared with beta4 (separate look).

## M-R3 (2026-11-26): the merge re-based on 0.1.6-beta4 (`399ff60`), worktree LBPPC-merge-b4

Worktree `LBPPC-merge-b4`, branch `merge-lbp3pc-b4` from `399ff60` (60 commits after `5d76962`). Source: the
LBPPC-merge working tree as it stood after M-R2 (fresh `git diff --binary HEAD`, so the M-R2 fixes are in; the
11-25 safety patch predates them) applied with `git apply --3way`, plus its 94 untracked files
(`gpu_fault_report.txt` at its root left out: a fault report, kept in out/runs there). Submodule contents copied
from LBPPC-support without git metadata (same commits). LBPPC-merge and LBPPC-support were only read.

**Conflicts (10 files with markers; 169 others merged clean) and choices.** "b4" = beta 4, "merge" = the merge tree.

| File | Choice |
|---|---|
| `amdgpu/liverpool.cpp` | both: b4's `lbppc_drawpos.h` include + `LbppcDrawPos::FlipB()`, then their `rasterizer.OnGuestFlip()` (sgdc3 6f4b3cd); `lbp3_write_log.h` (forwards to bbport_write_log) |
| `cache_storage.cpp` | b4: `WriteBlob` / `WriteFileAtomic` / `Submit`, writer lock, `SavePair` order. Their rename-into-place `WriteVector` is the same fix, b4's also refuses non-writers and pairs code with metadata. Their `ListBlobs`, `ConcurrentReads`, `ForEachBlob(stop)` (merged clean) kept |
| `vk_camera_motion.h/.cpp` | both: b4's `normalized` parameter (DLSS FG vectors in screen fractions, mode bit 2) on our camera path; their scene-profile path (`vp_mode`, only with `LBPPC_LBP_CAMERA=0`) unchanged, it writes pixels (noted in the code) |
| `vk_rasterizer.cpp` (6 regions) | both everywhere: b4's #43 diagnostics (`LBPPC_VOLUME_READERS`, `LBPPC_BUFFER_RANGE`, `LBPPC_VOLUME_DRAW_LOG/DUMP`, `LBPPC_PASS_LOG`, gas readback bindings) beside their `DREC_MARK`s, F80 fill HLE / F81 masked fill / F111 THUMBWAIT and `src_access` bindings. The gas sample is taken right before their `BindResources` (after the fill match); a failed bind ends both. Build fixes: the pass log's "ui" field dropped (their rasterizer has no `ui_pass`), the volume draw log prints the attribute's list index (their `VertexAttribute` has no `semantic`) |
| `texture_cache.cpp` | `<mutex>` include (theirs) |
| `src/probe.c` | b4's `LBPPC_WIND_ZERO_STORES` / `LBPPC_FLUID_A(_ZERO)` test switches kept in `guards_install`; `anim_step_install` stays removed (X1, E10) |
| `launcher/lang/strings.json` | both (b4's Google Drive split-zip text, then the 12 save-backup texts) |
| `tests/test_pad.c` | both (b4's #71 stick test, then local player 2) |
| `tests/test_probe_stubs.c` | merge's comment (same stubs) |
| `tests/test_gpu_runtime_stubs.cpp` (merged clean, did not build) | both sides added `lbppc_watch_set` / `lbppc_read_trap_set`: one copy kept |

Checked by hand among the clean merges: M-R1/M-R2 fixes all present (`DeferOperation(std::move(erase))`,
`uniformAndStorageBuffer16BitAccess`, vertex-stage-only fetch data, single `gl_InvocationID`); b4's flip timing
(`LBPPC_FLIP_NOW`, on), present timing, `LbppcDrawPos` hooks (liverpool, buffer cache, video_out, presenter,
swapchain) and #91 sign-in fallback are in.

**Shader cache.** The merge kept LBPPC's pipeline cache subsystem (G1 item 3), so b4's integrity work (BLPSPVH1
code-hash trailer, `ChoosePermIndex` collision fix, `SavePair` order, writer lock, cache_pairing / cache_integrity)
applies unchanged; nothing of their binary cache is wired. Versions bumped to ShaderBinary 22, ShaderMeta 11,
PipelineKey 9 (above G1's 21 / 10 / 8 and 0.1.6's), so every cache of the beta-2-based merge builds (doubled
`gl_InvocationID`, empty vertex fetch data) and of 0.1.6 is rebuilt once. Shader build of this tree:
`33e771ef525914a7` (beta 4: `30c2a41118fe66a7`), which clears an old cache folder on its own too. Warm start:
"649 of 649 pipelines preloaded", no refused pairs.

**Build and tests.** `out/` build (clang, RelWithDebInfo, ninja -j4): game rc 0, 0 errors. C++ tests 37 of 40 pass;
failing: fg401-bridge-test, fg401-stress-test, shared-graphics-overlay-test ("FSR 4.1 Settings"), all known and
unrelated. fsr-driver-test passes (fixtures given). mp3, videodec, env-compat tests pass. Python tests 7 of 8 pass;
test_launcher_input.py "mouse settings survive writing and reading" fails (known). Tests run from PowerShell with a
real TEMP (`& exe *> log` there reports exit 0 for failing exes: use Start-Process exit codes).

**Launches** (batch `out/runs/m3a.batch`, tools `out/tools/` = M-R1's with paths to this tree, lsum.py also prints
the latency median; each run after 5 min idle, no LBPPC process; RTX 4090 unless said; 1080p 30 fps; numbers only).
Beta 4 numbers are M-R1's s-* runs of 2026-11-25 (same route, same PC; support tree not launched again, it is
read-only).

| Run | Merge on b4 (M-R3) | M-R1 merge (on beta 2) | Beta 4 |
|---|---|---|---|
| R1a podmovie, warm (m3-r1a, m3-r1a2) | p99 36.1 / 35.7 ms; pacing stddev 0.81 / 0.80 ms; latency median 13.1 / 11.2 ms; FPS 30.0 | p99 37.9; stddev 1.8-2.0; latency 14.3 (15-19 by the tail lines) | p99 35.1-35.3; stddev 0.9-1.0; latency 10.1-10.6 |
| R1c podmovie, cold cache (m3-r1c) | p99 36.6, stddev 1.10, latency 12.5; slow frames 57; seconds with skipped draws 8 | 101 slow frames; 22 s skipped | 55 slow frames; 8 s skipped |
| manor (m3-r1a-mn) | p99 35.6, stddev 0.95, latency 15.1; map-manor distance 31.4 | p99 37.9, stddev 1.99, latency 17.3; 31.4 | p99 35.3, stddev 0.80, latency 11.0; 23.6 |
| picture, pod / map (movie) | 9.8-9.9 / 19.0 | 10 / 19 | 0.5-1.1 / 1.8-1.9 |
| validation 1.4.363 (m3-val) | only `RuntimeSpirv-OpEntryPoint-08743` x4 (+ the settings notice); 07939 / 06332 / 08740 / 08737 0 | 08743 x4 after M-R2 | 08743 on the iGPU too |
| Radeon iGPU `BB_GPU_ID=1`, podmovie, fresh cache (m3-i1g) | 263 s, no exit, no device loss; FPS 17.1; p99 61.8; stddev 0.42; latency 117 ms; "textures in shared system memory" + "Object motion: off" lines; pod step "not reached" only by the picture distance 10.7 (MATCH=0, as M-R2) | M-R2: 263 s, 17.0-17.5 FPS, p99 62-63 | 15.7 FPS, p99 67.4 (118 s run) |
| A2 arm 2 `LBPPC_FILL_MATCH=1` (m3-a2fill) | FAIL as in M-R1: the map never opens (map-movie distance 48.2, the screen stays at the pod, jump 1.4-3.6); pod distance 6.5 with it (9.8 without); orange 1.6 % | same failure | - |

Every run: Image sync lines as beta 4 (6 / 5), VRAM budget line once, no Run out of space / PM4 dropped / device
lost / out-of-device-memory. Exit 1 = the driver's taskkill at the end of the route.

**Reading.** Re-basing fixed the pacing and most of the latency gap: M-R1's 37.9 ms p99 / 2.0 ms stddev came from
beta 2's flip handling; beta 4's `LBPPC_FLIP_NOW` brings the merge to beta 4's numbers (p99 within 1-2 %, stddev
equal). Latency is still about 1-3 ms above beta 4 (11-13 vs 10.1-10.6). The picture difference (pod ~10, map 19,
manor map 31 vs 24) is unchanged by the re-base: it is in the merged renderer, not in beta 2 vs beta 4. Open as
before: the picture difference (corners, bottom row, centre), fill match on the map route, 08743.

**Commits** (Ethan approved local commits on this branch on 2026-11-26; nothing pushed):

| Commit | Author | What |
|---|---|---|
| `da06a3f` | sethlikepie (+ Co-authored-by EmreO33) | vendored renderer: gpu/shadps4, sirit, gpu/CMakeLists.txt (G1, G1b); conflicted regions as the merge tree had them, M-R1/M-R2 fixes and the cache bump left out (does not build alone) |
| `ecf5ccd` | sethlikepie (+ EmreO33) | runtime, shim, scripts, launcher, tests, CI (M2, L2, L3, I1, G2, G4, S1, X1, P1) |
| `c2665b0` | ethan | docs/merge, tools/merge, README credits |
| `94e36cb` | ethan | conflict resolutions against beta 4 (the table above; texture_cache and test_probe_stubs needed no change: merge side) |
| `805dca4` | ethan | M-R1 / M-R2 fixes (the four above) |
| `6172bc7` | ethan | shader cache versions 22 / 11 / 9 (the tree builds and tests from here) |
| (this one) | ethan | these M-R3 notes |

Their identities: sethlikepie `<86757322+sethlikepie@users.noreply.github.com>` (author of their 07cc7e7);
Emre_exe = `EmreO33 <274893088+EmreO33@users.noreply.github.com>` (the Co-authored-by line of their own 07cc7e7).
Safety copy: `out/merge-b4-2026-11-26.patch` (`git diff --binary 399ff60 HEAD`).

## M-R4 (2026-11-26): why the merge's picture differed from beta 4, fixed

**Where (numbers only).** `LBPPC_TEX_DUMP_TRIGGER=all` at the pod, beta 4 twice (noise) and the merge once: every
sampled target agrees within noise (scene colour `0x10899c0000` etc.: small distance 0.84 merge vs 0.66 noise,
same means), while the shown frame differs (13.1, merge = 0.6 x beta 4 + 21 per channel, corners / bottom row /
centre). So the scene was right and the difference came from a late pass reading a target that was missing a
write in that frame.

**Cause.** Their texture cache defers the refresh of a render target written this frame to the next frame
(`defer_rt_refresh`, `LBP3_DEFER_RT_REFRESH`, their default on; meant for CPU re-uploads, it also covers GpuDirty).
Beta 4 has no such deferral. Our `BufferWriteImageSync` (the default with `LBPPC_FILL_MATCH` off) brings a shader's
buffer write over an image in by marking the image to reload: deferred, the scene target's alpha-only surface
fill (cs `5c5e1be6`, mask `0xff000000`) reached it a frame late. Their own fill path works around the same thing
(F81 masked fill applied to the image), which is why `LBPPC_FILL_MATCH=1` fixed the picture and
`LBPPC_FILL_MATCH=1 LBP3_FILL_MASKED=0` did not (pod never under 2, 10.7). `LBP3_DEFER_RT_REFRESH=0` alone fixes
it too.

**"FILL_MATCH=1 never opens the map" (M-R1, M-R3) was the route, not the build.** With `MATCH=12` the pod step
was taken while a dialog was still up in the centre of the pod (distance 6.5, centre grid 32/41) and no cross
was sent to close it, so the map key presses went to the dialog. Beta 4 does exactly the same with `MATCH=12`
(m4-pm-s: pod 6.5, map-movie 48.2). With `MATCH=2` (possible now that the merge reaches 0.6) every arm opens the
map.

**Fix (defaults; the switches stay):** `LBPPC_FILL_MATCH` on (`=0` off; texture_cache.h `TheirFillMatch`) and
`LBP3_DEFER_RT_REFRESH` off (`=1` on; shim emulator_settings.h). Both measured, alone and together;
BufferWriteImageSync still runs on every buffer write (fills included, so PLAN row 15's "never both on one write"
is not enforced: measured as beta 4 with both).

| podmovie, `MATCH=2`, RTX 4090 (out/runs) | pod | map-movie | p99 ms | stddev ms | latency ms | reload MB / 30 s |
|---|---|---|---|---|---|---|
| beta 4 (m4-s) | 0.6 | 1.7 | 35.0 | 0.92 | 8.7 | 92,670 |
| merge before (M-R3, `MATCH=12`) | 9.8 | 19.0 | 35.7-36.1 | 0.80-0.81 | 11.2-13.1 | 92,660 |
| `FILL_MATCH=1` (m4-fm, m4-a3) | 0.6 | 1.9 / 1.8 | 36.2 / 35.5 | 1.06 / 1.23 | 10.9 / 11.1 | 14,337 |
| `DEFER_RT_REFRESH=0` (m4-ndr, m4-b2) | 0.6 | 1.9 / 1.7 | 35.0 / 35.9 | 0.81 / 0.82 | 12.0 / 10.8 | 92,660 |
| both by env (m4-ab1, m4-ab2) | 0.6 | 2.0 / 1.9 | 35.9 / 35.6 | 1.00 / 0.97 | 10.4 / 10.3 | 14,345 |
| **new build, no env (m4v-r1a, m4v-r1a2)** | 0.4-0.6 | 1.9 / 1.9 | 35.9 / 35.9 | 1.10 / 1.03 | 10.3 / 10.6 | 14,345 |

- Manor map: beta 4 23.6; `FILL_MATCH=1` 23.6, both 23.5, new build 23.6 (m4v-mn: p99 35.9, stddev 1.11,
  latency 15.0; M-R3 35.6 / 0.95 / 15.1).
- A2 flare movie (`a2.plan`, `MATCH=2`): `FILL_MATCH=1` orange / black / jump series frame by frame as beta 4
  (4.45 % vs 4.27 % at the one orange frame, 0.00-0.08 % elsewhere).
- Validation 1.4.363 (m4v-val): `RuntimeSpirv-OpEntryPoint-08743` x4 only, as M-R3; map 1.8.
- Radeon iGPU `BB_GPU_ID=1`, podmovie + 110 s (4 min, same route, warm caches): new build 241 s, no exit / device
  loss, map 1.3, FPS 14.1, p99 105.5, latency 144; same build `LBPPC_FILL_MATCH=0` 11.3 / 113.1 / 192; beta 4
  (m4-i1gs) 11.7 / 122.8 / 186. (M-R3's 17 FPS was the pod only: its route never left the pod.)
- Pacing: p99 within 2-3 % of beta 4 (35.9 vs 35.0); stddev 1.0-1.1 vs 0.9 (the fill path adds ~0.2 ms;
  `DEFER=0` alone 0.8). Reload bytes 6x lower; the iGPU gains 20-25 % FPS from the fill path.
- Build: game rc 0, 0 errors; C++ tests 37 of 40 (fg401-bridge, fg401-stress, shared-graphics-overlay: known);
  Python 7 of 8 (test_launcher_input mouse: known).

Tools: `out/tools/mdrive.py` got `texdump [addresses]` (writes the `LBPPC_TEX_DUMP_TRIGGER` file; dumps kept in
`<run>/tex` for numbers) and `keepshot <label>` (one shown frame kept there); compare scripts were in the session
scratchpad. All dumps deleted after the numbers were taken. Route note: use `MATCH=2` from now on.

**Open:** whether to keep their deferred refresh for CPU writes only (a narrower rule than off; beta 4 never had
it); PLAN row 15's "never both" (BufferWriteImageSync skipped for fills their path applies) as a later saving;
08743 (shared with beta 4).

## Left (G1 is NOT ready for R1)

- (done in G1b) Decide and restore the base fixes of item 13.
- Their features kept inert in G1 (their versions wait for G3 / S2 / A4): upscaler hooks (F51, F61, F108,
  F109), MIN/MAX blend square pass, F111 thumbnail wait in the pipeline cache, timed flips, VRS, XeSS.
- WSL / Linux build not run (memory ~6.8 GB free, under the 6 GB floor once a WSL build runs).
- No synthetic-frame validation test in this tree (it lives in LBPPC-render).
- object-motion-cache-test and shared-graphics-overlay-test do not link (lbppc_watch_set, same externs at
  HEAD: probably not new); fsr-driver-test needs its fixture arguments.

## M-R5 (2026-11-26): status of every PLAN step and launch, then the remaining steps

Worker M-R5, branch `merge-lbp3pc-b4` from `3faef96`. Ethan: "bring EVERYTHING over". Local commits only.
`tools/merge/build_g1b.sh` / `build_win.sh` now `cd` to their own repository (they pointed at LBPPC-merge).

### Status at the start (evidence = these notes, STEPS-NOTES.md, the tree)

| Step | State | Evidence / what is missing |
|---|---|---|
| M0 | done | `c2665b0`: PLAN, README credits (sethlikepie, Emre_exe co-owners), licence notes |
| M1 | done | `tools/merge/clash_check.py`, CLASH.md (one clash 0xb2aa, resolved in X1) |
| M2 | partly | alias layer (`src/runtime_env_compat.c`, `scripts/lbp3_compat.py`, env-compat test), ini import (`scripts/lbp3_ini_import.py` + test) done. `NAMES.tsv` + rename script not made: their names are kept through `gpu/lbp3gpu.h` (STEPS-NOTES G2) |
| L1 | partly | `packaging/scan_local_paths.py` in both package.sh (Windows, Linux). Their `tools/hostprof.py`, `tools/gen_import_names.py` not taken |
| L2 | done | save backups + restore page, test_save_backup 9 pass |
| L3 | done | MP3, Videodec (tests pass both platforms), hang sampler (H1 passed) |
| G0 | done | OURS-GPU.md, ticked |
| G1 | done | G1, G1b, M-R1 to M-R4; R1 numbers as beta 4 after M-R4 |
| G2 | partly | API union, settings keep unknown keys, lbp3.ini import. Not: frame-rate limiter (-> S2), perf stats, display modes, menu (the deferred block) |
| G3 | partly | FSR patch review (nothing to take), Reflex review (ours kept), DLSS model (`dlss_model`). Not: XeSS bridge (MSVC + Intel SDK), DLSS file chooser (I2), their FG / scene-profile path kept inert |
| G4 | partly | our carrier + their literal rescale behind `LBPPC_SHADER_SCALE=theirs`, 6 extra sites behind `LBPPC_RENDER_RES_EXTRA=1`. Not: their F108 output modes |
| G5 | not done | waits for A1 to A7 |
| I1 | done in code | `LBPPC_LOCAL_PLAYERS` 2-4, light bar; pad tests pass (WSL). L1p not run |
| I2 | not done | |
| X1 | done in code | 0xb2aa ours removed, their hooks behind `LBPPC_FREECAM=1`; A8 partial (hooks on, camera cannot be turned on without the menu) |
| X2 | not done | trophies, Discord presence in the game |
| P1 | partly | `.github/workflows/windows-ci.yml` written; its commands never run locally |
| S1 | done | mode 0 default, S1z / S1o pass, check_60fps_sites 15 PASS |
| S2 | not done | flip plumbing, limiter |
| S3 | not done | |

| Launch | State | Evidence |
|---|---|---|
| R1 | done (scripted part) | M-R3/M-R4: p99 35.9 vs 35.0, picture 0.4-0.6 / 1.9; community levels and Create not reachable offline |
| R2, R3 | not run | menu block missing / after S3 |
| A1 | not run | their readback mode lives in their shim |
| A2 | done | M-R4: fill match on = beta 4 flare series; default on |
| A3 | numbers only | arm 2 no exit; lights = Ethan's eyes (FNAF level) |
| A4 | not run | their pipeline subsystem not wired (ours kept) |
| A5 | numbers only | no exit, sizes applied; stripes / SMAA = Ethan's eyes |
| A6, A7 | not run | their FSR 3 FG / scene profile kept inert in G1 |
| A8 | partly | hooks install; rest needs the menu, then co-op (Ethan) |
| A9, A10 | not run | DualSense tilt; latency per low-latency path |
| F1 | partly | 30 sim steps/s, no fault, 0 extra frames (no S2 limiter) |
| F2 | not run | two PCs (Ethan) |
| F3 to F6 | not run | after S2 / S3 |
| V4, H1, I1g | done | M-R1, M-R2, M-R3/M-R4 |
| V4r, L1p | not run | no 4 GB card; two controllers |

### M-R5 progress log (newest last)

- Order taken: S2 (with G2's frame-rate limiter, which only means something with S2) first, then X2, then the menu block,
  I2, P1, G5. Reason: S2/S3 are the steps with launches this PC can judge; the menu needs R2.
- **S2 (code, uncommitted at this line):** `lbppc.ini frame_rate_limit` (BbSettings, default 30 = off; saved only when
  the menu changes it; `LBPPC_FRAME_RATE_LIMIT` session override), `BbSettings::FrameRateLimit()` (30 when started at
  30 or frame generation is on), their `lbp3_frame_rate.cpp` (status, display refresh, FR pacing lines) and
  `lbp3_menu_options.*` (verbatim), their flip plumbing in `videoout/driver.cpp` + `video_out.cpp` (discarded flips ->
  `FlipDone`, present kind per frame, F94 timed flips with the frame watcher and `Lbp3RateTake`), `Presenter::WaitRendered`,
  `lbp3_api_union.cpp` 60fps/flip functions real. `scripts/frame_rate_env.py` (run.py): limit != 30 -> `LBPPC_60FPS=23`,
  `BB_VBLANK_HZ=60`, `BB_FPS_LIMIT=0` (their pacing; LBPPC's 480 Hz vblank + 30 FPS limit would hold every second flip);
  online -> limit 30 (S3 rule, F2 pending). `tests/test_frame_rate_env.py` 6 pass. Game builds, 0 errors / warnings.
  Extra 'E' flips do not count as game frames for the touchpad mouse / overlay.
- **X2 (code):** `src/runtime_trophies.c` (their trophy part of runtime_services.c, verbatim + lbppc: own file, resolved
  before the services table, also logs `<user>/trophies.log` for the launcher page and reads it back as unlocked, on
  unless `LBPPC_TROPHIES=0`, no WAV), `src/trophy_info.h`, `scripts/trophies.py` (+ `LBPPC_TROPHY_KEY`), run.py unpacks
  the set into out/trophy. Our stubs removed from runtime_services.c / runtime_extra.c. `tests/test_trophies.c` passes
  (Windows clang). `src/runtime_discord.c` theirs with LBPPC's app ID / asset, off unless `LBPPC_DISCORD_IN_GAME=1`
  (launcher's presence then stays quiet); place read in every mode through `place_g` (image checked, reads only);
  "Place:" log line per change always. Not launched with Discord (nothing posted).
- **S2 launches** (docs/merge/RESULTS.md has the table): R1 after S2 x3 as M-R4 (p99 35.8-36.5, stddev 1.04-1.35,
  latency 10.5-10.8); F1 at 60 / 120 / match display / unlimited: 59.8 / 99 / 85 / 118 FPS, sim 30 steps/s, no fault;
  F4 (start-up only): FG on + limit 60 -> 30 + FG (FG wins), no crash. Live FG switching (the 0.1.6 crash case) needs
  the menu: not run. F5 (Radeon, forced DXGI / GDI fallback) and F3 (Radeon / iGPU) not run yet.
- **Volume download check (open since M-R1): closed.** The merge's CPU-read downloads go through their batched
  `RecordImageDownload` path, which had no `LBPPC_DISPATCH_LOG` line; added (`(batched)` in the line). m5-r1b: 22 volume
  download lines, the first `0x10536f5b00 bytes 131072 zero 32768 means 255.0 255.0 255.0 0.0 pitch 64`, the same
  bytes as beta 4's first (s-r1a). The wind volume reaches guest memory.
- **Latency gap (1.5-2 ms above beta 4): located, not fixed.** All of it is the GPU command thread: per-frame latency
  parts (median) beta 4 m4-s game 2.7 / GPU thread 5.9 ms; merge m4v/m5 2.7-2.8 / 8.0-8.3 ms. Frame stats: 4.03 us per
  draw on beta 4, 7.3-7.65 us on the merge, same ~740 draws a frame (+2.4 ms a frame). Their rasterizer's draw path
  costs twice ours per draw; which part needs a host-frame profile of the GPU thread (`LBPPC_SAMPLE` with
  `LBPPC_SAMPLE_HOST=1`, or their `LBP3_PROFILE`), next step.
- I2 (part): `scripts/lbp3_import.py` + launcher save list entry "Import from LittleBigPlanet 3 PC..." (their saves after
  a backup of ours, lbp3.ini keys we lack, trophy unlocks we lack; never caches, online_id, keys);
  `tests/test_lbp3_import.py` 4 pass. lbp3_ini_import also skips online_id and their old lbp3_60fps keys. Launcher:
  frame generation list has "Drawn by the game, 60 / 120 FPS / display rate (beta, offline)" (lbppc.ini frame_gen=off +
  frame_rate_limit; S3's launcher half). 8 new launcher texts in strings.json, English until translated (as L2's 12).
- G3: their XeSS bridge source vendored (`gpu/xess_bridge`, `scripts/build_xess_bridge.ps1`, not built: no MSVC or
  XeSS SDK on this PC). L1: their `tools/hostprof.py`, `tools/gen_import_names.py` in (hostprof needs their host
  profiler part of runtime_sampler.c, which L3 left out).

### The menu block (G2 menu / perf stats / display, and what waits on it): plan for the next worker

Not started in M-R5 (size: their `lbp3_overlay.cpp` 3,404 lines, 13 modules, 89 settings fields, driven by their
presenter). What needs it: R2, the in-game half of S3 (Frame rate limit row), live FG switching (F4's 0.1.6 crash
case), free camera / teleport / Create mouse switches (A8), the trophy notice, the save-list chooser, the F12 report.
Order that builds at each step:
1. Settings union: their `Lbp3Settings::Values` fields BbSettings lacks, as BbSettings fields with LBPPC defaults
   (display_mode / monitor / window sizes from the launcher's resolution and display, vsync from the present mode,
   reflex / anti_lag from BB_LOW_LATENCY, players / gyro from runtime_pad, mouse_create* false, lbp3_60fps derived
   from frame_rate_limit, render_scale 1x, upscale_output "auto", overlay_* their defaults, discord / trophies as X2);
   their helper functions (FrameRateLimit exists; SetFrameRateLimit: sets the limit, clears frame_gen, as their rule).
2. Leaf modules verbatim or nearly: `lbp3_ui_style`, `lbp3_version` (LBPPC_VERSION), `lbp3_perf_stats` (our counters
   added), `lbp3_upscaler_support` (on BbSettings' problems), `lbp3_display` + `lbp3_window_fit` (window.cpp hooks),
   `lbp3_freecam`, `lbp3_teleport`, `lbp3_mouse`, `lbp3_png`, `lbp3_bug_report` (our builder / privacy rules behind
   it: F12 hands off to the launcher's report), fonts from `gpu/third_party/fonts`. Inert stand-ins stay for record and
   drawdiff.
3. Their overlay compiled beside ours, chosen by `LBPPC_MENU=theirs` (ours default until R2): Init / HandleEvent /
   Render / Visible / CapturesInput mapped to the places BbOverlay is called (vk_presenter.cpp NotePresent site,
   window.cpp event loop, bbgpu_overlay_captures_input). Then the api-union functions the menu feeds (freecam_poll,
   teleport_take, mouse_poll, choice_begin/poll, trophy_notice, player_pad, button_maps) become real.
4. Ours ported into it: frame generation list (FSR 3 / DLSS / 4.0.1 / 4.0.2, multiplier), FSR 4.1.x backend dialog,
   invitations, VRAM warning, our perf counters, the frame-gen-vs-60-fps rule (one clears the other).
5. R2 launch (every page; FG switched live at limit 30 and 60), then the launcher Debug-page keys (I2 rest).
- **F3 / F5 (Radeon iGPU, `BB_GPU_ID=1`):** no device loss, no 0x17 with limit 60, with DXGI forced (limit 60) and GDI
  forced (unlimited): F5 stability passes. But the iGPU cannot hold 30 here, and with extra frames on the game itself
  slows: 11.8 / 5.0 (DXGI) / 10.1 sim steps a second against ~14 in 30 fps mode; their status stays "Active" / "Held
  back by this PC" (their single-present fallback did not engage). A slow-PC rule is needed before 60 fps is a
  default (E8). Numbers in RESULTS.md.
- **F6 (start only, US copy):** online session (local dead server, `LBPPC_60FPS_ONLINE=1`), exact math on (3373 sites):
  the 60 fps install lines are the same 60 (numbers aside) as the offline run, none "unavailable", "differ" or
  "failed": their byte checks pass on the exact-math image. EU copy not on this PC: not run.
- **S3 online guard:** limit 60 + shadNet sign-in -> "Frame rate: limit 60 kept at 30 online", nothing installed.

### M-R5 status at the end (2026-11-27)

| Step | State now |
|---|---|
| M0, M1, G0, G1, L2, L3, S1 | done (before M-R5) |
| M2 | partly, as before (no NAMES.tsv / rename script: their names stay through gpu/lbp3gpu.h) |
| L1 | done: scan in both package scripts, their hostprof.py / gen_import_names.py in |
| G2 | partly: settings (frame_rate_limit, bloom, async_shaders), limiter (S2). Menu / perf stats / display: NOT done (plan above) |
| G3 | partly: XeSS bridge source in, not built (no MSVC / XeSS SDK; renderer side waits); DLSS model done; DLSS file chooser not taken (LBPPC ships the DLSS files: import_dlss.py); FSR / Reflex reviews done |
| G4 | partly, as before (F108 output modes wait for A5's eyes) |
| G5 | done for now: no default moved beyond M-R4's two (fill match on, deferred refresh off); every other A/B is open (RESULTS.md) |
| I1 | done in code; L1p needs two controllers |
| I2 | partly: import from their install, frame rate in the launcher's list, texts; launcher Debug-page keys for the menu's settings wait for the menu |
| X1 | done in code; A8 needs the menu (switches) and co-op |
| X2 | done: trophies (on, launcher log kept), Discord status in the game (off by default, checked by "Place:" lines only) |
| P1 | done locally (workflow commands pass); never pushed |
| S2 | done: F1 (60 / 120 / match / unlimited), F4 (start-up only), F5 (Radeon DXGI / GDI) pass; live FG switching needs the menu |
| S3 | partly: launcher choice, online 30, F6 (US) pass; the menu's row waits for the menu; F2 (two PCs) and the default (E8) are Ethan's |
| R3 | not run (after the menu: R2 is part of it) |

Open findings: 60 fps latency (~60 ms vs 10.5 at 30, frames queue on 60 Hz vblanks; a low-latency limit at the target
gives 48 ms at 60 but worse pacing: no default change); 60 fps slows the game on a PC that cannot hold 30 (iGPU 11.8 vs
~14 steps/s; their fallback does not engage); the 30 fps latency gap is the GPU thread's per-draw cost (4.0 -> 7.3-7.7 us
a draw, +2.4 ms a frame; needs their host profiler or another profile to name the part); 08743 x4 (shared with beta 4).

## M-R6 (2026-11-27): the menu block

Worker M-R6, branch `merge-lbp3pc-b4`. Local commits only.

**Decision (for Ethan): their menu content was ported into OURS, not ours into theirs.** Their `lbp3_overlay.cpp`
(3,404 lines) is driven by their presenter, display, record, bug-report and perf-stats modules and 89 settings fields,
most of them for features LBPPC does not have (their render-scale / readback / engine-fps patches, their FSR 1 path,
video recording). Our menu already has every LBPPC feature (FSR 4.1.x dialog, FG 4.0.1 / 4.0.2, DLSS FG multiplier,
latency, counters, invitations, VRAM warning), so it is the base: their rows with a working feature here were added as
pages. Their overlay file itself is not in the tree; if Ethan wants their look (ui_style) or their remaining tabs
(Recording, About, Trophies list, button mapping, players) that is a separate step.

Progress log (newest last):
- `2d0befe` (theirs): lbp3_freecam / lbp3_teleport / lbp3_mouse verbatim (record_toggle left out).
- `22fe656` (ours): settings union (mouse_create x4, trophies, menu_tab; SetFrameRateLimit, Apply, FrameRateOnline,
  FrameRateNeedsRestart), menu pages Picture / Frame rate / Display / Camera / Controls / Counter, menu file
  `LBPPC_MENU_FILE` (their commands; `tab=<page>`), live display mode + windowed size (window.cpp, not saved: the
  launcher's Display chooses the start), `settings-union-test`. Build 0 errors, 0 warnings in touched files; C++ tests
  38 of 41 (known three); Python scripts 9 of 10 (known test_launcher_input mouse).
- Their test_graphics_settings.cpp / test_perf_overlay.cpp: not taken as such. They test their Lbp3Settings
  implementation (render_scale, readbacks, engine_fps, fps_limit, their overlay_* perf layout), which the merged tree
  does not have; their Lbp3Options asserts are in settings-union-test.
- R2 (m6-r2a, m6-r2b; RESULTS.md M-R6): every page, each FG type and upscaler switched live in the movie level, output
  resolution, display mode (borderless / exclusive / windowed + size) live, settings saved: no exit, no fault. Sign-in /
  invitation part not run. FINDING (open, their 60 fps path): back to "60 fixed" after single-present passes (FG on or
  limit 30), extra frames stay off (50 ms passes -> their fallback loops); variable rate recovers; start at 60 fine.
- `out/tools/mdrive.py` (not in git): plan op `menu <cmd> ...` writes runs/<name>.menu (LBPPC_MENU_FILE).
- Slow-PC rule proposal (S3 / E8; uncommitted at this line): `LBPPC_60FPS_SLOW_PC=1`, runtime_lbp3_60fps.c reports
  each 5 s window (`lbp3gpu_60fps_window`: synced steps/s, shown extras/s), lbp3_frame_rate.cpp: 3 windows in a row
  under 25 steps/s with >= 5 extras/s -> `slow_pc_30`, FrameRateLimit() 30 for the session. Off by default.
- `aba5999`: slow-PC proposal committed (off). m6-slow / m6-slow2 (iGPU): fires at 15 s, lifts the worst stretch
  (4 -> 8.5 steps/s), but a 60 session stays slower than a 30 one: E8 needs a start-up decision (RESULTS.md).
- R1 after M-R6 (m6-r1): p99 36.2 ms, latency 10.6 ms, FPS 30.0: holds.
- m6-r2c: the 60-fixed "no return" is their adaptive fallback in that level (also without frame generation, and
  once before any switch), not the menu.

### M-R6 status at the end (2026-11-27)

| Item | State |
|---|---|
| Menu block | done as ours-with-their-rows (decision above): pages, frame rate row (S3 menu half: offline only, default 30), live display mode, Camera page, Create mouse switches (A8, default off; judging Ethan's), trophies switch, bloom |
| Settings union | done for keys with a feature; their other keys kept by the unknown-key rule |
| R2 | done except sign-in / invitation (not run: no real-server sign-in); FG / upscaler / display switching live: no crash |
| Slow-PC rule | proposal behind `LBPPC_60FPS_SLOW_PC=1`, measured; not default; start-up rule proposed |
| Not taken | their overlay file and look (ui_style), Recording / About / Trophies-list / button-mapping / players tabs, perf_stats layout, display monitor / exclusive-mode list, their test_graphics_settings / test_perf_overlay as such, launcher Debug-page keys (I2 rest) |
| Open | 60 fixed + their adaptive fallback after a live return (RESULTS m6-r2b/r2c); 30 fps latency gap (M-R5) |

## M-R7 (2026-11-27): the rest of their menu, the stuck 60 fps fallback, the slow-PC start-up rule

Worker M-R7, branch `merge-lbp3pc-b4`. Local commits only. Our menu stays the base (every LBPPC row kept).

Progress log (newest last):
- Step 1 (code): pages Players, Trophies, Recording, About after ours (`menu_tab` 6..9; menu file `tab=players` etc.);
  Button mapping on the Controls page, on LBPPC's input.ini (PLAN row 29: ours; `gpu/shim/bbport_input_map.*`, their
  capture + swap rule, writes input.ini and reloads it as F8; `input-map-test` checks it with the runtime's parser);
  their trophy corner notice (`lbp3gpu_trophy_notice` real) and trophy list with pictures (`lbp3_png` verbatim);
  their video recording module (`lbp3_record*.cpp` verbatim + lbppc edits: `<user>/videos`, `LBPPC_` file names,
  record_* keys in lbppc.ini via `BbSettings::RegisterKeys`, off unless `recording=1`; F9; `vk_record.cpp` in,
  `record_nv12.comp` built; game frames only, generated frames are not recorded; input log fed by our runtime_pad.c,
  their bug-report input log left out); counter toggles `show_upscaling`, `show_ram_total` (their perf overlay items
  we lacked; default off). Runtime -> menu functions through `lbp3gpu_set_runtime` (probe.c), so renderer tests link.
- Step 2: first idea (a deep flip queue: latency read 300 ms) was WRONG: `LBPPC_FLIP_TRACE=1` (new diagnostic in
  videoout/driver.cpp: every flip queued / taken with vblank count, rate, kind) shows 1 flip between the guest and
  VideoOut (the latency line's 300 ms is a marker artefact). m7-r2n (started at 60, NO live switch, current build):
  133-142 of 150 passes single from the heavy part of the movie level to the end, GPU thread idle 50 % there: the
  "stuck after a live return" is not about live switching (M-R6's "a session started at 60 is fine" compared an older
  build/run). Cause (trace): sceVideoOutSetFlipRate is port-wide and the vblank loop read it when a flip REACHED it;
  the GPU thread is 10-16 ms behind, so a 2-present pass's real flip was shown with the next (single) pass's rate 1:
  held for the even vblank, pass 50-66 ms, counted late, next pass single again, forever. Fix: the rate is latched
  per flip when the guest asks for it (Request::lbp3_rate, `LBPPC_FLIP_RATE_LATCH=1`). m7-r2l (same route, latch
  on): real flips now go at rate 0 as meant, but the passes stay single (128-145 of 150 per window from the heavy
  part on): every frame still reaches VideoOut 15-19 ms after the flip before it (mean 15.6 ms for single frames,
  17.7 / 18.8 for extra / real), and the guest waits for the previous flip before the next (depth 1), so one frame
  per 60 Hz vblank does not fit there. NOT FIXED: in that scene their fallback is right for this build; the latch is
  kept OFF by default (not proven). Next: why this build's GPU thread needs ~16 ms per frame where M-R5's m5-f1-60
  did 60 there (GPU thread busy ~13 ms per frame) - a host profile of the GPU thread (M-R5's open latency gap).
- Step 3 (code): start-up rule `LBPPC_60FPS_SLOW_START=1` (off): the game writes `frame_rate_history.txt` next to
  lbppc.ini in a 60 session; `scripts/frame_rate_env.py` starts the next session at 30 when the last one on the same
  `BB_GPU_ID` stepped under 25/s over >= 30 s (`LBPPC_60FPS_SLOW_STARTED` -> menu note); choosing a frame rate in the
  menu removes the file. tests/test_frame_rate_env.py 8 pass.
- Commits: `e710e1f` (theirs: lbp3_record*, lbp3_png verbatim), `db6e7de` (ours: pages, button mapping, recording
  wiring, trophy notice, counter items, flip trace / latch (off), start-up rule game side), `c1181e4` (start-up rule
  in frame_rate_env.py, launcher Debug-page keys).
- m7-r2 / m7-r2b (r7 plan: every new page opened in the pod, `Menu: page players / trophies / recording / about /
  controls / counter` logged, no exit or fault; then the live 30/60/FG switches): route to the end (263-266 s).
- Step 4 (I2 rest): launcher Debug page has show_upscaling, show_ram_total, recording, mouse_create and the start-up
  rule's switch. New launcher texts, English until translated: "Start slow PCs at 30", its hint ("With a frame rate
  above 30: ..."), "Upscaler", "PC's total RAM", "Video recording (F9)", "Mouse in Create mode". Menu texts are
  English (the menu has no translation table except the FSR 4.1 dialog).
- C++ tests: 33 of 34 targets pass (fsr-driver-test is a harness needing fixture paths); first run showed
  shared-graphics-test failing on the new key name show_upscaler (its "upscaler=" substring check): renamed
  show_upscaling. srt-walker-test / taa-shader-test crash only when PowerShell redirects their output (pass run
  plainly). Python tests: 9 of 10 (known: test_launcher_input mouse).
- Step 3 measured (Radeon iGPU `BB_GPU_ID=1`, r7n route 240 s): m7-slow1 (60, rule on) wrote
  `frame_rate_history.txt` (42 windows, 8.95 steps/s); game steps per 5 s window 14-18.6 in the pod, 4.1-4.6 in the
  movie level's heavy end. m7-slow2 (lbppc.ini frame_rate_limit=60, no tester override, rule on): run.py "Frame rate:
  limit 60 started at 30: the last 60 fps session on this PC ran 8.9 game steps a second", the game's note line, no
  hooks; FPS (= steps at 30) median 11.3 against 9.45 presents (~4-5 steps) at 60; heavy end ~9 steps/s against ~4.1.
  The rule works as built; default (E8) is Ethan's. lbppc.ini restored after the run.
- Step 5 (m7-r2o, local dead server `BB_SHADNET_SERVER=127.0.0.1:9`, never a real server): "shadNet server ... is
  offline", "sign-in failed; the game goes on offline"; menu pages frame_rate / players / trophies / about opened in
  that session; no exit. Recording checked in the same run: recording=1, F9, 10 s, F9: "hevc_nvenc 3840x2160 60 fps",
  300 frames, 0 dropped, encoder 0.92 ms/frame; files (mp4 29.9 MB + input csv / markers / meta) in
  out/m-r3-user-merge/videos (git-ignored; never opened). NOT testable without a real server (listed for Ethan):
  receiving an invitation (BbInvite box, Cross / Circle answer), joining from it, the menu while a co-op session
  runs, the frame rate row's online lock with a signed-in session.
- Step 6 (`500c9c5`): WSL Ubuntu 24.04 gcc-14 build of the game: one gcc error (vk_runtime.cpp extent), FFmpeg missing
  from build.sh's game link (since L3), the package's run paths (refused by their local-path scan) - fixed. C tests:
  all pass except runtime-test (posix_mutexes assertion at test_runtime.c:157; runtime_mutex.c and the test are as in
  0.1.6-beta4, so not this merge: open). AppImage built, package checks pass, 0 local paths. The WSL copy is
  ~/lbppc-m7 (rsync of the worktree; its build.sh patch loop and CRLF ends were adjusted in the copy only).
- Step 7, R1 after M-R7 (podmovie, defaults, 30): m7-r1 p99 37.2 / latency 14.6 (first launch after the iGPU and WSL
  work), m7-r1b 36.3 / 11.3, m7-r1c 35.7 / 10.7; FPS 30.0 in all; no exit. Median of three: p99 36.3, latency 11.3.

### M-R7 status at the end (2026-11-27)

| Item | State |
|---|---|
| Their tabs as pages | done: Players, Trophies (list + pictures + notice), Recording (module in, off by default), About (co-owners), button mapping (on input.ini), counter items show_upscaling / show_ram_total (off) |
| Stuck 60 fps fallback | NOT fixed: cause found to be per-frame cost (GPU thread + guest > one 60 Hz vblank in the movie level's heavy part and its end) with a depth-1 flip pipeline; reproduced without any live switch (m7-r2n), so M-R6's "after a live return" framing was wrong. Flip-rate latch built (`LBPPC_FLIP_RATE_LATCH=1`, off), `LBPPC_FLIP_TRACE=1` diagnostic. Next: profile why this build's GPU thread needs ~16 ms per frame there where m5-f1-60 kept 60 |
| Slow-PC start-up rule | built (`LBPPC_60FPS_SLOW_START=1`, off), measured on the iGPU: works (8.9 steps/s -> next start at 30, ~2x steps in the heavy part). Default = E8, Ethan's |
| I2 rest | done: launcher Debug-page keys; 6 new texts English until translated |
| R2 sign-in / invitation | dead local server only: offline sign-in path and menu pages fine; invitation receive / join / co-op menu not testable without a real server |
| WSL / AppImage | done (runtime-test posix_mutexes open, older than the merge) |
| R1 | holds on 2 of 3 runs (36.3 / 11.3 and 35.7 / 10.7); the first 37.2 / 14.6 |
| Not brought over (theirs) | their overlay look (ui_style, fonts, icons), overlay corner / size / opacity / one-line layout options, their bug report (F12, zip) and its input log, the save-list chooser with pictures (lbp3gpu_choice_begin stays inert), drawdiff capture (F10), their per-player controller choice (player_pad "GUID|name", keyboard player choice) and pad_background / gyro sensitivity settings (our runtime_pad.c has its own assignment), their Discord on/off menu row (Discord in-game stays env-only), display monitor / exclusive-mode list, generated (FG) frames in recordings, their test_graphics_settings / test_perf_overlay as such |

## M-R8 (2026-11-27): the rest of theirs, the 60 fps cost

Worker M-R8, branch `merge-lbp3pc-b4` from `0f630f8`. Local commits only. Our menu stays the base.

Progress log (newest last):
- `5760ee5` (theirs, verbatim): lbp3_ui_style.*, lbp3_display.*, lbp3_drawdiff.cpp, fonts (Inter, Fredoka, Patrick Hand
  OFL; Tabler Icons MIT) with licences.
- Step 1 (ours, code; build 0 errors, no new warnings): items 1-10 of the M-R8 list.
  1 Look: Counter page "Menu look" = lbppc.ini `menu_style` 0 LBPPC (default) / 1 their dark / 2 their craft colours;
    live (UpdateStyle re-applies the style at the current scale; their Inter + Tabler font pushed for the frame; tab
    icons with `###key` ids). Their own page layout (sidebar, stickers) is not taken: our pages in their look.
  2 Counter: `overlay_corner` (1), `overlay_scale` (100), `overlay_opacity` (50), `overlay_layout` (their meaning:
    0 one line, 1 per item; default 1 = ours). One line leaves the graph out.
  3 F12 report: `gpu/shim/bbport_bug_report.*` (ours, after theirs): F12 only with `bug_report=1` (off: Steam's key),
    About page button always; ONE zip `<data>/out/reports/LBPPC-ingame-*.zip` (report.txt: version, place, frame
    stats, controllers; lbppc.ini with secret-looking keys "(left out)"; inputs.csv last 30 s); picture.png only with
    `report_picture=1` (off); launcher.json never read; no logs (launcher's Make a report adds them scrubbed); no
    upload. Input log fed by `lbp3_record_pad` when bug_report is on.
  4 Save list: runtime_services.c SaveDataDialog list (their code) when `save_chooser=1` / `LBPPC_SAVE_CHOOSER=1`
    (off: as before); overlay ChoiceBox (their look, keys: arrows / D-pad, Enter / Cross, Esc / Circle);
    runtime_extra.c GetResult asks `runtime_save_dialog_result` first. NOT launched yet (needs a save dialog in a run).
  5 F10: their drawdiff, only with `effect_capture=1` (Recording page; off); output `<user>/captures/drawdiff_*`;
    driver.cpp NotePresent, presenter DumpCapturePng (their code). Picture data: never opened.
  6 Players: per-player controller ("auto" = ours, "none", "GUID|name|k"), keyboard player (1), background input (on =
    ours: off gives neutral input while unfocused), motion sensitivity (1.00): runtime_pad.c via lbp3gpu_*.
  7 Discord row (About page, `discord_in_game`, off): runtime_discord.c on with it or LBPPC_DISCORD_IN_GAME=1; the
    launcher skips its own status when the ini line is 1.
  8 Display page: Monitor + Exclusive mode lists (window.cpp PublishDisplays every 2 s, their ApplyDisplay rules);
    live only, not saved (as display_mode).
  9 `record_generated` (off): with FG on, presented + generated frames recorded (window size), in show order; skipped
    when the FG output is detached (other queue).
  10 tests/test_perf_overlay.cpp, test_graphics_settings.cpp (adapted: their Lbp3Settings/Lbp3Graphics/PerfStats
    parts have no counterpart; overlay keys, display list, unknown-key rule instead), test_bug_report.cpp (zip
    content, secrets absent, no picture by default). C++ tests: 37 of 39 targets pass (fsr-driver-test harness needs
    fixture args, shared-graphics-overlay-test known). pad-test hangs on Windows at HEAD too (WSL is its platform).
  Profiler (for item 11): runtime_sampler.c `LBPPC_PROFILE_HOST_FILE=<f>` + `LBPPC_PROFILE_THREADS=<words>` (their
  LBP3_PROFILE_HOST record format for tools/hostprof.py; off unless both set).
- `54cd475` (ours): step 1 committed.
- Item 11a (m8-p30: podmovie, 30 fps, host profile of GpuCommandProcessor 130-200 s, 42,157 samples): 12.8 % of the
  GPU thread's time is two getenv calls (LBP3_60FPS_BLOOMTICK / _BLOOMHZ, vk_rasterizer.cpp F98 block) made on EVERY
  draw (~1100 a frame; ucrt lock + environment scan): ~4 ms a frame with the profiler, the +2.4 ms / 7.3 vs 4.0 us a
  draw. Their own fix (F103 HOTENV: only the two bloom shaders read them) was off by default; now ON
  (LBPPC_F103_HOTENV=0 = old), same behaviour (the block acts only on those shaders). Other GPU-thread time:
  ProcessDownloadImages -> Scheduler::Finish 10.8 % (sync CPU-read downloads, as beta 4's DownloadImageMemory sync;
  their deferred readback stays off), DrawRecord rest ~9 %, GetGraphicsPipeline 3.4 %, BindResources 4.0 %.
  Tool: scratchpad callsites.py (call sites into a module, with source lines) next to tools/hostprof.py.
- After the fix: m8-r1 (podmovie, defaults, 30): GPU thread 3.34-3.55 us/draw (was 7.3-7.7; beta 4 4.0), latency
  median 9.2 ms (was 10.5-11.3), p99 36.2, stddev 0.87, FPS 30.0; pod 0.5 / map-movie 1.8 (as M-R4).
- Item 11b: m8-f60 (r7n route, LBPPC_FRAME_RATE_LIMIT=60, no latch): single-present passes per window 1-3 all the way
  (m7-r2n: 87-142 from the heavy part to the end); 60.0 FPS, p99 17.6, stddev 0.95; the latency line reads 150 ms at
  60 (marker artefact noted in M-R7). Same cause as 11a: the GPU thread's per-draw getenv. Their fallback no longer
  engages there; flip-rate latch stays off (not needed for this).
- Apply: menu-file keys monitor=<n>, fullscreen_mode=desktop|WxH@Hz (their names; live only) for the R2 pass.
- `cc3e6c5` (ours): the per-draw fix + menu-file monitor= / fullscreen_mode=.
- R2-style pass m8-r2 (r8 plan): every page opened (Menu: page lines), look 1 / 2 / 0 live, counter one line /
  bottom right / 150 % / 20 %, monitor=0 ("Window: windowed 1920x1080, monitor 1"), F12 report (zip: report.txt,
  lbppc.ini, inputs.csv 266 lines; no picture; "nothing was sent"), F10 capture (16 presents, 138 KB draw list, under
  the run's user/captures; not opened), keyboard player 0 / 1, player1_pad none / auto, gyro 2 / 1, then 30 -> 60 ->
  FSR 3 FG -> off -> 30 live in the movie: no exit, no fault; pictures 0.5 / 1.8. lbppc.ini restored after each run.
  No controller was connected: the controller choice ran with none (the pad tests cover "local player 2").
- m8-rec2 (record_generated=1, FSR 3 FG, F9 10 s, BB_VK_VALIDATION=1 with VK_ADD_LAYER_PATH=C:\msys64\clang64\bin):
  301 conversions per 5 s (60/s: game + generated frames), 664 frames, 0 dropped; validation: only the known
  RuntimeSpirv-OpEntryPoint-08743 x4. Video in the run's user/videos (not opened).
- R1 (podmovie x3 after the fix): p99 36.2 / 35.6 / 36.3, latency 9.2 / 8.4 / 8.4, stddev 0.87-0.97, FPS 30.0.
- Python tests: 9 of 10 (test_launcher_input mouse, known). C++: 37 of 39 (fsr-driver-test harness,
  shared-graphics-overlay-test known).
- WSL (Ubuntu 24.04, gcc-14, ~/lbppc-m7 rsynced; .sh/.py line ends fixed in the copy): build OK, no warnings in
  touched files; build.sh --test: all pass except runtime-test posix_mutexes (known); pad-test passes there (incl.
  local player 2). AppImage dist/LBPPC-0.1.6-beta4-linux-x86_64.AppImage built, "Local paths: 0 found" (4 and 35
  binaries). The save list with pictures: the game opened no SaveDataDialog on any route, so not launch-tested.

### M-R8 status at the end (2026-11-27)

| Item | State |
|---|---|
| 1 look | in: menu_style 0 LBPPC (default) / 1 their dark / 2 craft colours, live; their fonts + icons. Their page layout (sidebar, stickers, craft widgets) is not: our pages in their look. Eyes: Ethan |
| 2 counter options | in (their keys, our defaults) |
| 3 F12 report | in, ours after theirs (local zip, secrets out, picture opt-in, F12 off by default). Not taken: their screenshot by default, note box, last_context.json every 10 s, teleport.json, scripts/bug_report.py |
| 4 save list | in, off by default; not launch-tested (no SaveDataDialog on the routes) |
| 5 F10 capture | in, off by default; measured once (16 presents) |
| 6 Players settings | in; defaults = LBPPC; controller choice not tested with real controllers (none connected) |
| 7 Discord row | in, off; not switched on in a run (no Discord activity from tests) |
| 8 monitor / exclusive list | in, live only; monitor=0 applied in m8-r2; exclusive mode list not switched in a run |
| 9 FG frames in recordings | in, off; m8-rec2: 60 conversions/s, 0 dropped, no new validation messages |
| 10 their two tests | adapted (perf-overlay-test, graphics-settings-test) + bug-report-test; pass |
| 11 60 fps cost | found and fixed: per-draw getenv in their F98 block (12.8 % of the GPU thread); 30: 3.3-3.5 us/draw, latency 8.4-9.2; 60: movie level holds 60 (1-3 single passes per window) |
| Still not theirs | their overlay layout itself; their perf_stats module and overlay_fps..overlay_vram item keys (lbp3_ini_import does not translate them to show_*); lbp3_window_fit work-area clamp; their deferred readback (off; ProcessDownloadImages Finish is 10.8 % of the GPU thread at 30, as beta 4's sync downloads) |

## M-R9 (2026-11-27): the last pieces (perf stats, overlay keys, window fit, their page layout)

Worker M-R9, branch `merge-lbp3pc-b4` from `2fb1e23`. Local commits only (no push). Our menu stays the base.

Progress log (newest last):
- `48b48cd` (theirs, verbatim, byte-identical but line ends): lbp3_perf_stats.{h,cpp}, lbp3_window_fit.{h,cpp}.
  (Committer on this one is sethlikepie too, not Ethan as on 5760ee5; left as is: no history rewriting.)
- `b8971ea` step 1: their sampler wired in. New counter rows `show_vram_driver` (VK_EXT_memory_budget in use / budget
  now = their VRAM item) and `show_gpu_3d` (3D engines summed for this process = their GPU item), off by default;
  menu Counter page + launcher Debug page (2 new English texts: "Video memory (driver)", "GPU 3D engine"). The thread
  starts only when one is on or bug_report=1; the counter takes a copy at most every 250 ms (per frame: one clock
  read; no lock / string copy / getenv). Both off: counter unchanged (label column too). F12 report.txt gets
  "perf now: <GPU> n%   CPU n%   RAM x / y GB   VRAM x / y GB" (BbBugReport::SetPerfLine). Their Format /
  CpuPercent asserts in perf-overlay-test; bug-report-test checks the line.
- `09c5a6b` step 2: lbp3.ini overlay keys. Their show_fps = overlay on; overlay_fps / frametime / upscaler / gpu / cpu /
  ram / vram = items (fps, frame time, upscaler without any). lbp3_ini_import.py translates (OVERLAY_ITEMS: RAM item
  -> show_ram + show_ram_total, VRAM item -> show_vram; their one-line layout when overlay_layout is missing) and no
  longer copies the item keys; the game does the same for a lbp3.ini read as lbppc.ini (TranslateTheirOverlay: their
  item keys and no show_frame_times line, so a file LBPPC wrote is never touched). The LBP3_* variable layer needed
  nothing: their only overlay / perf variables (LBP3_OVERLAY_DBG, LBP3_PERF_DIAG) already reach their code through
  the mirror (point 8 above). Synthetic-ini tests: test_lbp3_ini_import.py (4 tests), perf-overlay-test.
- `8b31e7f` step 3: window fit. Start-up window: the exact work area minus frame (aspect kept; old rule where
  unknown), centred in the work area; menu live windowed size: their ApplyDisplay (pixels -> window coordinates,
  fitted with a log line, one correction, centred, the size it gets becomes the windowed size; no size yet: 1920x1080
  fitted); monitor list carries fit_width/height; Display page list = their WindowSizeOptions. The windowed size is
  now in pixels (was window coordinates). Their PT3B-CLAMP asserts + this PC's monitor in settings-union-test. Our
  launcher has no window-size choice (window = render size), so nothing to add there.
- `bd0ee9e` step 4: their page layout = Menu look 3 "LittleBigPlanet 3 PC (their menu: sidebar)", default stays 0.
  Their frame (blueprint sheet, stitched edge, sidebar of sticker tags, Quit with confirmation, heading + close,
  per-page scrolling body, footer with button prompts and the restart button) around OUR pages, which are unchanged:
  their Toggle switch for our Checkbox and their paper section label for our section titles
  (ImGui::SeparatorText -> PageSection, LBPPC's separator in looks 0-2). Size: ~330 lines, no page rewritten.
  NOT taken: their two-column rows (Row / CheckRow / ChoiceRow / InfoRow / SliderRow: name + short note left, control
  right), paper tooltips, "Advanced" folds, DevRows: they would mean rewriting every one of our ten pages (~1,000 lines
  of rows), which the brief said to stop at.
- `e9e7fe8` (menu-pass fixes): Q / E did not reach ImGui (KeyFromSdl had no letters); the report's perf line now waits
  up to 1.5 s (its own thread) for the sampler's first numbers.
- Tests: C++ 35 of 37 runnable targets pass every time (fsr-driver-test needs fixture args, shared-graphics-overlay-test
  known); Python 9 of 10 (test_launcher_input mouse, known; the launcher tests need user site-packages, so not -I).
- Launches (RESULTS.md M-R9): R1 x3 p99 36.2 / 36.3 / 36.1, latency 8.6 / 9.7 / 8.6, FPS 30.0; menu passes m9-r2..r2d
  (synthetic lbp3-style ini via BB_CONFIG): translation line, new rows in both layouts, look 3 every page + Q/E, live
  windowed sizes incl. 2560x1080 and the fitted 3424x1400, F12 report with numbers. ONE device loss (m9-r2, 2 s after
  the live resize to 3424x1400, menu open); not reproduced in 5 more such resizes: open. lbppc.ini restored (hash
  8C9EB9F6...).
- WSL (Ubuntu 24.04, gcc-14, ~/lbppc-m7 as M-R8's ~/wsl_m8.sh; script ~/m9wsl.sh): build OK, no warnings in touched
  files; build.sh --test: all pass except runtime-test posix_mutexes (known); AppImage built, "Local paths: 0 found"
  (4 and 35 binaries). Slip: my first two rsyncs into the copy lacked M-R8's excludes and overwrote the copy's
  build.sh (M-R7's 2-line patch-loop change put back, diff checked: 2 lines) and lbppc.ini (removed), and refreshed
  files in the copy's user/ (that folder was already there from M-R7; nothing new left the PC).

### M-R9 status at the end (2026-11-27)

| Item | State |
|---|---|
| 1 perf stats | in: their sampler (verbatim) feeds show_vram_driver / show_gpu_3d (off) and the F12 report line; no per-frame cost when off, one clock read per frame when on |
| 2 lbp3.ini overlay keys | in: import translates to show_* (and stops copying the item keys), the game reads a lbp3.ini the same way; synthetic tests + launch check |
| 3 window fit | in: start-up window, live windowed size, monitor list, Display page list (their WindowSizeOptions); windowed size now in pixels |
| 4 their page layout | frame in as look 3 (default stays LBPPC's); their two-column rows NOT (would rewrite our pages) |
| Tests | C++ 35/37 (known two), Python 9/10 (known), WSL all but runtime-test (known) |
| R1 | holds: p99 36.2 / 36.3 / 36.1, latency 8.6 / 9.7 / 8.6 |
| Open | one device loss on a live 3424x1400 resize (m9-r2), not reproduced in 5 tries |
| Theirs NOT in (final list) | their two-column rows / paper tooltips / Advanced folds / DevRows (rewrite of our pages); their native launcher (launcher/native/lbp3_launcher.cpp: ours is the Python launcher) and scripts/graphics_options.py window planning in run.py (our window = the render size, no window-size setting to plan); their render-scale / readback / engine-fps settings and FSR 1 path (M-R6: no feature here); deferred readback (in the tree, off: not proven); XeSS (needs MSVC + Intel SDK); their online sign-in with a fixed code and the bbnet removal (PLAN: ours kept); in the bug report: screenshot by default, note box, last_context.json every 10 s, teleport.json, scripts/bug_report.py (LBPPC privacy rules); their launcher's perf_diag switch (LBP3_PERF_DIAG works as a variable only); their test_graphics_settings / test_perf_overlay parts for their Lbp3Settings / Lbp3Graphics (no counterpart) |

## M-R10 (2026-11-28): release-readiness testing, 0.1.7-beta1 merge beta packages

Worker M-R10, branch `merge-lbp3pc-b4` from `893476e`. Local commits only (no push, no tag). lbppc.ini backed up
(hash 8C9EB9F6...) and restored around runs. Added by Ethan mid-run: every merged feature reachable from the menu or
launcher (defaults unchanged), an F2 co-op test switch `LBPPC_60FPS_ONLINE_TEST=1` (off), out/merge-test-checklist.txt,
any crash or fault found = blocker before packaging (incl. the resize device loss).

Progress log (newest last):
- Device loss (m9-r2) FOUND and fixed. Repro: 65 live resizes over 5 runs (rz plans: 12-13 sizes each, menu open then
  closed, look 3, FG off / FSR 3 / DLSS, lbp3-style ini; m10-rzv/rza/rzf/rzd/rzc) and 28 more with validation
  (m10-rzv2, m10-rzfv): no device loss. M-R9's exact route r9.plan (every page opened, then the resize): device lost
  2 of 2 (m10-r9a, m10-r9b). Validation in m10-r9b: from the moment the Trophies page opens,
  `vkCmdBindDescriptorSets-06563` (VkDescriptorSet 0x0) and `vkCmdDrawIndexed-08600` on the overlay's draws; the device
  is lost ~10 s later (at the resize: the resize was only when it gave way). Cause: the overlay's ImGui descriptor
  pool had 16 sets; the Trophies page makes one texture per trophy picture (41+), so the sets past 16 were null and
  bound. Fix: `DescriptorPoolSize` 1024 and a CheckVkResultFn that logs "Overlay: Vulkan call failed" (bbport_overlay.cpp).
- Second finding in the same runs (validation, m10-rzv): `Threading-MultipleThreads` vkSetLatencyMarkerNV (Reflex marker,
  game thread) against vkQueuePresentKHR ("bb:Present") on the same swapchain. Fix: the Reflex state mutex is held
  around vkQueuePresentKHR and vkAcquireNextImageKHR (LowLatency::SwapchainMutex, vk_swapchain.cpp). Gone in
  m10-rzv2 / m10-rzfv (only 08743 x2, known).
- Launcher Debug page: "Drop slow PCs to 30" (`LBPPC_60FPS_SLOW_PC`, off), so both slow-PC rules switch on without
  files. run.py names `LBPPC_60FPS_ONLINE` (the F2 lift, existing switch) in the log's test switch line.
- Fix check: r9.plan again with the descriptor pool fix: m10-r9c (validation), m10-r9d, m10-r9e: route to the end, no
  device loss; validation only 08743 x2 (known). Device loss: 0 in 3 (was 2 of 2).
- Route exploration (m10-exp): in a level, options / down / cross / cross goes back to the Prologue map (after 8
  jumps in the manor: map distance 23.5, the map's own means). The same after 9 minutes in the manor did not (m10-soak1080,
  probe means differ: a pause screen or a later part of the level), so the soaks stayed in the manor after its 9 minutes.
- Version 0.1.7-beta1 (launcher VERSION, LBPPC-Game.rc 0,1,7,0) built in before the soaks (exe FileVersion 0.1.7-beta1).
- Soak 1080p (m10-soak1080, RTX 4090, 30 fps, cache warm): 3245 s (54 min) pod, map, manor (walk / jump, menu open
  once); no exit, no fault, 0 error lines. Per sixth of the run: p99 36.5 / 36.4 / 36.1 / 36.0 / 36.1 / 36.1 ms,
  stddev 1.19 -> 0.81, FPS 30.0 all, latency 12.5 -> 11.9 ms. VRAM 2323 MiB from the 1st sixth to the end (flat),
  textures 785 -> 792, process committed 4288 -> 4255 MiB, RAM 1918 -> 1940 MiB (+22 MiB in 45 min). No drift.
- Python tests 9 of 10 (test_launcher_input "mouse settings survive writing and reading", known).
- Cold shader cache (m10-cold: podmovie, new empty BB_CACHE_DIR; "Pipeline cache: new"): no exit; 53 slow frames,
  9 seconds with skipped draws, p99 36.6, stddev 1.01 (beta 4: 55 slow / 8 s skipped; M-R3 merge: 57 / 8).
- 60 fps offline (F1, RTX 4090, 1080p): movie at 60 (m10-f60-movie): FPS 60.0, p99 17.6, stddev 0.78; airship at 60
  (m10-f60-air, map-airship distance 0.8): 60.0, p99 17.6, stddev 0.40; manor at 120 (m10-f120-manor): 99.6 FPS, p99
  16.9; manor at "match" (m10-fmatch-manor): 100.2 FPS, p99 16.7; airship unlimited (m10-fun-air): 140 FPS, p99 9.8.
  Game speed: 151 world steps per 5 s statistics window in phase 2 in every run (30.2 a second, as at 30). No exit, no
  fault, level loads in each. Live switching (m10-fg, r8 plan: pages, looks 1/2, 30 -> 60 -> FSR 3 FG -> off -> 30 in the
  movie): no exit, p99 35.5 at 30.
- C++ tests (rebuilt): 35 of 37 pass, the known two (fsr-driver-test needs fixture args, shared-graphics-overlay-test).
- WSL (Ubuntu 24.04, gcc-14, ~/lbppc-m7 rsync, ninja -j4 shim: scratchpad m10wsl.sh): build OK, 0 errors, no warnings in
  the touched files; build.sh --test: all pass except runtime-test posix_mutexes (known, older than the merge).
  AppImage packaged twice (second from the committed tree, with the font licences): "Local paths: 0 found" (4 and 35
  binaries); extracted: 497 files, LICENSE-Inter.txt etc. under opt/lbppc/licenses, no eboot / sprx / CUSA / farc /
  lbppc.ini / launcher.json. WSL shut down after (its VM had taken free RAM to 5.1 GB; 9.1 GB after).
- Commits: `053007c` (device loss + Reflex lock), `808e315` (launcher slow-PC switch, run.py F2 name), `89f0080`
  (0.1.7-beta1 version, docs/beta-0.1.7.md, beta.env lines, font licences in both package scripts).
- Windows package (packaging/windows/package.sh at `89f0080`; out/NVIDIA-DLSS-LICENSE.txt copied from the beta 4 tree,
  the DLSS DLLs there and here are byte-identical): dist/LBPPC-0.1.7-beta1-windows.zip, 116,968,917 bytes, sha256
  2cd3a2393276dfaa358eba61ae360c9093d6e01cca8eb66dec9e02edb79d0a02; "Local paths: 0 found" (3 and 36 binaries);
  1251 entries, none matching eboot / sprx / CUSA / farc / savedata / lbppc.ini / launcher.json / logs / cache;
  against beta 4 (outside _internal): + 5 font licences, + scripts frame_rate_env, lbp3_compat, lbp3_env_aliases,
  lbp3_import, lbp3_ini_import, save_backup, trophies, build_xess_bridge.ps1; nothing removed.
  AppImage: out/LBPPC-0.1.7-beta1-linux-x86_64.AppImage, 37,669,368 bytes, sha256
  fc010f65017cd24566ea513ac8d22cbcc60eb39d19fbe357e917bd98c2e1125f.
- Upgrade path (m10-up1, m10-up2): a copy of the beta 4 test user folder (out/m-r3-user-support), the beta 4 shader
  cache (out/m-r4-cache-support) and a beta-4-style lbppc.ini (no merge keys; sharpness 0.45, show_fps 1, FSR 3 FG):
  first start "0 of 0 pipelines preloaded" (cache rebuilt once), second "172 of 172 pipelines preloaded"; "Frame
  generation: FSR 3.1, 2x", sharpness / show_fps kept in the file; the saves mount ("existing") and the pod is reached
  (distance 0.5) both times; no exit.
- m10-soak1440 ran at 1080p, not 1440p: BB_OUTPUT_RES does not override lbppc.ini's output_res ("Output resolution:
  1920x1080 (live)"; the M-R runs with BB_OUTPUT_RES=1920x1080 were 1080p from the ini anyway). It counts as a second
  1080p soak: 54 min, 0 error lines, p99 by sixth 36.5 / 36.2 / 36.2 / 36.1 / 36.0 / 35.7, stddev 1.38 -> 0.77, VRAM
  2323 MiB flat, RAM 1912 -> 1919 MiB. 1440p / 4K soaks rerun with `menu output_res=WxH` after the pod (m10-soak1440b,
  m10-soak4k; "Output resolution: 2560x1440 (live)" checked). The 4K run on the old plan was stopped after 5 min.
- Tester message: out/beta-0.1.7-beta1-message.txt (plain text). Ethan's checklist: out/merge-test-checklist.txt.
- Soak 1440p (m10-soak1440b: output_res 2560x1440 set from the menu after the pod; "Scene resolution: raster
  2560x1440"): 3263 s, no exit, 0 error lines; p99 by sixth 36.5 / 36.5 / 35.7 / 36.1 / 36.3 / 36.1, stddev 1.26 ->
  0.85, FPS 30.0, latency 11.9-13.2; VRAM 2323 MiB flat; RAM 1912 -> 1920 MiB; textures 783 -> 803.
- Soak 4K (m10-soak4k: lbppc.ini had kept 2560x1440 from the run before (the menu saves output_res), then 3840x2160
  from the menu; "Scene resolution: raster 3840x2160"): 3248 s, no exit, 0 error lines; p99 by sixth 36.0 / 36.4 / 36.2
  / 36.1 / 36.0 / 35.9, stddev 1.18 -> 0.78, FPS 30.0, latency 11.0-12.8; VRAM 2364 MiB flat; RAM 1890 -> 1902 MiB.
  lbppc.ini restored after (8C9EB9F6...). Places reached in every soak: pod, Prologue map, manor (the exit after 9
  minutes does not reach the map; movie and airship are covered by the 60 fps runs).
- Radeon iGPU (`BB_GPU_ID=1`, 512 MiB device-local, shared-memory textures): m10-ig60 (r7n route, limit 60,
  `LBPPC_60FPS_SLOW_PC=1`): slow-PC checks 14.0 / 17.3 / 18.0 steps/s -> "30 for the rest of this session" at ~15 s;
  no exit. m10-igstart (lbppc.ini frame_rate_limit=60 for this run only, `LBPPC_60FPS_SLOW_START=1`): "limit 60 started
  at 30: the last 60 fps session on this PC ran 8.9 game steps a second"; no exit. m10-ig30soak (30 fps, 2092 s = 35
  min): no exit, no device loss, 0 error lines; per sixth FPS 18.9-19.3 (the iGPU does not hold 30, as before: M-R3
  17.1), p99 54.2-56.8, stddev 0.40-1.44, latency 103.6-105.5 ms (flat), VRAM 1175 -> 1182 MiB, RAM 1922 -> 1947 MiB
  (+25 in the first sixth, flat after), committed 2659 -> 2636 MiB. lbppc.ini restored.
- Package smoke test (scratchpad m10pkg.ps1, as beta 4's launch_pkg.ps1): the zip unzipped to out/m-r10-pkgcheck,
  LBPPC.exe --script run.py <dump>: "Game files: all present", "Test switches: none (defaults)", 778 of 778 pipelines
  preloaded, menu ready, 30.0 FPS at the title; closed after 120 s; game exe ProductVersion 0.1.7-beta1.

### M-R10 status at the end (2026-11-28): release readiness of 0.1.7-beta1

| Item | State |
|---|---|
| Device loss (m9-r2) | FIXED: overlay descriptor pool (16 -> 1024; Trophies page pictures); 2 of 2 before, 0 of 3 after on M-R9's route; 93 live resizes in other runs without it. Also fixed: Reflex marker vs present threading error |
| Soaks (RTX 4090, 30) | 1080p x2 (54 min each), 1440p (54 min), 4K (54 min): no exit, no fault, 0 error / validation lines; p99 35.7-36.5 in every sixth, no drift; VRAM flat; RAM +7 to +22 MiB per run |
| Cold shader cache | 53 slow frames, 9 s with skipped draws (beta 4: 55 / 8) |
| 60 fps offline | 60 / 120 / match / unlimited in movie, manor, airship: 60.0 / 99.6 / 100.2 / 140 FPS, game at 30 steps a second in all; live 30 <-> 60 and FG switching: no crash |
| Radeon iGPU | 35 min at 30: stable (19 FPS, as before); both slow-PC rules work (off by default) |
| Upgrade from beta 4 | settings kept, cache rebuilt once (then 172 of 172 preloaded), saves load |
| Tests | C++ 35/37 (known two), Python 9/10 (known), WSL build.sh --test all but runtime-test posix_mutexes (known) |
| Packages | dist/LBPPC-0.1.7-beta1-windows.zip 116,968,917 bytes sha256 2cd3a2393276dfaa358eba61ae360c9093d6e01cca8eb66dec9e02edb79d0a02; out/LBPPC-0.1.7-beta1-linux-x86_64.AppImage 37,669,368 bytes sha256 fc010f65017cd24566ea513ac8d22cbcc60eb39d19fbe357e917bd98c2e1125f; 0 local paths, no game files; zip smoke-launched |
| Defaults | unchanged: frame_rate_limit 30, FG default unchanged, Dive In off, LBPPC_LOCAL_PLAYERS 1, Discord in-game off, recording off, F12 off, slow-PC rules off, menu look 0 (LBPPC) |
| Reachable without files | every merged feature: menu pages (Frame rate, Display, Camera, Controls incl. button mapping and Create mouse, Counter incl. menu look and items, Players, Trophies, Recording incl. F9 / F10, About incl. F12, report picture, Discord, save list) or the launcher's Debug page (slow-PC rules both, Create mouse, recording, counter items); only test switches (F2 lift, flip latch, F103 off) are beta.env lines |

**Verified (numbers and logs):** the list above.

**Left / known (not blockers for a beta):** runtime-test posix_mutexes on Linux (older than the merge); 08743 x2
validation (shared with beta 4); the iGPU cannot hold 30 (19 FPS) or 60; the soak routes reach pod, map and manor only
in one session (movie and airship in separate runs); Create mode was not driven by a route (no route reaches it);
the save list with pictures was never launch-tested (no SaveDataDialog on the routes); BB_OUTPUT_RES does not override
lbppc.ini (test tooling note); the menu's output resolution is saved to lbppc.ini (as designed); new launcher texts
are English until translated; XeSS not built; their native launcher, two-column rows and the other items in M-R9's
"Theirs NOT in" list.

**Only Ethan / testers can check:** eye checks (pod, map, the FNAF level's lights, stripes and SMAA at 1440p / 4K,
the four menu looks, FG ghosting); the Create mode mouse; real controllers and the controller choice per player, the
tilt level; the Discord row with Discord running; F12 report and recording by eye (files open); sign-in, invitations and
co-op on the real server; F2 co-op 60 fps on two PCs (`LBPPC_60FPS_ONLINE=1` on both; the Sync: lines in
out\last_run.log); a real Linux PC; the default decision for 60 fps / slow-PC rules (E8). Ethan's list:
out/merge-test-checklist.txt; tester guide docs/beta-0.1.7.md; message out/beta-0.1.7-beta1-message.txt.
Nothing published, uploaded, tagged or pushed.

## M-R11 (2026-11-29/30): launcher path, frame rate restart, FG + extra frames together, launcher pages, 0.2.0-beta1

Worker M-R11, branch `merge-lbp3pc-b4` from `b69d64f`. Added mid-run by Ethan (through the coordinator): launcher
cohesion and page plan (A), version 0.2.0 (B), frame generation and the game's own 60 fps together, credits as one
team. Stopped before the package rebuild for a design review of the launcher (as asked).

### Frame rate, menu change mid-session (task 1)
- Chosen: the safe option. A session started at 30 has no extra-frame hooks and LBPPC's 30 FPS pacing, so it keeps
  its start mode until a restart (BbSettings::FrameRateLimit already returned 30 there). The Frame rate page now says
  "Restart the game to apply the new frame rate." (orange) and "Until then the game draws 30 fps." The page's
  Apply and restart button was already there. A log line: `Frame rate: limit 60 chosen: restart the game to apply`.
- Found and fixed: the menu's Apply and restart reused the first start's environment in run.py, so a restart after
  30 -> 60 came back with LBPPC's 30 FPS pacing (no hooks, or hooks held at 30). run.py now sets the frame rate again
  from lbppc.ini at every restart (`frame_rate_env.session(env, ini, base=...)`, SESSION_KEYS from the environment
  before the first start). The `Frame rate:` line is now in the log header (it was printed before the log opened).
- The FR status read "Applies after a restart" in a 60 session until the runtime's first pass (loading); now
  "30 fps in menus and loading screens" (lbp3_frame_rate.cpp, before_first_pass).
- Test hook: the menu file (LBPPC_MENU_FILE) has `restart` (Save + runtime_restart; the file is emptied so the
  restarted game does not restart again) and ignores commands written before the process started.

### Launcher-to-game audit (task 2)
| Launcher sends | run.py / frame_rate_env relied on | Result |
|---|---|---|
| BB_LOW_LATENCY / BB_VBLANK_HZ / BB_FPS_LIMIT always (latency on: 0 / 30; off: 60 / -1) | setdefault 60 Hz pacing | fixed in b69d64f (assigned); now tested for latency on and off, 60 and 120 |
| frame_gen via lbppc.ini only | "FG wins" rule | rule removed (below); LBPPC_60FPS_WITH_FG=0 brings it back |
| online: BB_SHADNET_NPID etc. | online -> 30 | correct; beta.env's LBPPC_60FPS_ONLINE=1 is in run.py's environment and wins (tested) |
| Debug page: LBPPC_60FPS_SLOW_START / SLOW_PC as 0 or 1, BB_FRAME_STATS, LBPPC_PROFILE, LBPPC_POS_LOG, LBPPC_TOGGLES, LBPPC_FRIENDS_LOG, BB_ASYNC_PIPELINES, LBPPC_WRITE_FAULT_NO_READBACK as 0/1 | readers check `== '1'` / `[0]=='1'` / `[0]=='0'` | all read "0" as off (checked each getenv) |
| Discord: launcher presence unless env or lbppc.ini discord_in_game | beta.env's LBPPC_DISCORD_IN_GAME=1 never reached the launcher (it is run.py's) | fixed: the launcher reads beta.env too; and a menu switch-on mid-session ("Discord: connected" from the game) stops the launcher's status: one status, not two |
| recording / F12 / report picture / save list | lbppc.ini only | nothing set by the launcher; fine |
| the launcher's "Running" state matched any line with "Frame rate" | run.py's `Frame rate:` line came before the game | fixed: lines starting `Frame rate:` do not count |
Tests: tests/test_frame_rate_env.py (launcher values on every path, restart, FG together), test_launcher_options.py.

### Frame generation and the game's own extra frames together (Ethan)
- Default now: both run. FrameRateLimit, SetFrameRateLimit, Apply(frame_gen), the menu's FG combo, Save and the FR
  status follow `BbSettings::NeverBoth()` = LBPPC_60FPS_WITH_FG=0 (their rule back); frame_rate_env the same.
- Pacing: the game is paced on 60 Hz vblanks with no present-thread limit; FG spaces its images by the measured
  game-frame interval / (generated + 1) (vk_presenter.cpp), so at 60 it presents at 120. frame_gen_flip_limit (FIFO
  only) is ignored while BB_FPS_LIMIT=0 (driver.cpp: `fg_limit > 0 && frame_limit`): with FIFO on a 60 Hz display
  the presenter's own "does not keep up" pause turns FG off for a while (not tested: the 4090 PC is 240 Hz Mailbox).
  Fit to display: hz / game fps = 4 at 60 on 240 Hz, the multiplier as chosen.
- Camera: LbpCamera takes each displayed frame's camera from that frame's own draws (EndFrame at the display pass),
  so the extra frame's interpolated camera is the one FG sees for it. Ghosting is an eye check (checklist 10).

### Launcher pages (A): plan and what changed
Plan (each page shows what most players change; niche options one click deeper):
- **Game**: Game folder; Settings (two columns): Resolution, Display, **Frame rate** (30 (original) / 60 / 120 /
  Match display, beta offline; a menu-set unlimited or custom value is shown as "N (set in the game)" and kept),
  **Frame generation** (Off / FSR 3.1 / DLSS), Low latency, **Upscaling** (one list: Off, or FSR 1 with no / low /
  medium / high / maximum sharpening; sharpening only works with FSR 1, so it is no longer its own control),
  Language, Save file. Online: sign-in, and **Discord status** as one choice (Off / Playing LittleBigPlanet 3 /
  Where I am in the game) instead of a launcher checkbox and a hidden game switch. With Online ticked and a rate
  above 30 the Frame rate hint says "Online games stay at 30 for now."
- **Controls**: Controllers panel: "Controllers work while the game is in the background", "Mouse in Create mode",
  "Motion sensitivity" (slider); one line pointing to the menu for each player's controller and the button details.
  Then the existing key / button list.
- **Extras** (new tab): Counter (FPS, Frame times, Frame time graph, GPU / CPU / RAM usage; "More counter items"
  swaps in Render latency, VRAM, VRAM (driver), GPU 3D engine, Upscaler, PC's total RAM, Graph the game's own
  frames, Colour-coded values; corner / size / layout stay in the menu); Recording and reports (Video recording (F9),
  Frame generation's frames too | F12 saves a bug report, Picture of the game in the report); Game (Trophies, Save
  list with pictures, Menu look).
- **Debug**: diagnostics only (the nine switches) + Effect capture (F10). The counter moved to Extras. The slow-PC
  rules stay here: test rules waiting for E8, not player settings yet.
- In the game only (each listed with its reason in launcher/launcher_options.py IN_GAME_ONLY, checked by the test):
  Create mouse details, counter look, keyboard player, per-player controllers, bloom, DLSS model, mute in background,
  the window / monitor (live; the launcher's Display + Resolution choose the start), free camera, teleport.
- Names: the menu's own (test_launcher_options.py checks each launcher label against bbport_overlay.cpp); every
  control reads and writes the same lbppc.ini key as the menu. Defaults unchanged (the test checks each against
  bbport_settings.h).
- Fit: same window size as before (no new height); out/tools/layoutcheck.py at scale 1.0, 0.625 (1280x720), 0.51
  (125 %), 0.40 (150 %): nothing outside the window but the title bar buttons (as before), no overlap of text and
  widgets beyond the ones HEAD has (tabs drawn overlapping by design, two old hints).
- New launcher strings (49, English only, untranslated): listed in launcher/lang/strings.json (i18n.py --extract;
  launcher_options.py added to its sources).

### Version and credits (B)
- 0.2.0-beta1: launcher VERSION, LBPPC-Game.rc (0,2,0,0); docs/beta-0.1.7.md renamed docs/beta-0.2.0.md (updated:
  restart after choosing a higher rate, FG with 60, the launcher pages); beta.env comments; out/beta-0.2.0-beta1-
  message.txt (new) and out/merge-test-checklist.txt (0.2.0-beta1, items 10 and 12 new). Release notes draft:
  docs/release-0.2.0.md (0.1.6 betas + merge).
- Credits: one team, as equals: "LBPPC is owned and made together by its team: Ethan, sethlikepie and Emre_exe."
  (README, the menu's About page "Team" section, release notes). Lineage credits kept.

### Launches through the launcher (task 3; numbers only)
All with `launcher/lbppc_launcher.py --play` (the desktop shortcut's path: Play from launcher.json + lbppc.ini, the
launcher's own environment) in a data folder of its own (LBPPC_DATA_DIR=out/m-r11-data; out/tools/ldrive.py,
lbatch.py; each after 5 min idle and no LBPPC process). RTX 4090, 240 Hz, 1080p, latency On (Reflex), airship route
(pod, map, airship) unless said. "Game frames" = the game's own presents; FG adds as many generated.
| Run | Settings | Result |
|---|---|---|
| m11-l60 | 60 | VideoOut 60 Hz / limit 0; 60.0 FPS, p99 17.6, stddev 0.39; 151 steps per 5 s; latency 116.8 (as M-R10's run.py m10-f60-air: 116.8) |
| m11-l120 | 120 | 120.0 FPS, p99 9.1; 151 steps; latency 67.7 |
| m11-lun | unlimited (-1; launcher shows "Unlimited (set in the game)") | 140 FPS, p99 9.7; 151 steps |
| m11-fsr60s | 60 + FSR 3.1 FG | 60.0 game frames + 300 generated per 5 s (120 presents/s); p99 17.6; steps 150-151; latency 125.1 |
| m11-dlss60s | 60 + DLSS FG | 60.0 + 300 generated per 5 s (120/s); p99 17.6; latency 125.0 |
| m11-fsr120s | 120 + FSR 3.1 FG | game held at ~95 FPS (81-97; "Held back by this PC"), ~190 presents/s; p99 17.2; steps 151; latency 91.6. Works, but FSR 3.1's presenting at ~190/s holds the game below 120 |
| m11-dlss120s | 120 + DLSS FG | 120.0 + 600 generated per 5 s (240 presents/s = the display); p99 9.3; latency 73.7 |
| m11-live | 60; menu: FSR 3.1 -> off -> DLSS -> off -> FSR 3.1 live | each switch applied ("Frame generation: off, its memory freed"; 300 generated per 5 s with each); no exit; latency 50.1 off / 58.4 FG (pod) |
| m11-val | the same with validation (layer 1.4.363) | VUID 08743 x2 only (known); no other message |
| m11-mid / mid2 / mid3 | start 30; menu frame_rate_limit=60; menu restart | "Frame rate: limit 60 chosen: restart the game to apply"; session stayed 30 (480 Hz / limit 30); after the restart "Frame rate: limit 60, extra frames on", VideoOut 60 Hz, 60.0 presents/s "Active". mid/mid2: the scripted restart ran 3 times (the test hook re-read its own file; fixed in window.cpp, mid3: once). Status while loading now "30 fps in menus and loading screens" (mid3) |
No run exited by itself, no fault, no device loss. Earlier m11-fsr60 / dlss60 / fsr120 / dlss120 set frame_gen only in
launcher.json, which lbppc.ini overrides (load_settings, as designed): they ran without FG; rerun as *s with the ini.
Not covered by the script: after a scripted menu restart the restarted game did not act on later menu-file
commands (3 of 3; it presents and takes pad input; probably its window gets no events in the background under
--play, the menu file being polled in the event loop). The live 60 -> 30 -> 120 changes are covered by M-R10's
m10-fg and the FG switches by m11-live.

### Tests and builds
- C++ (MSYS2 CLANG64, -j4): 35 of 37 (fsr-driver-test fixtures, shared-graphics-overlay-test: known); settings-union
  with the new FG-together, restart-keeps-start-mode and NeverBoth cases.
- Python: 10 of 11 files (test_launcher_input "mouse settings survive writing and reading": known); new
  test_launcher_options.py, test_frame_rate_env.py +3 tests.
- Launcher layout: out/tools/layoutcheck.py (above).
- Version: log header "System: LBPPC 0.2.0-beta1", game exe FileVersion / ProductVersion 0.2.0-beta1, the launcher's
  title from VERSION, the About page from LBPPC_VERSION (the launcher sets it).

### Design review round (2026-11-30): all must-fix and should-fix items applied
- ui_scale.image(): redrawn text is no longer cropped to the scaled width (labels "Frame rat", "Resolutior" ...);
  layout check at 0.9 / 0.625 / 0.51 / 0.40: nothing outside but the title bar buttons (as before), no new overlaps;
  launcher pictures (launcher UI only) at 0.9 and 0.51 checked by eye: labels whole.
- Hints: Save file, Background shader builds (new texts, no ellipsis). Recording and reports: one hint per column
  (wrapped, two lines).
- Game page: Frame rate items 30 (original) / 60 (beta) / 120 (beta) / Match display (beta); Frame rate and Frame
  generation hints follow the choices and Online ("Online is ticked: this game runs at 30." in orange; "Adds frames
  between the game's 60: 120 fps or more."); "DLSS is not installed here: FSR 3.1 is used." when its files are
  missing; a Settings change while the game runs: "Used the next time the game starts." Names: Display mode,
  Upscaling (FSR 1), Frame rate (also the menu's O::FrameRateName, was "Frame rate limit").
- Create mode mouse (must-fix 4, made to work): lbppc.ini mouse_create=1 -> frame_rate_env.create_mouse sets
  LBPPC_FREECAM=1 for the session, offline only (a tester's LBPPC_FREECAM kept; set again at a menu restart). The
  launcher greys it online ("Off online, as the free camera"). Launch m11-mouse3 through the launcher (30 fps):
  "Create mode mouse: on", "LBP3: MOUSE (R18d): cursor velocity hook 3 of 3", "MOUSE (R18g) ... on", "FREECAM (R17) on
  (60 fps mode off: free camera hooks only)", "MOUSE (R18) on". (m11-mouse / mouse2 / m11-ctl logs were empty: the
  game killed at 30 fps loses its buffered output; ldrive.py now closes the game first.)
- Discord: third choice "Playing + where I am (pod, level, Create)"; choosing it says "Discord will show where you
  are in the game on your profile."
- Debug: three panels (Logs; Fixes with Clear shader cache on its title row, "Skip slow GPU reads"; "Test rules:
  frame rate above 30", greyed with "Needs a frame rate above 30" at 30, new names).
- Extras: "Performance counter", six items 3 x 2, "More items (8)" / "Fewer items" opens the eight beneath and pushes
  the panels down; "Frame generation's frames too" indented, greyed ("Needs video recording" / "Frame generation is
  off"); "Menus and trophies" with "In-game menu look" (+ hint), "Save list with pictures" (+ hint), "Mute when the
  game is in the background"; menu look "LittleBigPlanet 3 PC (sidebar)" (overlay too); status line under the last
  panel.
- Bottom bar: Shortcut, Show log, Make a report, Discord; "Open log file" in the log window; "Import a PS4 save..."
  and "Open saves folder..." in the Save file list.
- Nice-to-haves done: ui_scale docstring; motion sensitivity "Off" at the slider's left end (0).
- Tests: test_launcher_options.py also checks the Game page names; test_frame_rate_env.py the Create mouse rule.
  Launcher strings: 91 new since b69d64f, English only (said in the guide and the tester message).
- Process note: two diagnosis starts of the launcher (empty-log hunt) were made without the 5-minute idle wait (the
  PC was idle > 90 min, no LBPPC process at the second); the screenshot tool once started run.py's preparation in
  its own scratch folder (no game) while M-R12's game ran; the tools now open the launcher without --play.
## M-R12 (2026-11-29/30): PR #31 (Emre_exe), PC settings inside LBP3's own Settings screen

Worker M-R12, branch `pr31-in-game-settings` from `merge-lbp3pc-b4` at `b69d64f` (worktree LBPPC-merge-pr31). Local
commits only, nothing pushed, nothing written on GitHub. Not merged into merge-lbp3pc-b4 (the coordinator does that
after M-R11).

Commits:
- `7f920e0`, `c63ff7f` (author EmreO33): the PR's two commits, cherry-picked. Only conflict: scripts/quit_menu.py
  (the merge's prepare had grown the voice fixes and the map rebuild). Resolved by keeping the merge's prepare and
  putting the PR's per-script machinery (script_of, load_script, repack, quit_edit, settings_edit) under one
  `script_edits(game, guid_map)` that returns the .farc edit and map patches the merged prepare already writes.
  The other four files are byte-identical to the PR's head (`beac19d`).
- `efc992f` (ours): the section on the merged settings. Every line is a BbSettings value the overlay and the launcher
  use (same lbppc.ini key), under the overlay's own name; Frame rate (30 (original) / 60 / 120 / Match display /
  Unlimited) through SetFrameRateLimit + ForgetSlowStart as the overlay's row, "(after a restart)" when a session
  started at 30 leaves 30, "30 (online)" and no change online; counter row Upscaler added. Frame generation and the
  frame rate are separate lines (a frame generation press only calls SelectFrameGen; whatever rule M-R11 leaves in
  SetFrameRateLimit / FrameRateLimit applies here too). Each script edit applies on its own (an exception in one leaves
  the other); `LBPPC_GAME_SETTINGS=0` leaves the Settings screen unchanged. game-menu-test, tests/test_settings_menu.py,
  both in the CI lists. clash_check.py: the new hook in OURS_RUNTIME; the three anim_step_install addresses removed
  (gone since X1: the check stopped on them as stale).
- `8c58c42` (ours, shared code, FOUND IN THE LAUNCH): Save wrote frame_rate_limit only when it differed from the start
  value, else kept the file's line, which by then was the menu's last other choice: 30 -> 60 -> 30 left 60 in the file.
  Also true of the overlay's row. Now a SetFrameRateLimit choice is always written (session overrides still never).
  Touches bbport_settings.cpp, which M-R11 also edits (3 small hunks: a static flag, Load, SetFrameRateLimit, Save).
- `345ca42` (ours): design-review names: "Frame rate"; player-facing lines only: 3 buttons (Frame generation,
  Multiplier, Frame rate) + 11 check boxes (Fit to display refresh, FPS, Frame times, Render latency, VRAM, GPU usage,
  CPU usage, RAM usage, Frame time graph, Upscaler, Mute when the game is in the background). Colour-coded values and
  Graph the game's own frames (in the PR) stay on the overlay's Counter page only. Log lines (no pictures needed):
  "Quit Game: shown in the pause menu" (once), "Quit Game: pressed once", the PC section shown (once), "cursor on <line>"
  on each move. `LBPPC_TRANSLATE_TRACE=1` (diagnostic, off): distinct LAMS.Translate keys per half second, a line on
  change. Keys that are not the section's leave the menu code before its lock (every game text lookup passes it).
- `bb0d8db`: the trace's lock as a pthread mutex (SRWLOCK broke the Linux build; caught by the WSL rerun).

Checks against the patch machinery:
- Script edits: the US copy gets both ("Quit Game: added ... 31,107 bytes", "PC settings: added ... 28,480 bytes");
  file_edits.bin checked offline the way the game looks scripts up (map path -> hash -> .farc table -> resource with
  that hash, table sorted): both scripts found and valid, the voice map rebuild (1,073 patches, rebuilt tail) keeps
  them. The Settings script has no fixed hash in the PR (shape checks only); Quit Game keeps its 1.28 hash check.
- Hook `0x82304b` (call to `0x7d6d20` inside Profile.IsSectionHeadingToggled): CLASH.md "PR #31 hook". clash_check
  (their tree) gives the 3 known hits only; ours-vs-ours 0 overlaps with 730 red-zone, 3,373 exact-math and the
  run-time ranges, no literal of the merged tree's 60 fps / ported code near it; rel32 call intact in the eboot and
  the linked image; the callee takes the key in edi and returns a byte (disassembly), as the stub assumes. Online:
  the stub returns the game's own answer for every other key, exact math's byte checks are far away: no effect on
  sessions. EU copy: none on this PC. Note: quit_menu_install exits the game on any eboot but US 1.28, so an EU copy
  does not start with this build at all (older than the PR).
- 60 fps code: no shared address; the frame rate line only calls the settings API (no hook of its own).

Tests: C++ 36 of 38 targets (fsr-driver-test fixture args, shared-graphics-overlay-test: known); srt-walker / taa pass
plainly. game-menu-test (new): every line, its lbppc.ini key, check box answers, frame rate cycle incl. one session
back to 30, online, keys not ours. Python 11 of 12 files pass (test_launcher_input "mouse settings", known);
test_settings_menu.py 8 tests on a synthetic script (section code, keys and branches, description functions, shape
refusals, 16-bit limit, lines vs the C++ table, .farc / map edit with each edit alone). Runtime C tests (mp3,
videodec, env-compat, trophies, file-edits) pass. WSL (own copy ~/lbppc-m12, gcc-14, -j4): build 0 errors, 0
warnings in the touched files; build.sh --test all but runtime-test posix_mutexes (known); game-menu-test passes.

Launches (US copy, RTX 4090, scripted pad through run.py as the launcher starts it, M-R10's way: my copy of mdrive,
logs only, frame dumps deleted unviewed; waited for M-R11's runs to end each time; lbppc.ini backed up and restored,
hash 8C9EB9F6 after every run). Route: pod, pause, down twice = Settings (down once = Quit Game; found with the trace in
m12-exp1/exp2), down to the PC heading by the cursor log, every line pressed.
- m12-pc5 / m12-pc6 (final names): all 14 lines reached; each press logged and changed lbppc.ini: frame_gen off -> fsr3
  -> off (no DLSS frame generation offered in this session, as the overlay's rule: dlssg_max_multiplier), Multiplier no
  change (2x only without DLSS), frame_rate_limit 60 -> 120 -> 0 -> -1 -> 30 ("(after a restart)" shown), each check
  box 0 -> 1 -> 0 under its key. No script error or new error line in the log; no exit or fault.
- m12-pc3 found the frame-rate save bug (`8c58c42`; pc5/pc6 end on 30).
- Clean close: m12-pc4, Quit Game from the pause menu: "Runtime: Quit Game chosen", run.py exit 0. After a Settings
  visit (pc5, pc6) the scripted route did not find Quit Game again (the menu seems to reopen on the last button; the
  driver never presses one up from an unknown place, Take Photo could be there), so those two were closed by the
  driver.
- Not run: EU (no copy); a card with DLSS frame generation; the frame rate line online (unit-tested only).

For Emre (PR findings): (1) the section's labels, presses and descriptions are fine on the merged tree; (2) the
Settings script had no version check beyond its shapes (kept; a hash like Quit Game's would be stricter); (3) the
frame-rate save bug above is not his, but his section showed it. For Ethan: label widths ("Frame rate: Match display
(after a restart)", "Mute when the game is in the background") need eyes; whether to keep Upscaler on this screen.

### PR #31 merge and the 0.2.0-beta1 packages (2026-11-30)
- Merged `pr31-in-game-settings` (M-R12) as `f852d02`: bbport_settings.cpp keeps their frame_rate_chosen (30 -> 60 ->
  30 saved) with the restart-aware never-both switch; the Settings screen's Frame generation line follows the
  combinable rule (never-both only with LBPPC_60FPS_WITH_FG=0) and its descriptions say frame generation adds its
  frames on top of the frame rate. Names: "Frame rate", "Mute when the game is in the background".
- Tests after the merge: C++ 36 of 38 (game-menu-test passes; fsr-driver-test, shared-graphics-overlay: known);
  Python 11 of 12 (test_settings_menu.py passes; test_launcher_input mouse: known); WSL build OK, build.sh --test all
  but runtime-test posix_mutexes (known), game-menu-test and test_settings_menu.py pass there too.
- Through the launcher (60, FG off; m11-pc, m11-pc3): "PC settings: added to the Settings screen", "section shown",
  no script error; pause, down twice, Settings, PC: a Frame generation press "Frame generation: FSR 3.1" and lbppc.ini
  frame_gen=fsr3 (m11-pc); then 120.0 presents/s with 60.0 game frames + 300 generated per 5 s (60 + FSR 3.1);
  a Frame rate press "Frame rate: 120" and lbppc.ini frame_rate_limit=120 (m11-pc3). Blind presses miss at times
  (m11-pc2 did not reach Settings; in m11-pc a down moved two lines), as M-R12 found.
- Windows: dist/LBPPC-0.2.0-beta1-windows.zip, 116,996,332 bytes, sha256
  ea99c2bf056d81643170a32d3edebfdbc13af6da0d6930dc8aefaa8fdd38c941; "Local paths: 0 found" (3 and 37 binaries);
  1252 entries (0.1.7-beta1 + scripts/settings_menu.py), none matching eboot / sprx / CUSA / farc / savedata /
  lbppc.ini / launcher.json / logs / cache.
- Linux: out/LBPPC-0.2.0-beta1-linux-x86_64.AppImage, 37,718,520 bytes, sha256
  c602b1e35d5ac3a586cc8f50e3a6d0961a5e6f2437e0a7752df5972f1a518fca; "Local paths: 0 found" (4 and 36 binaries);
  extracted 498 files, no game files, scripts/settings_menu.py in.
- Smoke start: unzipped to out/m-r11-pkgcheck, `LBPPC.exe --script run.py <dump>` (output piped, as the launcher
  does): game files all present, Quit Game and PC settings added, menu ready, ~28.6 FPS at the title on a cold
  pipeline cache, closed cleanly. Game exe ProductVersion 0.2.0-beta1. (A first try without a stdout pipe hit the
  windowed exe's missing stdout and was closed; not a player path.)
- Deleted: dist/LBPPC-0.1.7-beta1-windows.zip (+ .sha256), out/LBPPC-0.1.7-beta1-linux-x86_64.AppImage.
  out/m-r10-pkgcheck untouched.

## Trophy key (2026-11-30)

- Launcher Extras > Menus and trophies: a "Trophy key" row (masked field, Show/Hide, Save, status) and a one-line
  hint. Save writes shadPS4's keys.json beside lbppc.ini (TrophyKeySet.ReleaseTrophyKey, upper-case hex, 4-space
  indent, other contents kept; empty field = key removed), the file run.py already passes to scripts/trophies.py, so
  the names come on the next Play (trophies.py runs at every start).
- Pasted forms accepted (trophies.normalize_key): spaces, commas, colons, 0x per byte or whole, either case, quotes or
  braces; 32 hex digits or a "this has N" message. keys.json written by hand in those forms works too.
- Status: trophies.check_key decrypts the first two AES blocks of TROP.ESFM (the console copy in trophy/<id>/ first,
  as run.py) and wants 32 printable bytes starting '<': "Trophy names: on" / "No key: trophies still unlock, without
  names" / "This key doesn't open your game's trophy file" / "Key saved. It is checked once your game is set up."
  Rechecked when the Extras page opens.
- Privacy: keys.json is never in Make a report (filtered by name; the in-game F12 zip never read it); log_privacy
  replaces the key (env, beta.env or keys.json value, any case) and any TROPHY_KEY=/ReleaseTrophyKey value with
  <trophy key>, also with LBPPC_RAW_LOGS=1; run.py's "Test switches" line shows LBPPC_TROPHY_KEY=(hidden) and hides
  ignored beta.env lines that look like a key (before: the value was printed, then only caught if scrubbed).
- Tests: tests/test_trophy_key.py (synthetic TRP and key; in CI), tests/test_bug_report.cpp (keys.json beside
  lbppc.ini stays out). 11 new launcher texts, English only for now.

## Settings overlay (M-R13)

Worker M-R13, branch `merge-lbp3pc-b4` (shared worktree), built in its own `out/gpu-overlay`. Design:
docs/merge/SETTINGS-OVERLAY-DESIGN.md; Ethan's decisions (team agreed): Emre's 14 lines removed for one "PC settings"
button; look-0 players moved to the new look once; the Look list trimmed to three; seven pages for every look; steps
2-3 first (beta1 rebuild can be cut there), the rest as beta2 work in separate commits. Step 1 (launcher C1) is
another worker's. No game launched for steps 2-3; no picture viewed.

### Steps 2-3 (beta1 cut): the PC settings button and the open request
- `gpu/shim/bbport_menu_request.h/.cpp` (new, no ImGui): `Request(open, source)` from any thread (1 open, 0 close,
  -1 toggle; last one wins, two toggles cancel), `Take(open_now)` on the present thread, dropped (logged once) before
  the overlay's Init calls `SetReady(openers)`. `Openers()`: the overlay's names once ready, else from
  BB_MENU_KEY / BB_MENU_PAD (empty when only the launcher opens it).
- Overlay: `Render` takes the request under `imgui_mutex` before NewFrame and calls `SetOpen`; `Visible()` counts a
  waiting request; `SetMenuOpen` (menu file, window thread) now requests instead of calling `SetOpen` without the
  lock (the small race the design names). Log lines "Menu: opened (game menu | keyboard | controller | menu file)" and
  "Menu: closed".
- `bbport_game_menu.cpp`: one line, "PC settings"; description "Frame rate, frame generation, the window,
  controllers, the performance counter and more. Opens LBPPC's own menu; it also opens at any time with <openers>."
  (the clause is left out when no key opens it); press = `Request(1, "game menu")` (open, never toggle). Logs
  "PC settings (game menu): button shown" (once), "... pressed, menu asked to open", "cursor on ...".
- `settings_menu.py`: `LINES = ['button']`, the check-box frame and CHECKED gone; two shapes: 1 (default) the "PC"
  heading with the button inside (the shape M-R12 ran), 2 the button alone (`LBPPC_GAME_SETTINGS=2`, untried: needs
  the launch). `quit_menu.py` reads the switch (0 off, 2 alone, else 1). `probe.c`: `pc_settings_checked_install`
  (`0x82304b`) and its call removed; `bbgpu.h` loses `bbgpu_settings_menu_checked`; clash_check.py and CLASH.md
  updated.
- Tests: game-menu-test rewritten (request rules, label, description with and without openers, press asks once,
  old keys not ours); test_settings_menu.py 9 tests (both shapes, no check box / LBC key, shape 3 refused, switch 0
  and 2 through script_edits, runtime and probe.c match).

### Steps 4-9 (beta2): the row table, seven pages, the LBPPC look (menu_style=4, default)
- Row table `gpu/shim/bbport_menu_rows.h/.cpp` (no ImGui): 54 rows (id, page, label <= 34, description 20..200,
  state function: Live / AfterRestart / ThisSession / NextUse / Info / Greyed + the words). The (check) rows of table C
  confirmed by their readers: player_pad_version, keyboard_player, pad_background, gyro_sensitivity (runtime_pad.c
  every sample), discord_in_game (runtime_discord.c): live; the recording's settings: next recording. The overlay's
  rows take labels / descriptions / greying from it (`Describe`, `RowCheckbox`); a few labels shortened to fit 34
  ("Controllers in the background", "Mute in the background"; the launcher's names follow).
- Step 5: the counter is drawn while the Counter page is open (`MenuRows::CounterShown`); the LBPPC look's footer
  names what waits ("Frame rate: after a restart"; also "Mouse in Create mode" when switched on without its hooks,
  which also shows Apply and restart).
- Step 6: seven pages for every look (decision 5): Frame rate, Display (+ Picture), Controls (+ Players), Counter
  (nine readouts, "More readouts" closed, Appearance), Game (Trophies, save list, Discord, mute, menu look), Capture
  (Recording; free camera and teleport only with the hooks; "For bug hunting" closed: bug report, effect capture),
  About. lbppc.ini menu_tab = 20 + page; older builds' 0..9 open the page holding their rows (0, also the default,
  opens Frame rate); ShowTab keeps the old names as aliases. To leave the upscaler worker's Picture block untouched,
  it stays where it was in Menu(): `PagePicture` is now the Display page, whose window rows BeginPage draws first;
  Frame rate is a leading tab in the tab looks.
- Step 7: `gpu/shim/bbport_menu_skin.h/.cpp` (palette from launcher/lbppc_theme.py: NIGHT felt ~94 %, LIME
  stitching, Card tags, CREAM text, ORANGE focus / on, WARN amber, MUTED; pill switch, stepper, section sticker,
  description strip, prompt pills; look 3's blueprint painter moved here; layout numbers `LayoutFor`). Tool
  `menu-preview` (EXCLUDE_FROM_ALL; ImGui draw lists rasterized on the CPU, PNGs via miniz; no game, no GPU): pages
  at 1280x720, 1920x1080, 3840x2160 and a narrow 1000x720, checks: smallest text >= 15 px (the small sizes are
  clamped to 15 at 720p), sheet within 95 % x 92 %, every description <= 3 strip lines, every status <= 1 line,
  every label within the label column: 0 failed. Its PNGs (only our own menu on grey) were looked at once at 720p:
  readable, nothing cut off.
- Step 8: look 4 = the sheet layout (BeginSheet / EndSheet take a skin, not a copy): sidebar "LBPPC / Settings",
  icons only below 1100 px at scale 1, page entries not on the pad's path (L1 / R1 change page), Close button off
  the pad's path (Circle closes); the first row takes the focus on open and on page change (`FocusRule`); switches
  label-left / switch-right; ChoiceCombo of up to 6 values a stepper (left / right; ends stop); Hint() and
  Describe() fill the strip (pointer or pad focus; the last stays); Triangle (pad) opens "Apply and restart?" with
  "Unsaved progress is lost"; footer online line "Online: the game keeps running while this menu is open." Looks
  0-3 unchanged apart from the seven pages. Fonts missing: every look falls back to Plain (logged once).
- Step 9: menu_style default 4; `menu_style_seen` (Load: a file on 0 without it moves to 4 once; the launcher's
  Look list shows LBPPC for such a file and writes menu_style_seen=4 with any choice, so a Plain chosen there stays);
  the Look list LBPPC / LittleBigPlanet 3 PC / Plain (decision 3), looks 1 / 2 listed only while chosen
  (launcher_options.py `menu_looks`; lbppc_launcher.py's combobox: 8 lines changed, the only edit there).
- Tests: menu-rows-test (new: table limits, table C states, restart note, page mapping and aliases, counter rule,
  stepper, focus rule, the look move incl. "Plain stays"); perf-overlay-test updated (default look 4, 5 looks);
  test_launcher_options.py (menu_looks; names checked against the overlay and the row table). CI list: + menu-rows-test,
  menu-preview. C++ 44 of 48 targets pass (fg401-bridge-test, fg401-stress-test, fsr-driver-test args,
  shared-graphics-overlay-test: known); Python all but test_launcher_input "mouse settings" (known).
- **Part of M-R13 landed in d48b199** (the 60 fps / launcher worker's commit): the beta2 work above (row table, skin,
  menu-preview, overlay pages and look, settings look move, launcher Look list, tests, docs) was staged in the shared
  index when that commit was made from it. Not rewritten (coordinator's call). The beta1 cut stays `ee5be7c`.
- After it: the Frame rate row's online texts follow 0.2.0's rule (online runs the chosen rate; only
  LBPPC_60FPS_ONLINE=0 holds 30): "30 (online, LBPPC_60FPS_ONLINE=0)".

### Step 10: the launches (2026-11-30)
Through the launcher (out/tools/ldrive.py with the coordinator's launch rules: launch.lock, no LBPPC process, >= 6 GB
free; its own data dir out/m-r11-data, Ethan's lbppc.ini untouched), game exe from out/gpu-overlay (out/LBPPC-Game.exe
backed up and restored), LBPPC_TRANSLATE_TRACE=1, logs only, frame dumps deleted unviewed (0 left).
- m13-pc1 (default shape): pod, pause, Settings, PC heading, down, Cross: "PC settings (game menu): button shown",
  "cursor on PC settings", "pressed, menu asked to open", "Menu: opened (game menu)", "Menu: page frame_rate" (first
  open: Frame rate), menu file tab=counter "Menu: page counter", key E "Menu: page game" (Q / E in the LBPPC look),
  Cross and Down pressed while open: no Translate trace change (the game got neutral input), Esc "Menu: closed",
  then Circle twice backed out of Settings and pause (trace changes only then). lbppc.ini: menu_style 0 -> 4 and
  menu_style_seen=4 (the one-time move). No script error, no validation line, no fault; 60 FPS.
- m13-pc2 (LBPPC_GAME_SETTINGS=2, the button without heading): "button shown", no script error, but the blind route
  (down, down, up, Cross) did not reach it (no cursor line, no press): not shown to work, so the heading shape stays
  the default. Needs a route found with the trace, or Ethan's eyes.
- Not checked in a launch (no pictures, and ImGui gets SDL events, not the scripted pad): the look itself, the strip,
  controller focus, Triangle; those are for Ethan and the beta2 checklist.

## 60 fps by default, online too; the launcher keeps in-game frame rate changes (2026-11-30)

- Ethan: "60 FPS should be default". No frame_rate_limit line now means 60: scripts/frame_rate_env.py DEFAULT_LIMIT,
  BbSettings::FrameRateDefault (Values::frame_rate_limit{60}), launcher FRAME_RATE_DEFAULT. An explicit
  frame_rate_limit=30 stays 30. The launcher never writes the default into a file without the line.
- Written-by-default 30: the merge betas' launcher (0.1.7-beta1 from 92dac97, and 0.2.0-beta1) wrote
  frame_rate_limit=30 on every save, chosen or not (0.1.7: even over another value while frame generation was on);
  0.1.5 and older never wrote the key, and the game's Save writes it only when the menu changed it. So once per
  launcher.json (marker frame_rate_default=60 in launcher.json), a frame_rate_limit=30 is dropped from lbppc.ini
  (forget_written_frame_rate). A tester who chose 30 on purpose gets 60 once and picks 30 again; after that it stays.
- Online at 60 by default (Ethan's co-op test: "works like a charm"): LBPPC_60FPS_ONLINE=0 brings back online at 30
  (frame_rate_env.online_at_30, BbSettings::FrameRateOnline, runtime_lbp3_60fps.c's guard). Online the free camera's
  hooks stay off (frame_rate_env sets LBPPC_FREECAM=0 online; the 60 fps hooks bring them with them, LBP3_FREECAM=0
  skips them), so free camera, teleport and Create mouse stay offline-only. packaging/beta.env: the opt-out line,
  commented. Not changed: the in-game menu texts shown only online with the opt-out (bbport_overlay.cpp "30 (online)",
  "Online the game runs at 30 ... until co-op at 60 has been checked.") belong to the overlay redesign.
- Slow-PC rules unchanged (LBPPC_60FPS_SLOW_START, LBPPC_60FPS_SLOW_PC off): a weak PC now starts at 60 and stays
  there however slow (the game steps fewer than 30 times a second: slow motion, not dropped frames), until the
  player picks 30 or turns a Debug-page rule on.
- Design C1 (docs/merge/SETTINGS-OVERLAY-DESIGN.md step 1): _save_settings wrote frame_gen= and frame_rate_limit= from
  the lists the launcher loaded at its start, so finished() -> refresh_game() -> store() undid in-game changes. Now
  each key is written only when the launcher's value differs from what it last read from or wrote to lbppc.ini
  (_INI_SYNCED); finished() re-reads both (reload_ini_choices: lists, the custom-limit entry, hints) and the Extras /
  Controls checkboxes (IniSwitches.reload) before refresh_game(); Make a report reads without resyncing. Those two
  keys are the only lbppc.ini lines save_settings writes; the other launcher controls write their line at the click
  (latest wins). Left: the game's own Save writes frame_gen= from its memory, so a launcher change made while the
  game runs is replaced if the game saves later (the game's is then the latest).
- Tests: tests/test_frame_rate_env.py (default 60, online, opt-out, free camera online), tests/test_launcher_ini_sync.py
  (game change kept, launcher change written, latest wins, custom kept, default not written, the one-time drop),
  tests/test_settings_union.cpp and test_graphics_settings.cpp (default 60, FrameRateOnline opt-out).

## Temporal upscalers (M-R12)

Worker M-R13 (upscalers), 2026-11-30, branch `merge-lbp3pc-b4`. Ethan: "DLSS and FSR support too."

### What happened before this step, per upscaler (LBP3)

| Upscaler | Where offered | What ran | Inputs it got |
|---|---|---|---|
| FSR 1 | launcher "Upscaling (FSR 1)" | the presenter's EASU + RCAS on the finished picture (`BB_FSR1`) | the display image only; works |
| FSR 3.1, FSR 4 / 4.1.x, TAA, DLSS | in-game menu, dev only (`LBPPC_UPSCALER_MENU`), and M-R6's menu-file commands | **nothing**: LBPPC's `TemporalUpscaler` runs only before Bloodborne's compute shader `0x9a9cf8a9` (`OnDispatch`) or on an RGBA16F scene colour (`OnSceneColor`); LBP3 has neither. Their profile hooks (`OnPixelShader`, F108 `OnDisplayPass`, F114 `SrDisplayDepth`, F51 RESOLVEDCOPY) were neutral stubs since G1 | none. M-R6's "switched live without crash" switched a setting nothing read |
| DLSS FG / FSR 3.1 FG | launcher, menu | frame generation | depth, motion vectors and camera from LbpCamera at the scene-end marker; the picture before the UI at FinalComp's end: these work |

Missing for the temporal upscalers: (1) a point where the colour before post / UI is handed over (Bloodborne's trigger
never fires); (2) jitter: `OnFrameStart` made a Halton jitter (the lbppc.ini default `upscaler=fsr3` made `Active()`
true), but a draw is jittered only when its depth is CameraMotion's scene depth, which LbpCamera names only at the
scene's end, so no scene draw was ever jittered; (3) a scene below the output with the UI at the output:
`LBPPC_RENDER_RES` sized every target including the display buffers; (4) camera-cut resets beyond LbpCamera's own
"no matching draws" cut. Motion-vector scale and jitter sign were already right (camera_motion.comp: render pixels,
previous minus current, jitter removed), as frame generation shows.

Their path (sethlikepie's tree, 0b07b21): the scene profile names the scene colour / depth by vertex shader hash
(8af210a5 main, ed24e101 pre-pass) so the jitter lands on the scene draws; native AA before the post composite
(ps 33c89263) on the RGBA8 scene colour, written back with the scene alpha and copied to the SMAA target (F51
RESOLVEDCOPY); super resolution (F108/F109) with display buffers at the output size (their "Output Resolution"
eboot template), the upscale at the display pass, F114 output-size UI depth, F116 guided alpha, F90 cut reset.
Their camera is the profile's world-to-clip constants (`camera_motion_vp.comp`) and their object motion.

### Decision (PLAN row 3): combination

- **Camera and motion vectors: ours** (LbpCamera + LBPPC's object motion, `camera_motion.comp`). Frame generation
  has used exactly these since 0.1.6; one camera for both keeps FG's inputs unchanged and FG + upscaler consistent.
- **Scene targets, trigger, jitter and the super-resolution structure: theirs**, the only LBP3 implementation, tuned
  in their playtests (F64 small-draw jitter, B2-SMOKE depth-only draws, F108/F109/F114/F116, F90 cut reset). A new
  switch `LBPPC_UPSCALE_PROFILE=lbp3` (`SceneProfile::UpscaleProfile`) turns on only these; their object motion
  (`LBP3_UPSCALER_PROFILE`, `Lbp3()`) stays off. Their camera stays behind `LBPPC_LBP_CAMERA=0` +
  `LBP3_UPSCALER_PROFILE=lbp3` for A7.
- Cut reset: their thresholds (150 units and 6x the last step, or 6 degrees and 6x) on LbpCamera's frame step
  (`CameraMotion::FrameStep`), plus LbpCamera's own cut.
- Their F51 STABLEDEPTH and F61 OVERLAYAA (both off by default in their tree) not taken.

### Built

- `src/probe.c` `LBPPC_OUTPUT_RES`: display buffers above the render size (same aspect), the six display-size reads
  of their template moved to the render-size immediates, GPU heap grown by their heap:320 rule; window at the output.
- `vk_temporal_upscaler*.cpp`: native AA (Run on the RGBA8 scene colour, LDR merge, resolved copy) and F108 super
  resolution (`vk_temporal_upscaler_lbp.cpp`, ported, GPL-2.0-or-later); FSR 3.1 context without HDR flags for LDR,
  far plane from LbpCamera's projection; the choice resolved against the GPU at start (FSR 4: 4.1.2 driver / DX12
  bridge, else INT8, else 4.1.1; unavailable FSR 4 or DLSS -> FSR 3.1); `upscalers.ini` written for the launcher.
- `gpu/shim/lbppc_upscaling.h`: choices, quality modes (Native AA 1.0, Quality 1.5, Balanced 1.7, Performance 2.0 per
  axis), render sizes, Halton jitter, cycle length 8 x (output / render)^2, availability, restart rules.
- lbppc.ini `upscaling` / `upscaling_quality`; `scripts/upscaling_env.py` in run.py (start and menu restart). No line
  = as before (nothing temporal; default unchanged: Ethan decides defaults).
- Launcher Game page: one Upscaler list (Off, FSR 1, FSR 3.1, FSR 4, DLSS) with Quality (temporal) or Sharpening
  (FSR 1) beside it only when it means something; entries this PC can't run are named so ("FSR 4 (not on this
  GPU)", "DLSS (not installed)") with the reason in the hint. In-game menu (Picture): the same choice and Quality;
  FSR 3.1 / FSR 4 / DLSS switch live at the same quality, the rest "Applies after a restart".
- Purely GPU-side: the render size and display size patches change no game state (same aspect, the online aspect
  rule unchanged).

Licences: DLSS: NVIDIA's DLSS SDK licence lets an application redistribute the DLSS runtime DLLs with its notice;
LBPPC's packaging is unchanged here (`import_dlss.py`, `build_dlss.sh`). FSR 3.1 / FSR 4: AMD FidelityFX SDK, MIT.
No binaries added in this step.

### Launches (RTX 4090, 240 Hz display; output 2560x1440 windowed; numbers only, dumps deleted unviewed)

Program: a `git archive HEAD` snapshot built in out/m13-build (the worktree's menu was mid-redesign), run through its
run.py with LBPPC_DATA_DIR = this worktree (prepared game), `LBPPC_UPSCALING` / `LBPPC_UPSCALE_QUALITY` as a
tester's switches; launch.lock held per run; lbppc.ini restored after each. Sharpness = mean |Laplacian| of the shown
frame (grey, 0..255); change = mean |difference| between consecutive dumps (1.5 s apart in the pod, 3.3 s while
running in the airship level); "pod distance" = the route's match to the pod reference (64x36 grey, 0..255).

| Run | Scene -> output | FPS (game) | Val. errors | Sharpness | Change | Pod distance | Notes |
|---|---|---|---|---|---|---|---|
| m13-pod-off (30) | 2560x1440 native | 30.0 | - | 4.68 | 2.44 | 0.5 | the game's SMAA only |
| m13-pod-dlssq (30) | 1706x960 -> 2560x1440 | 30.0 | - | 2.86 | 2.15 | 0.5 | F108 run, display pass redirected |
| m13-pod-dlssn (30) | 2560x1440 (DLAA) | 30.0 | - | 3.41 | 1.99 | 0.5 | |
| m13-pod-fsr3q (30) | 1706x960 -> 2560x1440 | 30.0 | - | 3.35 | 1.58 | 0.9 | |
| m13-pod-fsr3n (30) | 2560x1440 (native AA) | 30.0 | - | 4.41 | 1.84 | 0.8 | |
| m13-pod-fsr4p (30) | 1280x720 -> 2560x1440 | 30.0 | - | 2.98 | 1.40 | 0.9 | INT8 files missing -> FSR 3.1 at the first frame: fixed (a059156) |
| m13-pod-val (60) | DLSS Quality | 58.0 | **0** | 3.01 | 1.78 | 0.5 | validation layer 1.4.363 |
| m13-pod-valf (60) | FSR 3.1 Native AA | 57.8 | **0** | 4.54 | 1.89 | 0.9 | validation layer 1.4.363 |
| m13-air-off (60) | native | 59.2 | - | 4.45 | 11.98 | 0.5 | airship level, running |
| m13-air-dlssq (60) | DLSS Quality | 59.1 | - | 2.61 | 11.51 | 0.4 | 7,200 SR runs, 9 cut resets (the game's own cuts) |
| m13-air-fsr3q-fg (60) | FSR 3.1 Quality + FSR 3.1 FG | 59.0 | - | 2.81 | 11.17 | 1.0 | 120.0 presents/s |
| m13-air-dlssq-dfg120 (120) | DLSS Quality + DLSS FG | 106.0 | - | 2.61 | 12.87 | 0.4 | 213.6 presents/s, 14,400 SR runs |

No exit, fault or device loss in any run. Lower sharpness with upscaling is expected (fewer rendered pixels, and the
anti-aliasing removes stair-step edges the Laplacian counts); the still pod's frame-to-frame change is lower with
every temporal upscaler than without (1.4-2.15 vs 2.44: less shimmer). The upscaler's camera cut resets fall on the
60 fps code's own cuts (same frames). Not run here: FSR 4 on a Radeon RX 9000 (none on this PC), a real ghosting
measure (needs motion-compensated comparison; Ethan's eyes, A7), FSR 1 (unchanged code).

## Triage fixes (M-R14, 2026-11-30)

From docs/merge/0.2.0-TRIAGE.md (its status column updated). Own build dirs out/gpu-triage (compile check of the
working tree) and out/gpu-triage-head (a `git archive` copy of HEAD 20ebdd5 in the scratch folder, submodules by
junction, so the other workers' unfinished edits were not in it); -j4, free memory 7.7-8.5 GB throughout.

1. **Players on this PC (#45), `20ebdd5`.** Launcher Controls > Controllers: "Players on this PC" 1/2/3/4 (the code
   supports 4: runtime_pad.c MAX_PLAYERS), lbppc.ini `local_players`, default 1. run.py ->
   scripts/local_players_env.py -> `LBPPC_LOCAL_PLAYERS` at start and at a menu restart; a tester's own
   `LBPPC_LOCAL_PLAYERS` wins; log header "Players on this PC: N". The in-game Players page text now names the
   launcher choice (two strings in PlayersRows, bbport_overlay.cpp; a minimal edit, the overlay redesign may move it).
   What works (code + one launch): players 2-4 each take a further controller (player 1 keeps keyboard, mouse and its
   controller), log in as "<name> (n)" guests while connected, light bar per player, Insert > Players picks
   controllers. Not for players 2-4: keyboard, mouse, BB_PAD_FILE, recording. Online: guests get no NP state of their
   own; never tested (no real-server sign-ins with test accounts) -> the hint says "Not tested online yet".
   Tests: tests/test_local_players_env.py 5/5 (in Windows CI), test_launcher_options 4/4, test_frame_rate_env pass;
   launcher screenshots of the Controls page at 1 and 2 (scratch data folder, synthetic lbppc.ini).
   **Launch tri1** (HEAD copy, US copy, RTX 4090, own data/user folder, `local_players=2`, `keyboard_player=2` so
   player 2 is present without a second controller; one DualSense connected; logs only, no dumps): header "Players
   on this PC: 2", "Runtime: 2 local players", "UserService event LOGIN user 2", "pad opened for user 2 (its own
   controller)", **"Place: In the Pod / 2 players"** (the game counted two players), 30.0 FPS in the pod, 437
   draws/frame, no fault; ended by the driver at 150 s. Not shown: a second real controller (only one here).
2. **Ultrawide prompts (#98): not fixed.** The stretch is about 2.389/1.778 = 1.34, so those prompts are laid out on
   a fixed 16:9 width that is neither the canvas (0x1060a04) nor one of the six centre constants probe.c already
   moves. Finding it means tracing the prompt widget's code and checking the result at 21:9 by eye, which a worker
   cannot (no pictures). Known issue added to release-0.2.0.md.
3. **Create mode lines (#104, #40, #74): no launch.** Create mode is not reachable offline by script (R1 notes
   above), and the check needs eyes for the open outline. Code re-checked: PrimitiveType 18 (LineLoop) is in both
   switches of liverpool_to_vk.cpp, the shader recompiler's primitive switches only see it as a geometry shader's input (the players' logs name the topology switch, now
   handled), no other UNREACHABLE for it. Tester whitenoises confirmed the background case on beta 1; checklist
   line added to beta-0.2.0.md (colour selector, background, Popit on the moon, outlines closed?).
4. **Weak PCs.** Built: Resolution hint "Lower runs faster on a slow PC; wider than 16:9 shows more."; release notes
   known issue with the slow-PC settings (Frame rate 30, Frame generation Off, 1280 x 720 + FSR 1); beta checklist.
   No default changed. **Proposal (not built; the Game page rows are being changed by the frame-rate and upscaler
   workers now):** a "Slow PC settings" link under the Settings panel that sets Resolution 1280 x 720, Upscaling
   FSR 1 (medium), Frame rate 30, Frame generation Off in one click and says what it changed; and on the first start
   on a GPU that Vulkan reports as integrated (bb-gpu-capabilities), a one-time notice offering it. Bigger, for
   Ethan: LBPPC_60FPS_SLOW_START on by default for integrated GPUs (a default change), a published minimum /
   recommended line (needs a measured iGPU run), and the renderer rework (P3 rows) for real gains.
5. **Intel (#86, #36, #48, #92): no code change.** From the triage text only: #92 is the igc64.dll compiler fault
   d33ca07 already catches (thread-local recovery point; both game pipeline kinds go through GuardedCompile). #86 is a
   device lost after a 3 s GPU wait with FSR 3.1 frame generation on an Ice Lake UHD on driver 101.2141 (2022): a
   Windows GPU timeout, cause not in the logs, so no safe fix. #36/#48 (Arc 130V) have no 0.2.0 log. What we need from
   them (in beta-0.2.0.md): a 0.2.0 report with Frame generation Off, then with Intel's newest driver; the driver
   version and GPU name (the log header has them); whether it dies at the title, the intro or the first level; for a
   device lost, the "Compiling at the fault" lines and the last "Frame stats" line before it; Windows Event Viewer >
   System, a Display "4101" (driver stopped responding) entry at that time.

## M-R15 (2026-11-30): Slow PC settings, launcher-path checks, 0.2.0-beta1 repackaged

Worker M-R15, the only worker in this worktree. Game exe rebuilt from HEAD (`150d666`, -j4) into out/gpu and copied
to out/ (out/LBPPC-Game.exe was 1:20 AM's, before the upscalers and the overlay redesign).

- **Slow PC settings** (`3fce1f2`, triage item 4's proposal): a "Slow PC settings" link on the Settings panel's title
  row (Game page) sets Resolution 1280 x 720, Upscaler FSR 1, Frame rate 30, Frame generation Off (LO.SLOW_PC); only
  what differs changes; each changed list's hint says "Was <old> before Slow PC settings." (green) until that list is
  changed again or the game has run; status "Slow PC settings: N changed". One-time offer: at launcher start (not
  --play), scripts/vulkan_check.py in a process of its own (BB_GPU_ID from the environment or beta.env, as the game
  picks); type "integrated" -> card "Integrated graphics" (Use slow PC settings / Keep mine); launcher.json
  slow_pc_offer = offered / not needed (a check that found no card asks again next start). No default changed; the
  slow-PC rules untouched. Tests: test_launcher_options.py +2 (changes, values in the lists, defaults kept;
  integrated_gpu). Checked in the launcher UI (pictures of the launcher only): the link on a default folder (4
  changed, four green hints, frame rate changed back -> its note gone), the card with BB_GPU_ID=1 (the Radeon iGPU)
  and Use -> 4 changed, slow_pc_offer=offered; on the 4090 slow_pc_offer=not needed. Launcher strings +23 (English).
- **Through the launcher** (out/tools/r15drive.py = ldrive.py on a fresh data folder out/m-r15-data made for this:
  launcher.json with only the game folder and notice/Discord off, no lbppc.ini; saves from m-r1-save-src; the game
  closed by WM_CLOSE so the launcher's finished() runs; out/tools/r15ui.py reads the launcher window's state):
  | Run | Result |
  |---|---|
  | m15-default (fresh folder) | "Frame rate: limit 60, extra frames on, frame generation dlss too" (the launcher's frame_gen default is dlss); pod 60.0 game FPS, 120.0 presents/s, p99 9.1 ms; no fault |
  | same run, menu file frame_rate_limit=30, frame_gen=fsr3, save; window closed | launcher exited 0 by itself; lbppc.ini 30 / fsr3; reopened launcher shows Frame rate 30 (original), Frame generation FSR 3.1 (design C1 holds through the player's path) |
  | Upscaler lists (4090) | launcher: Off, FSR 1, FSR 3.1, FSR 4 (not on this GPU), DLSS (NVIDIA RTX); upscalers.ini fsr3=ok, dlss=ok, fsr4="the FSR 4 model files are not installed". Menu (code): FSR 4 greyed with "- needs an AMD Radeon RX 9000 GPU" (the overlay does not get the files reason) |
  | m15-dlssq (launcher: DLSS, Quality, 60, FG off) | "F108 super resolution 1280x720 -> 1920x1080", 60.0 presents/s, p99 17.65 ms; no fault |
  | trophy key, no key | launcher "No key: trophies still unlock, without names"; log "trophies: 38 (no names: no trophy key)" |
  | Players on this PC | row present, 1 |
  | look | lbppc.ini menu_style=4 after the first start; launcher Look "LBPPC" |
  | m15-pc .. pc5 (PC settings button) | NOT reached: the blind pause-menu route lands on Quit Game or back on Resume (the cursor positions share translate key sets; one Quit Game press each time, never two within 3 s). The Settings screen and "button shown" were reached in pc3; no press of the button. M-R13's m13-pc1 is the last proof |
  last_run.log is written through a buffer, so a live log wait (r15drive.py stepto) does not see lines in time.
- **Tests (Windows):** C++ 44 of 48 (fg401-bridge-test "FAIL Supported ML provider selection failed",
  fg401-stress-test "FAIL ML-FG requires Win32 memory/fence interop", fsr-driver-test "Assertion failed: argc == 3 ||
  argc == 4", shared-graphics-overlay-test "Assertion failed: text.find("FSR 4.1 Settings") != std::string::npos":
  all known); menu-preview 12 PNGs, 0 checks failed; runtime C tests (mp3, videodec, env-compat, trophies) pass;
  Python 17 files, all pass but test_launcher_input "mouse settings survive writing and reading" (known).
- **Linux: not built.** Starting the WSL VM alone took free memory from 7.4 to 5.2 GB (below the 6 GB rule); WSL
  shut down at once (7.7 GB after). The old AppImage (packaged at `8c9d005`, before the trophy key, 60 default,
  overlay, upscalers) is renamed out/LBPPC-0.2.0-beta1-linux-x86_64.AppImage.stale-8c9d005 so it is not uploaded by
  mistake. Needs a reboot (the zombie-process leak) and then the WSL build, build.sh --test and package.sh.
- **Windows package:** dist/LBPPC-0.2.0-beta1-windows.zip, 117,089,056 bytes, sha256
  2a3c05c0aaebded3590098286f40021b9181cc3a017bed3886bb6e13d22f1fbe (.sha256 beside it); "Local paths: 0 found" (3 and
  39 binaries); 1254 entries, none matching eboot / sprx / CUSA / farc / savedata / lbppc.ini / launcher.json /
  keys.json / logs / cache / user; beta.env all comments; no trophy-key-like text. Unpacked to out/m-r15-pkgcheck and
  started once through its LBPPC.exe --play (its own user folder with only the game path): game exe ProductVersion
  0.2.0-beta1, "Frame rate: limit 60", title screen, closed by its window, launcher exit 0.
- **Deleted** (worker build dirs and snapshots): out/gpu-overlay 2.52 GB, out/gpu-triage-head 0.83 GB, out/m13-build
  0.83 GB, out/m13-src 0.36 GB, out/gpu-triage 0.28 GB, out/m-r1-save-tri1 (< 1 MB); also the worktree root's stray
  upscalers.ini (an M-R13 run's) and bug-report-test-data/ (this run's test). out/m-r11-pkgcheck, out/m-r10-pkgcheck
  untouched.

## Menu feedback (M-R17, 2026-11-30)

Ethan's feedback on the in-game menu at 2560x1440, and online mouse / free camera. Branch `merge-lbp3pc-b4`, local
commits only; no game launched (Ethan was playing), no game picture viewed; menu-preview PNGs (our menu on grey) were.

- **Clipping (why the checks passed):** M-R13's menu-preview never ran the overlay's layout. It hand-drew its own copy
  (rows `body_px + 18k` high, its own footer) and silently skipped rows that did not fit, and its checks were formula
  checks of `MenuSkin::LayoutFor`. The game stacked the footer with ImGui item spacing the sheet had not budgeted
  (`footer = frame + 34k + strip`, about 25k short at the theme's 9 px spacing: the prompt row ran under the page's
  padding), drew ImGui widgets at the scaled style (frame height + spacing), and scaled an already-scaled style on
  every resize. DPI is not a separate path: the menu scales with the swapchain's pixel height; mouse positions are
  pixel-density corrected.
- **Fix:** `gpu/shim/bbport_menu_sheet.h/.cpp` (ImGui + skin + rows): one layout the overlay and menu-preview both run,
  every rectangle computed first (tab bar, body, strip, footer with a second line for the frame rate and the note),
  labels cut with "..." and reported, text wrapped at the body's edge, the sheet 92 % of the window's height, a lime
  scrollbar, the style rebuilt from unscaled on resize (`ScaleFor` / `ThemeStyle` / `ScaleStyle`).
- **Top tab bar:** the sidebar is gone (both sheet looks): L1 / R1 (Q / E without a pad) glyph pills at the bar's
  ends, clickable like the tabs; tabs show icon + name, the open one's name only, or icons only, whichever fits;
  Quit game and Apply and restart moved to the footer.
- **Rows that could not be selected:** `MenuSkin::Switch` / `Stepper` were `InvisibleButton`s, which ImGui leaves out of
  navigation unless `ImGuiButtonFlags_EnableNav`: every switch (the whole Counter page, Fit to display, Bloom, ...)
  and stepper was unreachable by controller and keyboard. Fixed, steppers own left / right while focused (nav would
  move away), a label click flips its switch, and the first row's focus is visible at once (`SetNavCursorVisible`:
  else ImGui spends the first Cross on showing the cursor; found by the walk).
- **menu-preview** now: 17 window sizes (1280x720 to 5120x1440, 3440x1440, 2560x1080, 1366x768, 1024x768, 800x600,
  640x480, odd windows), each page with a controller and a keyboard footer (worst case: restart + three notes +
  online), fails on any item outside its panel; strip lines; then a controller walk on every page at 1920x1080,
  1280x720 and 800x600 (Down from the first row reaches every row; Cross / left-right / slider / list changes each).
  0 failures.
- **Stats:** the Counter page is "Stats" (menu, launcher panel and hints, docs); page key `counter`, ini keys and
  `menu_tab` numbers unchanged, `stats` also names the page.
- **About:** `MenuRows::About` (menu-preview lays it out): one project made and owned by its team as equals; upstream
  credits stay (Built with, README); the licence line said GPL 2.0 but LICENSE is GPL 3.0: fixed. README credits and
  licence lines, release notes, tester guide and message reworded the same way. Look names: Blueprint, Dark, Craft.
- **PC Settings in the pause menu:** `quit_menu.py pause_edit` (see CLASH.md M-R17); the Settings screen untouched by
  default; `LBPPC_GAME_SETTINGS=0` none, `=settings` / `=2` the M-R13 button. Checked offline on the local 1.28 script
  (90 instructions, branches inside each button, other functions unmoved, 31,235-byte script). Needs a launch.
- **Mouse / free camera online:** frame_rate_env no longer keeps them off online; `LBPPC_MOUSE_FREECAM_OFFLINE_ONLY=1`
  does (also greys the rows). Found: the free camera is render-only (camera block swapped per present and put back)
  except **Pause**, which skips this PC's sim steps: ignored online now (runtime + greyed row). **Not purely local:**
  the Create mouse writes the Popit cursor point (and, holding, poppet speed settings) into game memory before each
  step on one PC, and teleport moves Sackboy with the game's own TeleportSackthings from the host; online steps in
  lockstep (probe.c "The game diverged"), so these can put co-op out of step. PLAN row 31 had this as A/B A8. Needs a
  co-op test before 0.2.0 ships.
- **Online default narrowed (for beta1, safety):** only the free camera works online by default (drawing only; Pause
  still ignored online). The Create mouse and teleport are offline only unless `LBPPC_MOUSE_ONLINE=1` (beta.env,
  commented: "co-op test: Create mouse and teleport online"): runtime_lbp3_mouse.c turns the mouse off online,
  runtime_lbp3_60fps.c `tp_online_blocked` refuses teleport requests online, frame_rate_env.create_mouse no longer
  installs the hooks for the mouse online (logs "offline only for now"), menu rows grey Mouse in Create / Teleport
  ("Offline for now: online it could put co-op out of step."), launcher greys the mouse switch ("Offline for now").
  `LBPPC_MOUSE_FREECAM_OFFLINE_ONLY=1` still makes all three offline only.
- **M-R18 (Ethan, testing 0.2.0-beta1: "the mouse mode toggle still does not let you enable it with online play"):**
  the Create mouse is on online by default again, with a note in the launcher ("Online: new, tell us if co-op goes
  out of step", amber, beside the switch while Online is ticked) and in the menu's Controls page / row strip.
  `LBPPC_MOUSE_ONLINE=0` keeps it offline only; `LBPPC_MOUSE_FREECAM_OFFLINE_ONLY=1` stays the kill switch for all
  three. Teleport stays offline only: it is not the mouse's mechanism (the mouse writes the Popit cursor point before
  a step; teleport calls the game's TeleportSackthings from the host and moves a player's body), so it got its own
  co-op test switch, `LBPPC_TELEPORT_ONLINE=1` (was `LBPPC_MOUSE_ONLINE=1` for both).
- **Motion blur on Sackboy's idle (investigated, nothing changed):** likely causes, in order: (1) DLSS frame
  generation interpolating skinned animation: object motion vectors come from object matrices, not per-bone skinning,
  so a breathing / swaying Sackboy is blended along wrong vectors; (2) the 60 fps mode 23 interpolating bones between
  30 Hz poses (and FG on top: 4 pictures per sim step); (3) the game's own camera motion blur (camera only; the 60 fps
  mode spans it over the half step); upscaling is off, so no TAA / DLSS SR. A/B: Frame generation
  Off; `LBPPC_60FPS_WITH_FG=0` (FG over 30); Frame rate 30 (original); `BB_OBJECT_MOTION=0` (camera-only vectors);
  `LBPPC_60FPS_BLUR=0`; `LBPPC_60FPS_HOLDMASK=1` (creature animation held on the extra frame); all beta.env lines
  (runtime_env_compat maps LBPPC_X to the LBP3_X the runtime reads).
- **Tests:** C++ 29 of the CI list pass (incl. menu-rows-test, game-menu-test, menu-preview, perf-overlay-test);
  Python all but test_launcher_input "mouse settings" (known). Game exe built (out/gpu, 0 warnings in touched files).
  Not run: WSL build, fg401 / fsr-driver / shared-graphics-overlay tests, any launch.

## DLSS smear report and DLSS 4.5 (0.2.0-beta1 tester, RTX 5070 Ti, 4K; 2026-11-30)

Report: DLSS Quality and DLAA "really smeary": Sackboy clear, textured surfaces (cloth tiles, grass, mesh basket)
smear into themselves. Owner: also a slight blur on Sackboy's idle (upscaling off: see M-R17's list). Tester log
(out/tester-reports/b1-monstertrex/x/last_run.log): DLSS Quality 2560x1440 -> 3840x2160, F108 super resolution, 60 fps
extra frames on (mode 23), 30 passes/s = 60 SR runs/s (run 3600 and run 7200 about 60 s apart: the real AND the extra
frame of each pass go through DLSS), 2 camera-cut resets, LOD bias -0.58 (= log2(1/1.5), as meant).

**Cause: not found by numbers yet. No launch was possible:** the owner's LBPPC launcher (out/m-r18-pkgcheck) stayed
open from 18:00 to past 20:15 (the rule: no launch while any LBPPC process runs), and free memory was 5.8-6.7 GB (7 days
up, the zombie leak; reboot first). What the code shows (all inputs are the ones FSR 3.1 gets too, so a wrong shared
input would smear FSR 3.1 the same way; the tester did not try FSR 3.1):
- Jitter: Halton(2,3) in render pixels, put on the scene draws as a viewport shift of +j (content moves +j, x right,
  y down; vk_rasterizer.cpp). FSR 3.1's shaders read jitter that way (ffx_fsr3upscaler_accumulate.h
  `fLrUvJittered = fHrUv + Jitter() / RenderSize()`), so sign +1 is right for FSR; DLSS gets the same value. NVIDIA's
  Streamline docs only say "pixel space" (no sign); not proven for DLSS.
- Camera vectors (camera_motion.comp): previous minus current, render pixels, both positions unjittered: no jitter in
  the vectors. Object vectors (emit_spirv_special.cpp): clip positions from the vertex shader (unjittered), previous
  minus current, viewport scale: right. LbpCamera reads the camera from the drawn WVPs, so 60 fps extra frames
  (interpolated camera) get their own camera.
- DLSS flags: MVLowRes, MV scale 1 (pixels), depth not inverted (LBP3: 0 near, 1 sky), LDR (no auto exposure): right.
- **Found, proven by code: DLSS was the only upscaler with no sharpening.** DLSS has ignored InSharpness since 2.5.1;
  ExtraSharpen only adds sharpness above 1.0 for anything but FSR 4, so the menu's Sharpness (0.30 default: RCAS in
  FSR 3.1) did nothing with DLSS. M-R13's pod numbers fit: mean |Laplacian| off 4.68, FSR 3.1 native AA 4.41, DLAA 3.41;
  FSR 3.1 Quality 3.35, DLSS Quality 2.86. Softness, not smear: it does not explain "smears into themselves".
- Still open hypotheses, in order: scene draws that miss the jitter (only draws into CameraMotion's scene depth get it;
  texture detail drawn by an unjittered pass blurs on static pixels while moving ones such as Sackboy stay sharp:
  exactly the report), DLSS's jitter sign (FSR's is right), wrong vectors on the 60 fps extra frames.

**Built (commit below):**
- DLSS 4.5 by default (owner): lbppc.ini `dlss_model` 0 now = DLSS 4.5, preset M at DLAA / Quality / Balanced /
  Performance and L at Ultra Performance (lbppc_upscaling.h `DlssPreset`); `dlss_model=1` = NVIDIA's own choice
  (preset 0: K at DLAA / Quality / Balanced, the old default); 5/6/10..13 = E/F/J/K/L/M as before;
  `LBPPC_F113_DLSS_MODEL` still overrides (letters too). The bridge (lbppc_dlss.dll) puts the asked value on every
  quality's hint key and the feature is made for one quality, so this needs no bridge rebuild. nvngx_dlss.dll is
  310.9.1 (has the 4.5 models). NGX cannot report the preset in use: the DLL has only the `DLSS.Hint.Render.Preset.*`
  keys (no Get key); the log says what was asked ("DLSS: model asked: M (transformer 2, DLSS 4.5) (dlss_model 0,
  Quality)") and `LBP3_GPU_PROFILE=1` now has an "upscaler Run (DLSS)" label ending at the upscaler, so K vs M shows as
  GPU time. The in-game menu has no DLSS model row (the option table in lbp3_menu_options is updated, 8 entries).
  Not built here: no MSVC / DLSS SDK on this PC (packaging/windows/build_dlss.sh needs both).
- DLSS gets the menu's Sharpness through the host sharpener (the full 0..2 range, as FSR 4); `LBPPC_DLSS_SHARPEN=0`:
  none, as before. (First committed off; on after the measurements below.)
- Diagnostics: `BB_DUMP_TRIGGER=<file>` (+ `BB_DUMP_FRAMES`) now also dumps the LBP3 profile's upscaler inputs (input,
  motion, output, depth of consecutive frames) with an "Upscaler dump N: ... jitter x y, reset, camera step, jitter
  sign" log line.
- Test: lbp-upscaling-test (DlssPreset per quality, dlss_model 1 kept, unknowns -> 0): passes. Game exe built
  (out/gpu, -j2, 0 errors, no warnings in the touched files), copied to out/.

**Launch kit (ready, not run):** out/tools/smeardrive.py (takes out/launch.lock, mdrive's precheck, the Pod, then per
state a toggle mask + menu lines and an 8-frame upscaler dump) with out/runs/smear.states (DLSS M, DLSS K, DLSS M with
the jitter sign flipped (toggle 1<<26), DLSS without jitter (1<<25), FSR 3.1, FSR 3.1 flipped), and
out/tools/smearstats.py (Windows python with numpy): per pair of frames the measured sub-pixel shift of the input
against the told jitter (slope +1 = the draws really carry the told jitter; ~0 = they do not), the warp error with the
vectors as given / jitter flipped / no vectors, output sharpness and change. Run (PC idle, no LBPPC open, >= 6 GB free):
`python out/tools/smeardrive.py smear1 out/runs/smear.states LBPPC_UPSCALING=dlss LBPPC_UPSCALE_QUALITY=quality
LBPPC_RENDER_RES=1920x1080 LBP3_GPU_PROFILE=1`, then `python out/tools/smearstats.py out/runs/smear1 out/runs/smear1.log`;
then the same with `LBPPC_UPSCALE_QUALITY=native`. A slope near 0 points at unjittered draws (next: `LBP3_B5CULL_TRACE`
lists each scene draw's jitter); -1 at the sign; a high warp error with vectors at the vectors.

### Measurements after the reboot (RTX 4090, output 1920x1080, Pod; numbers only, dumps not viewed)

Five launches with out/tools/smeardrive.py (lock taken and freed, no other LBPPC running, 22 GB free, PC idle):
smear1 (DLSS Quality, six states), smear2 (DLAA, six states), smear3 (Quality in the airship level, holding right
with jumps), smear4 / smear5 (DLAA / Quality after the sharpening change). out/tools/smearstats.py per state, 8
consecutive drawn frames (the dumps' jitters follow Halton index by index: every drawn frame, real and extra, is one
upscaler frame).

- **The draws carry exactly the jitter the upscaler is told.** Measured input shift / told shift: slope +0.89..+1.01
  in every jittered state (the gradient fit reads large shifts a little short); 0.00 with the jitter off (measured
  shift < 0.025 px). Warp error (grey 0..255, input t-1 moved onto t): with the told jitter 0.70-1.27, with it flipped
  1.55-4.00, so the sign is right. With the jitter off the inputs agree to 0.10-0.11: the scene itself is still.
- **Vectors:** the Pod's camera step is 0.000 and mean |mv| 0.000 px (no stray vectors on a still scene). In the
  airship run (camera step 0.17-0.33 units/frame, mean |mv| 0.02-0.03 px: slow drift only) the warp error with the
  vectors is at or below the one without (1.14 vs 1.14 .. 1.00 vs 1.05). A run with real camera motion is still to do.
- **Sharpness (mean |Laplacian|, grey), output vs this frame's input moved back by its jitter:**

| State | DLAA out (input 4.33) | Quality out at 1920 / at render size (unjittered input ~4.1) | output change/frame DLAA / Q |
|---|---|---|---|
| DLSS M (4.5) | 3.32 | 2.88 / 4.4-4.5 | 0.24 / 0.13 |
| DLSS K (old default) | 2.91 | 2.61 / 4.00 | 0.04 / 0.05 |
| DLSS M, jitter sign flipped | 3.03-3.13 | 2.50-2.71 / 3.7-3.9 | 0.3-0.6 |
| DLSS M, no jitter | 2.92-2.97 | 2.61-2.65 / 4.0 | 0.16 / 0.16 |
| FSR 3.1 (RCAS 0.30) | 4.11 | 3.22 / 4.40 | 0.07 / 0.05 |
| FSR 3.1, sign flipped | 3.23-3.32 | 3.17 / 3.77 | 0.1 |
| DLSS M + host sharpening 0.30 (new) | 3.43-3.47 | 2.98-2.99 / 4.50-4.56 | 0.24 / 0.14 |
| DLSS M, sharpen=0 (old) | 3.35 | 2.90-2.91 / 4.48-4.51 | 0.23 / 0.13 |
| DLSS K + host sharpening | 3.10 | 2.80 / 4.15 | 0.04 / 0.05 |

**Result: no input fault.** Jitter (applied, value, sign) and motion vectors are right; the inputs are consistent
frame to frame. On a still scene, K, the old default, keeps 67 % of the input's detail at DLAA, which is no more
than DLSS with the jitter off (2.92-2.97): it does not use the jitter's extra detail. M keeps 77 %, FSR 3.1 + RCAS
95 %. DLSS also had no sharpening at all.
So "smeary" here is DLSS's own reconstruction plus no sharpening, not a wrong input. Fix: DLSS 4.5 (M) by default
(+14 % detail at DLAA, +10 % at Quality) and host sharpening for DLSS (+3-4 % at 0.30, no change in frame-to-frame
stability: 0.24 vs 0.23). M changes more per frame on a still picture than K (0.24 vs 0.04 at DLAA: possible
shimmer, for the eye check). Not measured: a moving camera (the airship route drifted only), 4K output, the tester's
RTX 50.

**K vs M GPU time** (LBP3_GPU_PROFILE, "upscaler Run (DLSS)" segment incl. the motion pass; 4090): Quality 1280x720 ->
1920x1080: K 0.81-1.09 ms, M 3.74-3.80 ms; DLAA 1920x1080: K 0.75-1.04 ms, M 2.20-2.33 ms. The game is paced at 60 Hz
(16.66 ms/frame in every state), so on the 4090 the frame rate did not change; at 4K or on slower RTX cards M's
~+1.5..2.9 ms per drawn frame (60 per second with the extra frames) will show.

## Bubble drops and image reload churn (0.2.0-beta1 tester, RTX 5070 Ti, Ryzen 7 3700X, 4K; 2026-12-01)

Report: collecting prize bubbles drops to ~30 FPS briefly; the frame rate jumps around (60-90 at 4K). Tester log
(out/tester-reports/b1-monstertrex/x/last_run.log): DLSS Quality 2560x1440 -> 3840x2160, 60 fps extra frames on;
`Image sync` lines 40-100 GB reloaded per 30 s. All measurements below: RTX 4090, output 3840x2160, FSR 3.1 (the
DLSS files are not installed on this PC), Newton's Airship by out/tools/perfdrive.py (the map route lands there; a
Needlepoint Peaks route was not found), numbers only, no picture viewed. Other workers built and launched in between;
A/B pairs ran back to back with the CPU idle (2-13 % load before each launch).

### 1. Image reload churn: what is written back and reloaded

`LBPPC_IMAGE_SYNC_TRACE=1` (new, diagnostics): every 30 s the image sync work per writer shader and image. **All of
it comes from one shader, LBP3's surface fill cs `5c5e1be6e0ada38c`** (render-target clears done as buffer writes).
BufferWriteImageSync treats it like any buffer write: each image in the fill's range with GPU-drawn data is first
copied into the buffer (written back), then reloaded from it after the fill. For a fill that covers an image
completely that write-back is wasted (every byte is overwritten; the reload is already a clear, F36). For a masked
fill that F81 FillMasked applies to the image itself, both are wasted: the image already holds the result, and the
reload (marked after ApplyMaskedFill) copied the same result over it again. Per frame at 2560x1440 that was 5 full
images written back (2560x1440 targets, the 16 512x256 reveal tiles, 512x4096) and 2 reloaded.

**Fix (`LBPPC_FILL_SYNC_SKIP`, default on; `=0` = before):** for the fill's own destination binding
(`ImageSyncSkip`, video_core/texture_cache/image_sync_skip.h): images wholly inside a full-mask fill are not
written back (still reloaded, by a clear); the image a masked fill is applied to is neither written back nor
reloaded (it stays NotInBuffer, so a later write over it still writes it back; if ApplyMaskedFill does not apply
after all, the image reloads as before and the `Image sync` line counts a fallback). Partial overlaps keep the full
write-back + reload. Test: `image-sync-skip-test` (the rule, no GPU): passes.

| Airship level, per 30 s (same build, switch only; nA1 / nB1, nB2) | write-backs | reloads | reload GB |
|---|---|---|---|
| `LBPPC_FILL_SYNC_SKIP=0` (before) | 45,000 | 3,600 | 51.7 |
| default (new) | 5,400 (39,600 spared) | 1,800 (1,800 spared) | 25.9 |
| Pod, before / new | 12,600 / 1,800 | 3,600 / 1,800 | 51.8 / 25.9 |

GPU profile (`LBP3_GPU_PROFILE=1`, level, 30 blocks of 300 frames, ms per drawn frame): image download 2560x1440
1.673 -> 0.284, 512x256 0.190 -> 0, 512x4096 0.159 -> 0, image upload 2560x1440 0.558 -> 0.287: **image sync 2.58 ->
0.57 ms per drawn frame (-2.0 ms)**. The 4090 is ~60 % idle at this load and clocks down, so other passes got
slower in the same run (labelled busy 6.03 -> 5.90 ms only); on a GPU-bound card (the tester at 4K: frames waiting
to present 30 ms, `GPU ticks` blocked up to 41 %) the 2 ms is headroom. Native 4K (DLAA-size render): what remains is
1.50 download + 0.60 upload ms/frame.

**Remaining (not changed):** a 0x3c0000 fill (1280x720 bytes) at the start of a 2560x1440 target (0x1081670000: the
fill size not raised by the resolution change) and the 256x8192 RGBA16F reveal volumes partly under two fills: those
still write back and reload every frame (~0.57 ms at 2560x1440). Fixing them needs a per-region write-back or a
scaled fill size.

**Picture (numbers only):** Pod shown frame A vs B mean |grey diff| 0.59 / 0.64 at 160x90 (B vs B noise 0.80 /
0.28), channel means equal within 0.2. The flare movie (a2.plan, 1080p, `flA` / `flB`): orange / black / frame-jump
series frame by frame the same (orange 1.46 % vs 1.55 % at the one orange frame, others within 0.03 %; black within
0.6 %). Level shots are not comparable (the camera still moves: B vs B 13-15).

### 2. Bubble pickups: the picture capture

On our route one event per run shows the pattern: `F111 THUMBWAIT` arms for ~30 frames, then two consecutive frames
read back the capture target synchronously (texture_cache.cpp ProcessCaptureImages: `scheduler.Finish()`, then a
memcpy into guest memory on the GPU thread); at native 4K each is 66 MB (29.5 MB at the tester's 4K DLSS Quality),
the frame has +34 dispatches and the guest's writes that land on GPU-written pages wait for the busy GPU thread
(`write faults ... waiting for GPU readbacks` 22 ms in that frame). In the tester's Needlepoint Peaks section the five
`F111 capture readback` events (log lines 19054, 27904, 27968, 28282, 28590) are each followed by slow frames. I could
not confirm by eye that the event is the prize pickup itself (owner check: collect a prize and look for an
`F111 capture readback` line).

Measured (new timing in the `F111 capture readback` line; cap1/cap3 = before, cap2 = after):

| | GPU wait | copy | frames | 60 fps pass |
|---|---|---|---|---|
| one copy (`LBPPC_CAPTURE_COPY_THREADS=1`) | 7.1-9.9 ms | 12.9-13.3 ms | 49-50 + 67 ms | 66.7-66.9 ms (late) |
| 4 threads (default) | 7.2-9.5 ms | 5.0-5.3 ms | one 49.8 ms | 50.2 ms |

**Fix:** the capture copy is split over 4 threads for captures >= 8 MB (`LBPPC_CAPTURE_COPY_THREADS`, 1..8; 1 = one
memcpy as before). Same bytes, same order of completion before the guest's fence. The GPU wait stays: it is the
whole GPU queue, longer on a GPU-bound card. Next step (not done, risky for photos): a deferred capture readback
(copy queued, read-watch on the pages, the CPU waits only if it reads early), only safe if every reader of the picture
(the JPEG encoder path included) reads through the faulting view.

Also seen, not changed: `THUMBWAIT` re-arms every frame until the capture target is bound (30 frames here); with a
shader cache being rebuilt (the tester's case after the update) those frames wait for compiles, matching the
"stalls during shader compiles".

### 3. The tester's 30-40 FPS windows (for the gas worker)

The tester's long drops (log lines 14300-18000, 19000-25000, 27300-28600) are frames with 47 dispatches instead of
13: the gas-cloud compute shaders (93470a9e, f8ca5fa4, d3f1bde4, db624fa6, 1db9533c, 8e534fb4 writing 0x103b9..-
0x103bd.. and 0x10541..), buffer uploads 11-13 MB/frame (3 MB otherwise), write faults 10,000-52,000/s (600-800
otherwise), GPU thread 2-6.6 us/draw (0.2-0.6) and idle 8-15 % (45-50 %): the GPU command thread saturates, passes
go late (6-18 per 5 s) and the 60 fps logic falls back to 30 (1-3 fallbacks per 5 s). Readback waits are not it
(37 ms over the whole session). `LBPPC_FAULT_TRACE=1` (new) prints write faults per 1 MiB region every 5 s; on our
airship route ~1,400 faults/s in 0x1005000000 / 0x1002800000 / 0x1034300000 / 0x1001a00000 / 0x1000600000, with a
12,000/5 s spike in 0x103d800000 / 0x103bc00000 (gas and capture memory) at the event above.

### Builds, tools

Game exe built from HEAD a7aab55 + this change only (other workers' uncommitted edits in this worktree left out: a
copy in the session scratchpad, -j4, 0 errors), copied to out/LBPPC-Game.exe; image-sync-skip-test passes.
Tools (git-ignored out/tools): perfdrive.py (one launch, takes out/launch.lock for that launch only, Pod shots, PRE
plan, idle + run with jumps), perfstats.py (sync / GPU profile / FPS / faults / stalls per log), gpulabels.py (GPU
label costs A vs B), perfshots.py and flarescore.py (picture numbers, never shown; need clang64 python for PIL),
lockrun.py (any launch command under the lock). Runs: out/runs/nA1, nB1, nB2 (level A/B), flA / flB (flare movie),
cap1-cap3 (capture), diag2 / trace1 / np1 (traces).

## Gas in front of Sackboy / the front layer (T3, since 0.1.x; 2026-12-01)

Worker: gas. RTX 4090, 1920x1080, 60 fps default, route out/runs/manor.plan (Pod, map, "The Gates of Stitchem Manor"
movie, Manor level). Numbers only: depth and gas targets dumped to git-ignored out/runs/<run>/gas, read by scripts,
never viewed, deleted after. Own builds (out/gpu-gas from a `git archive` copy, later out/gpu-gas2 = HEAD 6f64a45 +
this change only), launched with `LBPPC_GAME_EXE`; out/LBPPC-Game.exe not touched.

**How LBP3 draws the gas (from the shaders, spirv-cross of the cached SPIR-V, and per-draw logs):** DrawGasClouds runs
in the frame's tail. Front / back faces of the gas volumes (ps 680522e4 into 0x107b018000, ps 6931948a into
0x107b818000) are depth tested (LEQUAL, no write) against **0x1078938000**; the 960x540 march (ps f790c0f9) samples
that same depth and fades by `clamp((depth - fragment z) * k)`; the composite (ps ebb656d6) adds all of it to the
scene colour without a depth test. 0x1078938000 is not the scene depth (0x1071478000): it is the depth of the game's
**velocity pass** (vs ed24e101 + ps a9a72c3f writes `(1, 0.498 + dy, 0.498 + dx, 1)`: screen motion from current and
previous positions; their scene profile calls it the pre-pass). The scene depth's HTILE is cleared before the gas
(ClearStuffWhileWaitingForMLAA), so the game uses the velocity depth.

**Cause (measured):** the velocity pass has **no creatures**. Census of every draw that touches the gas depth over a
3-minute run: only ed24e101 velocity draws (and the 9f99bb04 clears) write it; Sackboy and the other creatures
(vs 95fc9845) write the scene depth only; their fuzz shells (vs afab4dd4) test the gas depth without writing. No draw
into it is dropped by us (FilterDraw / no pipeline / outputless: 0 of them), no draw has DB_Z_READ_BASE !=
DB_Z_WRITE_BASE (0), and the velocity draws' index counts match none of the creature draws'. At the gas, comparing
the two depths (distance 1/(1-z), "missing" = scene nearer than the gas depth by > 2 %, letterbox rows left out):
movie frames 0.1-6 % missing, level frames **4-30 %**, in creature-shaped blobs at 40-60 units (scene median ~200);
some late frames 100 % (a plane at ~28 units covering the picture, in the scene depth only). Gas behind any of those
had nothing to hide behind. Not the cause: depth units (G3: same z transform everywhere), staleness (the gas depth is
this frame's: drawn after the frame's FinalComp, cleared after the gas), resolution (with DLSS Quality the gas depth
and the scene depth are both 1280x720 at render size; f790's UV is 2 x FragCoord / textureSize of the same image; the
FragCoord rescale of reduced scene proxies is not used by the 0.2.0 upscalers), other port: their tree has no gas
handling.

**Fix (`vk_gas_depth.cpp`, on by default; `LBPPC_GAS_SCENE_DEPTH=0` = as before):** before the first gas face pass of
a frame, the scene depth (the depth the last scene draw of this frame wrote: vs 8af210a5 / 9d4e1cf1 / 95fc9845) is
drawn into the gas depth where it is nearer: one full-screen triangle exporting the sampled scene depth, depth test
LESS, zero (rows the scene never drew) left out (host shader gas_depth_merge.frag). Found by the shaders' hashes, not
addresses, so it works at any render size; scene proxies are left alone (logged "not merged").
- After the merge: missing 0.0 % of drawn pixels in every sample (was up to 33 %).
- A/B on the same scene (`LBPPC_GAS_AB=1`: off, on, off two frames apart; out/tools/gasab3.py), validation run, 8
  threes: gas pixels (march alpha > 0.02) on the creature mask 6,079 / **4,540** / 4,121, alpha sum 2,384 / **612** /
  1,652 (off / on / off); where the gas lay behind a creature the drop is large (507 / 86 / 578 and 654 / 111 / 787
  pixels; front-face target 36 / 0 / 44, 92 / 0 / 45). What stays is gas in front of the creature (the march draws
  volume slices; slices nearer than Sackboy still show, as they should). Elsewhere unchanged within the gas's own
  frame-to-frame change: 204,167 / 210,105 / 227,222 pixels, alpha 47,519 / 49,234 / 61,906; pixels where the scene is
  only 0.1-2 % nearer (gas hugging a surface) 4,914 / 3,399 / 7,229 (an earlier run: 39,843 / 56,900 / 71,634).
- Validation layer 1.4.363 on the route with the merge: only the known `RuntimeSpirv-OpEntryPoint-08743` x4.
- DLSS Quality (1280x720 -> 1920x1080): merged every frame (gas 0x10775e8000 1280x720, scene 1280x720), no "not
  merged". Cost: one depth-only full-screen pass per frame (not measured separately; frame pacing unchanged at 60).

**Owner check by eye:** Sackboy (or a sackbot) standing in or behind gas, in front of it, and the front layer with gas
behind it: gas should now stop at his outline where it is behind him; gas in front of him still shows. A/B with
`LBPPC_GAS_SCENE_DEPTH=0`. Also look at gas hugging floors and walls (should look as before).

Diagnostics (off by default): `LBPPC_GAS_DUMP=<every n frames>[,<samples>]` (+ `LBPPC_GAS_DUMP_DIR`, `LBPPC_GAS_AB=1`)
dump the gas / scene depths at the first face pass, the gas depth at the march and the gas targets at the composite
(the addresses are the 1080p ones; at other render sizes the gas depth lives elsewhere). Tools (git-ignored):
out/tools/gasdrive.py (one launch under out/launch.lock, lbppc.ini restored), gaswait.ps1 (waits on the lock by file
events, no polling processes), gasstats.py, gasab.py, gasab3.py.

Not changed: the composite ebb656d6 has 1/1920 and 1/1080 tap offsets (at other render sizes its 4-tap average is a
little wider or narrower; adding it to RenderScale::Overridden would rebuild every player's shader cache once). The gas
compute cost in "3. The tester's 30-40 FPS windows" above is the gas simulation, not this drawing order, and is not
addressed here.

## Smear in motion and Sackboy idle blur (0.2.0-beta1; 2026-12-01)

Worker: blur/smear. RTX 4090, 240 Hz display, 60 fps (limit 60, extra frames on). Own build out/gpu-blur from a
`git archive` of a7aab55 + this change only (submodules by junction, -j4), launched with `LBPPC_GAME_EXE`;
out/LBPPC-Game.exe not touched. Numbers only: dumps under git-ignored out/runs/<run>, read by scripts, never viewed,
deleted after. Tools (git-ignored out/tools): blurdrive.py (smeardrive + frame dumps, `RUN=2` pans the free camera
right/left every 2.5 s with `freecam=1 freecam_pad=1` from the menu file), smearmotion.py (upscaler dumps in motion),
blurstats.py (frame dumps: a region's sharpness, per present kind, generated vs real frames).

**New diagnostics:** the log names the present kind of each dumped frame: `Upscaler dump N shown as E|R` and
`Frame dump N shown as E|R|S` ('E' the 60 fps extra frame, 'R' real, 'S' single; driver.cpp at the flip). Toggle bit
29 (`BB_TOGGLE_FILE` 536870912) now also turns the object vectors off in LBPPC's camera path (camera vectors alone),
as it did in their profile's path.

### Found: LBP3 had no object motion vectors at all

The shared object motion (vk_object_motion, pipeline selection in vk_pipeline_cache.cpp) only instruments draws with 5+
colour targets and a bone palette: Bloodborne's G-buffer. LBP3 draws its scene into one target with world-space,
CPU-deformed vertices, so no LBP3 draw ever matched (still Pod dumps: max |mv| 0.0002 px with Sackboy idling; FG
motion in his region exactly 0). Every temporal upscaler and frame generation got camera vectors only: anything that
moves by itself (Sackboy, swaying grass and cloth, moving things) was reprojected along the camera. Their tree
(0b07b21) selects by vertex shader hash for LBP3 (min 0 targets, EsGs allowed, `ObjectMotionVs`, no vector from draws
that do not write depth); that part of vk_pipeline_cache.cpp was not merged (the file was kept as ours), the
rasterizer half was.

**Fix:** their selection ported (GPL-2.0, theirs) behind `SceneProfile::Lbp3ObjectMotion()`, with LBPPC's camera
(LbpCamera + camera_motion.comp, which already merges object vectors). **On by default with a temporal upscaler**
(run.py's `LBPPC_UPSCALE_PROFILE=lbp3`); `LBPPC_LBP3_OBJECT_MOTION=0` = before (camera vectors only); `=1` also
without an upscaler (frame generation alone: no measured gain, below). The object motion line now reads e.g.
"103472 draws, 88308 stored, 88067 with history, 241 unmatched" per 600 frames (was "3 draws").

### Problem A: smear in motion (tester: RTX 5070 Ti, 3840x2160, DLSS Quality, 60 fps extra frames)

blur-a2: output 3840x2160 (`LBPPC_RENDER_RES=3840x2160`, DLSS Quality: scene 2560x1440), the Pod with the free camera
panning (camera step ~10 units per drawn frame, mean |mv| 3-23 render px per frame), states switched live, 8
consecutive drawn frames each. blur-a1: 1920x1080 (scene 1280x720), airship level running right (slow camera,
0.13-0.7 px/frame). Per pair of drawn frames: input warp error with the vectors (grey 0..255) and without, the shift
left after warping (background pixels, Lucas-Kanade), "kept" = the output brought to the render size vs this frame's
unjittered input (detail kept, Laplacian ratio), "out warp err" = the previous output warped by the vectors vs this
one (smear / instability; lower is better).

| 4K, panning (blur-a2) | mean\|mv\| px | warp err mv / none | residual px | kept | out warp err | out sharpness 4K |
|---|---|---|---|---|---|---|
| DLSS M, sharpen 0.30 (object vectors) | 2.96 | 1.01 / 2.40 | 0.04 | 1.13 | **0.47** | 2.29 |
| same, camera vectors only (as 0.2.0-beta1) | 1.49 | 1.57 / 2.18 | 0.15 | 1.06 | **1.12** | 2.20 |
| DLSS M, sharpen 0.30 (#2) | 8.49 | 1.67 / 7.56 | 0.06 | 1.11 | 1.25 | 2.27 |
| DLSS M, sharpen 0 | 2.72 / 23.2 | 0.95 / 2.27, 1.70 / 6.04 | 0.06 / 0.12 | 1.07 / 1.04 | 0.46 / 1.31 | 2.18 / 1.90 |
| DLSS M, sharpen 0.60 | 11.6 | 1.16 / 6.80 | 0.06 | 1.17 | 0.80 | 2.39 |
| DLSS K, sharpen 0.30 | 17.7 / 8.9 | 1.34 / 5.68, 1.63 / 6.90 | 0.08 / 0.06 | 1.02 / 1.04 | 0.97 / 1.17 | 2.06 / 2.13 |
| FSR 3.1, RCAS 0.30 | 16.7 / 17.1 | 1.08 / 4.94, 1.09 / 5.00 | 0.08 / 0.08 | 0.99 / 0.97 | 0.74 / 0.76 | 1.78 / 1.81 |

1080p running (blur-a1, slow camera): DLSS M 0.30 with object vectors out warp err 0.26 / 0.27 (two repeats), camera
vectors only 0.48 / 0.51; input warp err 0.99 vs 1.21. K 0.30: kept 1.16-1.20, out warp err 0.17 / 0.27; M 0.30:
1.11-1.14, 0.26 / 0.27; M 0: 1.03; M 0.60: 1.20; FSR 3.1: 1.01-1.02, 0.19 / 0.31.

- **Vectors and the 60 fps extra frames are right in motion:** residual shift after warping 0.03-0.09 px (0.15 only
  without object vectors, from the moving things), the same for pairs ending on an extra frame (E) as on a real one
  (R) in every state (e.g. 0.051 / 0.034, 0.066 / 0.087); camera steps of E and R frames alternate evenly (~9.7 /
  ~10.3 units: the extra frame is drawn at the half step). No camera cut resets in motion. No wrong vectors or camera
  on the extra frames.
- **The smear cause found: the missing object vectors.** With them DLSS's motion-compensated output change drops
  2.4x at 4K (1.12 -> 0.47) and 1.9x at 1080p, and it keeps 6 % more detail (1.06 -> 1.13). Sackboy stays clear
  either way (DLSS rejects history that disagrees strongly); slow self-moving texture (grass, cloth, a swinging
  basket) is what reprojects wrongly without vectors: the tester's "smears into themselves".
- **K vs M in motion:** at the same motion (8.5-8.9 px) M keeps 7 % more detail than K (1.11 vs 1.04) with about the
  same stability (1.25 vs 1.17); M stays the default. (At 1080p with a slow camera K looked a little sharper; on a
  still scene M was better: earlier section.)
- **DLSS sharpness (recommendation):** each +0.30 of sharpening adds ~6 % kept detail in motion (0: 1.04-1.07, 0.30:
  1.11-1.13, 0.60: 1.17) with no measurable loss of stability (0.60: 0.80 out warp err at 11.6 px, between 0.30's 0.47
  at 3 px and 1.25 at 8.5 px). Recommendation: **0.50 for DLSS** (FSR 3.1's RCAS default 0.30 unchanged); the shared
  menu default stays 0.30 until Ethan decides (one Sharpness value serves every upscaler).
- Not done: an Off (native 4K) reference run in the same launch conditions (the launch lock was taken by the other
  workers back to back for over an hour; "kept" compares against the native-resolution input of the same frame
  instead). The tester's RTX 50 and a level route with real running (the airship route moves the camera slowly).

### Problem B: Sackboy's idle looks slightly motion-blurred (60 fps default)

blur-b1 (camera vectors) / blur-b2 (object vectors forced on with `LBPPC_LBP3_OBJECT_MOTION=1`): the Pod, 1920x1080,
upscaler off, 24 consecutive presented frames per state, region x 800-1248, y 352-896 (the 32-px blocks with the most
frame-to-frame change: Sackboy); sharpness = mean |Laplacian|, grey.

| State (b2; b1 alike) | Sackboy sharpness | change / shown frame | generated frame vs real ones |
|---|---|---|---|
| 30 fps | 13.22 (b1: 12.88 / 13.48) | 1.26 | - |
| 60 fps, extra frames (E / R) | 13.44 / 13.43, 13.43 / 13.45 | 1.01, 0.98 | - |
| 60 + DLSS FG (E / R / generated) | 13.55 / 13.56 / **13.08**; 13.26 / 13.26 / **12.92** | 0.57 / 0.40 | 0.09 / 0.06 grey from the plain average of its two real neighbours, 0.55 / 0.39 from the nearer |
| 60 + DLSS FG, camera vectors only | 13.62 / 13.64 / **13.21**; 13.13 / 13.14 / **12.83** | 0.48 / 0.37 | 0.07 / 0.05 vs 0.43 / 0.35 |

- **The 60 fps extra frames are not it:** E and R frames are equally sharp (13.43-13.45) and as sharp as 30 fps; each
  sits between its neighbours as much as 30 fps frames do. So `LBPPC_60FPS_BLUR` (the game's motion blur is
  camera-only and the Pod camera is still) and `LBPPC_60FPS_HOLDMASK` were not launched separately;
  `LBPPC_60FPS_WITH_FG=0` would give FG over 30 fps (more blended frames, not fewer).
- **Cause: frame generation (DLSS FG, the launcher's default on NVIDIA).** Every generated frame is 3.5 % softer than
  the real ones in Sackboy's region (13.08 vs 13.56; 12.92 vs 13.26) and sits at the cross-fade of its neighbours;
  elsewhere (static regions) it is only 0.4-1 % softer. At 120 presents/s every other frame is that blend: a slight
  blur on the moving parts. The object vectors now reach FG (14 % of Sackboy's region > 0.05 px, up to 1.9 px; 0
  before) but do not change it: idle motion is sub-pixel and DLSS FG blends it anyway (13.08 vs 13.21, within the
  run-to-run spread). Not fixed in code: no input of ours makes it sharper. **Owner:** Frame generation Off (the 60 fps
  extra frames already give 60) removes it; recommend the launcher default frame generation Off while the 60 fps mode
  is on (Ethan decides defaults).
- Upscaling off: nothing else temporal runs. With a temporal upscaler, the object vectors above now also cover his
  animation.

### Owner check by eye

1. DLSS Quality at 4K (or 1440p), run through a level with grass, cloth and baskets: the smear on them should be gone
   or much less; A/B `LBPPC_LBP3_OBJECT_MOTION=0` (beta.env line). Also watch for new artefacts on moving things
   (ghost trails, Sackboy's outline) and the frame rate (more pipelines compiled at first: the scene draws now have a
   motion-vector variant).
2. Sackboy idling in the Pod at 60 fps: with Frame generation DLSS vs Off: the slight blur should go with FG off.
3. DLSS Sharpness 0.30 vs 0.50 in motion.

Cost: GPU thread 5.5-5.7 -> 7.4-7.7 us/draw in the Pod with object motion on (frame pacing unchanged at 60 on the
4090); the motion buffers were already allocated (225 MiB) whenever the bbport upscaler key was not off.

Builds and tests: the launches ran the a7aab55-based build with `LBPPC_LBP3_OBJECT_MOTION=1` (with a temporal
upscaler that is the new default path). Rebuilt on HEAD 3014dc6 + this change (out/gpu-blur, -j4, 0 errors):
lbp-upscaling-test and motion-history-test pass; camera-motion-test and object-motion-cache-test segfault in this
build dir **with and without this change** (HEAD's sources alone, same result; the Nov 30 out/gpu builds of both
pass), so not from this change; for whoever owns the image-sync / gas commits to look at. Not launched on the HEAD
build.

**Cause of that segfault (2026-12-01): not a commit, the DLSS DLLs in out/gpu-blur.** A fresh configure + build of
HEAD a0ca1ec (out/thb) and the incremental out/gpu both pass; the out/gpu-blur test exes copied to a folder without
DLSS DLLs pass; the HEAD test exes next to `lbppc_dlss.dll` + `nvngx_dlss.dll` (both needed; either alone passes)
segfault every time. The tests' `main` returns (a breakpoint on `exit` hits first); the access violation is in
nvoglv64.dll during exit: `Dlss::Get()`'s atexit handler shut NGX down after the test had destroyed the Vulkan device
NGX was initialized on. **Fix:** `Instance::~Instance` shuts NGX down first (`Dlss::ShutdownFor(device)`, only if NGX
was initialized on that device, so a short-lived second Instance cannot stop DLSS for the live one); the atexit
handler then has nothing left to do. With the DLSS DLLs beside them: camera-motion-test 6/6 PASS, rc 0;
object-motion-cache-test PASS, rc 0 (twice each); without them as before. The game takes the same order on any exit
that destroys the Instance (an exit crash avoided where DLSS is installed).

## Gas-cloud cost (tester's 30-40 FPS windows; 2026-12-01): measured, no fix shipped

**Repro:** the gas worker's route (out/runs/manor.plan: Stitchem Manor, hold right) with the game held to 4 of the
7800X3D's 8 cores (`out/tools/gasbatch.ps1 -Affinity F`): gas windows 40-55 FPS (min 30, 60 fps fallbacks), calm
windows 60.0, the tester's pattern (GPU thread 10-12 us/draw vs 3, 25-50k pages made writable/s vs 730). On all 8
cores the same scene holds ~57-59. Run-to-run spread of the gas-window FPS on 4 cores is large (40.2-54.3 for the
same build and switches), so one run per arm decides nothing; pairs below ran back to back, CPU idle before each
except where noted. Summaries: `python out/tools/gasperf.py <log>`.

**What the faults and uploads are** (`LBPPC_FAULT_TRACE=1`, `LBP3_BUFFER_STATS=1`, `LBPPC_PROFILE=1`):
- Real write faults rise from ~1,100/s to 2,400-4,700/s, in the gas buffers (0x103b9..-0x103cd.., 0x10525..,
  ~1,000-1,800 per 5 s per MiB) plus the per-frame rings 0x1002800000 / 0x1005000000. The Frame stats "write faults/s"
  (25-57k) counts pages made writable: each real fault opens its 256 KiB fault window (64 pages).
- Re-uploads: 0x103 region 39 -> 250-400 MB/s, 0x100 region 134 -> 200-330 MB/s.
- ~900 guest writes/s land on GPU-marked pages and ask the GPU thread for a readback; **every one found no GPU-written
  bytes** (new `Readback:` field "with GPU data": 0 of 1,364-4,553 per 5 s). Each still holds a game thread
  while the GPU thread drains its draw pipe (8-11 ms per stall frame on 4 cores).
- GPU thread (host profiler, `LBPPC_PROFILE_HOST_FILE`, `out/tools/hostdiff.py`): in gas windows +20 % polling the
  compute queues parked at WAIT_REG_MEM (on counters the game's CPU writes), +6 % in `Scheduler::Finish` under
  ProcessDownloadImages. New `Sync downloads:` line: **every frame, in every scene**, the CPU-read storage images
  0x103b99d400 / 0x103c96f400 (32 KiB) and 0x1053783000 (128 KiB, the #43 volume) are downloaded with a full GPU wait:
  60 waits/s, 300-815 ms per 5 s of GPU-thread blocking (6-16 %). On a GPU-bound card that wait is a whole frame of GPU
  work each time: the likeliest reason for the tester's "GPU ticks" share and the 60-90 jumps even outside gas.
- No EOS GDS stores in this scene (new `EOS GDS stores:` line never printed).

**Tried, none clearly better (not kept):**

| 4 cores, gas windows FPS (2 runs each unless noted) | before | after |
|---|---|---|
| queue polling yields (`std::this_thread::yield`) / sleeps 100 us when all queues wait | 42.8 | 42.7 / 41.0 (polling rounds 10M/s -> 15k/s, GPU thread CPU unchanged) |
| `LBP3_HOT_PAGES=1` (existing) | 59.6 (8 cores) | 26.2 (re-uploads 6.5 GB/s) |
| `LBP3_FAULT_WINDOW=4` (no window, existing) | 59.6 (8 cores) | 59.7, real faults 4k -> 114k/s |
| `LBPPC_WRITE_FAULT_NO_READBACK=1` (test switch, unsafe) | 40.8 | 35.1 (1 run, 25 % CPU load before) |
| clear the GPU mark when a readback finds no GPU data | 54.3, 42.4 | 46.0, 41.3 (readbacks/5 s unchanged: the GPU re-marks the pages every frame) |
| `LBP3_DEFERRED_READBACK=1` (existing, off) | 41.4, 40.2 | 40.7, 49.4; GPU thread idle 11 % -> 23 % |

**Next step (design, not built):** take the per-frame sync downloads off the GPU thread without changing what the
guest sees: record the copy, and write both the copied bytes and the EOS/EOP label that follows them from a thread
that waits on the GPU tick, with every later label write queued behind it (labels stay in order, so a game that sees a
later fence also sees the picture). Needs a GPU-bound test (the 4090 here is ~60 % idle; the tester's 5070 Ti at 4K
is not) and the #43 wind volume check. Also worth a look: why `LBP3_DEFERRED_READBACK=1` reports "queued 0" for images
the sync path downloads every frame.

Diagnostics kept (off unless `LBPPC_PROFILE=1`): `Sync downloads:` (texture_cache.cpp), `EOS GDS stores:`
(liverpool.cpp), the `Readback:` line's "with GPU data" count (buffer_cache.cpp). Tools (git-ignored out/tools):
gasbatch.ps1 (gas route launches, `-Affinity <hex>`), gasperf.py, hostprof.py, hostdiff.py.

## Per-frame sync downloads off the GPU thread (`LBPPC_ASYNC_DOWNLOADS`, 2026-12-01): built, OFF by default

The design above, built behind `LBPPC_ASYNC_DOWNLOADS=1` (default 0 = the GPU thread waits, as before).
`video_core/renderer_vulkan/lbppc_async_downloads.h` describes it; in short:
- `TextureCache::ProcessDownloadImages` (sync path) records the copies as before, then `Flush()`es instead of
  `Finish()` and hands the batch ("job") to the scheduler's new guest-write thread (`Scheduler::QueueGuestWrite`): it
  waits for that submission's tick, writes the bytes (`WriteDownload`, the old loop incl. the #43 `LBPPC_DISPATCH_LOG`
  line), then the job counts as done. The job is a deferred signal, so `WaitDeferredSignals()` (WriteData, flip, ZPASS,
  the GDS-store EOS, ...) still waits for it. Staging goes back to the pool on the GPU thread.
- Labels: `SignalAfterHostCopies` runs each label through `RunOrQueueGuestWrite`: at once when nothing is queued, else
  behind the queued jobs (FIFO), so a label issued after a download is never written before its bytes. With the switch
  on, the labels that follow the downloads use that path on stage A too (it is where they run here: the first build only
  deferred jobs and the GPU thread waited for them at the next label instead): EOS SignalFence (`RunEventWriteEos`),
  EOP / RELEASE_MEM (`RunEventWriteEop` / `RunReleaseMem`) and the compute queue's unpipelined RELEASE_MEM (not GDS
  stores). `LBP3_ASYNC_FENCES` is ignored while the switch is on (it bypasses the queue).
- Image downloads that write guest memory from the GPU thread (`DownloadImageMemory`, F111 captures) first let queued
  jobs finish (`WaitAsyncDownloads`; counted as "overlap waits": 0 in every run).
- Proof switch `LBPPC_ASYNC_DOWNLOADS_CHECK=1` (either mode): every job gets a number in GPU-thread order, every label
  carries the number of the last job issued before it; when the label is written it counts "late" if that job's bytes
  are not in guest memory yet, and hashes that job's guest memory against the downloaded bytes (XXH3; "mismatched").
  `Async downloads:` line every 5 s (with `LBPPC_PROFILE=1` or the check), incl. the GPU thread's remaining waits by
  caller.

**The "queued 0" question:** not a bug. `LBP3_DEFERRED_READBACK=1` logs `queued 0` only in the windows before the
level (loading); in play it queues 600 per 5 s (dA4.log: the same two images per frame, 120/s). (That mode also turns
F111 captures off.)

**Correctness (numbers only, no picture viewed):**
- Label order / bytes: every run with the check on (on: acB1, adB2, adB3, hB1, hB2, cB1-cB3, pxB1-2; off: hA2, hA3,
  cA1-cA3, pxA1-2): **late 0, mismatched 0, superseded 0**; each run verified 7,915-27,031 job ranges (both images and the
  128 KiB volume, every frame).
- #43 volume (manor, `LBPPC_DISPATCH_LOG=1`, acA1 off / acB1 on): first volume download line the same, `zero 32768 means
  177.0 177.0 177.0 0.0 pitch 64`, then all-zero downloads in both (51 / 43 lines). The volume's bytes are among the
  verified ranges above.
- Picture: the flare movie (a2.plan, 1080p, pxA1/pxA2 off, pxB1/pxB2 on): all 13 frames per run within A-vs-A noise
  (orange 1.19/1.42 % off, 1.30/1.24 % on at the orange frame, others within 0.02 %; black within 0.5 %; jump within
  1.3 of the off runs except the first, 69.9/76.2 off vs 77.4/73.0 on). Pod / map probes 0.5-0.7 / 1.6-1.8 in all.
- No error lines, no exits in 24 launches.

**Performance** (manor gas route, out/runs/manor.plan, output 3840x2160 FSR 3.1 Native AA, RTX 4090, 7800X3D; runs
interleaved A/B, CPU idle before each; `python out/tools/asyncsum.py <log>`):

| GPU-bound: frame rate limit 120 (`LBPPC_FRAME_RATE_LIMIT=120`), 8 cores | off (gA1, hA2, hA3) | on (gB1, gB2, hB1, hB2) |
|---|---|---|
| presents/s in play (mean of runs) | 104.2 / 101.9 / 104.4 = 103.5 | 104.3 / 104.8 / 104.9 / 106.0 = 105.0 |
| gas windows FPS | 101.9 / 94.0 / 101.5 = 99.1 | 105.5 / 105.0 / 106.2 / 106.3 = 105.8 |
| calm windows FPS | 110.5 / 106.5 / 111.7 = 109.6 | 104.7 / 106.1 / 107.5 / 110.1 = 107.1 |
| present interval p99 (median of 5 s windows) | 16.2 / 15.3 / 15.0 ms | 12.0 / 11.7 / 12.0 / 12.0 ms |
| frames over 1.5x median | 754 / 902 / 703 | 607 / 572 / 562 / 509 |
| GPU thread blocked on GPU ticks | 12.5 / 12.1 / 12.5 % | 0.1 % |
| GPU thread CPU (gas / calm) | 72 / 63 % | 89-91 / 85-87 % |

| CPU-bound: 4 cores (affinity F), limit 60 | off (cA1, cA2, cA3) | on (cB1, cB2, cB3) |
|---|---|---|
| presents/s in play | 56.1 / 56.9 / 56.2 = 56.4 | 58.1 / 58.2 / 58.3 = 58.2 |
| gas windows FPS (min) | 57.5 (51.2) / 53.0 (32.3) / 56.7 (47.0) | 56.6 (47.2) / 59.7 (59.0) / 57.8 (51.4) |
| frames over 1.5x median | 236 / 125 / 216 | 200 / 132 / 196 |
| GPU thread blocked on GPU ticks | 6.9 / 7.2 / 6.6 % | 0.1 % |

gB1/gB2 are the build before the compute RELEASE_MEM change (the GPU thread then still waited 7.4 s per run there);
hB1/hB2 after it (remaining waits: 105 ms per run, WriteData). hA1 is left out (the level never loaded; 30 FPS all run).
Reading: the GPU-thread wait is gone (12 % -> 0.1 %); gas windows +7 % and long frames -28 % when GPU-bound, +3 % presents
on 4 cores; the calm windows at 120 are 2 % lower on average (within the off runs' own 106.5-111.7 spread). The GPU
thread's CPU share rises ~20 points: it now runs on (more polling of compute queues parked at WAIT_REG_MEM on labels
written later) instead of sleeping in the semaphore wait; the whole process rose ~3 % in one sampled window (205 vs 199 % of a core).
**Proposal:** turn it on for beta 3 (or as a beta 2 tester switch first: the tester's 5070 Ti at 4K is the case it is
for); default not changed here.

Build: out/gpu-sync (-j4, c983de7 + the beta 2 version edits of 6e396c5 + this change). Tools (git-ignored out/tools): asyncbatch.ps1 (A/B launches,
`-Res`, `-Affinity`, `-Plan`; stops instead of waiting when another launch runs), asyncsum.py.

## First-run defaults and the setup's Trophies step (0.2.0-beta2, Ethan's decisions; 2026-12-01)

| Default | Value | Where |
|---|---|---|
| Frame generation | **Off** (was DLSS FG in the launcher since 0.0.1) | launcher `FRAME_GEN_DEFAULT` / `DEFAULTS['frame_gen']`; game `Values::frame_gen{FrameGenOff}` (unchanged); `frame_rate_env.py` reads no line as off |
| Resolution | 1920x1080 for new installs (unchanged, verified) | launcher `DEFAULTS['resolution']`; `upscaling_env.session` output fallback; `BbSettings::OutputDefault` |
| Frame rate | 60 (unchanged, verified) | `frame_rate_env.DEFAULT_LIMIT`, `BbSettings::FrameRateDefault`, launcher `FRAME_RATE_DEFAULT` |
| Upscaler | the default for this PC when lbppc.ini has no `upscaling` line: DLSS on NVIDIA RTX (with the DLSS files beside the game), FSR 4 on AMD where the game found FSR 4 runs, else Off | `scripts/upscaling_env.py default_choice` (run.py, start and menu restart, `game_dir` = the game exe's folder); launcher `read_ini_choices` -> `UC.from_ini(default=...)` shows the same |
| Upscaler quality | **Quality** when no `upscaling_quality` line (Native AA in the first beta2 build; see "Quality default and the Create mouse once" below) | `upscaling_env.DEFAULT_QUALITY`, `LbpUpscaling::DefaultQuality`; the menu's start quality falls back to it, and Load takes the session's (`BB_UPSCALE_PRESET`) when run.py started the default |
| DLSS sharpness | **0.50**, DLSS only | new lbppc.ini key `dlss_sharpness` (`Values::dlss_sharpness`, `SharpnessFor`; `LBPPC_DLSS_SHARPNESS` session override); host sharpener (`ExtraSharpen`) and the bridge's value use it with DLSS; `sharpness` 0.30 stays for FSR 3.1 / FSR 4 / TAA. The dev upscaler page's slider edits the DLSS one while DLSS runs. The launcher has no temporal sharpness control (its Sharpening is FSR 1's), so nothing there to keep in step |
| Create mode mouse | **on** (offline and online) | `Values::mouse_create{true}`, `launcher_options.CONTROLS`, `frame_rate_env.MOUSE_CREATE_DEFAULT` (no line: hooks installed, `LBPPC_FREECAM=1` at 30) |
| `LBPPC_ASYNC_DOWNLOADS` | stays off; commented `beta.env` line for 4K / GPU-bound players | packaging/beta.env |

**Migration (existing players):**
- Frame generation, as the 60 fps default's "30 the betas wrote": once per launcher.json (marker
  `frame_gen_default=off`), `forget_written_frame_gen` turns launcher.json's `frame_gen=dlss` into off and drops a
  `frame_gen=dlss` line from lbppc.ini (no line = off; the launcher writes `frame_gen=off` at its next save). A DLSS
  there cannot be told apart from a choice: every launcher wrote its default DLSS into lbppc.ini at its first save and
  the game's Save writes `frame_gen=` from memory every time. FSR 3.1 or Off (chosen) stay; a file FSR 3.1 over the
  launcher's DLSS stays (the file wins). A player who chose DLSS gets Off once and picks it again; after the marker it
  stays. tests/test_launcher_ini_sync.py DefaultsTest.
- Upscaler: no migration needed: no `upscaling` line means never chosen (the launcher writes it only on a change, the
  game's Save only when the file had one), so those players get the PC's default; a line (Off included) is kept. The
  only choice kept elsewhere, FSR 1 in launcher.json from before 0.2.0, is written into lbppc.ini once so the default
  never replaces it.
- Create mode mouse: new installs and files without the line. The game's Save writes `mouse_create=` every time, so an
  existing `mouse_create=0` (chosen or written) stays: not migrated (a once-only flip like frame generation is possible
  if Ethan wants it). Superseded: turned on once, see the section below.
- DLSS sharpness: a new key, so everyone gets 0.50 until they change it.

**FSR 4 availability:** the Windows package ships no FSR 4 files (no `fsr4_shaders` INT8 model, no `fsr4vk`
amd_fidelityfx_upscaler_vk.dll, no DX12 bridge DLLs: package.sh copies only DLSS); the tester's "FSR 4 INT8 model files
not found: FSR 4 not offered" is that. FSR 4 on an RX 9000 is then only the AMD driver's own FSR 4.1.2 (Vulkan driver
provider or DX12 via the driver), which the game checks at start. So FSR 4 is the default only after the game wrote
`fsr4=ok` into upscalers.ini on an AMD GPU (new `gpu_vendor=` / `gpu=` lines, written by vk_temporal_upscaler.cpp; an
older file falls back to the adapter names); a new install's first start on a Radeon stays Off (never asks for an FSR 4
that would fall back to FSR 3.1). DLSS before the first start: Windows' display-adapter names from the registry
(`gpu_adapters`, no program started) contain an NVIDIA RTX, and the DLSS files are beside the game; after it,
upscalers.ini's `dlss=ok`. Not tested on an RX 9000 (none here).

**Quality note:** Native AA (DLAA) at 1080p is cheaper than Quality with DLSS 4.5 on the 4090 (2.2-2.3 ms vs
3.7-3.8 ms, earlier section) and keeps the most detail, so it suits the 1080p default. At 1440p / 4K output Native AA
costs much more (4x the pixels at 4K); Quality would be the better default there. Not built: a resolution-aware
default quality (Ethan's call).

**Setup's Trophies step** (`TrophyStep`, launcher): after SetupWizard finishes (set up or "Use this folder"), once per
launcher.json (`trophy_step_seen`) and only while keys.json has no key: explains trophies unlock without a key, the
masked key field with Show, Save / Skip (Escape = Skip). Save goes through `store_trophy_key`, now the one function
Extras > Trophy key uses too (same normalize_key check, same keys.json beside lbppc.ini; redaction unchanged); a key
that does not open the game's trophy file is saved but the card stays saying so. Layout: the card at UI scales 1.0,
0.625, 0.51, 0.40: nothing outside, only the two tabs' shadows overlap (as on the other cards); launcher pages
(out/tools/layoutcheck.py) as before. Synthetic key only.

Tests: test_frame_rate_env (FG off, mouse default on/offline/online, explicit 0), test_upscaling_env (default choice
before/after the first start, FSR 4 only on AMD with fsr4=ok, DLSS files, Native AA session), test_upscaling_choice,
test_launcher_ini_sync DefaultsTest (new install, FG migration once, chosen FG kept, FSR 1 kept), test_trophy_key
SetupStepTest, settings-union-test (mouse on, FG off, 1920x1080, sharpness 0.30 / DLSS 0.50, startup quality),
lbp-upscaling-test (DefaultQuality). Built in out/gpu-defaults (-j4): the four settings tests and the three changed
game sources (vk_temporal_upscaler.cpp, bbport_overlay.cpp, bbport_settings.cpp); no game launch.

### Beta 2 smoke-run fixes (2026-12-01)

- **Quality shown vs used:** every earlier launcher saved `upscaling_quality=quality` in launcher.json, chosen or not;
  with no line in lbppc.ini the launcher showed DLSS Quality while run.py started Native AA. Rule now: the launcher's
  quality is always lbppc.ini's line, else the default (`UC.from_ini` = `upscaling_env.choice_of`, unknown values too).
  No marker needed: launcher.json's copy was never what the game ran, and a quality chosen in the launcher or the menu
  is always written into lbppc.ini with it. Tests: test_upscaling_choice (shown = what run.py uses),
  test_launcher_ini_sync `test_beta1_player_sees_what_the_game_runs` (launcher.json frame_gen dlss + quality,
  lbppc.ini frame_gen=dlss only: FG off, DLSS Native AA shown and started; a chosen quality in lbppc.ini kept).
- **APPCRASH in tcl86t.dll (0x80000003) on every close with the X, since the first packages:** LBPPC.exe is frozen with
  PyInstaller `--windowed`, so `sys.stdout` / `sys.stderr` are None. `Launcher.close` flushed them before
  `os._exit(0)`: the AttributeError skipped `os._exit`, and Python's normal shutdown ran with the Tk main window
  destroyed inside its own click event, the log/friends threads alive: a Tcl panic. Reproduced from source with
  pythonw.exe (no console streams): title-bar click 0x80000003 twice, same module offset 0xfee74 as the testers'
  events; an `after` close (as --play's) survived it, which is why --play never crashed. Fix: the flush only for
  streams that exist, destroy guarded, `os._exit` always reached. After: pythonw click x3, WM_CLOSE, after: exit 0, no
  event; a frozen build (out/pyi-defaults-dist, package.sh's PyInstaller arguments) closed with its X 6 times: no new
  LBPPC.exe APPCRASH. Test: test_launcher_ini_sync CloseTest (close() reaches os._exit with both streams None).

### Quality default and the Create mouse once (0.2.0-beta2 final, Ethan; 2026-12-01)

- **Upscaler quality default: Quality** (was Native AA in the first beta2 build): `upscaling_env.DEFAULT_QUALITY`,
  `LbpUpscaling::DefaultQuality` (the in-game menu's start quality falls back to it); the launcher shows lbppc.ini's
  line, else Quality (`UC.from_ini`). At 1920x1080: run.py's line "Upscaler: DLSS Quality (default for this PC): scene
  1280x720, output 1920x1080", BB_UPSCALE_PRESET=1, and the launcher hint "Scene 1280 x 720, shown at 1920 x 1080".
  No migration: no line = the code's default, and no released launcher wrote `upscaling_quality=native` unasked
  (0.2.0-beta1's default was Quality; the launcher writes the line only when the Upscaler or Quality is changed there,
  the game's Save only when the menu changed one). Only the never-handed-out first beta2 build could have written
  `native`, and only with an Upscaler change. A chosen `upscaling_quality` line is kept.
- **Create mode mouse on once for existing players:** `forget_written_mouse_off` (launcher, once per launcher.json,
  marker `mouse_create_default=on`) drops a `mouse_create=0` line from lbppc.ini (no line = on). Up to 0.2.0-beta1 the
  default was off and the game's Save wrote `mouse_create=0` on every save (BbSettings `Switches`), so a 0 cannot be told
  from a choice. launcher.json never held the mouse (checked back to the Controls page's first version: its "Mouse in
  the game" is input.ini's mouse mode, a different thing), so there is nothing to change there but the marker. The
  marker is written into launcher.json at once (`store_marker`, the file's other keys untouched), because the
  Controls page writes a later "off" straight into lbppc.ini without saving launcher.json; after it, off stays off.
- **test_launcher_input** (known failure "mouse settings survive writing and reading"): not the Create mouse; the
  input.ini mouse mode is read as off while `input_settings.MOUSE_SUPPORTED` is False, by design. The test now
  expects that (also for "writing is stable" and R1's default mouse button); it passes.
- Tests: test_upscaling_env (Quality default, 1080p session 1280x720 -> 1920x1080, a chosen native kept),
  test_upscaling_choice, test_launcher_ini_sync (beta 1 files: FG off, DLSS Quality shown and started;
  `test_old_mouse_off_becomes_on_once`, `test_mouse_migration_keeps_on_and_other_files`), lbp-upscaling-test
  (DefaultQuality == Quality, RenderSize 1280x720).

## Beta 2 report, monstertrex (5070 Ti, 165 Hz, 4K DLSS Quality, uncapped; 2026-12-01): F120 up-lock fix

Text log only (`out/tester-reports/monstertrex-20261201/r/logs/run-20261201-233238.log`; launcher.json not opened).
The scene was 2560x1440 -> 3840x2160 for the whole log: his saved `upscaling_quality=native` came after it.

**Issue 2 ("uncapped sits at 60, randomly unlocks to 70+, back to 60 on a prize bubble").** The lead (REVEALFX
drops the rate) is refuted: REVEALFX only holds effect clip steps; nothing in a pickup touches `vr_q`. The only rate
changers are `vr_control`'s fit down, the late-pass down (two passes > 50 ms in a row) and the up-lock. Per-window fits
recomputed from the F94 lines (GPU / main thread / recording) show two cases:
- **The up-lock** (`vr_step_failed`: any down within 90 passes of an up doubles the lock, 60 -> 960 passes = 2 s .. 32 s,
  and the failed rate waits it out). Lines 10232-10451 (Introduction): 30 s at 60 with every fit 128-178/s, 0-16 late
  frames of 300, GPU thread 65 % idle, `ups 0`; it climbed (75) right when a 960-pass lock would run out after the
  downs at 9712/9836/10021. Same at 13343-13964 (Needlepoint): one try per ~30 s. Hitch passes (pipeline-build waits:
  "Pipelines: ... N waits, 50-100 ms waited" in every level window; 21 of the 113 logged slow passes in levels > 60 ms)
  right after a step up count as a failed step, so a pickup's first effect locks the rate for up to 32 s: "randomly
  unlocks" = the lock running out.
- **A real ceiling** in heavy scenes (Needlepoint 12251-13274, Introduction 8471-9522): GPU thread 0-12 % idle and
  30-40 % blocked on GPU ticks (`texture_cache.cpp:474`, the per-frame sync download `scheduler.Finish()`;
  `LBPPC_ASYNC_DOWNLOADS` off), recording 15-18 ms per frame -> the fit itself is ~60/s and most frames are late even
  there. That is the case `LBPPC_ASYNC_DOWNLOADS=1` (section above) is for; his 30-40 % is 3x the manor test's 12 %.

**Fix (on by default; each part has an off switch):**
- (a) A down within 8 passes of a hitch pass (pass > 55 ms or not one sim step; `LBP3_60FPS_VRHITCH=<ms>`, 0 = off)
  still steps down but starts no lock: the rate climbs back by the normal 15-pass rule once the fit allows.
- (b) A lock ends early, once per lock streak, when the up-fit stays >= the failed rate + 15/s for 45 passes (the scene
  got lighter); a retry that fails again waits the full lock as before (`LBP3_60FPS_VRRELEASE=0` off).
- F94 line: `; F120: up-lock N passes at R/s, downs after a hitch not locked N, locks ended early N`.
Build: out/gpu, ninja -j4, rc 0, 0 errors, no new warnings. No launch: no test drives a level, and the Pod on the 4090
sits at the cap where the lock never engages. Check in the next tester log with the new F94 fields.

**Issue 3 (drops to 30):** no 30 fps fallback anywhere (`fallbacks 0` in every window). The 30s are single-present
catch-up passes after a late pass (1-7 per 5 s in Introduction/Needlepoint, `single N`), slow frames of 75-190 ms with
pipeline-build waits (Introduction: 39 slow frames, max 596 ms; 966 compiles, 419 blocking waits, 2.9 s waited) and
level starts (10-17 passes/s). Heavy windows run near their ceiling (above), so each hitch shows.

**Issue 4 (layer movers stutter when they first load in, first levels after start):** first-use pipeline builds. The
pipeline cache started empty for this shader build (`Pipeline cache: new ... 0 of 0 preloaded`); Introduction:
10,231 draws skipped while building (async shaders: the object is not drawn until its pipeline exists) + 419 waits;
Bunkum / Needlepoint ~400 skipped each. The pipeline cache (storage database, flushed in play) and the driver cache
(saved every 20 s and at exit) keep them, so a second launch of the same build should preload them (not checked on his
PC: ask for the second run's `Pipeline cache: N of M pipelines preloaded` line). Interpolation of layer moves (LAYERDELAY, PLAYERFIX `layer`) shows small errors in the same log; not the
cause. No change.

## Local co-op without a count: console-style joining (2026-12-01)

Ethan: "Local co-op needs to be more intuitive, a launcher option to select how many controllers will be used is
clunky, I want seamless." Replaces #45's launcher box (Triage fixes, item 1).

**How the game finds users (unchanged, read first).** src/runtime_services.c: user 1 is logged in from the start
(`sceUserServiceGetInitialUser`, `GetLoginUserIdList` from `logged_in_mask`); users 2-4 come and go through
`runtime_user_login`, which queues LOGIN / LOGOUT for `sceUserServiceGetEvent` (the game polls it). On LOGIN LBP3 runs
its own join (it opens the user's pad with `scePadOpen(user)`, handle = user id, sets its light bar, adds a Sackboy,
"Place: ... / 2 players"); on LOGOUT it drops the player. Names: `sceUserServiceGetUserName` gives `LBPPC_USER_NAME_<n>`
or "<name> (n)"; online the users 2-4 are guests of user 1 (core/user_manager.h `guest_of`, np_guest.h ids
"<npid>(n)"). Until now src/runtime_pad.c logged users 2..N in as soon as a further controller was connected, N from
`LBPPC_LOCAL_PLAYERS` (launcher box -> lbppc.ini `local_players` -> scripts/local_players_env.py), default 1.

**Design (src/runtime_pad.c `local_players_join`, default when `LBPPC_LOCAL_PLAYERS` is unset):**
- Up to 4 players, no count. Player 1 = keyboard + mouse + the first controller, and it follows the controller in use
  as before (the DS4Windows/Steam mirror fix), but never takes one that is pressing Options/Start or PS/Guide.
- A controller nobody has joins as the lowest free user when **Options/Start or PS/Guide** is pressed on it (the
  PS4's "press PS to sign in"; Start as the usual PC "press Start to join", since Windows or Steam often takes the
  Xbox Guide button). Connecting alone does not join: a mirrored or
  virtual twin of player 1's pad, a pad left plugged in, or a wheel would otherwise become a ghost player 2 at every
  start. The press is confirmed 100 ms later and refused when, in that time, an owned controller (player 1's too)
  pressed Options/Start or PS/Guide as well, or another free one started its press (then only the first joins): a
  mirror presses with its real pad. The join press is hidden from the new player until let go (no pause menu).
- Unplugged / turned off / Bluetooth drop: the user stays logged in for `LBPPC_COOP_GRACE_MS` (5000) with its pad
  reading "not connected" (what a PS4 game sees); the same controller coming back (same serial when SDL has one, else
  the same GUID) takes the player again with no press; after the grace time LOGOUT (the game's leave). A PS4 keeps the
  user signed in for ever; logging out is the console-free way to let a friend leave by unplugging.
- When all 4 play, a further press is logged ("no free player"); when all are taken and one is in its grace time, a
  new controller's press takes that player over.
- The Players page choices (player2_pad..player4_pad, a fixed controller) and `keyboard_player` work as before.
- `LBPPC_LOCAL_PLAYERS=N` (tester's switch, beta.env or shell): exactly the old fixed-count code (1 = one player, no
  joining; 2-4 = each further controller is a player at once, logged out the moment it goes).
- Launcher: the "Players on this PC" box is gone; the Controllers panel's hint says how to join. lbppc.ini's old
  `local_players` line is **ignored** (named in the log header): as a fixed count it would keep everyone who once chose
  2 on the old behaviour with no box left to change it, and as a cap it would silently stop a third friend joining.
- Online names/ids: core/user_manager.h (both copies) now creates the guests 2-4 whenever joining is on (it only knew
  users 2..N before), same names "<name> (n)" and ids; only user 1 signs in to shadNet. test_np_guest updated.
- Test hook (off by default): `LBPPC_TEST_VPADS=<file>`: tokens `N` / `N:start+guide+cross...` attach SDL virtual
  controllers ("LBPPC test controller N") holding those buttons; unlisted ones are unplugged.
- **Found on the way, fixed:** SDL drops controller presses while none of the game's windows has the keyboard focus
  (`SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS` defaults to 0, never set), so the "Controllers in the background" switch
  (on by default) could not have worked for presses, and a join press did nothing (launch coop1: no join. Corrected
  2026-12-02: coop1's build did not log the focus yet; that its window was unfocused too is inferred from coop2, which
  logged "window focused: no" and joined with the hint set. No run compared the hint alone, or a real controller.) runtime_pad.c now sets the hint to 1 before it opens controllers; background_blocked() (the switch)
  decides alone, and a join press is not taken while it blocks.
- New log lines for players' reports: "controller connected: <name> (n connected)", "join press on <name>",
  "player N joined (<name>)", "... ignored: another controller pressed with it", "player N controller gone (logged
  out in 5000 ms unless it comes back)", "player N controller back", "player N left (controller gone)".

**Tests.**
- tests/test_pad.c (WSL Ubuntu, SDL3 /opt/deps, gcc -Werror; built in ~/coop-padtest): all 16 PASS, including the old
  fixed-count player 2 test and 4 new ones on SDL virtual controllers: no join on connect; Options/Start joins
  (LOGIN user 2), the join press hidden from player 2, player 1 keeps its controller; player 1 pressing with the
  free one (at once or 40 ms later) = no join; two free ones at once = one joins; PS/Guide joins; 4 players max
  (a fifth press: "no free player"); unplug = still logged in for the grace time, same controller back without a
  press, then LOGOUT; re-plug + press joins as player 2 again; `LBPPC_LOCAL_PLAYERS=1` = no joining. (pad-test
  hangs on Windows MSYS2 in the older file-injection part before any co-op code: run it in WSL, as before.)
- np-guest-test (out/gpu-coop): all passed (unset = guests 2-4 exist with "host (n)" names; 1 / 2 / 9 / x as before).
- Python: test_local_players_env 4/4 (old ini line ignored, tester switch wins, restart drops an earlier value),
  test_launcher_options 6/6 (new: no box, no local_players key, hint in strings.json and the menu text). Launcher
  screenshot of the Controls page (scratch data folder): the box gone, the two-line hint fits.
- **Launches through the launcher** (out/tools/coopdrive.py: `lbppc_launcher.py --play`, own data folder
  out/coop-data with an old `local_players=2` line, saves from m-r1-save-src, exe out/gpu-coop built from a HEAD copy
  + this change only (out/coop-src), launch.lock held per launch, text logs only, no frame dumps). No real controller
  was connected; virtual 1 became player 1's. **coop2** (fixed build): header "Local co-op: up to 4 players ...
  (lbppc.ini local_players=2 ignored)"; Pod at 31 s; Start on controller 2 -> "player 2 joined", "UserService event
  LOGIN user 2", "pad opened for user 2", the game's own **"Place: In the Pod / 2 players"**; unplugged 2 s and back ->
  "controller back", no logout; unplugged 15 s -> "LOGOUT user 2" after 5 s, "Place: In the Pod"; controller 3 plugged
  in + PS/Guide -> LOGIN user 2, "2 players"; controllers 3 (player 2) and 4 pressing Start together -> "ignored";
  controller 4 alone -> LOGIN user 3, **"In the Pod / 3 players"**. 60 FPS throughout, no fault. All with the window
  unfocused ("window focused: no").
- **Not shown (needs Ethan with real controllers):** two real pads (a DualSense/DS4 and an Xbox pad) in a level, not
  the Pod: join mid-level with Options/Start; the game's own on-screen join/leave (pictures not viewed here);
  unplug/replug and turn-off/turn-on (Bluetooth) mid-level within and after 5 s; a pad with DS4Windows or Steam Input
  mirroring it (no ghost player 2); the Xbox Guide button (Windows Game Bar may take it; Start works anyway); player
  2's light bar colour; online with a joined guest.

## Beta 3 check: `LBPPC_ASYNC_DOWNLOADS` at 4K, and F120 in a game (2026-12-01): async stays OFF; F120 works

Setup: RTX 4090, 7800X3D, through run.py with `LBPPC_GAME_EXE=out/gpu` (3ec6721), output 3840x2160, FSR 3.1 Quality
(scene 2560x1440; no DLSS files on this PC), frame generation off, frame rate limit -1 (no limit), `LBPPC_PROFILE=1`,
own user folder (out/m-r3-user-async, a copy of m-r3-user-merge: warm caches). Routes: the manor gas route
(out/runs/manor.plan, mdrive) and Newton's Airship (perfdrive, down from the map, 10 s idle + 150 s running right with
jumps; 2-3 `F111 capture readback` = prize-bubble captures per run). Needlepoint / Introduction: not on the route
save. Numbers are the level only (5 s windows after the last loading window); 1% low = 1000 / median of the windows'
p99 present interval. Text logs only. Runs out/runs/b3*.log; summaries: scratch scripts b3level.py / b3sum.py (as
asyncsum.py).

| Level only | ASYNC=0 | ASYNC=1 |
|---|---|---|
| Manor FPS | 92.3, 98.4 (77.4 first, cold run) | 99.4, 102.0, 97.5 (check run) |
| Manor 1% low | 58.0, 59.3 (51.9) | 59.6, 59.4, 58.7 |
| Manor gas windows FPS | 78.2, 89.1 (62.1) | 87.5, 87.9, 90.0 |
| Manor frames over 1.5x median | 861, 926 (893) | 1,076, 1,017, 1,269 |
| Airship FPS | 125.0, 126.1 | 112.6, 119.1, 124.5 |
| Airship 1% low (p99 interval) | 110.3 (9.07 ms), 112.4 (8.90) | 87.0 (11.49), 85.5 (11.70), 89.8 (11.14) |
| Airship frames over 1.5x median | 413, 422 | 920, 987, 440 |
| GPU thread blocked on GPU ticks | manor 14-20 % (max 44), airship 26 % (max 43) | 0.0 % |
| Crashes / error lines | 0 | 0 |

**Result: (a) fails the beta 3 bar ("better or equal everywhere"), so the default stays off.** The GPU-thread wait is
gone (as at 1080p), and the manor is a little better (+3-7 % FPS, 1% low equal), but the airship's 1% low is ~22 %
lower in all three on runs. Why: the airship at a 1440p scene is not GPU-bound on the 4090 (GPU 3.6 ms a frame), and
with the switch on the passes get slower: the F65 pass split shows the flips taking longer (extra flip 7.0 -> 7.6-7.9
ms, real flip 6.5 -> 7.2, real to flip 0.9 -> 1.1-1.3) and the F94 main thread 2.95 -> 3.2-3.5 ms a pass. Flips (and
WriteData, ZPASS, ...) still wait for the queued download jobs (`WaitDeferredSignals`), i.e. for the writer thread and
the GPU, and the GPU thread polls more (74-76 % of a core vs 60 %). More frames come in late (376-394 of ~585 per
window vs 220-322 of ~640), so the rate controller mixes in 3-present passes: p99 interval 8.9 -> 11-12 ms. The tester's
case (5070 Ti at 4K DLSS, 30-40 % blocked) is GPU-bound like the manor, not like this airship; the switch stays a
`beta.env` line for such players. Next step if wanted: no flip / WriteData wait for download jobs whose bytes no later
label depends on, or the switch only while the GPU thread is blocked > N % (both need a design pass).

**Correctness (check run b3mC1, switch on):** 12,031 jobs, 922,687 labels, late 0, mismatched 0, 24,063 job ranges
verified, overlap waits 0; no error lines, no exit in 13 launches (both modes).

**F120 (3ec6721) in a game: works.** Uncapped, the rate climbs well above 60 when there is room (pod 240, airship
130-135, manor 85-130 outside the gas). Evidence from the F94 lines:
- b3aB1 (airship): a window at rate 60 with `up-lock 921 passes at 110/s` (a ~30 s lock), the next window `locks ended
  early 1` and rate 80, then 120-130. Without (b) that is ~30 s at 60.
- Every run counts `downs after a hitch not locked` 1-6 and `locks ended early` 1-3; no run sat locked at <= 60 for
  more than one 5 s window, except b3mA1 (gas, ASYNC=0): 3 windows at 60-65 with a lock at 70 while the gas windows
  ran 58-62 FPS (a real ceiling there, the lock correct).
- Locks above 60 that do run their length are at rates that really failed (e.g. lock at 130 while the rate holds 125).

**Found on the way: 60 fps hooks missing for a whole session (NOT fixed by this change, and the cause given here was
wrong: it was never checked, the image is at 0xbf40000 and up, not 0x400000; see "60 fps hook memory" at the end).** 2 of the first 6 launches here (b3aA1, b3mB2;
also hA1, nB2 earlier: 4 of ~160 logs) printed `LBP3 60fps: unavailable (no memory within reach of the image)` and ran
at 30 all session. `alloc_near` (src/runtime_lbp3_60fps.c) searched 256 MiB above image + 64 MiB (below 0x400000 there is
almost nothing with `LBPPC_LOW_BASE`); when that was taken by host / driver allocations, no hook block fitted. Now 960
MiB each way (every block within ~1.03 GiB of the image and within 2 GiB of every other: rel32 still reaches), with a
log line `hook memory at ..., beyond the old 256 MiB search` when the new range is used. After the change: 7 launches,
0 failures, the new line never needed (not a proof: the failure is intermittent). Watch tester logs for both lines.

Build: out/gpu (-j4, rc 0; the default unchanged; includes the alloc_near change and, from the shared tree, the
shader-list worker's uncommitted pipeline-serialization edits at the time of the build).

## Shader list for 0.2.0-beta3: list loading fixed, no code in the list, first list recorded (2026-12-02)

Ethan approved shipping a shader list in beta3. Commit 2a24229 (shader build 67a4cf61c7becb7f). Recording still works
on the merged tree (`*_vs.meta`, `.meta`, `.key`, `build.bin` in user/cache/CUSA00473). Loading a list did not.

**Found and fixed**
- **Crash with a list (every cold start, in the Introduction, 3 of 3):** `Fault: read access to 0x8 at nvoglv64.dll`
  in `vkCmdPushDescriptorSetKHR` on `lbp3:VkRecorder`. Validation (B5): `Couldn't find VkPipelineLayout`. Instrumented
  (B6): `BuildListedPipelines` replaced pipelines the game had just made at use (origin 2) and drawn once; with the
  merge's deferred recording their commands still waited for the recorder thread. Now a pipeline already there is
  kept (`Shaders: listed pipeline ... already made: kept`, 6-7 per run) and `GPU: a ... pipeline was destroyed after N
  draws` logs any pipeline destroyed after use (0 since). Not explained: how the slot was filled between the
  "already there" check and the jobs loop on one thread (all were game-made, 1 draw); the fix holds either way.
- **733 ms frame at the end of the intro:** ~700 listed pipelines set up in 30 lookups of one frame. Now at most 4 ms
  of setting up per 33 ms (B8: 508 set up in 486 ms over 4.4 s); one log line per run.
- **Game-derived code in the list:** every meta ends with the SRT walker, x86 code the recompiler makes from the
  shader's own code. `tools/shader_list.py` now leaves it out (walker size 0, no address, also the writer's zero slack
  after it); the player's game makes it again from its own copy (`TranslateRecorded`) and saves it with the code.
  Format `LBPSLST3`.
- **Old memory in cache files:** `InfoPersistent` was written raw with its resource lists' unused `static_vector`
  slots, and every struct with its padding. Now `Info::Serialize` writes a clean copy, serdes `Write(const T&)` clears
  padding (`__builtin_clear_padding`), and the SRT header has no walker address. Format unchanged; a warm start from
  such a cache preloaded 873 of 873 (W1). The shader build changed (d8f5cf5a -> 67a4cf61): caches rebuild once.
- **Versioning:** the list carries the shader build that recorded it. Another build logs `Shaders: the shader list is
  for shader build X, this is Y: not used`. Both `package.sh` ship `out/lbp3-shaders.bin` only when the game binary
  holds that build, else print a WARNING. Any change to a fingerprinted source (gpu/CMakeLists.txt
  BB_SHADER_BUILD_SOURCES) means recording again.
- `run.py` flushes last_run.log per line. Python's 128 KiB file buffer kept minutes of log off disk, lost on a hard
  end and late for live readers.

**The list** (not in git; built from Ethan's dump): `out/lbp3-shaders.bin`, 8,474,795 bytes, SHA-256 6b126c96...201b,
shader build 67a4cf61c7becb7f. It holds:
- 857 pipelines (849 graphics, 8 compute) and 797 shader metadata;
- 719 programs: 622 located in the game files (file name, resource SHA-1, footer offset), 97 the game makes in memory
  (prepared at their first use);
- 83 vertex V# sets.

Recorded with out/tools/sldrive.py A5: through the launcher (`--play`), a fresh data folder (empty cache), the route
save, 4090. Covers the boot intro and its cutscene, the Pod and its menus, the Introduction (pause menu, Popit, tutorial
videos, prize bubbles), and The Legend of Bunkum. Needlepoint Peaks is not covered (A6 tried; a merge added nothing).
- Rebuild: see the `tools/shader_list.py` docstring (play on an empty cache with the build shipped, then the tool, then
  `--check`).

**What is in it, checked:** `tools/shader_list.py --check out/lbp3-shaders.bin --game <dump>` parses every section and
confirms every meta is walker-free. It reads all 622 listed shaders' code from the dump (110,703 distinct 16-byte
runs) and finds none of them in the list. An independent pass on the A3 list searched every run with `bytes.find`
(unfiltered), every whole program and every first 32 bytes: 0 found, and a planted 64-byte piece was found.

The metadata is the recompiler's description of each shader:
- resource lists with their T#/V#/S# locations (and the small immediates the shader builds them from);
- the runtime info and specialization;
- the flattened user-data buffer: descriptor values and any dwords the shader read through its tables, as recorded.

The keys are pipeline state, and the V# sets are vertex buffer descriptors. No shader code, no SPIR-V, no walker.

**Cold start, same build, same route (Pod, Introduction, Bunkum; 4090, 1080p, upscaler off), A5 no list / B8 list:**

| place | compiles | waits (ms) | draws skipped | slow frames | worst frame |
|---|---|---|---|---|---|
| intro cutscene (to the Pod) | 367 / 147 | 114 (77) / 90 (67) | 107 / 43 | 0 / 2 | 266 / 400 ms |
| Pod | 367 / 17 | 93 (81) / 32 (32) | 59 / 0 | 5 / 6 | 317 / 133 ms |
| Introduction | 736 / 99 | 353 (369) / 80 (65) | 118 / 17 | 6 / 4 | 251 / 134 ms |
| The Legend of Bunkum | 130 / 5 | 61 (81) / 4 (6) | 6 / 0 | 26 / 0 | 150 / 35 ms |
| total | 1,600 / 268 | 621 (608) / 206 (170) | 290 / 60 | 37 / 12 | |

Notes on the table:
- A5's Bunkum row covers 3 visits; most of its compiles are on the first.
- Needlepoint (not in the list): B8 83 compiles, 36 waits, 11 skipped; A3 (older build, no list) 86 / 43 / 1.
- First start: the preparation scripts took 6.7-7.7 s before the game's first line, the same with and without.
- With the list the game spends 0.9 s more before play ("632 shaders translated from the game files ... 11 of 857
  pipelines ready, 846 waiting"). The launcher shows "Preparing shaders" from 0 % to 100 % in 53 steps over that 0.9 s,
  then "Running".

**Open**
- **One 400 ms frame at the end of the intro with the list:** about 60 in-memory programs are first used in one frame,
  and `InstallListedProgram` translates all of each one's listed permutations at once (up to 22, 31 ms). Without the
  list the same point had 367 compiles, 107 skipped draws and a 266 ms worst frame. A per-frame budget there would
  spread it.
- 846 of 857 pipelines wait for programs the game makes in memory, so most of the list's pipelines are set up during
  play (budgeted), not at the start.
- The other workers' builds from this shared tree also see out/lbp3-shaders.bin (run.py's fallback). It is used only
  when the shader build matches.
- The list was not run on AMD or Linux. The shader build is a source fingerprint, so it is the same on Linux.

## 0.2.0-beta3 packages (2026-12-02)

**These hashes are the first packages, replaced: see "The shader list off by default" below.**

Commit 912b47e, shader build 67a4cf61c7becb7f (in both packages' game binary). Nothing pushed or published.

| File | Bytes | SHA-256 |
|---|---|---|
| dist/LBPPC-0.2.0-beta3-windows.zip | 117,419,945 | 0bf23299e880328101ed08f32a60f77b5646b48d0a0630d0b4ea162bbb4dea70 |
| out/LBPPC-0.2.0-beta3-linux-x86_64.AppImage | 37,968,376 | b50b87be7e0eecf63d2f8531f16b731844fd8554b846ee97bed482e33b5a9460 |
| bin/lbp3-shaders.bin in both | 8,474,795 | 6b126c96e452b09ee25dcba4243a3c9e7f5519167dc7b193e9ed87d8d182201b |

- **How (as beta2d):** `git archive` into out/pkg-src-beta3, the six submodules' sources by tar, the git-ignored root
  input.ini, the DLSS files and lbp3-shaders.bin copied in by hand. Windows: LTO and PGO off, ninja -j4, package.sh.
  Linux: an LF archive (`core.autocrlf=false`) into ~/lbppc-b3, ~/env.sh's environment, build.sh with -j4 and an emptied
  fsr-vulkan patch loop, **LTO ON** (build.sh's default there, as beta2d's AppImage had).
- **Contents:** against beta2's file lists the only difference is lbp3-shaders.bin, in both. Local paths 0; no game
  files, keys, logs or user files. `shader_list.py --check --game` on the packaged list: 622 shaders read, 0 code runs
  found.
- **Tests:** Python 18 of 18 with Windows Python (MSYS2's Pillow fails test_icons: other PNG compression; a bash login
  without USERPROFILE fails test_trophy_key). C++ on Windows 46 of 50, the four known failures (run them from
  PowerShell: without TEMP five more fail). Linux build.sh --test: only posix_mutexes; pad-test passes with its co-op
  cases.

**Smoke runs** (through the launcher's Play, RTX 4090, text logs only, a pad file pressing Cross up to the Pod; all
reached the Pod, 60.0 FPS there, no fault, no crash event, launcher closed with its X each time):

| Run | List | Compiles | Worst frame reaching the Pod |
|---|---|---|---|
| beta3, new install, DLSS Quality 1080p | yes | 328 | 751 ms |
| the same, `BB_SHADER_LIST=off` in beta.env | no | 543 | 400 ms |
| beta3 first start on beta2 files, FSR 3.1 Balanced 720p | yes | 327 | 667 ms |
| beta3 second start on them | cache | 293 | 234 ms |
| beta2 first start, the same settings | - | 543 | 400 ms |
| beta2 second start | cache | 437 | 384 ms |

- The list saves compiles, but its single frame on reaching the Pod is **longer** (one run per case). This is the open item
  in the section above (`InstallListedProgram` translates every listed permutation in one frame); the per-frame budget
  there is the next step.
- beta2 files: `Pipeline cache was written by another build (d8f5cf5a9bd6b3d8): rebuilding it for this one`, 933 files
  cleared once; second start `679 of 824 pipelines preloaded`. 145 are not preloaded (beta2's second start also left
  145: 47 of 192), so not new; not looked into. Settings kept (upscaler, quality, resolution, mouse_create=0);
  `local_players=2 ignored` logged.
- Not tested: real controllers, the AppImage on a real Linux desktop, AMD / Intel, online.

### The shader list off by default, beta3 repackaged (Ethan, 2026-12-02)

`run.py` (`use_shader_list`) sets `BB_SHADER_LIST` only with `LBPPC_SHADER_LIST=1` (a commented `beta.env` line); a
`BB_SHADER_LIST` someone set still wins. Nothing else turns it on (launcher and AppRun checked). The list stays in both
packages. The first beta3 packages (the table and hashes above, never handed out) had it on by default.

**Why:** the evidence does not carry a default.
- Intro and Pod, at the decision: one run per case. The frame on reaching the Pod was longer with the list (751 against
  400 ms); only the compile count was clearly better. The repackaged build's smoke runs are a second DLSS pair: the same
  for both (683 against 399 ms; 325 against 543 compiles). The waits (178 / 152 ms with, 125 / 126 without) lean the
  same way; the skipped draws (164 / 6 with, 87 / 56 without) are run-to-run noise.
- Levels (Introduction, Bunkum; the A5 / B8 table): upscaler off, on the very route that was recorded, and the no-list
  Bunkum row is 3 visits.

**Still to do before it can be on by default:**
- a per-frame budget in `InstallListedProgram` (a fingerprinted file: the list must be recorded again after it);
- recording with DLSS and FSR on;
- several runs each way.

**The packages now (commit 0c6cb73, same shader build and list file):**

| File | Bytes | SHA-256 |
|---|---|---|
| dist/LBPPC-0.2.0-beta3-windows.zip | 117,419,171 | 90a696574f968acc3f0fc1f7b4b48cd71987ad066e330b9743737167e351cda0 |
| out/LBPPC-0.2.0-beta3-linux-x86_64.AppImage | 37,968,376 | bcb79d8f21ca0b35bdb4145f459cbbca7d161ce74d9ae541fb7bdd6fccd297f9 |

Nothing was compiled: the commit's files over out/pkg-src-beta3 and ~/lbppc-b3 (compared: no difference), then
package.sh. The game binaries are byte-identical to the first packages'. Changed: run.py, beta.env (beta.env.example) and
what PyInstaller makes anew each time (`_internal/base_library.zip`; on Windows LBPPC.exe too). Python tests 18 of 18.
Smoke (out/pkgcheck-beta3b, new install, DLSS Quality 1080p, to the Pod, 60.0 FPS there, no fault): list off, no
`Shaders: list prepared` line, `Pipeline cache: 0 of 0 pipelines preloaded`; `LBPPC_SHADER_LIST=1` in beta.env, `Test
switches: LBPPC_SHADER_LIST=1 (beta.env: 1 line)`, `Shaders: list prepared in 0.9 s: 632 shaders translated`.

## Local co-op on / off (2026-12-02, Ethan): launcher and in-game menu, live

lbppc.ini `local_coop` (1, or no line: on; 0: off), apart from the old ignored `local_players`. Launcher: Controls >
Controllers, "Local co-op", with what it does now beside it. In-game menu: Controls page, "Players" section, first row.

- **Off:** one player, no joining, and any controller drives player 1 (it follows the one in use), as
  `LBPPC_LOCAL_PLAYERS=1`. Two differences, so that nothing is left dead when the switch is used in play: a keyboard
  given to player 2-4 is player 1's, and a controller chosen for player 2-4 can drive player 1. Both choices are kept
  and count again when it is on.
- **Live** (src/runtime_pad.c `coop_off`, read at every pad read). Off in play: everybody who joined leaves through the
  same LOGOUT as an unplug, at once, also in the 5 s grace time. On: joining is possible again; a Start held since
  before does not join, and a controller that had gone comes back as nobody's until it presses. Turned off with player
  2's controller: the menu has the input, so the press does not reach the game, and that controller then drives player 1.
- **`LBPPC_LOCAL_PLAYERS` wins**: the row is greyed in both places, with the reason. Nothing goes into the environment
  for the switch, or the menu could not turn it on again.
- **Neither side undoes the other:** the launcher writes the line only when its box is clicked, and reads it again when
  the game closes. The game writes it only in the first Save after its own menu changed it (`SetLocalCoop`); any other
  Save keeps the file's line. (`mouse_create` and the other switches are still written at every Save.) The launcher's
  change while the game runs counts from the next start.
- **pad-test correction:** the older tests left a touchpad click held on player 1's virtual controller, so it counted as
  in use and could never follow another one: 667d85c's "player 1 does not follow a joining controller" check passed
  whatever the code did. It is released now, and the check passes for real.
- **Tests:** pad-test (WSL): all pass, with off at start, off live with a guest, off in the grace time, on again, held
  presses, `LBPPC_LOCAL_PLAYERS=2` over the switch. settings-union-test, menu-rows-test, np-guest-test, game-menu-test
  pass; menu-preview: 17 sizes, 0 failed. Python: local_players_env 5, launcher_options 6, launcher_ini_sync 17,
  frame_rate_env 15, settings_menu 13, launcher_input pass. The launcher's Controls page measured with its window hidden
  at scales 0.6, 0.75, 0.9, 1.0 and 1.5 (on, off, reloaded after a game change, beta.env): fits. No screenshot taken
  (Ethan's launcher was open).
- **Shader build 67a4cf61c7becb7f, unchanged** (in out/gpu/LBPPC-Game.exe too): no file of the fingerprint was edited.
- **Not done:** no game launch (Ethan's launcher was open). Not seen: the row in the real menu, with a controller; how
  the game takes a LOGOUT from the menu, two or three at once, mid-level or online.

## Launcher: taller title bar, the logo on the banner (2026-12-02, Ethan)

- **Title bar 38 -> 52** (Windows; `TITLE_HEIGHT`, still 0 on Linux): globe 30 -> 42 px, LBPPC 17 -> 23, version 12 ->
  13, buttons 24 -> 28, all centred in the felt above the lime rule (`theme.TITLE_RULE`). The window is 1180 x 1046 (was
  1032); the Game log window has the same bar and grew by 14 too. The scale a screen gets is unchanged at 1080p and
  1440p (100 %); on 1280 x 720 about 0.617 (was 0.625), at 1536 x 864 about 0.749 (was 0.759).
- **The logo** (logo.png as it is, over a soft shadow, `theme.shadowed_logo`, made at the shown pixel size): 132 px on
  the banner's right end over the friends list, on Linux the window's only one; 84 px in the top right corner of the
  welcome and setup cards. No new asset: both package.sh pass launcher/assets to PyInstaller (--add-data; no .spec).
- **Older fault fixed on the way:** `ui_scale.image` cropped redrawn text to its scaled height, so labels lost their
  lowest 1-2 pixels at 0.75 ("Password", "Save file"). It now keeps the height, as it did the width.
- **Checked:** all pages at 0.6, 0.75, 0.9, 1.0, 1.5 (nothing outside the window, nothing on the logo, no text over
  text), the two cards' titles clear of the globe in every language, drag, minimise, close, Game log, with the window
  off-screen. Linux's layout (no title bar) only as drawn on Windows. Python tests 18 of 18 files.
- **Not checked:** a real Linux desktop; the banner over a real game's artwork (a plain colour picture stood in for
  it); restoring from the taskbar by hand. Not packaged: Ethan sees out/launcher-logo first.

## Player 1 keeps its controller; the join notice (2026-12-02, Ethan's two real controllers)

**Cause** (his log, pkgcheck-beta3b, DualSense + DualSense Edge): current_gamepad() let player 1 follow any free
controller in use while its own was idle, except one holding Start / PS. The Edge pressed Cross first (5249-5250), became
player 1's, and its Start then only paused (5938 -> "Paused" 5958). It joined at 7192 because Start was its first press
after a connect. (The pause at 5780 has no Start in the log; not explained.) 667d85c's pad-test never tried another
button first.

**Rule, with local co-op on** (src/runtime_pad.c "Player 1's controller"; off or `LBPPC_LOCAL_PLAYERS`: as before):
- The controller player 1 really used is player 1's while it is connected. Used = a button, or a stick or trigger past
  half, after it was seen at rest once (a pedal held since the connection is no use).
- One only assigned (silent virtual pad, wheel, a keyboard player's) gives way to the one used, Start included: no ghost
  player 2. So a friend who presses a second controller before player 1 ever used one is player 1; for a player 1 on
  the keyboard only, choose "None" for player 1 on the Players page, then the first controller joins as player 2.
- Player 1's drops: a free one is lent at once; player 1's own back within 5 s is player 1's again, also when the lent
  one was pressed. Back later: again with any press, if the lent one was not used; if it was used, it stays and the old
  one waits to join (a single player who swapped).
- Mirrors (DS4Windows, Steam Input) are learned: 5 presses in a row that both have within 100 ms and none that only one
  has. A mirror never joins, gets no notice, and player 1 has it when its own goes silent. A single press of one's own
  settles the other way for that connection. Not covered: player 1's controller goes silent, still connected, before
  its mirror was learned; then Players page, or unplug.
- Notice ("Press Options / Start on this controller to join as player N", the trophy notice's box, lbp3gpu_notice): once
  per connection, at most one a minute and five a session; not for the join press, a mirror, a full game, co-op off,
  the menu open.

**The join press does not pause the game for player 1**: his log has no player 1 Options read and no "Paused" between the
join press (7192) and "2 players" (7592); pad-test reads both players at each frame of the press.

**Tests.** pad-test (WSL): the regression test (Cross, stick, then Start on the second one) fails on 2dd9579
("current_gamepad()==p1") and passes now; 6 new ones for the rules above; all pass. The tests found two faults in the new
code before it was committed: a quick Start tap gave the notice too, and a lent controller's press made player 1's own
forgotten (seen in the code after a failed run; that run may also have failed from the test's own timing, 280 of 300 ms,
which later failed a run of the fixed code; shortened, then 8 of 8 runs pass). Virtual controllers only. out/tools/coopdrive.py needs a press on virtual controller 1 first now.

**Not done:** no game launch (a launcher was open), so the notice was never seen on screen. Real controllers: the tester
guide's "The second controller, in any order".

## 0.2.0-beta3 packages from d657f0c (2026-12-02); replaced by the 5097320 packages at the end

| File | Bytes | SHA-256 |
|---|---|---|
| dist/LBPPC-0.2.0-beta3-windows.zip | 117,426,765 | c453d9df6fd4d992af45b3b082d9d30560821b65bde61ced03b99909341c26c0 |
| out/LBPPC-0.2.0-beta3-linux-x86_64.AppImage | 37,976,568 | 33292c3628ae121758d6875f5ec3cb46d4628397deb54de4830b5628adfaef6b |

- Both rebuilt; every file of out/pkg-src-beta3 and ~/lbppc-b3 compared with the commit (1,334, no difference). Shader
  build 67a4cf61c7becb7f in both game binaries; list file 6b126c96...201b in both, off by default. Local paths 0; against
  the beta2 zip only lbp3-shaders.bin is new.
- `package.sh` must run from a shell that has not sourced msys2-env.sh (it stops at `USER: unbound variable`).
- Tests: C++ on Windows 46 of 50 (the four known), Python 18 of 18, WSL only posix_mutexes; pad-test passes ("presses
  Cross, moves its stick, then Start: joins as player 2, no pause").

**Smoke runs** (launcher's Play, RTX 4090, 1080p DLSS Quality unless said, text logs; a real DualSense was connected, not
used; virtual pads by LBPPC_TEST_VPADS, both named "LBPPC test controller 1" by SDL). No fault, no crash event.
- New install, Pod reached. Virtual pad 2: Cross, then Cross + Circle -> `notice on ...: Press Options / Start on this
  controller to join as player 2`; Start -> `player 2 joined`, `LOGIN user 2`, "In the Pod / 2 players".
- Launcher's Local co-op off: `local_coop=0`; log `Local co-op: off (lbppc.ini local_coop=0), one player` and `local co-op
  off (lbppc.ini local_coop): one player, no joining`; the same Start joins nobody; still 0 after the game closed.
- On again, guest joined, the real row in Insert > Controls (LBPPC_MENU_FILE key_press Down, Up, Space): `local co-op off`,
  `player 2 left (local co-op off)`, `LOGOUT user 2`, "In the Pod"; after closing, lbppc.ini and the launcher's box off.
- Beta2 files (made with beta2; FSR 3.1 Balanced, 720p): settings kept, 933 cache files cleared once. Second start: 47 of
  192 pipelines preloaded, and the 30 fps fault below.
- Not driven: opening the menu with Insert or L3 + R3 (the menu file's `open`), the notice seen on screen, real
  controllers, a level.

(The cause and the fix after these packages: "60 fps hook memory" at the end.)

**Open in these packages: `LBP3 60fps: unavailable (no memory within reach of the image)` in 2 of 5 beta3 starts** (new install
first start; second start on beta2 files), so those sessions ran at 30. The wider search (4da49ef) does not help there.
- Read-only map (VirtualQueryEx) at the Pod, below 0x50000000: a 1,024 MiB private block, ~80-98 MiB committed, at
  0x132a0000 to 0x140e0000 in every mapped start, good ones too. It starts ~100 MiB above the image (0xbf40000), and the
  search range above the image ends at 0x4bf40000, so this block covers nearly all of it. Free 64 KiB steps below 0x50000000:
  0.1 MiB in the failed start, 5.5 to 13.1 MiB in the good ones (beta2: 32.2).
- Who makes the block is not known (not runtime_low_map, which commits all it hands out). The maps are from later than the
  hook installation. The first failed start was not mapped.
- To look at: the block's owner; a search past its end (rel32 reaches 2 GiB); or a hook block reserved at process start, as
  the stub pool is (probe.c stub_pool_reserve).

## 60 fps hook memory: the cause of the 30 fps starts, and the fix (2026-12-02, 56a01b1)

**Cause.** The exe is linked without high-entropy addresses, on purpose (gpu/CMakeLists.txt: the PS4 range must stay
free), so every allocation without an address goes to the lowest place it fits, next to the image (0xbf40000 in the
packages; 0xd6a0000 / 0xee10000 in some checkout starts). The hooks were the last to ask, after `bbgpu_init` had loaded the driver.
- The 1,024 MiB private block is NVIDIA's driver: lldb with a breakpoint on `NtAllocateVirtualMemory` >= 512 MiB shows
  two reservations of 0x40000000 with no address: `nvoglv64.dll`, then `nvgpucomp64.dll` (the driver's shader
  compiler). Same in `bb-gpu-capabilities.exe` (once) and `LBPPC-Game.exe --vulkan-only` (3 of 3 runs). Driver 617.14, RTX 4090.
- Map of one `--vulkan-only` run: the first block at 0x9d40000-0x49d40000, the second does not fit below 2 GiB
  (0x7fff0000), and ~830 MiB between the first one's end and 0x7ffe0000 is free. 4da49ef searched to image + 1 GiB,
  which ends inside the first block.
- So a start depended on the small gaps left between the image and that block. What fills them on a bad start (heaps,
  stacks, DLL data) is inferred from the packager's maps (0.1 MiB free in the failed start, 5.5-13.1 in good ones).
- Not the SlotVectors (58 and 6 MiB), checked in the exe.
- Frequency: 41 different starts in this worktree's readable logs, 6 failed, all on driver 617.14 (38 starts); 621.14
  has 3 starts, too few to compare. No commit found that made it more frequent. 0.1.x has no such hooks.

**Fix.** `alloc_near` takes its blocks from the 2 MiB pool probe.c reserves first thing in `main` (`runtime_hook_memory`):
from the top down, each with a no-access page after it; the game patches keep the bottom. The search is the fallback:
to image + 1728 MiB, 256 MiB below, so every block is within rel32 of the image and of the others. A failure logs the
largest free gap and the largest allocation; the first block's address is logged at every start. Linux installs no
60 fps hooks (both files pass `gcc -fsyntax-only` in WSL; no Linux build made).

**Deterministic test** (no window, no GPU): `LBPPC_LOW_BASE=0x400000 LBPPC-Game.exe --hook-memory-test` takes every free
64 KiB place within reach of the image. The search alone then finds nothing; with the pool 24 of 24 blocks are placed,
in reach and executable. 30 of 30 runs pass; also with the pool's usual place taken (`LBPPC_TEST_STUB_SPACE=below`,
build before the wider fallback); with `LBPPC_TEST_HOOK_SPACE=nopool` it fails. In a game start, `full` / `nopool`
does the same before the hooks (not run).

Tests: all 50 C++ test targets build; object-motion-cache, np-guest, pad-use and settings-union pass, the other 46 were
not run. 5 related Python tests pass. Shader build 67a4cf61c7becb7f unchanged.

**NOT DONE: real game starts.** 0 of the 20 asked for, and no start with the new code has installed the hooks in the game
yet: the PC was in use at every attempt (Ethan's ~10 minute rule). When it is free:
`python out/tools/hookstarts.py cold 20` (stops by itself when anything is in the way), then one longer start to see F94
lines. The tool is git-ignored.

## 0.2.0-beta3 packages from 5097320 (2026-12-02); these replace all earlier beta3 packages

| File | Bytes | SHA-256 |
|---|---|---|
| dist/LBPPC-0.2.0-beta3-windows.zip | 117,429,595 | 592436e669c8e898fa2f360f31bc6963360b6122bde5f9d1cc2e17f094c72f62 |
| out/LBPPC-0.2.0-beta3-linux-x86_64.AppImage | 37,976,568 | 13215bb3c8d1772d1b93bc0dcba6f6bfd001b559705cf5b3a791a558e619710f |

- Built as the d657f0c packages; 1,334 files compared with the commit, no difference. Against those packages only the game
  binary changed (and what PyInstaller makes anew). Shader build 67a4cf61c7becb7f, list 6b126c96...201b in both, off by
  default. Local paths 0, no dump, keys or user files.
- Tests: C++ on Windows 46 of 50 (the four known). Python 18 of 18 on Windows, 17 of 18 in WSL: test_icons, the icon
  file compared byte for byte (see "Tests" in the first beta3 packages section for the same under MSYS2). WSL build.sh
  --test: only posix_mutexes.
- **Hook memory test, the packaged exe:** with `LBPPC_LOW_BASE=0x400000` (what run.py sets, with setdefault, at every
  start) 20 of 20 pass, "24 of 24 blocks with the pool"; the control `LBPPC_TEST_HOOK_SPACE=nopool` fails, as it should.
  **Without LBPPC_LOW_BASE it fails every time (10 of 10)**: stub_pool_reserve makes no pool then and the image goes to
  0x800000000. No launcher start is like that; a bare `--hook-memory-test` is not a valid check.
- **Real game starts: none.** No game or launcher was started in this job (Ethan at the PC). The 30 fps start has a fix;
  whether it holds in real starts is open.

## 0.2.0 packages from 95e4b6d (2026-12-02); final, nothing published

| File | Bytes | SHA-256 |
|---|---|---|
| dist/LBPPC-0.2.0-windows.zip | 117,437,343 | 98a3ca40a039b0437878feb85ce6e464882ccc60929727d1db675173e3e5a0ae |
| out/LBPPC-0.2.0-linux-x86_64.AppImage | 37,976,568 | 3bb6926a792d543bf57b5d8d06becde3ce96281d43a10cc0b36ecb38c375cf89 |

- Built as beta3, in out/pkg-src-0.2.0 (Windows exe with symbols: out/LBPPC-Game.exe there) and ~/lbppc-020; 1,336 files compared
  with the commit on each side, no difference. Shader build 67a4cf61c7becb7f, list 6b126c96...201b in both, off by default.
  Game binaries built from eacb44e + 48e99a2; 95e4b6d changes only Python, a test and a note.
- **48e99a2:** LBPPC-Game.rc still said FileVersion / ProductVersion 0.2.0-beta3; now 0.2.0 (two strings, no code).
- Against the beta3 zip: beta.env gone (package.sh ships it only for versions with a "-"), five licence files back (protobuf,
  abseil, openssl, miniupnpc, zlib; 0.1.5 had them): package.sh reads /clang64/share/licenses, so it must run in MSYS2's own bash
  (`C:/msys64/usr/bin/bash -lc`), not Git Bash. The beta3 zips lack them. Local paths 0; no dump, keys, logs or user files.
  "beta3" is left only in a comment in run.py. The title bar says "0.2.0 beta" by design.
- **Linux LTO link:** -flto=auto ran 8 jobs and took free memory to 5.35 GB (under the 6 GB rule); stopped, then done with
  `taskset -c 0-3` (4 jobs, lowest reading 6.7 GB). Use that next time.
- **Tests:** C++ on Windows 46 of 50 (the four known). Python 19 of 19 on Windows, 18 of 19 in WSL (test_icons, known). WSL
  build.sh --test: only posix_mutexes. Packaged exe, hook memory test with LBPPC_LOW_BASE=0x400000: 10 of 10. AppImage: libraries
  resolve (0 missing, 0 from build folders), the frozen launcher starts scripts, updater.stage() takes it; no window was opened.
- **Update from 0.1.5** (the official zip, digest as on GitHub): 0.1.5's own updater.py check / download / stage / start_apply, with
  GitHub replaced by a server on this PC; the staged 0.2.0 LBPPC.exe installed itself and started the launcher ("Updated to
  LBPPC 0.2.0"). Invented saves (Main and a second save file) and input.ini byte-identical; the settings kept (launcher.json: new
  keys only; lbppc.ini: upscaling=fsr1 added from launcher.json); all 1,204 packaged files are 0.2.0's (input.ini is the player's);
  no old file left. The update card's buttons were not clicked: 0.1.5's LBPPC.exe itself was not run.
- beta.env is neither in the 0.2.0 package nor in updater.KEEP: by the code (not run), an update over a beta leaves the
  tester's beta.env in place, with any switch they turned on still in force.
- **Change password:** lbppc.com answers 400 to the packaged scripts' GET; the link stays hidden (seen in two launcher starts).
- **Launcher:** started with an empty data folder: the welcome card, closed with exit 0. Picture for the website: out/launcher-0.2.0.png.
- **No game start to the Pod:** no LBPPC process was running, but the PC was in use (idle 0 s; Ethan's ~10 minute rule).

- **Game start of the packaged 0.2.0 build (after the list above):** the first try was closed while loading (free memory below 6 GB, a build in WSL). The second reached the Pod in 30 s and stayed there 65 s at 59-60 FPS; closed by its window, launcher exit 0. Offline, own data folder.

## #114 black picture on an HD 620 (2026-12-02): cause inferred, fix written, GAME NOT BUILT OR STARTED WITH IT

Logs: out/tester-reports/114 (git-ignored). Driver 101.2141, 4 hardware threads, so **one** background build thread.

**From the logs (proven):**
- The builder does not stall for good. The same thread (13044) had both caught faults of last_run.log and then built all the rest:
  the "draws skipped while building" lines end about 3 s after the second one. "27 open ... until the end" was the
  last such line, not the state (it is printed once per pipeline, 20 at most).
- What held the queue was the driver call itself: pipeline 65c908bbc04f014f (vs 461c4e6d9a93c15b, no pixel shader) kept the only
  thread about 20-25 s and then faulted. In last_run.log that was the second visit (the first faulted at once); in
  run-20261202-183208.log (134-155 open) the first, so the skips began **before** a fault was caught.
- The second visit is ours: FinishAsyncBuilds drops the pipeline object with its kCompilerFault mark, and the #68 rule
  ("unusable (empty), made again") sends it to the driver once more.
- Then nothing is skipped as "building" for over 2 minutes, with that one pipeline missing.

**Why it faults (inferred, strong):** it is a rect list, so it gets our tessellation stages. Those are made from
runtime_infos[Fragment], which keeps an **earlier** draw's pixel shader when the draw has none. Cached keys on this PC: 65c908bb's
stages read location 2, the vertex shader writes only 0 (VUID-RuntimeSpirv-OpEntryPoint-08743). d1d0a8ea841f75f2 is the same
vertex shader and state apart from cb_shader_mask, with leftover locations 0 and 1, and a pipeline of that vertex shader did
build on the HD 620 ("Empty draw (skipped): vs 461c..."). The rect list with a pixel shader has no inputs at all.

**Why the picture is black (not shown):** the missing pipeline is the only thing left out after the queue emptied. What its draws do
(a depth or stencil clear?) was not looked at in a run.

**Fix** (gpu/shim/bbport_intel_pipelines.*): vkCreateShaderModule and vkCreateGraphicsPipelines are wrapped on Intel's Windows driver
only (`LBPPC_INTEL_PIPELINES=0` off, `=1` on any driver). Our stages without a pixel shader pass positions only; a pipeline the compiler
faulted in is refused the second time. It is a wrapper because vk_graphics_pipeline.* and vk_pipeline_* are in the shader
build fingerprint: unchanged, 67a4cf61c7becb7f. **At the next change of the fingerprint: give EmitAuxilaryTessShader an empty fs_info
when there is no pixel shader, keep the kCompilerFault pipeline in FinishAsyncBuilds, and drop the first half of the wrapper.**

**Minimised window (all three logs end with it, exit 0x17):** the surface was 0 x 0, Intel refused the swapchain, the port went over to DXGI at
1 x 1, and 1 x 1 at 16:9 is a frame image of 1 x 0. Now Recreate keeps the old swapchain while the surface (or the client area) has no pixels,
Present skips, and SetExpectedGameSize keeps the last size. This part is on every driver: one more surface query per resize,
otherwise the same calls while the window has pixels.

**Tests:** intel-pipelines-test (made-up driver, 300 ms then a real access violation, one thread, newest first): without the
wrappers 2 visits and 311 ms of waiting, with them 0 and 0 ms; another faulting pipeline 1 visit, 2 ms. driver-fault-guard-test passes.
Both compiled by hand into out/build-114. Python 18 of 19 (test_icons: MSYS2's Pillow, known).

**NOT done:** the full build, the other C++ tests and any launch: the session's permission check refused ninja. vk_instance.cpp, vk_presenter.cpp
and vk_swapchain.* have **never been compiled** with this change. To do: full build, all C++ tests, then one launch with
`LBPPC_INTEL_PIPELINES=1` and the window minimised and restored (windowed and exclusive fullscreen; also `LBPPC_PRESENT=dxgi`).

**Cannot be guaranteed:** a fault jumps out of the driver without unwinding; a lock it held stays held. At igc64.dll+0x1b05289 it
evidently held none. A first visit to some other bad pipeline can still hold the one build thread for as long as the driver takes.

**On staging (2026-12-12, branch staging-tickets, for 0.2.1):** cherry-picked onto origin/staging 3642f14. Full build (build.sh) passes; bbport_intel_pipelines.h now comes after vk_common.h in vk_instance.cpp (before it, vulkan_core.h came without VK_ENABLE_BETA_EXTENSIONS and vulkan.hpp failed). The 28 CI C++ tests, intel-pipelines-test and driver-fault-guard-test pass. **Still no launch.**

## UI smear with DLSS / FSR (0.2.1, branch staging-ui; 2026-12-13)

Report: menu and UI text smears with DLSS (less with FSR, gone with no upscaling); #119 (a wrong-looking face icon in the
level rating UI that went away with another upscaler), maybe #118/#120/#121.

**Cause.** LittleBigPlanet 3 draws part of its UI into the render-size scene colour after the scene, before the display
pass: the frame's tail after the `ClearStuffWhileWaitingForMLAA` marker (`RenderPlanets`, `RenderPod`: the Pod computer
menu and the Prologue map's globe, badges and labels; in levels `RenderAdditionalUIItems`). In super resolution (the
default since 0.2.0: DLSS Quality, 1280x720 -> 1920x1080) the upscaler ran at the display pass (`OnDisplayPass`), so that UI
went through DLSS/FSR at the render size, partly jittered (the overlay jitter) and partly not, with the scene's motion
vectors under it. The UI after `FinalComp` (`RenderPostCompUI`, into the display buffer) was always drawn at the output
size and is not affected. Draw trace (`LBPPC_UI_TRACE`, below), Pod menu, one frame: 2 `RenderPlanets` + 22 `RenderPod`
draws with the scene depth (14+2+2+11 of them jittered), 40 `RenderPod` draws without depth, all into the 1280x720 scene
colour; the map: 115 depth-tested `RenderPlanets` draws (unjittered: small draws) + 6 without depth + 9 `RenderPod`.

**Fix (`LBPPC_SR_UI_AFTER`, on by default; `=0`: as 0.2.0).** `TemporalUpscaler::OnSrTail` (vk_temporal_upscaler_lbp.cpp):
at the first draw into the scene colour after the trigger pixel shader noted it and after `LbpEndScene` took this frame's
camera (the motion vectors are final there), the upscale runs; the tail's draws into the scene colour are redirected to the
output-size upscaled image (`RedirectColor`; viewports and scissors scaled 1.5x by the existing redirect path) with F114's
output-size copy of the scene depth (`RedirectDepth`, copied once at the tail's first depth pass and kept for the display
pass's UI), no jitter. The display pass then reads that image as before (`sr_redirect`). Not taken (as 0.2.0) without a
D32S8 blit, with `LBPPC_F114_UIDEPTH=0`, `LBPPC_SR_DEBUG=1`, when the camera is not taken before the tail (no marker) or the
upscale does not dispatch. A pass into another target with the scene depth keeps both at the render size. Tried and dropped:
starting the tail only at the first draw without the scene depth test (2D UI) and leaving depth-tested tail draws in the
upscaled scene: the Pod's menu text and the map's labels are depth-tested, so it measured as bad as 0.2.0 (below).

**Measurements** (RTX 4090, 1920x1080 output, DLSS Quality (model M) / FSR 3.1 Quality from 1280x720, 30 fps; route Pod ->
Pod computer menu (still) -> Prologue map; 8 consecutive presenter dumps per stop; numbers only, no picture viewed).
Reference: upscaler off at the same output (its per-pixel median). UI = pixels the tail drew (the upscaled image before and
after the tail, `LBPPC_UI_HUDLESS_DUMP`) that are identical in three Off samples (two launches) and still; edges = UI pixels
with a strong gradient (text and outlines); rest = the same still pixels 6+ px away from the tail where the upscaler inputs
of the compared launches agree (the Pod animates between launches). dB = PSNR to the reference; f2f = mean frame-to-frame
change (0-255). One row per launch sample.

| Pod menu | UI dB | UI edges dB (mean abs diff) | UI f2f | rest dB |
|---|---|---|---|---|
| Off, other launches (noise floor) | 49.7-51.4 | 53.4-55.2 | 0.014-0.019 | 48.3-49.7 |
| DLSS 0.2.0 (3 samples) | 30.8-31.3 | 17.5-19.5 (13.7-18.2) | 0.20-0.28 | 45.5-47.7 |
| DLSS fixed (3) | 33.3-37.3 | 35.4-39.5 (0.33-0.75) | 0.08-0.18 | 44.1-45.1 |
| DLSS, depth-tested tail kept upscaled (2) | 24.5-37.5 | 19.6-24.2 (5.1-8.9) | 0.14-0.37 | 47.0-47.6 |
| FSR 3.1 0.2.0 (2) | 25.2-29.1 | 13.9-16.8 (23.4-35.3) | 0.20-0.35 | 46.2-47.8 |
| FSR 3.1 fixed (2) | 36.1-42.2 | 38.9-42.1 (0.23-0.69) | 0.05-0.15 | 45.6-45.7 |

| Prologue map (camera nearly still) | UI dB | UI f2f: 1 px UI border / interior | UI px changing > 4 a frame | rest dB |
|---|---|---|---|---|
| DLSS 0.2.0 | 23.2 | 1.09 / 4.08 | 48,193 | 30.5-31.4 |
| DLSS fixed | 25.0 | 6.8 / 0.08 | 4,218 | 31.7-32.3 |
| FSR 3.1 0.2.0 | 24.5 | 0.57 / 0.10 | 476 | 28.1 |
| FSR 3.1 fixed | 23.4 | 7.1 / 0.03 | 4,509 | 28.1 |

- The Pod menu's text: DLSS's text edges went from 13.7-18.2 to 0.3-0.75 grey from the Off picture, FSR's from 23-35 to
  0.2-0.7; both now within ~15 dB of the Off-vs-Off floor instead of ~35 dB.
- The map with DLSS: the 0.2.0 UI shimmered all over (4.08 a frame inside the shapes, 48k pixels > 4); now the inside is
  still (0.08) but the **1-px border of the depth-tested map badges/labels flickers** (6.8-7.1 a frame on ~14k pixels, both
  upscalers): they are tested against the jittered render-size scene depth, upscaled nearest, so the occlusion edge moves
  with the jitter (with FSR 3.1 in 0.2.0 that edge was jittered with the scene and accumulated: 0.57). **Next step:** an
  unjittered output-size depth for the tail (a full-screen depth pass reading the scene depth at `uv + jitter`, as
  sr_compose.comp reads the alpha; the stencil keeps the blit), then measure the map again.
- Rest of the frame: edges unchanged (FSR 3.73 -> 3.61, DLSS 3.19 -> 3.20 grey from Off); flat areas +0.15-0.19 grey mean
  with the fix (one-level differences), Pod only (map rest equal or better). It goes away when the depth-tested tail draws
  stay in the scene (the dropped variant), so it likely comes from those draws' depth writes now landing in the output-size
  copy instead of the guest scene depth that later passes read (a nearest blit of the copy back to the guest depth after
  the tail would test that). Not visible at these levels; not done without a launch to check it.
- Levels (Newton's Airship, DLSS, walking): only `RenderAdditionalUIItems` (3 small depth-tested draws) is in the tail; the
  HUD is `RenderPostCompUI` in the display buffer as before. 0 passes "not redirected" in any fixed launch.
- Cost: the same frame times (p50 33.3 ms at the 30 fps cap in every launch); GPU busy within launch-to-launch noise. Extra
  work: one 1920x1080 D32S8 nearest blit in frames whose tail tests depth (it replaces F114's copy of that frame), and the
  tail's draws rasterised at 2.25x the pixels.
- Frame generation: unchanged (its picture before the UI is still taken where FinalComp ends; the tail's UI is in it, as
  before). Photos/thumbnails that read the guest scene colour no longer contain the tail's UI (untested).

**Diagnostics added:** `LBPPC_UI_TRACE=<file>`: once the file exists, every draw of the next 3 frames is printed (`UITR`:
marker scope, targets, scene colour/depth, viewport/scissor, jitter, depth/stencil test, whether it samples the scene
colour, tail). `LBPPC_UI_HUDLESS_DUMP=1` with `BB_FRAME_DUMP_TRIGGER`/`BB_FRAME_DUMP_COUNT`: the display buffer where
FinalComp ends (`hudless_NNN`) and the upscaled image before/after the tail (`fNNN_tailpre/tailpost`), numbers only.

### The tail's depth: unjittered, colour-guided (map badge flicker) and the write-back (2026-12-13, later)

**Cause of the border flicker, measured.** On the map the flickering 1-px ring is where the tail's coverage flips from
frame to frame (4.2-4.6k pixels covered in some of the 8 frames, not all), and those pixels sit on a small scene-depth
edge (3x3 depth range 2e-5 against 2e-6 inside the badges): scene geometry 0.99903 deep in front of the tail's UI,
which is drawn on the 0.99906 side. So the UI is really occluded there by scene geometry, and that occlusion edge moved
with the jitter of the render-size depth. Reading the depth at `uv + jitter` (the proposed fix, `LBPPC_SR_UI_DEPTH=1`)
does not help much: any single jittered sample of an edge is off by up to a render pixel, only centred differently
(DLSS map ring 7.35 -> 6.61 a frame, pixels changing > 4 a frame 4,686 -> 3,990).

**Fix (`sr_tail.comp`, `LBPPC_SR_UI_DEPTH`, default 2).** At the tail's first depth pass the output-size depth is
built by a compute pass (then copied over F114's nearest blit, whose stencil stays): for each output pixel, of the 4x4
render texels around `uv * render + jitter` (tent weight, radius 1.5), the depth of the texel whose colour is nearest
the upscaled colour at that pixel (the upscaled image before the tail, `sr_pre_image`; sigma 0.1 as sr_compose's guided
alpha). The occlusion edge then follows the upscaler's own stable, anti-aliased edge. Near-ties keep last frame's
choice: of the texels whose weight is at least a tenth of the best, the one within 3e-6 of last frame's depth at that
pixel is taken (always one of this frame's texels, so nothing stale when the scene moves; history only when the
previous frame built a mode-2 tail depth of the same size). Tuned offline on the map's dumps (the pass replayed in
numpy on 8 frames of render colour, depth, jitter and DLSS output; depth changes > 1e-5 near the tail: nearest 2,210,
unjittered nearest 2,195, guided 522, guided + history 159). `=0`: abd4ef9's nearest blit, `=1`: unjittered nearest,
`=3`: guided without history (diagnostics).

**Write-back (`LBPPC_SR_UI_BACK`, default 3).** When the tail ends (the display pass) the game's own render-size
targets get what the tail drew, as in 0.2.0: bit 0 the depth (output-size tail depth where it differs from the depth
the tail started with, nearest, into the scene depth's depth aspect; stencil not written back), bit 1 the colour (box
average over each render texel's output footprint of after minus before, added to the scene colour where the tail drew).
Cost: two small compute passes and three 8 MB buffer copies in frames with a tail (not measurable in frame times:
p50 33.3 ms at the 30 fps cap in every launch).

**Measurements** (RTX 4090, 1920x1080 from 1280x720, Quality, 30 fps; one launch per upscaler: route Pod -> Pod
computer menu held 110 s -> Prologue map held 110 s; the UI path switched at run time (`LBPPC_SR_UI_SWITCH`, a file
read each frame: `after=A depth=D back=B`), one 8-frame dump per setting ~9.5 s apart, so every setting sees the same
scene in the same launch. Off reference: 12 dumps from two Off launches; static = pixels where all 12 agree and are
still (35.8% of the Pod frame: the Pod animates between launches and over time; Off vs Off across launches at the same
second was only ~25 dB without that mask, so earlier cross-launch "rest" comparisons were noise-bound); UI = static
pixels the tail drew, edges = UI pixels with a strong reference gradient, ring = the tail mask's outer pixel, rest =
static pixels 6+ px from the tail where the upscaler inputs of the settings agree; pixels > 32 grey off the reference
in a setting's median (something passing in front of the menu) are counted apart and left out. 0.2.0 = `after=0` in the
same launch. Two dumps per setting where shown.)

| Pod menu | UI dB | UI edges dB (mad) | UI f2f | ring f2f | px > 4 a frame | rest dB |
|---|---|---|---|---|---|---|
| Off vs Off (11 dumps) | 51.1-68.3 | 54.6-69.1 (0.01-0.18) | 0.007-0.016 | 0.01-0.04 | 0 | 49.1-63.6 |
| DLSS 0.2.0 | 41.4-41.9 | 28.4-29.0 (5.1-5.8) | 0.17-0.18 | 1.76-2.31 | 731-802 | 48.2-48.8 |
| DLSS abd4ef9 (depth 0, no write-back) | 47.3 | 49.4 (0.17) | 0.09 | 0.07 | 743 | 49.5 |
| DLSS new default | 47.1-51.9 | 51.1-54.0 (0.13-0.19) | 0.03-0.04 | 0.04-0.05 | 34-229 | 48.1-49.5 |
| FSR 3.1 0.2.0 | 37.9-38.3 | 26.2-27.8 (6.5-8.5) | 0.24-0.27 | 1.58-1.89 | 1,610-2,180 | 47.7-48.9 |
| FSR 3.1 abd4ef9 | 45.5 | 48.7 (0.22) | 0.07 | 0.03 | 614 | 48.0 |
| FSR 3.1 new default | 49.3-49.5 | 51.1-51.3 (0.13-0.18) | 0.02-0.03 | 0.03 | 23-156 | 48.2-49.3 |

| Prologue map (still) | UI dB | UI edges dB | ring f2f | interior f2f | px > 4 a frame | rest dB |
|---|---|---|---|---|---|---|
| DLSS 0.2.0 | 35.3 | 27.7 | 1.03-1.08 | 0.29-0.30 | 1,254-1,288 | 35.8 |
| DLSS abd4ef9 | 34.6 | 27.7 | 6.59 | 0.09 | 3,454 | 35.9 |
| DLSS guided, no history (`=3`) | 38.1 | 30.9 | 1.68 | 0.09 | 1,029 | 35.9 |
| DLSS new default | 38.9 | 32.1-32.4 | 0.94-0.96 | 0.08 | 615-641 | 35.9 |
| FSR 3.1 0.2.0 | 34.0 | 27.2 | 0.55-0.56 | 0.09 | 336-355 | 34.6 |
| FSR 3.1 abd4ef9 | 34.1 | 27.6 | 6.49 | 0.03 | 3,533 | 34.5 |
| FSR 3.1 guided, no history | 37.5 | 31.1 | 1.06 | 0.02 | 595 | 34.6 |
| FSR 3.1 new default | 37.7-38.1 | 31.6-32.1 | 0.36-0.37 | 0.02 | 243-252 | 34.6 |

(The map's absolute dB are low for every setting, 0.2.0 included: this launch's map view differs from the Off
launches' in ~15k pixels; the stability columns need no reference.) A second DLSS launch gave the same Pod picture
(0.2.0 UI 42.0-42.4 / edges 28.8-29.6, new default 47.6-53.7 / 51.5-55.2, rest 48.2-49.6 vs 48.4-50.6).

- **Item 1:** the map's ring flicker is now below 0.2.0's with both upscalers (DLSS 0.95 vs 1.05, FSR 0.37 vs 0.56 a
  frame; unstable pixels 615-641 vs 1,254-1,288 and 243-252 vs 336-355), and the text sharpness is kept (Pod edges
  51-54 dB vs 0.2.0's 26-30; map edges 32 vs 27).
- **Item 2 (Pod rest +0.15-0.19 grey): not reproduced.** In the same launch the rest is the same for 0.2.0, abd4ef9
  and every write-back setting within the ~1.5 dB time-to-time spread (DLSS 48.2-48.8 vs 48.1-49.5; FSR 47.7-48.9 vs
  47.9-49.3; signed mean +0.02/+0.04 DLSS, -0.09/-0.12 FSR for all settings). The depth-write hypothesis was tested
  directly (`back=1` alone): no change. The earlier 2 dB came from comparing launches (the Pod animates between them).
  The write-back stays on for consistency with 0.2.0 (the game's scene colour and depth hold the tail as the game drew
  it), not because it was measured to matter.
- **Photos / thumbnails:** they do not read the scene colour. The `F111 THUMBWAIT: capture source` of the Pod captures
  in the DLSS launches is 0x107cf50000 (1280x720, the post target written before the tail); the tail's scene colour is
  0x1071940000 (new log line `Upscaler: UI after the upscale: scene colour ...`). With the colour write-back the scene
  colour also holds the tail again, as in 0.2.0.
- **Frame generation:** DLSS FG launch (Newton's Airship walking, its pause menu, Popit; 0.2.0 and new path switched in
  the launch): no errors, 30 fps game frames (p99 34.6-35.1 ms); in the level and the pause menu no tail is drawn (no
  `tailpre/tailpost`, display identical, f2f 0.031 in both paths in the pause menu); Popit draws a tail (3.1% of the
  frame): FG's hudless input equals the shown frame in the same share inside and outside the tail in both paths
  (14-18%), and the generated frames' tail changes as much as with 0.2.0 (f2f 7.1 vs 5.7-10.2). FSR FG (Performance):
  no errors, 30 fps, see below.
- **Other scale factors:** at Performance (960x540 -> 1080p) the path is never taken: `LbpCamera` ignores scene depths
  narrower than 1280 (`Rasterizer::LbpRecordMatrix`), so there is no camera, no `OnCameraTaken` and the upscale stays at
  the display pass as in 0.2.0 (FSR FG launch: no tail, map UI f2f 0.001). That also means Performance and Balanced at
  1080p get no LBP camera at all (no frame start from the camera, no camera motion vectors): older than this change,
  worth its own look. 1440p output (DLSS Quality, 1706x960 -> 2560x1440, one launch, no Off reference at that size;
  static mask from one new-default dump): the path is taken (tail helpers 2560x1440, 0 passes not redirected); map
  ring f2f 0.2.0 1.19-1.27, abd4ef9 2.66, new default 0.17-0.21; pixels changing > 4 a frame 2,688-2,729 / 2,105 / 0-50;
  the map's UI edges of 0.2.0 are 7.1 grey from the new default's, abd4ef9's 0.5. The Pod menu kept animating in that
  launch (interior f2f 0.5-0.75 in every setting), no conclusion there.
- Pause menu and Popit: not affected (no tail in the pause menu; Popit's tail drawn through the new path without
  passes "not redirected").

### LBP camera at Performance / Balanced: the 1280 cutoff (`LBPPC_LBP_CAMERA_SIZE`, 2026-12-13)

**What the cutoff was.** `Rasterizer::LbpRecordMatrix` took draws for `LbpCamera` only into depth targets at least 1280
wide. It came with the camera itself (4519424, 2026-11-02, "a color and a full-size depth target"), when the game always
rendered at the launcher's resolution (1280x720 at the least); super resolution (5364455, 2026-11-30) came later. So it
meant "the full-size scene depth, not a smaller target", and shadow maps are already left out by the colour check. With
DLSS / FSR at 1080p output, Performance (960x540) and Balanced (1130x636) fell under it: no LBP camera at all, and since
LbpCamera's scene draws are what start a frame for the upscaler (`OnFrameStart`, `OnDisplayPass`), **no upscale at all**:
the display pass stretched the render-size picture, no camera motion vectors, no frame generation camera, no UI-after
path (the "UI f2f 0.001" of the FSR Performance launch above).

**What it protected: nothing seen.** `LBPPC_LBP_CAMERA_TARGETS=1` (new diagnostic) logs, before the size test, every
depth/colour size and format of draws whose first vertex buffer decomposes as a world-view-projection. In four launches
(Pod, Pod menu, Prologue map, Newton's Airship walking; DLSS/FSR 3.1 at Performance and Balanced) there was exactly one:
depth = colour = the render size (960x540 or 1130x636), R8G8B8A8, vs ed24e101 / 8af210a5, ~1M draws. No half-size,
reflection or other target with a camera matrix.

**New test (`LBPPC_LBP_CAMERA_SIZE`, default 1; `=0` the 1280 cutoff).** The depth target must be exactly the render size
(`LBPPC_RENDER_RES`, 1920x1080 without it; the same variable the upscaler and src/probe.c use). Smaller targets stay out
as before at every scale, and at native 4K a 1920-wide half-size target no longer passes. `LBPPC_SR_UI_SWITCH`'s
`cam=N` overrides it at run time (diagnostics; the switch is now also read at display draws while no frame starts, or
`cam=0` could not be undone).

**Measurements** (RTX 4090, 1920x1080 output, 30 fps, 4 launches; route Pod menu -> map -> Newton's Airship walking;
`cam=1;cam=0;cam=1;cam=0` at each stop, 8-frame dumps; Off reference and metrics as above (ana4); numbers only).
cam=0 is 0.2.0/0.2.1 behaviour (no upscale). In the DLSS Performance launch the switch stuck at cam=0 after the first
combo (fixed afterwards), so it has one cam=1 Pod sample and no level comparison.

| Pod menu | UI dB | UI edges dB (mad) | UI f2f | px > 4 a frame | rest dB |
|---|---|---|---|---|---|
| Off vs Off | 50.8-67.5 | 54.3-68.5 (0.01-0.19) | 0.008-0.017 | 0 | 48.0-62.3 |
| DLSS Perf, new | 51.4 | 55.3 (0.15) | 0.029 | 14 | 46.4 |
| DLSS Perf, cutoff (3) | 35.5-36.0 | 25.7-26.0 (8.7-9.2) | 0.038-0.070 | 246-688 | 44.2-44.4 |
| FSR 3.1 Perf, new (2) | 49.9-51.3 | 51.3-54.5 (0.16-0.22) | 0.018-0.021 | 2-22 | 44.8-45.8 |
| FSR 3.1 Perf, cutoff (2) | 35.2-35.8 | 25.0-25.7 (9.6-10.1) | 0.029-0.066 | 126-521 | 43.2-44.1 |
| DLSS Bal, new (2) | 45.1-49.3 | 38.3-38.4 (0.59-0.68) | 0.032-0.058 | 26-452 | 45.1-45.7 |
| DLSS Bal, cutoff (2) | 36.8-37.4 | 25.4-26.0 (8.6-9.9) | 0.031-0.076 | 238-930 | 42.9-45.0 |
| FSR 3.1 Bal, new (2) | 48.5-50.1 | 39.4-39.7 (0.56-0.58) | 0.016-0.024 | 3-43 | 43.7-46.3 |
| FSR 3.1 Bal, cutoff (2) | 37.0-37.3 | 26.3-26.7 (8.1-8.4) | 0.027-0.055 | 148-499 | 44.5-44.7 |

Prologue map (absolute dB low for all: the view differs from the Off launches'): new vs cutoff UI 29.4-30.0 vs
27.7-28.7 dB, edges 28.6-29.1 vs 24.9-26.8 (mad 5.3-6.3 vs 8.7-11.3), rest 31.8-33.7 vs 30.6-32.4; the ring flickers
more with the temporal upscalers (FSR 0.39-0.45, DLSS Bal 0.80 a frame) than the plain stretch (0.00): the same order as
Quality's new default above (FSR 0.36, DLSS 0.95).

Newton's Airship, walking (dumps 9.5 s apart, so the content differs; motion-vector check from the upscaler's own
inputs: frame t's input warped by its vectors vs frame t-1's input, mean abs diff, against zero vectors):

| Airship | reprojection error with / without vectors | vectors at 1x vs -1x / 2x | shown f2f | shown gradient |
|---|---|---|---|---|
| FSR 3.1 Perf, new | 2.12 / 2.20, 1.97 / 2.08 | 2.12 vs 2.40 / 2.29 | 0.99, 0.35 | 1.43, 1.08 |
| FSR 3.1 Perf, cutoff | (no upscale, no vectors) | | 0.75, 0.24 | 0.92, 0.89 |
| DLSS Bal, new | 1.93 / 2.09, 2.12 / 2.26 | | 1.10, 0.33 | 1.62, 1.26 |
| DLSS Bal, cutoff | | | 0.73, 0.28 | 1.07, 1.04 |
| FSR 3.1 Bal, new | 2.08 / 2.27, 2.01 / 2.12 | | 1.05, 0.42 | 1.52, 1.19 |
| FSR 3.1 Bal, cutoff | | | 0.92, 1.54 | 1.06, 1.03 |

- The camera is taken in every new-path frame (`lbppc camera:` ~2,330 lines a launch, 1 cut each), the upscaler runs
  (F108 output 1920x1080) and the UI-after path runs (tail dumps in every cam=1 combo, 0 passes "not redirected").
- The vectors are right: the error is lowest at 1x (the sign and scale checked), 5-9% below zero vectors at this
  sub-pixel walking speed (|mv| 0.15-0.35 px; the jitter of the inputs dominates the rest).
- The level picture is sharper (horizontal gradient +20-50%) and, as with any temporal upscaler, changes a little more
  frame to frame than the stretched render; no level comparison can be like for like here (the walk moves on).
- Frame times unchanged (p50 33.3 ms at the cap in all four launches; GPU busy 29-42%).
