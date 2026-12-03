# Merge steps after G1b: running notes (L2, L3, I1, G4, G2)

Nothing is committed (Ethan: commit only when asked). G1 / G1b notes: `G1-NOTES.md`. Their code keeps its SPDX
lines; files taken from them say so in their header comment.

## L2: save backups + restore (done, not launched)

- `scripts/save_backup.py`: their `scripts/save_backup.py` (GPL-2.0-or-later) adapted to our save files
  (`save_files.py`): the savedata folder in use is copied to `savedata_backups/<time>` beside it
  (`<user>/savedata_backups` for Main: the folder their install uses, so an imported user folder's backups show up;
  `<user>/saves/<name>/savedata_backups` for the others). Newest 10 kept. A restore backs up the current saves first.
  Import backups (`user/save_backups/<time>`, save_import.py) are separate and untouched.
- `run.py`: one backup before every start, of `LBPPC_SAVE_DIR` or `user/savedata`; a failure is logged, the game
  starts anyway.
- Launcher: save file list gets "Restore a backup..." -> `SaveBackupCard` (choose a backup, Restore pressed twice);
  13 new texts in `launcher/lang/strings.json` (12 new + one older text the extractor had not picked up); English
  until translated (I2).
- param.sfo vs save_import.py: nothing to merge. The backup copies the whole savedata tree (title folder name
  included, which save_import.py derives from param.sfo); their runtime_savedata.c writes the same `.sce_sys` layout.
- Tests: `tests/test_save_backup.py` (their 7 cases + other save file + import backups left alone): 9 pass.
  `test_game_files.py`, `test_lbp3_compat.py` pass. `test_launcher_input.py`: "mouse settings survive writing and
  reading" FAILS, in files L2 did not touch (input_settings.py, untouched in this worktree): older than the merge.
  Not investigated.

## L3: MP3 in Ajm, Videodec (done); hang sampler (deferred to after G2)

- `src/runtime_ajm.c` = theirs (ours was the base file); our env name `BB_AUDIO_TRACE` kept. New, theirs verbatim:
  `src/runtime_mp3.c`, `src/runtime_videodec.c`, `tests/test_mp3.c`, `tests/test_videodec.c`, `tests/data/sine.mp3`,
  `tests/data/tiny.h264` (their generated test media, not game data). `runtime.h`: Mp3Frame + mp3/videodec
  declarations; `runtime.c`: `runtime_videodec_resolve` after Ajm. AAC still stops the game (as before).
- `build.sh --test` (Linux): mp3-test and videodec-test added (`-lm` after FFmpeg, theirs lacked it).
- Tests: Windows clang -Werror: mp3-test ok, videodec-test ok. WSL gcc-14: mp3-test ok, videodec-test ok. Game
  builds (Windows) with them.
- Hang sampler (`runtime_sampler.c`, 736 lines): it needs their GPU API (`lbp3gpu_flips_done`,
  `lbp3gpu_flips_submitted`, `lbp3gpu_hang_report`) and installs its own crash filter / vectored handler / debug
  register watch (`LBP3_WATCH`), which overlap probe.c's crash handling, `LBPPC_WATCH_ADDR` and `LBPPC_PROFILE`.
  Deferred until the G2 API union; then only its sampler + flip watchdog, off unless `LBP3_SAMPLE`, without its crash
  filter (ours stays the one). Recommendation for Ethan: yes to that scope.

### L3 hang sampler (done after G2, scope as Ethan accepted)

