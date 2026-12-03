# Merge A/B results (their default vs ours)

PLAN section 5 stop rule: a their-vs-ours default never changes without its A/B result written here. Numbers come from
log lines and frame-difference scores taken by tools (no picture is looked at by a tool's user); "eyes" items wait for
Ethan. Route = scripted podmovie (pod 40 s, map, the movie) on the RTX 4090 at 1080p unless said; logs in out/runs.

| # | Question | Arms | Result | Default now | Who decided |
|---|---|---|---|---|---|
| A2 / row 15 | Buffer writes over render targets: BufferWriteImageSync alone, or with their fill match (F80/F81) | M-R4 m4-fm, m4-a3 (`LBPPC_FILL_MATCH=1`) vs M-R3 | Fill match on: pod 0.6 / map 1.8-1.9 from the reference (beta 4 0.6 / 1.7; without it 9.8 / 19.0); flare movie orange / black / jump series as beta 4; reload bytes 6x lower; Radeon iGPU +20-25 % FPS; pacing stddev +0.2 ms | fill match on (`LBPPC_FILL_MATCH=0` off) | M-R4 by the numbers |
| (G1) | Their deferred render-target refresh (`LBP3_DEFER_RT_REFRESH`) | M-R4 m4-ndr, m4-b2 | Off fixes the picture alone (0.6 / 1.7-1.9); beta 4 never deferred | off (`=1` on) | M-R4 by the numbers |
| A3 / row 16 | Lights #9/#32: their F44 alone vs with our clamp | M-R1 arm 2 `LBPPC_VIEW_CLAMP=0` | No exit, numbers as arm 1; the lights place needs eyes | ours (clamp on) | open: Ethan's eyes |
| A5 / rows 9-10 | Render size above 1080p: our SPIR-V constants vs their decode-time rescale | M-R1 1440p / 4K, `LBPPC_SHADER_SCALE=theirs`, `LBPPC_RENDER_RES_EXTRA=1` | No exit, sizes applied; theirs compiles ~20 new pipelines per size (ours 4); stripes / SMAA need eyes | ours (theirs behind the switch) | open: Ethan's eyes |
| A1 / row 14 | Readbacks: ours vs their `LBP3_READBACKS=0` | not run (their mode is in their shim) | - | ours | open |
| A4 / row 12 | Pipeline compile policy | not run (their pipeline subsystem not wired) | - | ours | open |
| A6, A7 | Their FSR 3 FG / scene-profile camera | not run (kept inert in G1) | - | ours | open |
| A8 / row 31 | Create mouse: theirs vs our touchpad mouse | hooks install (M-R1); needs the menu, then co-op | - | ours (touchpad) | open: Ethan, co-op |
| A9, A10 | Gyro; low-latency path | not run | - | ours | open |
| E8 | 60 fps (their extra frames) default | F1 (M-R5, below) | works offline (below); latency 5-6x the 30 fps path | off (frame_rate_limit 30) | Ethan (E8), after F2 |
| S2 pacing | 60 fps sessions: their vblank pacing (no present limit) vs LBPPC's low-latency limit at the target (`BB_FPS_LIMIT=<limit>`) | m5-f1-60 vs m5-f1-60L; m5-f1-120 vs m5-f1-120L | 60: latency 61.3 vs 48.5 ms, pacing stddev 1.05 vs 1.43, p99 17.6 vs 18.7 ms; 120: 64.1 vs 62.0 ms, 99 vs 97 FPS. Mixed: no clear winner | theirs (no limit) | open (next pacing look) |

## M-R5 launches (2026-11-26, RTX 4090, 240 Hz display, VSync on, 1080p; podmovie, MATCH=2)

| Run | Env | FPS (flips) median | pacing median / stddev / p99 ms | latency median ms | sim steps/s (60fps line) | map distance |
|---|---|---|---|---|---|---|
| m5-r1, m5-r1b, m5-r1c | none (30, after S2) | 30.0 | 33.33 / 1.35, 1.20, 1.04 / 36.5, 36.3, 35.8 | 10.8, 10.6, 10.5 | - | 1.7, 1.7, 2.0 |
| m5-f1-60 | `LBPPC_FRAME_RATE_LIMIT=60` | 59.8 | 16.64 / 1.05 / 17.6 | 61.3 | 30 (min 19 at loads) | 1.6 |
| m5-f1-120 | `=120` (variable rate, timed flips) | 99.0 | 8.38 / 1.52 / 17.1 | 64.1 | 30 | 1.4 |
| m5-f1-md | `=0` (match display: 240) | 85.1 | 11.15 / 1.94 / 17.1 | 60.2 | 30 | 1.6 |
| m5-f1-un | `=-1` (unlimited, VSync: 240) | 117.8 | 8.28 / 1.42 / 17.1 | 62.5 | 30 | 1.7 |
| m5-f4-fg | `=60` + `BB_FRAME_GEN=fsr3` | 30.0 (FG on top) | 33.33 / 1.56 / 37.8 | 28.8 | - (no extra frames: FG wins) | 1.5 |
| m5-f1-60L / -120L | as 60 / 120 + `BB_FPS_LIMIT=<limit>` | 60.0 / 97.0 | 16.65 / 1.43 / 18.7; 8.34 / 2.14 / 17.2 | 48.5 / 62.0 | 30 | 1.7 / 1.4 |

Radeon iGPU (`BB_GPU_ID=1`, F3 / F5; the iGPU runs this route at ~14 FPS in 30 fps mode, M-R4 m4v-i1g):

| Run | Env | FPS | pacing median / stddev / p99 | latency | sim steps/s median | device loss / 0x17 |
|---|---|---|---|---|---|---|
| m5-f3-60 | limit 60 | 13.6 | 66.8 / 14.4 / 101.1 | 221 | 11.8 | none |
| m5-f5-dxgi | limit 60, `LBPPC_PRESENT=dxgi` | 10.1 | 99.7 / 9.4 / 133.6 | 345 | 5.0 | none |
| m5-f5-gdi | unlimited, `LBPPC_PRESENT=gdi` | 11.9 | 81.6 / 3.8 / 115.7 | 337 | 10.1 | none |

F5 stability passes (presents arrive, no `0x17`, no device loss). But on a PC that cannot hold 30, the extra frames
slow the game itself: 11.8 / 10.1 / 5.0 steps a second against ~14 at 30 fps mode, with their status still "Active"
or "Held back by this PC" (their fallback to single presents did not engage). A slow-PC rule is needed before 60 fps
can be a default anywhere (E8).

No exit, no fault, no device loss in any run; the movie part of 60 fps runs presents once per pass ("30 fps in menus and
loading screens"). Latency in 60 fps sessions is in the GPU command thread and the present wait (frames queue on 60 Hz
vblanks: 22.6 / 13.6 ms of the 61): their port has the same pacing (no low-latency limit).

## M-R6 launches (2026-11-27, RTX 4090, 240 Hz display; podmovie route; commands through `LBPPC_MENU_FILE`)

R2 (menu block). m6-r2a (limit 30): every page opened (`Menu: page picture / frame_rate / display / camera /
controls / counter`), then in the movie level, live: frame generation FSR 3.1 -> DLSS -> ML-FG 4.0.1 -> 4.0.2 -> off
(4.0.x on the 4090: "requires a Radeon RX 9000", FSR 3.1 kept as the fallback, as designed), upscaler FSR 3.1 -> FSR 4
-> FSR 4.1.2 (Vulkan, then DX12 backend) -> FSR 4.1.1 -> TAA -> DLSS -> off, FSR 3.1 + FSR 3 FG, DLSS + DLSS FG, FG
off, output 2560x1440 -> 1920x1080, window borderless -> exclusive fullscreen -> windowed 1600x900 -> 1920x1080, then
mouse_create / bloom / multiplier saved. 40 menu-file commands, 0 unknown; no exit, no fault, no device loss (route to
the end, 301 s); FPS median 30.0, pacing p99 median 36.4, latency median 17.4 ms (switching run, not an R1 number).
Saved lbppc.ini: frame_gen=off, frame_gen_multiplier=3, bloom=0, mouse_create=1, trophies=1, menu_tab=5 (read back:
settings-union-test round trip). Sign-in / invitation part of R2: not run (no real-server sign-in in this run).

m6-r2b (started at 60, `LBPPC_FRAME_RATE_LIMIT=60`): FSR 3 FG on -> limit 30 at once (extra frames 0/s, FG on top);
limit 60 -> FG off; DLSS FG -> 30; limit 120 / match (240) / unlimited: variable rate, 60-65 flips/s, extras 20-35/s;
limit 30 -> extras 1.8/s; limit 60 -> "60 fixed". Game steps 29-30/s in every window: the never-both rule holds live,
no crash. **Finding: back to 60 fixed after a stretch of single-present passes (FG on, or limit 30), the extra frames
do not come back**: passes take 50 ms (`slow pass 50.0 ms (extra frame 32.7 / 15.4 ms)`, three 60 Hz vblanks), their
adaptive fallback then holds single presents (140 of 150 passes per 5 s; extras 1.2-5.4/s) for the rest of the
session. Variable rate (above 61) recovers. A session started at 60 is fine. Open: their flip pacing in the 60 fixed
path after a live return (vblank parity of flip rate 1 in videoout/driver.cpp, or the runtime's pass timing).

R1 after M-R6 (m6-r1, defaults, 30): FPS 30.0, pacing p99 median 36.2 ms, stddev 1.29, latency median 10.6 ms, map
distance 1.9: holds (M-R5: p99 35.8-36.5, latency 10.5-10.8).

Slow-PC rule proposal (`LBPPC_60FPS_SLOW_PC=1`, off by default; Radeon iGPU `BB_GPU_ID=1`, limit 60, podmovie; steps /
shown extras per 5 s window):

| Run | Rule | pod (steps/s) | movie level (steps/s) | last 25 s | FPS median | p99 ms |
|---|---|---|---|---|---|---|
| m6-slow | on, first judge (only windows with >= 5 extras/s) | 18.2-19.5, extras 0-1.2 | 5.4-13.6 | 4.0-4.1 (extras 4.0-4.1) | 13.8 | 101.0 |
| m6-slow2 | on, judged on steps alone: fired at 15 s (18.2) | 18.7-19.5, extras 0 | 8.1-13.8 | 8.3-8.9 (extras 0) | 13.7 | 100.9 |

Their adaptive fallback already holds most passes at one present here (extras 0-1.2/s), yet the game steps 8-14 a
second in the level; the rule (limit 30 live) takes the last extras away and lifts the worst stretch (4 -> 8.5), but a
session started at 60 stays slower than a 30 fps session (~14 FPS = steps on this route, M-R4): the cost is the 60 fps
session itself (60 Hz vblank pacing, hooks), not only the shown extra frames. So a live switch cannot be the whole rule:
proposal for E8 = the launcher / run.py decide at start (a GPU that ran a 60 session under 25 steps/s, or under 30 FPS
in a 30 session, starts at 30 next time with a note). Not built; Ethan's call.

m6-r2c (start 60; limit 30 -> 60, then FG on -> off -> 60, no FG before the first return): the same as m6-r2b without
frame generation: after limit 30 -> 60 the passes stay single (118-141 of 150 per 5 s, extras 1.4-4.2/s) for 15 s and
after FG -> 60 for 20 s. Before any switch, the same level already fell into their fallback for two windows
(extras 2.6 / 1.2) and came back (19.9). So the open point is their adaptive fallback in the 60 fixed path (50 ms passes
in this level, pauses doubling to 8 s), which a live return lands in; not the menu, not frame generation.

## M-R8 launches (2026-11-27, RTX 4090, 240 Hz display, 1080p, MATCH=2; logs in out/runs)

| Run | Settings | FPS | pacing median / stddev / p99 ms | latency median ms | GPU thread us/draw | pictures (pod / map-movie) |
|---|---|---|---|---|---|---|
| m8-p30 | podmovie, defaults + host profiler (before the fix) | 30.0 | 33.32 / 1.36 / 37.4 | 11.4 | - | 0.4-0.5 / 1.8 |
| m8-r1 | podmovie, defaults (after the per-draw getenv fix) | 30.0 | 33.33 / 0.87 / 36.2 | 9.2 | 3.34-3.55 | 0.5 / 1.8 |
| m8-r1b | as m8-r1 | 30.0 | 33.33 / 0.97 / 35.6 | 8.4 | 3.5-5.6 | 0.6 / 1.8 |
| m8-r1c | as m8-r1 | 30.0 | 33.33 / 0.93 / 36.3 | 8.4 | 2.7-5.7 | 0.4-0.6 / 1.9 |
| m8-f60 | r7n route, LBPPC_FRAME_RATE_LIMIT=60 | 60.0 | 16.64 / 0.95 / 17.6 | 150 (marker artefact at 60) | - | - |
| m8-r2 | r8 plan: every page, look 0/1/2 live, counter options, monitor=0, F12 report, F10 capture, keyboard / controller choice, gyro, 30-60-FG-off live | 30 / 60 | no exit, no fault | - | - | 0.5 / 1.8 |

m8-f60 single-present passes per 5 s window: 1-3 in every window (m7-r2n, same route before the fix: 87-142 from the
movie level's heavy part to the end). m8-r2: report zip 3 entries (report.txt, lbppc.ini, inputs.csv; no picture),
drawdiff capture 16 presents saved under the run's user folder (not opened).

## M-R9 launches (2026-11-27, RTX 4090, 3440x1440 display, 1080p output, MATCH=2; logs in out/runs)

| Run | Settings | FPS | pacing median / stddev / p99 ms | latency median ms | pictures (map-movie) |
|---|---|---|---|---|---|
| m9-r1 | podmovie, defaults (step-4 build) | 30.0 | 33.32 / 1.18 / 36.2 | 8.6 | 1.6 |
| m9-r1b | as m9-r1, final build | 30.0 | 33.33 / 0.96 / 36.3 | 9.7 | 1.8 |
| m9-r1c | as m9-r1b | 30.0 | 33.34 / 0.95 / 36.1 | 8.6 | 2.0 |
| m9-r2 | r9 plan, BB_CONFIG = synthetic lbp3-style ini: show_vram_driver / show_gpu_3d (both layouts), look 3 (sidebar) every page, Q/E, windowed, 3840x2160 (fitted to 3424x1400) | 30 | DEVICE LOST 2 s after the live resize to 3424x1400 (waitSemaphores timeline, presenter) | - | - |
| m9-r2b | r9b: look 3, Q/E stepping, windowed 1600x900 / 2560x1080 / 1920x1080, borderless, F12 | 30 | no exit, no fault | - | - |
| m9-r2c | r9c: F12 at once, windowed 3424x1400 direct, 1920x1080, 3840x2160 (fitted), borderless; menu closed | 30 | no exit, no fault | - | - |
| m9-r2d | r9d: m9-r2's sequence again (look 3 open, 3840x2160 twice, fitted) | 30 | no exit, no fault | - | - |

m9-r2 to r2d: "Settings: LittleBigPlanet 3 PC's overlay keys ... read as LBPPC's counter" (the synthetic file came out
show_fps / show_frame_times / show_gpu / show_vram = 1, the rest 0, as asked); "Window: 3840x2160 does not fit this
screen ...; opening at 3424x1400" each time; "Menu: page" lines for every page with look 3 and for Q / E after the
fix (none before it: letters did not reach ImGui). F12 report.txt: "perf now: NVIDIA GeForce RTX 4090 47%   CPU 5%
RAM 1.5 / 31.1 GB   VRAM 1.6 / 22.8 GB" (m9-r2c; m9-r2b, made 3 s after bug_report=1, read "n/a" before the wait
fix). The m9-r2 device loss did not come back in 5 more big live resizes (r2c, r2d) with or without the menu open:
open, cause unknown (gpu_fault_report.txt kept as out/runs/m9-r2-gpu_fault_report.txt; no device-fault extension).

## M-R10 (2026-11-28): release readiness, 0.1.7-beta1

RTX 4090 unless said; 30 fps; numbers only (details in G1-NOTES M-R10).

| Run | Result |
|---|---|
| m10-rz* (5 runs, 65 live resizes) + m10-rzv2 / rzfv (28, validation) | no device loss; validation: Reflex marker vs present threading error (fixed in `053007c`), 08743 x2 |
| m10-r9a / r9b (M-R9's r9.plan) | device lost 2 of 2; validation 06563 / 08600 null descriptor set from the Trophies page on |
| m10-r9c / d / e (after the pool fix) | 0 of 3; validation 08743 x2 only |
| m10-soak1080, m10-soak1440 (ran at 1080p) | 54 min each; p99 by sixth 35.7-36.5; VRAM 2323 MiB flat; RAM +7 / +22 MiB |
| m10-soak1440b (2560x1440), m10-soak4k (3840x2160) | 54 min each; p99 35.7-36.5 / 35.9-36.4; VRAM 2323 / 2364 MiB flat; 0 error lines |
| m10-cold | 53 slow frames, 9 s with skipped draws (beta 4 55 / 8) |
| m10-f60-movie / f60-air / f120-manor / fmatch-manor / fun-air | 60.0 / 60.0 / 99.6 / 100.2 / 140 FPS; p99 17.6 / 17.6 / 16.9 / 16.7 / 9.8; 151 world steps per 5 s |
| m10-fg (live 30 -> 60 -> FSR 3 FG -> off -> 30) | no exit; p99 35.5 |
| m10-up1 / up2 (beta 4 user, cache, ini) | cache rebuilt once, then 172 of 172 preloaded; settings kept; saves mount; pod reached |
| m10-ig60 / igstart / ig30soak (Radeon iGPU) | live slow-PC rule at ~15 s; start-up rule "started at 30"; 35 min at 30: 19 FPS, p99 54-57, flat |
| m10-pkg (zip smoke start) | Game files all present, 778 of 778 pipelines preloaded, 30.0 FPS, version 0.1.7-beta1 |

## M-R11 (2026-11-30): through the launcher; frame generation with the game's own extra frames (A/B)

RTX 4090, 240 Hz, 1080p, Reflex on, airship route, started by the launcher (`--play`). A = the game's frames only,
B = with frame generation (now allowed together; LBPPC_60FPS_WITH_FG=0 is the old rule).
| Limit | A: FPS / p99 / latency | B FSR 3.1: game FPS + generated / p99 / latency | B DLSS: game FPS + generated / p99 / latency |
|---|---|---|---|
| 60 | 60.0 / 17.6 / 116.8 | 60.0 + 60 (120/s) / 17.6 / 125.1 | 60.0 + 60 (120/s) / 17.6 / 125.0 |
| 120 | 120.0 / 9.1 / 67.7 | ~95 + ~95 (~190/s; held back) / 17.2 / 91.6 | 120.0 + 120 (240/s) / 9.3 / 73.7 |
Game speed 150-151 world steps per 5 s in every run (30 a second). Live FG switching at 60 (FSR 3.1, off, DLSS, off,
FSR 3.1): no exit; validation 08743 x2 only. Unlimited without FG: 140 FPS, p99 9.7. 30 -> 60 from the menu: restart
prompt, the session stays at 30, after Apply and restart 60.0 "Active".
