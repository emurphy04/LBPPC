# Merging LittleBigPlanet 3 PC into LBPPC: the plan

Status: plan only, 2026-11-22. Nothing is merged, built or launched yet.

- **Theirs (T):** `sethlikepie/littlebigplanet3-pc`, one commit `07cc7e7` "LittleBigPlanet 3 PC 0.1.1", by
  sethlikepie and Emre_exe, who become co-owners of LBPPC.
- **Ours (O):** branch `merge-lbp3pc` at `214cb85` (0.1.6-beta1 + server kit).
- **Common ancestor:** `d04c7d9` "Import the Bloodborne PC port 1.9.5".
- **Rule (Ethan):** for every feature both have, compare; if theirs is better, use theirs. Move fast, then back
  to the renderer.

Paths below are relative to each repository root. "Read" means the code was read for this plan; "not read" is
said where a verdict rests on a header comment or a diff size only.

## 0. What the comparison found (short)

1. **Size.** Against `d04c7d9`: theirs 1,032 files (+90,906 / -205,231), ours 631 files. 445 paths changed on
   both sides; 97 of them still exist on both sides and are true three-way merges: 57 in `gpu/shadps4`, 18 in
   `src`, 5 in `gpu/shim`, 4 tests, 3 scripts, 3 in packaging, and `run.py`, `build.sh`, `gpu/CMakeLists.txt`,
   `README.md`. The rest are files both deleted, or files they renamed (`bbport_*` to `lbp3_*`) that we kept.
2. **Their `gpu/shadps4` is a newer vendor drop, not only features.** `gpu/VENDOR.txt` (T): upstream shadPS4
   `b4e7ae7..0fe263a4` (65 commits in video_core/shader_recompiler) plus 13 LBP3 fixes from sgdc3's fork, then
   their own work. In `gpu/shadps4/video_core` they changed 28,514 lines in 150 files; we changed 4,293 lines in
   48 files. **So for `gpu/shadps4` the cheap direction is their tree as the base with our changes re-applied**,
   not the reverse. This is the main decision of the plan (question E1).
3. **Both sides fixed several of the same bugs in different ways** (light volumes, the buffer-write clear behind
   the flares, the event-queue race, line loops, 1080p constants in shaders, render size patches at the same
   eboot sites). These need an A/B launch, not a code opinion.
4. **Address clashes are few.** A first check (section 5, step M1) found one real clash: both hook the
   simulation-step call at image offset `0xb2aa` (their free camera / teleport / Create mouse; our
   `LBPPC_SIM_DIVIDE` experiment). The render-size sites are the same list on both sides (65 of their 77 XML
   addresses are within 8 bytes of ours). One address their 60 fps file names (`0x2db333`) lies inside one of
   our red-zone rewrites; it is in a comment, to be confirmed as read-only.