- `src/runtime_sampler.c`: their file cut to the thread sampler and the flip watchdog, both off unless
  `LBPPC_SAMPLE=<s>` (`LBP3_SAMPLE` via the alias layer); watchdog `LBPPC_HANG_SECONDS` (default 8, 0 off) writes
  `hang_report.txt` (GPU state via `lbp3gpu_hang_report`, all threads with host frames); `LBPPC_SAMPLE_HOST=1` adds
  host frames to samples. Not taken: their crash filter, vectored host fault handler, `LBP3_WATCH` debug registers,
  1 ms profiler, import tracing (probe.c's own stay the only ones). Started from probe.c right after the image is
  read (`runtime_sampler_start`). Linux: stub (probe.c's SIGALRM watchdog). Windows game builds; Linux gcc-14
  -Werror syntax check of the changed runtime files passes.

## G3 (no-launch parts, 2026-11-23)

- FSR-Vulkan patches (their 0001-0003, README): renames (`BB_FSR4_*` -> `LBP3_FSR4_*`) and comment rewording only;
  no fix to take. Ours kept (our names).
- Reflex / Anti-Lag: their `lbp3_reflex.cpp` = our `vk_low_latency.cpp` in substance (Reflex sleep + markers, Boost,
  Anti-Lag input/present stages, 100 ms bounded sleep wait); theirs changes the mode live from the F1 menu. Ours kept;
  live switching comes with the menu (G2 part 5). A10 still decides any default.
- DLSS model (their F113): `lbppc.ini dlss_model` (0 = driver default, as before; 5 E, 6 F, 10-13 J-M),
  `LBPPC_F113_DLSS_MODEL` override (number or letter), passed as the bridge's `preset` (our bridge already had the
  field; it was always 0). The menu choice comes with the menu.
- Not done: DLSS file chooser (`lbp3_dlss_file.*`: their native launcher's "Choose nvngx_dlss.dll"; ours is the
  Python launcher: I2). XeSS bridge (MIT, `gpu/xess_bridge`): needs MSVC and Intel's XeSS SDK, neither on this PC,
  plus their upscaler hooks (kept inert in G1); not imported. Their DLSS bridge is a smaller rewrite without frame
  generation: ours (with DLSS FG) kept.

## I1: local players 2-4 + light bar on our remapping (done, off by default; not launched)

- Their player model (4 users, pad handle = user, login/logout events, light bar) on our `runtime_pad.c` (our
  input.ini remapping, motion, mouse touch, pad following kept). Their version needs their shim (F1 Controllers page,
  `lbp3.ini playerN_pad`, keyboard player, gyro switch, recording), which is G2, so the player assignment is ours:
  `LBPPC_LOCAL_PLAYERS=2..4` (default 1 = exactly the old behaviour). Player 1 keeps the keyboard, the mouse and the
  controller it last used; each further connected controller becomes the next user, logged in while connected
  (`runtime_user_login` in `runtime_services.c`, LOGIN/LOGOUT events and the login list from theirs; guest names
  "<name> (n)" or `LBPPC_USER_NAME_<n>`; no NP event for guests, as their default). Players 2-4 read their controller
  through the same input.ini controller bindings (`map_controls` / `finish_controls`, factored out of `sample_host`,
  per-player stick, touchpad-combo, touch-id and motion state); no keyboard, mouse, BB_PAD_FILE or recording.
- Light bar: `scePadSetLightBar` sets the controller's LED (per player, kept for a controller that comes later);
  `scePadResetLightBar` accepted. The old no-op stub in `runtime_extra.c` removed. This is on for player 1 too (the
  game's player colour on a DualShock / DualSense); nothing else changes for one player.
- Tests (WSL gcc-14, these tests are Linux-only): pad-test PASS (new case: player 2 opens, gets the second virtual
  controller, Cross reaches player 2 only, player 1 does not follow it, light bar handles, logout on detach, close),
  pad-triggers-test PASS, input-config-test PASS. Windows: game builds (-Werror).
- Open (decide with launch A9 / co-op): their F1 Controllers page (choose which controller is which player, keyboard
  player) comes with G2's menu; online sessions with guests logged in are untested (PS4 allows it; their default
  gives guests no NP state). Recommendation: keep `LBPPC_LOCAL_PLAYERS=1` default until an A9-style local co-op
  launch passes; then expose it in the launcher (I2).

## G4: render size, one mechanism (first part done)

- The carrier is ours: `LBPPC_RENDER_RES` (src/probe.c patches the video setup in memory, both regions). Their eboot
  patch file is not used. Their decode-time literal rescale (`render_scale.h`) now follows `LBPPC_RENDER_RES` (not
  `LBP3_RENDER_SIZE`) and only when `LBPPC_SHADER_SCALE=theirs`; then our SPIR-V `ScaleScreenConstants` is off. Default
  (unset): ours only, as before. Never both at once.
- Per program, not per session: with `LBPPC_SHADER_SCALE=theirs` our SPIR-V rescale stays on for the programs their
  decode-time rescale does not cover (`5ed16706` fog and the `=all` candidates only we list); the ones it covers
  (SMAA x5, FragCoord UV, bloom blur, post composite) are theirs only. Default (unset): ours only.
- Their 71 patch lines compared with probe.c's sites (address - 0x400000): 65 are ours already. The 6 we lacked
  (row pitches 0x42713c, 0x427153, 0x424c68, 0x424d41, 0x424d47 = 1920*4 scaled by width; Garlic heap 0x5bf56,
  0x6a200000 + 320 MiB per extra 1080p of pixels) are in probe.c behind `LBPPC_RENDER_RES_EXTRA=1`, checked against
  the 1080p bytes first (else not applied, rest unchanged); off by default.
- Left: their F108 output modes (display buffer at the render size, "Output Resolution" patch) and their 3840x2160
  template's other scale kinds; A5 decides first. Launch spec: A5 per PLAN 6 with arm 1 = unset, arm 2 = `LBPPC_SHADER_SCALE=theirs`, both
  with `LBPPC_RENDER_RES=2560x1440` and `3840x2160`, each also with `LBPPC_RENDER_RES_EXTRA=1`; pass = #39 stripes gone, SMAA/bloom right (Ethan's eyes), no new
  validation errors, cache keys differ per size (pipeline cache log).

## G2 (2026-11-23, Ethan accepted the order: API union, settings, limiter + perf stats, display, menu last)

Done (no launch needed):
- **API union.** `gpu/lbp3gpu.h`: their C interface on ours. The 9 functions both have are inline wrappers to
  `bbgpu_*`; the 28 only they have are implemented in `gpu/shim/lbp3_api_union.cpp` with LBPPC behaviour (gyro on
  unless `LBPPC_MOTION_SENSORS=0`, sensitivity 1, players "auto", keyboard = player 1, input in the background,
  no button maps (input.ini), Discord / trophies in the game off (X2), 60 fps / free camera / teleport / Create mouse /
  save-list chooser inert). Real: `lbp3gpu_flips_done` / `_submitted` (counters added in `videoout/driver.cpp` at
  their two places), `lbp3gpu_hang_report` = `GpuFault::HangState`. Their names are kept through this header instead
  of the PLAN's rename to `bbgpu_*` (the rename script can still do it; nothing depends on either yet).
- **Settings.** `BbSettings::Save` keeps keys it does not write (after ours, first value of a duplicate), so their
  keys live in `lbppc.ini` until their features read them (shared-graphics-test case added). `scripts/lbp3_ini_import.py`
  (+ `tests/test_lbp3_ini_import.py`, 2 cases pass): a `lbp3.ini` beside `lbppc.ini` is imported once by run.py
  (missing keys only, `frame_generation` -> `frame_gen`, unknown upscaler / frame-gen values skipped, pad_map /
  key_map left for the Controllers page and input.ini, marker `lbp3_ini_imported=1`). The launcher's "Import from
  LittleBigPlanet 3 PC" (chooses their install, copies lbp3.ini and saves) is I2.
- shared-graphics-overlay-test: its source has not changed since the Bloodborne import (d04c7d9), while the overlay
  changed in 0.1.0 / 0.1.1 / 8d81a10 (window "LBPPC - Settings", not "Bloodborne - Settings"; the FSR 4.1 texts moved
  into Fsr41Ui). G1 left `bbport_overlay.cpp` identical to HEAD (`git diff HEAD` empty; only bbport_settings.h +10),
  so HEAD fails the same way: stale since 0.1.0, not a merge regression. It is replaced by their menu's tests with
  the menu step (not fixed now).

Not done, and why (each needs its own work plus launches to judge):
- **Frame-rate limiter.** Their `lbp3_frame_rate.cpp` (F119) is the menu status of their 60 fps rate controller
  (`runtime_lbp3_60fps.c`, step S1/S2); without S1 it has nothing to control. Our `BB_FPS_LIMIT=30` + low latency stay.
  Moves to S2 with the flip plumbing (PLAN row 2 already says so).
- **Perf stats** (`lbp3_perf_stats.cpp`, row 23): their layout lives in their overlay; ported with the menu, our
  counters (latency, VRAM, CPU, GPU, RAM, graph) carried over.
- **Display modes** (`lbp3_display.cpp`, `lbp3_window_fit.cpp`, window.cpp +465/-302, row 25): window, monitor and
  swapchain changes; needs R2 (resolution / display mode changed live) and the Radeon present fallback check.
- **Menu** (`lbp3_overlay.cpp` 3,537 lines + options, UI style, row 22) with ours ported in (frame generation
  choices, FSR 4.1.x backend, invitations, VRAM warning): the largest part; launch R2.

Menu / perf stats / display block - DEFERRED (coordinator, 2026-11-23: after R1 and the renderer rebase; it is not on
that path). Not started; measured:
their `lbp3_overlay.cpp` includes 13 of their shim modules we do not have (freecam, teleport, graphics, perf_stats,
display, version, frame_rate, upscaler_support, menu_options, record, drawdiff, bug_report, trophy_info), reads 89
settings fields BbSettings lacks (display / window / fullscreen sizes, render scale, overlay layout, Reflex / Anti-Lag,
gyro, players, mouse_create, 60 fps, readbacks ...), and is driven from their presenter (ours is kept). Plan, in this
order, each building on its own: (1) settings union: their `Lbp3Settings::Values` fields and keys into BbSettings
(Set / Save; defaults = LBPPC behaviour), their helper functions (FrameRateLimit etc.) on it; (2) the leaf modules
(menu_options, ui_style, version, perf_stats, upscaler_support, display + window_fit, frame_rate status only),
with inert stand-ins for record / bug report / drawdiff / trophies (E5, X2); (3) their overlay compiled beside ours,
selected by `LBPPC_MENU=theirs` (ours stays default until R2), presenter hook points mapped to ours; (4) ours ported
into it: frame generation choices (FSR 3 / DLSS / 4.0.1 / 4.0.2), FSR 4.1.x backend dialog, invitations, VRAM
warning, our perf counters; (5) the launcher's Debug-page switches read the new keys (I2). Estimate: several
sessions; nothing in it can be judged without R2.

Remaining order proposed (first version, kept for the record): (1) API union: the 28 functions their runtime calls that our `gpu/bbgpu.h` lacks (list below),
implemented over our shim with our behaviour as defaults (gyro on unless `LBPPC_MOTION_SENSORS=0`, every player
"auto", keyboard player 1, flips counters from video_out, hang report = `GpuFault::HangState`); (2) settings: their
67 lbp3.ini keys added to lbppc.ini (section 4), lbp3.ini imported once; (3) frame limiter + perf stats; (4) display
modes; (5) their menu with ours ported in (row 22), the largest part; then shared-graphics-overlay-test re-checked.
Missing API: 60fps_status, 60fps_wanted, button_maps, choice_begin, choice_poll, discard_next_flip, discord_enabled,
flips_done, flips_submitted, freecam_info, freecam_poll, freecam_set_active, gyro_enabled, gyro_sensitivity,
hang_report, keyboard_player, last_flip, mark_next_flip, mouse_poll, mouse_want_relative, pad_background, player_pad,
player_status, teleport_report, teleport_result, teleport_take, trophies_enabled, trophy_notice.

## S1: their 60 fps file, mode 0 by default (done; no launch)

- In, theirs: `src/runtime_lbp3_60fps.c` (+ `runtime_lbp3_f96ctr.inc`, `record_pad.h`), `src/runtime_lbp3_probe.c`
  (LBP3_60FPS_PROBE). Called from probe.c after all our run-time installers (`if (!cpu_only)`), before the stub pool
  is sealed, so its byte checks see our link-time and run-time rewrites done (CLASH.md item 4).
- Mode 0 (LBP3_60FPS / LBPPC_60FPS unset, the default) installs nothing: their mode 0 still installed the free camera
  hooks unless LBP3_FREECAM=0; now only with LBP3_FREECAM=1 (LBPPC_FREECAM=1). Online sessions (shadNet sign-in or
  BB_ONLINE=1): nothing at all, any mode, unless LBPPC_60FPS_ONLINE=1 (for launch F2 only).
- spu.prx addresses module-relative: `SPUADDR(their address)` = spu.prx base (run.py: `LBPPC_SPU_PRX_BASE` from
  out/link.json; default 0x16c0000, ours) + (address - 0x1680000, theirs): F107 noise (0x16cb720), F104 / F49b calls
  (0x1680410, 0x1684440, 0x1681ec0), the F104 table (0x16f42b0), the F49b job hook (0x16c7960).
- What it needs from the rest, added: `runtime_memory_is_readable` (runtime_memory.c), `runtime_file_open_movie`
  (runtime_file.c), `runtime_thread_name` (runtime_thread.c), the guest memcpy watch (runtime.c), the frame-rate
  functions of their shim (inert in `lbp3_api_union.cpp`: limit 30, 60 Hz, VSync on), their recording / report
  input-log functions (off). Linux: the file compiles to stubs (Win32 throughout; their Linux path was never run).
- Byte checks without a launch: `tools/merge/check_60fps_sites.py <out folder>` reads the prepared image
  (boot-linked.bin + link.json) and repeats the install's call-target and code-byte checks and the rebased spu.prx
  sites; prints addresses and PASS/FAIL only. On this PC (../LBPPC/out, CUSA00473 1.28): 15 PASS, 0 failed, spu.prx
  at 0x16c0000 as assumed.

## X1: free camera, teleport, Create mouse (done in code, all off by default; launch A8)

- `0xb2aa` (CLASH.md's one real clash): `LBPPC_SIM_DIVIDE`, `LBPPC_UNCAP_TRIGGER`, `anim_step_install` removed from
  probe.c (decision E10; `guards_install` keeps the SPU NaN guard and LBPPC_ARENA_MON). The sort-key and shape fixes and
  the SPU NaN guard no longer switch on with SIM_DIVIDE (only their own switches). The fp-trap's quiet learning phase is
  `LBPPC_FPTRAP_LEARN` now. The call at 0xb2aa is theirs alone (their stub, installed only with the free camera or a
  60 fps mode).
- `LBPPC_POS_LOG`: our hook on 0x254450's first bytes stays; their stub at 0xb2aa calls 0x254450, so ours runs inside
  theirs (chained, no edit needed; CLASH.md 0x254450 row).
- Their `src/runtime_lbp3_mouse.c` in (Create mouse, R18): inert until the menu turns it on (`lbp3gpu_mouse_poll`
  returns disabled: our touchpad mouse stays the Create default until A8, decision E4 to be confirmed there).
- runtime_pad.c: `runtime_pad_freecam_read` (player 1's controller, standard layout, BB_PAD_FILE included) and
  `runtime_freecam_capture` (the free camera takes the keyboard / controller from the game; held buttons hidden after).
- Teleport: in the 60 fps file, takes requests from `lbp3gpu_teleport_take` (none until the menu).
- Online guard: as S1 (nothing installed online).

## P1: Windows CI workflow (written only, not pushed)

- `.github/workflows/windows-ci.yml`: MSYS2 CLANG64 build (build.sh), the 20 C++ tests that need no GPU, MP3 /
  Videodec / env-compat C tests, the Python tests; a Linux job runs the Python tests. No secrets, no game data, no
  vendor DLLs; `persist-credentials: false`; logs as a 7-day artifact. Never run (CI starts on push, which waits for
  Ethan).

## Builds and tests run (2026-11-23)

- Windows: `tools/merge/build_g1b.sh` (ninja -j4): game rc=0, 0 errors, 0 warnings in changed files; C++ tests 28/29
  (shared-graphics-overlay-test fails, older than the merge, see G1-NOTES).
- WSL (Ubuntu 24.04, gcc-14): pad, pad-triggers, input-config, mp3, videodec tests pass (copied tree in
  `~/merge-ctests`, script in the session scratchpad `wsl_ctests.sh`). A full WSL game build was not run.