5. **Licences.** Their own code: 68 files GPL-2.0-or-later, 5 MIT. No Lantern Engine or bbhost code in their
   tree (searched). LBPPC is GPL-3.0-or-later, so their code can come in; ours cannot go back into a
   GPL-2.0-only build of theirs. GPL-3.0 code on our side that must stay labelled: `gpu/bbnet` (bbhost online
   code) and the Sharp UI part of `gpu/shadps4/video_core/renderer_vulkan/ui_composition.h` ("from Awaken's
   Lantern Engine", already in `d04c7d9`; they removed Sharp UI, we kept it). Their release build ships FFmpeg
   (GPL-3.0 build); ours already links FFmpeg (`gpu/CMakeLists.txt:185`).

Verdict counts for the 38 shared areas (section 1): **take theirs 11, keep ours 13, combine 14**. Eleven of
them are provisional until an A/B launch (marked "A/B", and row 16).

## 1. Areas both projects have

Verdict words: **theirs** = their code replaces ours; **ours** = ours stays, theirs is not imported for that
area; **combine** = one result with named parts from each. Launch IDs (A1.., F1..) are defined in section 6.

### 1.1 Frame rate, presentation, upscaling

| # | Area | Theirs | Ours | Verdict and why |
|---|---|---|---|---|
| 1 | 60+ fps in game | T `src/runtime_lbp3_60fps.c` (12,417 lines, header read): simulation stays 30 Hz; each main-loop pass runs extra RenderPrep passes with interpolated camera, object matrices and extrapolated poses, each with its own submit-and-flip; the flip is hidden from the game (FlipState save/restore); up to 34 presents per pass (`FR_N_MAX`); all sites byte-checked, a mismatch leaves the game untouched; off live when frame generation is on (`lbp3gpu_60fps_wanted`, T `gpu/shim/lbp3gpu.cpp:290`) | O `src/probe.c:1375` `LBPPC_SIM_DIVIDE` + `LBPPC_UNCAP_TRIGGER` (test switch, shelved: double speed, NaN bounds); branch `native-60fps` (drawn twice, parked, ghosting) | **theirs.** Ours never shipped; theirs is a released feature with about 30 fix-ups. Remove `LBPPC_SIM_DIVIDE` / `LBPPC_UNCAP_TRIGGER` / `anim_step_install` (they clash at `0xb2aa`), retire `native-60fps`. Launches F1 to F6. |
| 2 | Frame-rate limit and present pacing | T `gpu/shim/lbp3_frame_rate.cpp` (30 / 31 to 1000 / match display / unlimited, read live from the ini), T `videoout/driver.cpp` (+629 lines, timed flips, `g_lbp3_discard_next_flip` at `video_out.cpp:356`) | O `run.py:388-390` (`BB_LOW_LATENCY`, `BB_VBLANK_HZ=0`, `BB_FPS_LIMIT=30`), our `driver.cpp` changes for FG 4.0.x pacing, AMD present fallback in `vk_swapchain.cpp:43-102` | **combine.** Their limiter and flip plumbing (needed by row 1); our FG 4.0.x pacing and the DXGI/GDI present fallback must keep working under it. Launches F4, F5. |
| 3 | Upscaler inputs for LBP3 (camera, depth, motion) | T `renderer_vulkan/scene_profile.h` (LBP3 profile by shader hash and constant slot), `stable_depth.comp`, `camera_motion_vp.comp`, `vk_temporal_upscaler.cpp` (+1,946) | O `renderer_vulkan/lbp_camera.cpp` (camera from the draws' world-view-projections), object motion cache | **combine, A/B A7.** Provisional: theirs (it comes with their rasterizer). Keep `lbp_camera` behind a switch until A7 is judged. |
| 4 | FSR 3.1 upscaling / TAA | from the base, calibrated by row 3; RCAS off by default for LBP3 (T `run.py`, measured +38% high-frequency energy) | from the base | **combine.** Same code path; take their RCAS default. Part of A7. |
| 5 | FSR 4 on Vulkan | T `gpu/patches/fsr-vulkan/0001`, `0003` changed | O `gpu/shim/bbport_fsr4vk_*.h`, `packaging/windows/prepare_fsr4vk.py`, FSR 4.1.x versions (`UpscalerFsr412`) | **ours**, then read their two patch diffs for fixes worth taking (not read yet). |
| 6 | DLSS super resolution | T `gpu/dlss_bridge/lbp3_dlss_bridge.cpp` (MIT), `dlss_model` preset setting, `lbp3_dlss_file.cpp` (player picks `nvngx_dlss.dll`), bridge built in CI | O `gpu/dlss_bridge/bbport_dlss_bridge.cpp`, `packaging/windows/build_dlss.sh`, `import_dlss.py` | **combine.** Our bridge stays (it also carries DLSS frame generation); add their model preset and the file chooser. |
| 7 | FSR 3 frame generation | T `vk_frame_generation.cpp` rewritten (+1,655): FSR 3.1.6, generated frame from the hudless image, UI put back by `fg_compose.comp`, letterbox found by `fg_rect.comp` | O base version (frames with UI included) plus `fused_fg_ui`, `test_ui_composition*.cpp` | **theirs for the FSR 3 path, A/B A6.** Our DLSS FG and FG 4.0.1/4.0.2 (DX12) stay: they deleted `gpu/fg401_dx12`, `gpu/fsr411_dx12`. |
| 8 | Low latency | T `gpu/shim/lbp3_reflex.cpp`, ini `reflex`, `anti_lag`; they deleted `vk_low_latency.cpp` | O `renderer_vulkan/vk_low_latency.cpp` (8 of our changes) | **ours, A/B A10.** Never accept their deletion. Their Reflex file is read in step G3 for anything ours lacks. |
| 9 | Render size above 1080p | T `patches/LittleBigPlanet3.xml` + `scripts/patches.py` (template scaled per line: `w`, `h`, `area`, `heap:N`; display buffer stays 1080p and the game's last pass supersamples; "F108" output-size mode for upscalers), needs eboot sha256 `4e335c5b...` (US only) | O `src/probe.c:979-1011` `LBPPC_RENDER_RES` patched in memory at load, same sites (`0x427a14` = their `0x00827a14`), quarter targets scaled, display buffer resized too; both regions | **combine, A/B A5.** One mechanism: ours as the carrier (in memory, no eboot hash list, EU copy works), their per-line scale rules, heap growth and output modes added to it. Never both at once. |
| 10 | 1080p constants baked into shaders | T `shader_recompiler/frontend/render_scale.h`: literals rescaled at decode, own cache key per render size; 8 programs incl. `33c89263` and bloom `104fa781` (4x4 lattice, "B3-LINES") | O `vk_pipeline_cache.cpp:1184` `ScaleScreenConstants` on SPIR-V: `33c89263`, `5ed16706` on; 9 more with `=all` (6 of them are their SMAA/UV list) | **combine, A/B A5.** Their decode-time rescale and cache key are the cleaner design and cover SMAA by default; keep our `5ed16706` and the three hashes only we list as candidates. #39 is the acceptance case. |

### 1.2 Renderer internals (vendored shadPS4)

| # | Area | Theirs | Ours | Verdict and why |
|---|---|---|---|---|
| 11 | Vendored shadPS4 baseline | upstream `0fe263a4` + sgdc3 LBP3 fixes (T `gpu/VENDOR.txt`) | upstream `b4e7ae7` + recompiler backports | **theirs.** 65 upstream commits and 13 LBP3 fixes we do not have. Our 4.3k changed lines are re-applied on it (step G1). |
| 12 | Pipeline compile policy | T `vk_pipeline_cache.cpp:838-871`: `perframe` policy by default with BAKEWAIT (one-time renders and full-screen passes wait for pipeline and shader stages; fixes textures baked once being skipped), `vk_async_compiler.h` (bounded queue with an urgent lane) | O `vk_pipeline_cache.cpp:293-446, 694`: pipelines in use first, a draw waits up to 8 ms per frame (`LBPPC_PIPELINE_WAIT_MS`, #76), unusable pipelines rebuilt once (#68), fault-time breadcrumb | **combine, A/B A4.** Different problems: theirs decides *which* draws may be skipped, ours bounds *how long* to wait and repairs failed builds. Their BAKEWAIT may be the real cause of some #68 reports. |
| 13 | Cache warm-up / shader list | T `vk_warmup_inbox.h`, `vk_pipeline_serialization.cpp` (+1,703), tests `test_pipeline_binary_cache.cpp` | O shader-list recording and `BB_SHADER_LIST`, `tools/shader_list.py` | **combine.** Keep our list (players' recordings feed it); take their warm-up hand-off and binary cache. Cache version bump: old caches rebuilt once. |
| 14 | GPU readbacks | T `LBP3_READBACKS=0` for LBP3 (T `run.py:262`: no readbacks at all; measured 51% to 97% of passes with the extra frame), `readback_queue.h`, `readback_sources.h` (who asked) | O `LBPPC_WRITE_FAULT_NO_READBACK=1` (`buffer_cache.cpp:272`: only write faults skip the copy back); downloads still reach guest memory (`texture_cache.cpp:138-161`, the #43 wind volume) | **ours as default, A/B A1.** With no readbacks the wind field the game reads back (#43) can never arrive. Take their queue and source tracking (it is how to find the remaining waits). |
| 15 | Buffer writes over render targets (flares, black mesh) | T `vk_rasterizer.cpp:2787, 3514-3590` `MatchComputeSurfaceFill` + `mask_fill.comp`: recognises the fill shader `5c5e1be6` and applies it to the image (sgdc3 3a4d9b0) | O `BbToggle::BufferWriteImageSync` (bit 62; `docs/rendering-fixes.md`): any buffer write is written back / reloaded, no shader-specific rule, about 2.4 ms GPU per frame at 1440p | **ours, A/B A2.** Ours is general and proven on three scenes; theirs is cheaper. If A2 shows theirs covers the three scenes, it becomes the fast path with ours as the fallback for unknown shaders. Never both applied to one write. |
| 16 | Light volumes drawn slice by slice (#9/#32) | T `texture_cache.cpp:1657, 2008-2020` "F44" `VolumeServesSliceTargets`: 2D-array target views of a 3D image kept; they dropped `ClampViewRange` | O `texture_cache.cpp:669-690` `ClampViewRange` counts depth slices as layers | **theirs if A3 passes, else ours re-applied.** Their texture cache comes with row 11; the question is only whether our clamp is still needed on it. |
| 17 | Event-queue race | T `kernel/equeue.cpp:84-93`: `kqueues_mutex` and queues held by `shared_ptr` (a deleted queue outlives its waiter) | O `equeue.cpp:26-60`: `kqueues_mutex`, raw pointers (lifetime noted open in P3.1f) | **theirs.** It closes the lifetime gap we left open. Keep our `tests/test_equeue_race.*` (in LBPPC-render) and the 400-start test as its check. |
| 18 | Line loops | T `liverpool_to_vk.cpp:101-118` | O the same fix (#74) | **theirs** (identical intent; comes with row 11). |
| 19 | Loader and guest patches | T `src/probe.c` (739 lines, image at `0x80000000`), no red-zone handling found | O `src/probe.c` (3,303 lines): `LBPPC_LOW_BASE`, red-zone rewrites (`patches/redzone.json`, 730 sites), exact math (`src/exact_math_sites.inc`, 3,373 sites), voices, language, quit menu, crash fixes | **ours.** Their eboot hooks are ported onto it (image offsets are the same on both sides). |
| 20 | System libraries in C | T `runtime_fiber.c`, `runtime_evf.c`, `runtime_http.c`, `runtime_jpeg.c`, `runtime_npwebapi.c`, `runtime_netloop.c`, `runtime_offline.c` | O `src/runtime_extra.c` (76 functions), `runtime_jpeg_codec.c`, and `gpu/bbnet` for Np/Net/Http | **ours.** Ours is what online runs on. Their files are not imported, except what we lack (section 2: MP3, Videodec). |
| 21 | Fault and crash logs | T host fault handler in `runtime_sampler.c:654` | O fault logs with host unwind chain, pipeline breadcrumb, `LBPPC_SORT_KEYS_FIX`, SPU NaN guard | **ours.** |

### 1.3 Player-facing

| # | Area | Theirs | Ours | Verdict and why |
|---|---|---|---|---|
| 22 | In-game menu | T `gpu/shim/lbp3_overlay.cpp` (3,537 lines), F1 / Insert / R3+L2: Display, Graphics, Controllers (players, button mapping, gyro), Mouse in Create, Free camera, Teleport, Recording, Trophies, Overlay, Report, About; shared option tables `lbp3_menu_options.cpp`; craft style `lbp3_ui_style.cpp` | O `gpu/shim/bbport_overlay.cpp` (1,643 lines, Insert): upscaling, frame generation, reactive mask, counters; `bbport_invite.cpp` (co-op invitations) | **theirs**, with ours ported in: frame generation choices (FSR 3 / DLSS / 4.0.1 / 4.0.2), FSR 4.1.x backend, invitations, VRAM warning. |
| 23 | Performance overlay | T `lbp3_perf_stats.cpp`, ini `overlay_*` | O ini `show_fps`, `show_fps_graph`, `show_frame_times`, `show_cpu`, `show_gpu`, `show_vram`, `show_ram`, `show_latency` | **combine**: their layout, our counters that they lack. |
| 24 | Settings file | T `data\lbp3.ini`, 67 keys read in `lbp3_settings.cpp` | O `lbppc.ini`, 34 keys in `bbport_settings.cpp`; 16 keys are common | **combine** (section 4): `lbppc.ini` stays; their keys are added; `lbp3.ini` is imported once. |
| 25 | Display and window modes | T `lbp3_display.cpp`, `lbp3_window_fit.cpp`, ini `display_mode`, `monitor`, `window_size`, `integer_scale`, `vsync`, live resolution | O launcher resolution / display mode; known ultrawide UI stretch | **theirs.** More modes, changed live. |
| 26 | Launcher | T `launcher/native/lbp3_launcher.cpp` (3,184 lines, SDL3 + ImGui, Windows only: `windows.h`, `bcrypt.h`), older Tk `lbp3_launcher_win.py`; English | O `launcher/lbppc_launcher.py` (3,402 lines): accounts and sign-in, friends, 29 languages, Controls page, self-update, game setup for two regions, Linux | **ours.** Theirs cannot do accounts, languages, updates or Linux. Port from theirs: frame-rate limit, new graphics options, DLSS file chooser, save-backup restore, Add to Steam, Report a problem. |
| 27 | Game folder check | T launcher: eboot sha256, US only | O `scripts/game_files.py` (0.1.6 overhaul, both regions, wrapped executables, `tests/test_game_files.py`) | **ours.** |
| 28 | Controllers | T `src/runtime_pad.c` (977 lines): 4 local players (`MAX_PLAYERS 4`, pad per player, keyboard player), light bar, rumble | O `src/runtime_pad.c` (1,029 lines): one player, remapping via `runtime_input_config.c`, trigger tests | **combine**: their player model and light bar, our remapping. Both rewrote the file: a hand merge (step I1). |
| 29 | Key and button mapping | T ini `pad_map`, `key_map` (`LBP3_PAD_MAP` syntax), `tests/test_pad_map.c` | O `input.ini` + launcher Controls page + `tests/test_launcher_input.py` | **ours**; their two ini keys are converted on import. |
| 30 | Gyro and motion | T gyro on/off and sensitivity in the pad code | O `src/runtime_motion.c` (accelerometer-referenced, idle drift removed, tested on a DualSense), `tilt_*` keys | **ours, A/B A9.** |
| 31 | Mouse in Create mode | T `src/runtime_lbp3_mouse.c` (1,196 lines): moves the Popit cursor in game memory before each step (empty cursor), steers the left stick while holding an object; buttons mapped to pad buttons; they tried the touchpad first ("weird placing") | O `src/runtime_mouse_touch.c` (103 lines): mouse as a touchpad finger; Popit tested, object moving untested | **theirs for offline play, A/B A8**; ours stays as a mode and is forced in online sessions until A8 shows the memory writes do not desync co-op. Reverses our 2026-11-04 decision record: update it. |
| 32 | PS4 save import | T `tools/import_ps4_save.py` (command line, one layout) | O `scripts/save_import.py` (launcher page, all LBP3 title IDs, three save kinds, backup before import, translated) | **ours.** Check their `param.sfo` to `param.bin` conversion against ours (step L2). |
| 33 | Save backups | T `scripts/save_backup.py`: before every start, keeps 10, restore from the launcher, `tests/test_save_backup.py` | O backups only on import and delete (`scripts/save_files.py:79`) | **theirs**, added to ours (same `savedata` layout on both sides: `src/runtime_savedata.c:3`). |
| 34 | Problem reports | T `scripts/bug_report.py` (875 lines) + `gpu/shim/lbp3_bug_report.cpp`: F12 in game, zip on the Desktop with logs, settings, screenshot, PC details; user name scrubbed | O launcher report (`lbppc_launcher.py:424`), `scripts/log_privacy.py`, `beta.env` switches included, support-ticket flow | **combine**: their in-game F12 trigger; our builder, privacy rules and ticket flow. A screenshot in a report is a game picture: opt-in, and never opened by tools. |
| 35 | Hang and slow-frame diagnosis | T `src/runtime_sampler.c` (`LBP3_SAMPLE`: thread samples, flip watchdog, `lbp3gpu_hang_report`), `vk_wait_diagnostics.h` | O `LBPPC_PROFILE` slow-frame profiler, `BB_FRAME_STATS` | **combine**: both, they measure different things. |
| 36 | Discord presence | T `src/runtime_discord.c`: in the game process, shows the place (Pod, level, Create, paused) | O `scripts/discord_presence.py`: from the launcher, fixed text | **theirs**, with our application ID and wording; ours removed once theirs is confirmed. Needs the place hook that lives in their 60 fps file (step X3). |
| 37 | Online | T `runtime_online.c` (online build only): host sockets, NP signed in as any `online_id` with the fixed code "AUTHEN", empty social graph, Matching2 fails; Bonsai only | O shadNet + Refresh, accounts, signed tickets, friends, invitations, UPnP, `gpu/bbnet` | **ours.** Their sign-in is the unsigned kind our 2026-11-13 incident was about: not imported. |
| 38 | Packaging, CI, tests | T `packaging/windows/package_lbp3.sh`, Inno Setup `lbp3.iss`, `scan_local_paths.py`, `.github/workflows/release.yml` (Windows build), 54 test files | O `packaging/windows/package.sh`, self-update, RecompLauncher manifest, Linux AppImage + its workflow, 46 test files | **combine**: ours stays; add their local-path scan, a Windows CI build, and every test that still has its subject. Installer: question E5. |

## 2. Areas only they have

| Area | Where (T) | Decision |
|---|---|---|
| XeSS | `gpu/xess_bridge/`, `lbp3_upscaler_support.cpp` | **Take.** Enum value clash: their `UpscalerXess = 6`, our `UpscalerFsr412 = 6`; XeSS gets 7, the ini stores names. Intel's `libxess.dll` is not shipped (check its licence before bundling). |
| MIN/MAX blend rewrite | `renderer_vulkan/vk_blend_rewrite.h` (from cuesta4/eltutz), `tests/test_blend_rewrite.cpp` | **Take** (comes with G1). |
| Indirect dispatch guard | `renderer_vulkan/vk_indirect_guard.*`, `indirect_guard.comp` | **Take.** Stops garbage group counts resetting the GPU. Check it against our compute-queue work (it rewrites where the counts are read). |
| Image aliasing copies, readback tracking | `texture_cache/aliasing.*`, `readback_queue.h`, `readback_sources.h`, `page_state.h` | **Take** (G1), with row 14's default. |
| Early-Z hint, coarse shading | `lbp3_early_z.h` (default off), `lbp3_vrs.h` (default on above render scale 1; not equivalent: texture detail per 2x2 block) | **Take, both off by default** until judged by eye at 4K. |
| Stable depth, overlay AA | `stable_depth.comp`, `overlay_aa.comp` | **Take** with row 3. |
| Free camera, teleport | `gpu/shim/lbp3_freecam.cpp`, `lbp3_teleport.cpp`, hooks in the 60 fps file (`fc_install_standalone`) | **Take, offline only.** Disabled in online sessions (teleport writes player state). |
| Video recording | `gpu/shim/lbp3_record*.cpp`, `renderer_vulkan/vk_record*.cpp`, `record_nv12.comp` | **Adapt later** (not on the fast path). Recordings are game pictures: the tools never open them. |
| Trophies | `scripts/trophies.py`, parts of `src/runtime_services.c`, `trophy_info.h` | **Take.** The trophy key is supplied by the player, never shipped, never in reports. |
| MP3 in Ajm, Videodec | `src/runtime_mp3.c`, `src/runtime_videodec.c` (FFmpeg) | **Take.** Ours stops the game on an MP3 instance (`src/runtime_ajm.c:410`). |
| Mods merger | `scripts/mods.py` (from the base; we deleted it), `tests/test_mods.py`, `test_mod_conflicts.py` | **Adapt**, after asking why we removed it (question E9); must go through our file check. |
| Local-path scan of release binaries | `packaging/windows/scan_local_paths.py` | **Take** into `package.sh` and the AppImage script. |
| Diagnostics for 60 fps | `src/runtime_lbp3_probe.c`, `gpu/shim/lbp3_drawdiff.cpp`, `lbp3_f83_scan.cpp`, `lbp3_record_input.cpp`, `tools/lbp3_60fps_trace.py`, `lbp3_frame_map.py`, `hostprof.py` | **Take** with the 60 fps steps (they are how its bugs are found). `drawdiff` output is picture data: scores only. |
| Fonts and icons | `gpu/third_party/fonts/` (Fredoka, Patrick Hand, Tabler icons, Inter) | **Take** with the menu; licence files come along. |
| LTO / PGO build options | `build.sh`, `gpu/CMakeLists.txt` (`LBP3_LTO`, `LBP3_PGO_DIR`) | **Adapt later.** |
| Native launcher, Tk launcher | `launcher/native/`, `launcher/lbp3_launcher_win.py`, `lbp3_lang.py` | **Skip** (row 26). |
| Their online runtime, "Standard / Online" split | `runtime_online.c`, `runtime_netloop.c`, `runtime_npwebapi.c`, `runtime_http.c`, `LBP3_ONLINE_BUILD` | **Skip** the code. Whether a no-online build must continue: question E6. |
| Inno Setup installer, Add to Steam | `packaging/windows/lbp3.iss`, launcher code | **Later** (question E5). |
| Old-name shims | `src/runtime_env_compat.c`, `scripts/lbp3_compat.py` (GOW3_ names) | **Adapt**: the mechanism becomes our `LBP3_*` alias layer (section 4). |

## 3. Areas only we have: do they survive?

They survive by one rule: **nothing of ours is removed because their tree lacks it.** In the three-way merge every
"deleted by them" result is refused unless this plan says otherwise. Their deletions that touch us:
`gpu/bbnet` (156 files), `gpu/fg401_dx12`, `gpu/fsr411_dx12`, `vk_low_latency.cpp`, `gpu/bbgpu.h`,
`gpu/mingw_libcxx_compat.h`, `docs/imports.md`, `docs/research.md`.

| Ours | Where their changes can break it | Guard |
|---|---|---|
| Online and co-op (shadNet, Refresh, `gpu/bbnet`, invitations) | They deleted `gpu/bbnet` and replaced the Np/Net glue in `gpu/shim` and `src/runtime_services.c` (their side +710 lines) with offline providers. Their 60 fps, Create mouse, free camera and teleport write game state outside the pad input. | Keep our `runtime_services.c`/`runtime_extra.c` side in conflicts. Free camera and teleport off online; Create mouse falls back to touchpad online; 60 fps online only after launch F2 (sync log clean). |
| Exact math (co-op determinism) and red-zone rewrites | Their hooks byte-check the original bytes: a site we already rewrote makes their check fail, and the feature silently stays off. Order of installation matters. | Step M1 clash check, then install order: their byte checks run against the pristine image copy, or before our rewrites; a failed check is a logged error, not silence. |
| AMD present fallback (DXGI / GDI), swapchain rebuild fixes | Their `vk_swapchain.cpp` (+156) and `vk_presenter.cpp` (+992) rewrite the present path; hidden and discarded flips and up to 34 presents per pass go through it. | Re-apply our fallback on their presenter in G1; launch F5 on the Radeon and on the iGPU repro (`BB_GPU_ID=1`). |
| FSR 4.1.x and FG 4.0.1/4.0.2 on DX12, DLSS frame generation | Deleted on their side; their settings enum and menu do not know them; their rule "60 fps off while frame generation is on" was written for FSR 3 FG only. | Rows 7, 22; launch F4 (switching each FG type with the frame-rate limit at 30 and at 60, the 0.1.6 switch crash case). |
| Flare / black-mesh fix (`BufferWriteImageSync`) | Their fill-shader path handles the same write (row 15); `LBP3_READBACKS=0` changes when images reach memory. | Row 15 rule (one handler per write); A1, A2. |
| #43 wind volume readback and its test switches | `LBP3_READBACKS=0` (row 14). | Our default stays; A1. |
| Lights #9/#32 | Their texture cache replaces `ClampViewRange` (row 16). | A3 before the default is chosen. |
| Volume and stack fixes, `LBPPC_WATCH_ADDR` tool, dispatch logs | Live in `texture_cache.cpp`, `vk_rasterizer.cpp`, `liverpool.cpp`, where their diffs are largest (2,716 / 2,901 / 457 lines). | G0 inventory: every `lbppc` hunk listed and ticked off after G1. |
| 0.1.6 fixes: voices (`voice_fallback_install`, hash fix), file check, pipeline wait/retry, screen constants, FG-switch crash, error-6 retry, save import, kqueues lock, start-up fix, sort-key guard | Voices, file check, save import, error 6: in files they do not have, safe. Pipeline, screen constants, kqueues: rows 12, 10, 17. | Unit tests + regression launches R1 to R3. |
| 29 launcher languages, accounts, lbppc.com, security (download and archive checks, read-only patch code) | New settings and menu text arrive in English only. Their launcher is not used. | New launcher strings go through the usual language files; the in-game menu stays English (as ours is). |
| Remapping, gyro, touchpad mouse | Row 28: both rewrote `runtime_pad.c`. | Hand merge with `tests/test_pad*.c`, `test_input_config.c`, `test_motion.c`, `test_mouse_touch.c` and their `test_pad_map.c`. |
| Shader-list recording | Their serialization rewrite (row 13). | Record and replay one list after G1 (launch R1 log lines). |
| Launcher self-update, RecompLauncher manifest | Untouched by them. | None. |
| Linux AppImage | Their new code is Windows-first: `runtime_sampler.c` and `runtime_lbp3_probe.c` are Windows only; `lbp3_reflex`, `lbp3_win_icon`, the XeSS and DLSS bridges too. Their 60 fps file has `#else` branches (mmap), unbuilt by us. | Every step builds on Windows and in WSL; Windows-only files are guarded in CMake. |
| New renderer (LBPPC-render) | Section 7. | Section 7. |

## 4. Names, settings and data folders

**Rule: LBPPC names stay; their names keep working.**

- **Environment variables.** Counted in code: theirs 708 `LBP3_*` names; ours 228 `BB_*` and 118 `LBPPC_*`.
  104 of theirs are `BB_X` renamed; 8 share a suffix with an `LBPPC_X` (`DATA_DIR`, `USER_DIR`, `VERSION`,
  `PROFILE`, `PROFILE_HOST`, `POKE`, `RENDER_RES`, `HOST_`: meanings to be checked one by one); 597 are new.
  - In our tree: an inherited name stays `BB_X`; every name new from them becomes `LBPPC_X`
    (`LBPPC_60FPS`, `LBPPC_READBACKS`, ...). `RENDER_RES` exists as both `BB_` and `LBPPC_` with us: an explicit
    table entry.
  - **Alias layer**, adapted from their own `src/runtime_env_compat.c` (a constructor that runs before C++
    statics) and `scripts/lbp3_compat.py`: `LBP3_X` sets `BB_X` when X is in the 104-name table, else
    `LBPPC_X`, unless that is already set; each mapping is logged once and listed in reports. Their old
    `GOW3_*` names are not carried.
- **Identifiers and files.** Imported by a script, not by hand, so a later version of their tree can be
  imported again the same way: `tools/merge/rename_theirs.py` (from their `tools/rename_gow3_to_lbp3.py`) with
  the table `docs/merge/NAMES.tsv`. `lbp3gpu_*` becomes `bbgpu_*`, `Lbp3Settings` becomes `BbSettings`,
  comment marker `lbp3:` stays (it shows whose change it is). The eight shim files both sides have keep our
  names (`bbport_copy`, `bbport_threads`, `bbport_toggles`, `bbport_write_log`, `bb_win_compat`, `bbgpu.*`,
  `bbport_settings`, `bbport_overlay`); files only they have keep theirs (`lbp3_*`). No mass rename of our
  files during the merge.
- **Settings.** `lbppc.ini` stays the one file. Their 51 keys we lack are added under their names. Different
  names for one thing: `frame_generation` (T) is read as `frame_gen` (O); `pad_map` / `key_map` convert to
  `input.ini`. First start with a `lbp3.ini` beside or chosen: its keys are imported once (never overwriting a
  key `lbppc.ini` already has), the file is left in place.
- **Data folder.** Theirs: `data\` beside the launcher (settings, saves, logs), plus
  `%APPDATA%/lbp3-launcher/settings.json` for the Tk launcher. Ours: beside the program or `LBPPC_DATA_DIR`,
  with `user/` and `out/`. The launcher gets "Import from LittleBigPlanet 3 PC": the player picks that install;
  saves are **copied** to `user/savedata` (same layout, row 33) after a backup of ours, `lbp3.ini` is imported,
  trophies data copied. Not imported: shader and pipeline caches (other versions), `online_id` (accounts are
  ours), keys.

## 5. Steps, as commits

How their code comes in: a local, never-pushed commit with their tree and `d04c7d9` as its parent
(`git commit-tree theirs^{tree} -p d04c7d9`) gives git a merge base, so each area is a real three-way merge
with rename detection (`git merge-file` per file, or a scratch `git merge --no-commit` to list conflicts). The
result lands as ordinary commits per area. Commits that bring their code carry
`sethlikepie <86757322+sethlikepie@users.noreply.github.com>` as author and a `Co-authored-by:` line for
Emre_exe (identity: question C2); committer Ethan; the body says what was adapted for LBPPC. No other
attribution lines. Nothing is committed or pushed until Ethan says so.

Every step: Windows build + `build.sh --test` + WSL build, 0 new warnings in touched files. Launches are listed
in section 6 and need Ethan's yes.

Tracks own files, so steps in different tracks can run at once: **A** `src/`; **B** `gpu/shadps4`;
**C** `gpu/shim`, bridges; **D** `run.py`, `scripts/`, `launcher/`; **E** `packaging/`, `.github/`, `docs/`,
`tools/`. `run.py`, `gpu/CMakeLists.txt` and `build.sh` have one owner at a time (track D / C / E).

| Step | Track | Commit | Build and test | After |
|---|---|---|---|---|
| M0 | E | This plan; README credits: sethlikepie and Emre_exe as co-owners; licence notes (their GPL-2.0-or-later files keep their SPDX lines) | docs only | - |
| M1 | E | `tools/merge/clash_check.py` + `docs/merge/CLASH.md`: every address their hooks write or byte-check (60 fps file, mouse, free camera, teleport, XML) against every range we change (`patches/redzone.json`, `exact_math_sites.inc`, each `*_install` in `probe.c`: render size, custom server, language, voices, SPU NaN guard, quit menu, sort guard, logs, `hooks_install`), for US and EU images, run locally on Ethan's dump (it never leaves the PC; the report holds addresses only). First pass done for this plan: clash at `0xb2aa`; `0x2db333` to confirm; render-size sites identical | script runs, report reviewed | M0 |
| M2 | A+D | `LBP3_*` alias layer (C constructor + Python), `NAMES.tsv`, rename script; ini key import; tests from their `test_lbp3_compat.py` | unit tests on both platforms | M0 |
| L1 | E | Local-path scan in `package.sh` and the AppImage script; their tools (`hostprof.py`, `gen_import_names.py`) | package dry run | M0; parallel with M1, M2 |
| L2 | D | Save backups before every start + restore page; compare `param.sfo` handling with `save_import.py` | `test_save_backup.py`, `test_game_files.py` | M2 |
| L3 | A | MP3 in Ajm, Videodec; hang sampler (Windows) | `test_mp3.c`, `test_videodec.c`, `test_runtime.c` | M2; parallel with L2, G0 |
| G0 | E | `docs/merge/OURS-GPU.md`: script-made list of each of our hunks in `gpu/shadps4` and `gpu/shim` (file, issue, test or launch that proves it), the checklist for G1 | review | M0 |
| G1 | B | **Vendored baseline**: their `gpu/shadps4` three-way merged with ours (rows 11 to 18; their features whose default is still open stay behind switches set to our behaviour: readbacks, fill match, `lbp_camera`). Try as two commits (shader_recompiler + common, then video_core + core); one commit if the first does not build alone. Cache version bumps | all C++ tests of both sides that apply (their 24 + ours); validation layer clean on the synthetic frame; launches **R1** (regressions, 30 fps) and A1 to A4 | M1, G0 |
| G2 | C | `gpu/shim`: their settings, menu, display, frame-rate limiter, perf stats, with ours ported in (rows 22 to 25); `bbgpu.h` API union | `test_graphics_settings.cpp`, `test_perf_overlay.cpp`, ours `test_fg401_*`, `test_upscaler_support.cpp`; launch **R2** | G1 (API), M2 |
| G3 | C | Upscalers: XeSS bridge, DLSS model + file chooser, FSR patch review, Reflex review (rows 3 to 8) | bridge builds (MSVC part by script, not in the main build); launches A6, A7, A10 | G2 |
| G4 | A+B | Render size: one mechanism (rows 9, 10) | `test_patches.py` adapted, `test_scene_resolution.cpp`; launch A5 (#39) | G1 |
| G5 | D | Defaults chosen from A1 to A7: `run.py` only | launch R1 again if a default moved | G1 to G4 launches judged |
| I1 | A | Pad: 4 players + light bar on our remapping (row 28) | all pad, input, motion tests of both sides | M2; parallel with G1 to G4 |
| I2 | D | Launcher: pages and strings for the new settings, import from their install (section 4), F12 report hand-off | `test_launcher_input.py`, language file check | G2, L2 |
| X1 | A | Free camera, teleport, Create mouse hooks at `0xb2aa`; our `LBPPC_SIM_DIVIDE`, `LBPPC_UNCAP_TRIGGER`, `anim_step_install` removed; `LBPPC_POS_LOG` chained after theirs; online guards | byte-check test against the linked image (local); launch A8 | M1, G2, I1 |
| X2 | A+C | Trophies; Discord presence in the game (needs the place hook from the 60 fps file, built with mode 0) | `test_services.c`; launch R2 | X1 |
| P1 | E | Windows CI build workflow (no secrets, no game data, no vendor DLLs), both platforms' test runs | CI green on the branch | G2 |
| **S1** | A | `runtime_lbp3_60fps.c`, its probe and tools, **mode 0 by default** (no hook installed); byte checks against the image before our rewrites; Linux branch builds | Windows + WSL build; start-up test (400 starts tool) shows no change | X1 |
| **S2** | B+C | Flip plumbing on: hidden / discarded / marked flips, flip rate 0, limiter live; with FG 4.0.x pacing and the AMD fallback | launches F1 (offline), F4, F5 | S1, G2 |
| **S3** | D | 60 fps as a setting in the menu and launcher; off in online sessions until F2 passes; default decided after F1 to F6 (question E8) | launches F2, F3, F6; then **R3** full regression | S2 |

Parallel groups: {M1, M2, L1, G0}; then {G1} with {L2, L3, I1}; then {G2 then G3} with {G4}; then
{I2, X1, P1}; then S1 to S3 in order. The renderer rebase (section 7) can start as soon as G1 passes R1.

Stop rules: a step that fails its regression launch is fixed or reverted before the next step on that track; a
their-vs-ours default never changes without its A/B result written into `docs/merge/RESULTS.md`.

## 6. Test plan

**Unit tests.** Union of both sides. Theirs that keep their subject (about 40 of 54): aliasing, async compiler,
async pipeline cache, blend rewrite, depth-stencil state, page state, readback queue and sources, warm-up
inbox, wait diagnostics, pipeline binary cache, PNG decode, graphics settings and options, perf overlay, pad
map, MP3, Videodec, save backup, bug report, upscaler availability. Dropped with their subject: `test_online.c`,
launcher tests of their launchers, `test_lbp3_compat.py` (replaced by the alias test). Ours: all 46 stay. New:
alias layer, ini import, clash check on a synthetic image, pad merge.

**Builds.** Windows (MSYS2 CLANG64) and Linux (WSL Ubuntu 24.04, AppImage package checks) at every step; the
real-Linux run of the AppImage is still untested and stays an open item. No builds were made for this plan.

**Game launches.** None is run without Ethan's yes. Measurements are log lines, counters and scores; pictures
are judged by Ethan's eyes only and are never opened by tools.

| ID | When | Route | Measures |
|---|---|---|---|
| R1 | after G1 | 30 fps, 1080p and 1440p. Pod; "Gates of Stitchem Manor" movie on the Prologue map (no input); sticker pickup in "Killer Whale Survival"; zombie deaths in "Plants vs Zombots"; the lights case of #9/#32; a windy place with particles (#43); Create mode with lines (#74); cold start after Clear shader cache (#76, #68) | Game stays up; `Image sync` and `Clear:` log lines as before; skipped-pipeline lines; volume download line for #43; `Texture cache: view ... clamped` lines; frame time p50/p99 against 0.1.6; validation errors 0; shader list still recorded |
| R2 | after G2, X2 | Every menu page opened; each upscaler and each frame-generation type switched in a level (the 0.1.6 crash case); resolution and display mode changed live; sign-in; an invitation received | No crash; settings written to `lbppc.ini` and read back; `LBP3_*` alias log |
| R3 | after S3 | R1 + R2 again with 60 fps off, then on | Same numbers as R1 with it off; nothing new with it on |
| A1 | after G1 | R1's flare movie, sticker pickup, windy place: our readback default vs `READBACKS=0` | Wind volume reaches memory or not; frame time; readback waits by source (their tracker) |
| A2 | after G1 | Flare movie, sticker pickup, zombie deaths: `BufferWriteImageSync` vs their fill match | Orange-pixel and frame-jump scores (the scripts from `docs/rendering-fixes.md`); GPU ms per frame |
| A3 | after G1 | The #9/#32 lights case: their F44 alone vs with our clamp | Lights present (Ethan's eyes); clamp log lines |
| A4 | after G1 | Cold shader cache, same level twice, Pod decoration after 5 boots: ours, theirs, both | Skipped draws, waits over 8 ms, p99 frame time, baked textures present |
| A5 | after G4 | Pod and a foggy level at 1440p, 4K, ultrawide: our render-size path vs theirs | #39 stripes gone; SMAA and bloom right; VRAM; frame time; UI stretch |
| A6 | after G3 | A level with HUD and letterbox: FSR 3 FG ours vs theirs | UI ghosting, pacing statistics |
| A7 | after G3 | Sackboy running in front of detail: FSR 3 / DLSS with our camera path vs their scene profile | Ghosting and jitter (eyes); motion-vector debug view |
| A8 | after X1 | Create mode: place, move, resize, rotate, with each mouse mode; then the same in a co-op session | What works; sync log clean in co-op |
| A9, A10 | after I1, G3 | Tilt level with a DualSense; latency overlay with each low-latency path | Head tilt, drift at rest; measured latency |
| F1 | after S2 | Offline: pod, manor, airship, the movie; limit 60, 120, match display, unlimited; level load and exit | `60fps` 5 s statistics line (share of passes with the extra frame), pacing statistics, game speed unchanged (sim step count per second = 30), no fault at level load |
| F2 | after S3 | **Co-op with 60 fps on** (both players, then one of two): the reset tutorial and one story level, 15 minutes | Exact-math sites applied on both; sync log without divergence; no stuck wheel regression; stutter compared with 30 |
| F3 | after S3 | F1 on the Radeon and on the iGPU repro (`BB_GPU_ID=1`) | As F1; no device loss; overlap-dispatch cases unchanged |
| F4 | after S2 | Frame generation (FSR 3, DLSS, 4.0.1) switched on and off with the limit at 30 and 60 | 60 fps yields while FG is on; no crash on the switch |
| F5 | after S2 | Radeon with the DXGI and GDI present fallback forced, limit 60 and unlimited | Presents arrive in order; no `0x17` exit; pacing statistics |
| F6 | after S3 | Online build with exact math on, 60 fps on: start only | Every 60 fps byte check passes on the patched image (no silent "off"), US and EU copy |

## 7. The new renderer

**What the rebase involves.** LBPPC-render sits on `06851b1` with its work uncommitted: new directories
(`gpu/rp/`, `tools/rp/`, `tests/rp/`, `tools/re/`, `docs/render-pipeline/`) that the merge does not touch, and
1,130 lines of hooks in 19 tracked files. Per file, after the merge:

| Hooked file (lines added) | After the merge |
|---|---|
| `src/probe.c` (+510) | Partly already in the merge base through 0.1.6 (sort guard, crash fixes). Ours stays the base file: low risk. |
| `amdgpu/liverpool.cpp` (+293, capture hooks) | Their side changed 457 lines: re-place the hooks by hand, then prove capture is unchanged. |
| `kernel/equeue.cpp` (+73) | Superseded by their lock (row 17): drop our hunk, keep `tests/test_equeue_race.*`. |
| `texture_cache.cpp/.h` (+88) | Their file is the base (2,716 lines changed): re-place; the hooks read image data, so row 14's readback default matters here. |
| `vk_runtime.cpp/.h` (+39), `page_manager.cpp` (+12), `gnmdriver.cpp` (+12), `vk_rasterizer.*`, `vk_pipeline_cache.cpp`, `vk_presenter.cpp` (few lines each) | Re-place on their versions; `page_manager.cpp` now sits on their page-state rewrite. |
| `gpu/CMakeLists.txt`, `build.sh`, `src/runtime.c`, `runtime_memory.c`, `compat_posix.h` | Small, mechanical. |

Acceptance of the rebase: ctest 23/23; the stored pod, manor, airship and movie packets replay with unchanged
scores (they do not depend on the vendored tree); one new pod capture with the rebased hooks whose per-pass
scores match the old capture's within the existing bars. One launch.

**The design problem with 60 fps.** The renderer's model (ARCHITECTURE sections 4, 6, 9, 12): one
`sceGnmSubmitAndFlipCommandBuffers` per simulation step is one packet; shown frames at the display rate are
built by the renderer from two packets (section 9.2); waits, the compute-queue schedule and the pacer are
counted per packet. Their 60 fps makes the *game* produce the in-between frames:

1. Each main-loop pass now submits and flips 2 to 34 times: extra frames ('E') and the real one ('R'), each a
   complete frame. Packets are no longer one per simulation step, and E frames skip some per-draw work
   (`extra_skip_calls`), so the per-frame counts proven on 30 Hz captures (waits with an outside writer, the
   128-step counter chain, queue dispatches per frame) do not hold for E frames as they stand.
2. The flip is hidden from the game: the guest frame counter and flip times are restored after an E flip, and
   in some modes the flip is discarded by the host. Anything in the packet format or the pacer keyed on the
   guest counter or on "one flip per packet" breaks.
3. Two interpolators: section 9.2 would interpolate between packets that are already interpolated.
4. The cost bars (5 ms p99 for the queue runner, render-thread ms per frame) were set per 33 ms frame.

**Sequence proposed.**

1. **Rebase with 60 fps off** as soon as step G1 passes R1 (not after the whole merge). With the renderer
   active the frame-rate limit is forced to 30, so every existing packet rule holds. Renderer rows
   (P3.4n to P3.4p and on) resume here. The 60 fps steps S1 to S3 touch `src/` and VideoOut, not `gpu/rp`.
2. **One renderer design row (a Fable pass), before any 60 fps + renderer work:** "shown-frame packets". To
   decide there, with the co-owners' notes in hand:
   - (a) *Tagged packets*: every submit is a packet with a tag (E / R / single), its simulation step and its
     fraction of the step (the host already knows: `lbp3gpu_mark_next_flip`); sequence numbers come from the
     host, not the guest counter; the outside-writer and queue rules are re-proven on one 60 fps capture; the
     renderer's own in-between frames are off. Cheapest, keeps one submit per shown frame, but the game pays
     RenderPrep per shown frame and their fix-ups stay game-side.
   - (b) *Renderer interpolation* (section 9.2 as designed): their 60 fps stays off under the renderer; their
     research (which matrices, poses and clocks must be blended or held) becomes the semantic table for it.
     Best end state, most work.
   - (c) *Side stream*: their after-predict hook exports the interpolated matrices and poses per shown frame;
     the renderer redraws the R packet with them (no second RenderPrep, no second submit).
   Recommendation to start from: (a) for the first working 60 fps under the renderer, (b) or (c) judged at
   phase 5, where section 9 already sits.
3. Until that row is done, 60 fps and the new renderer are mutually exclusive by a start-up check, stated in
   the log.

## 8. Questions

**For Ethan**

| # | Question | Recommendation |
|---|---|---|
| E1 | `gpu/shadps4`: their vendored tree as the base with ours re-applied (step G1)? | Yes. 28.5k of their lines against 4.3k of ours, and it brings upstream + sgdc3 fixes. |
| E2 | Launcher: keep ours and port their options? | Yes (row 26). |
| E3 | Menu key: F1, with Insert and R3+L2 kept? | Yes. |
| E4 | Create mouse: theirs by default offline, touchpad kept and used online until A8? | Yes. This reverses the 2026-11-04 decision record. |
| E5 | Recording, installer, Add to Steam: after the merge release? | Yes, later. |
| E6 | Their "Standard" build promised players it never connects. Keep a no-online build, or one build where online stays off until sign-in? | One build; say so plainly in the release notes. Ask the co-owners (C8). |
| E7 | Bonsai or other custom servers for their existing online players? | Only through our custom-server setting and signed sign-in; not their fixed auth code. |
| E8 | 60 fps default in the first merged release? (Their fresh installs default to 60.) | Off in the first beta, on once F1 to F6 pass. |
| E9 | Why did we remove `scripts/mods.py`? Bring mods back through their merger? | Adapt, behind the file check. |
| E10 | Remove `LBPPC_SIM_DIVIDE`, `LBPPC_UNCAP_TRIGGER`, `anim_step_install`, and retire branch `native-60fps`? | Yes. |
| E11 | Launches: R1, A1 to A4 (after G1) first; the rest as their steps land. Approve the first batch? | Yes; about one session. |
| E12 | Name, version and credit wording of the merged release; README credits both projects' lineage (their credits list sgdc3, FelipePrado0, cuesta4, IFreemz). | Ethan and co-owners to word it. |

**For the co-owners (sethlikepie, Emre_exe)**

| # | Question |
|---|---|
| C1 | The research notes the code cites are not in the repository: `R10_upscalers.md`, `R12_60fps.md`, `R13_online_bonsai.md`, `R17_freecam.md`, `R18_mouse.md`, `R20_teleport.md`. Can they be shared (they are the design record for 60 fps and the renderer row)? |
| C2 | Emre_exe's git name and e-mail for `Co-authored-by`; who wrote which areas, so commits credit the right person. |
| C3 | Is there work after 0.1.1 (branch `lbp3-sgdc3gpu`) we should merge instead of the release commit? |
| C4 | `LBP3_READBACKS=0`: did you see anything that reads GPU results on the CPU (the wind field, #43-like particles)? What broke with readbacks relaxed besides speed? |
| C5 | 60 fps and online: tested in co-op? Which simulation state does the extra pass write and restore (your probe results), and is any of it sent to peers? |
| C6 | Your byte checks: are any hooked sites in leaf functions that store below the stack pointer (we rewrite 730 such sites) or in `spu.prx` / `libc.prx`? Is `0x2db333` only read? |
| C7 | Create mouse: what exactly failed with the touchpad round ("weird placing")? Is the cursor position part of what co-op synchronises? |
| C8 | Must a no-online "Standard" build continue for your players? |
| C9 | Is the European copy (CUSA00063) byte-identical at your hook sites, as far as you know? Your patch file accepts one US eboot hash only. |
| C10 | Which upstream / sgdc3 commits were left out on purpose (VENDOR.txt lists three), and which later Bloodborne-port changes ("bbport 0.5") you pulled in. |
| C11 | Linux: was `run.sh` / `shell.nix` used after the LBP3 work began? |
| C12 | Your known open bugs and your test routes, so the regression launches cover them. |
| C13 | Agreement that the merged work is GPL-3.0-or-later (your files keep their GPL-2.0-or-later headers); Discord application ID to use; fonts' licences (Fredoka, Patrick Hand, Tabler). |
