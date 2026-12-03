# Fresh look: #43 wind and gas in front of Sackboy

Reviewer pass, 2026-11-23. Read: BUGS-GPU.md, BUGS.md, ticket #43, run logs in out/runs, and the code named below.
No launch, no code change. Everything here is a hypothesis until its experiment is run.

## What the code and logs show that the earlier rounds did not use

1. **The game's code is not recompiled.** The eboot and spu.prx run as native x86-64 (probe.c patches bytes in
   place). So "recompiler semantics" is not a cause. What differs from a PS4 is: the CPU's own results for
   rcpps/rsqrtps, the floating-point control state of each thread, the clocks, memory contents, and the GPU side.
2. **No guest thread gets the PS4's floating-point state.** Nothing in src/ sets MXCSR or the x87 control word at
   thread start (the only ldmxcsr/fldcw is the context switch in compat_win.c). Threads run with the Windows
   default MXCSR 0x1F80. From my memory of upstream shadPS4 (core/thread.cpp, ORBIS_MXCSR / ORBIS_FPUCW), a PS4
   thread starts with MXCSR 0x9FC0 (flush-to-zero and denormals-are-zero on) and x87 word 0x037F. Verify upstream
   before relying on it; our vendored gpu/shadps4 has no such code.
3. **The "wind" linear copy is a per-frame buffer, not one address.** Dispatch log lines show the 131072-byte
   volume download at 8 or more guest addresses (0x1053746700, 0x10535f9b00, 0x10535a9c00, 0x105a477f00, ...).
   The game hands the compute copy a new destination from an arena each frame.
4. **The read trap never tested that buffer's readers.** pf.log has two readers, at +0x20de0 (0x3d2889) and
   +0x20c18 (0x9a8d42). The buffer is 0x20000 bytes and does not start on a page boundary (…f00), so these offsets
   are in the last page, at or past the buffer's end: most likely neighbours in the arena. The trap opens the
   range at the first hit, so the real reader, if any, was never seen. "Nothing on the CPU reads it" is not shown.
5. **LBPPC_WIND_TEST only filled one path, late.** The memset is in the `sync` branch of DownloadImageMemory
   (texture_cache.cpp) and runs at ProcessDownloadImages, not when the compute dispatch ends. A reader that waits
   on a label and reads straight after would read the arena's old bytes before the fill arrives.
6. **sceKernelReadTsc is the raw host TSC** (runtime_kernel.c read_tsc): counted since the PC started, at
   3-5 GHz. A PS4 counts at about 1.59 GHz. A4 checked only that the reported frequency is true.
   LBPPC_TIME_SCALE scales the monotonic clocks and process time, but not the TSC.
7. **There is no number for "wind is present".** Particle drift mean abs x (1632/218/375 vs 1459/161/423) is
   noise from emitters. The signed mean is the useful part: a constant wind gives a signed mean with one sign in
   every window. All experiments below use: fixed scene with fire or smoke, 300+ frames, signed mean per axis.

## Bug 1: #43 strong wind

Tester wording to explain: constant direction, sideways; smoke "low to the floor"; particles "towards the screen
at times". Sideways + down + towards/away is what a field of (-1,-1,-1) looks like.

### Ranked causes

**1. The wind field reaches the CPU as zeros and zero does not mean "no wind" (or it arrives after the read).**
A 64x32x16 field that the game renders, linearises with a compute pass and that no GPU program reads has one
purpose: a CPU reader. Particles are the obvious one. If the reader decodes bytes as `x*2-1` or `x-0.5`, zero is
full wind along one diagonal, constant, on every particle type, on both ports (same GPU base and same download
timing). The slice constants were (0,0,0,1) on 14 of 17 frames but 0.475 and 0.425 on others: values near 0.5
are what a biased neutral looks like. This also fits points 3-5: the reader may see old arena bytes.
Weak point: A4 shows the GPU content is what the CPU inputs ask for, so if neutral is 0.5 the CPU inputs
(constants or the 8888 colour stream) are also off, or the slice draws blend with earlier content.

**2. Missing flush-to-zero / denormals-are-zero (point 2).** A value that decays towards zero (damped velocity,
turbulence filter) becomes exactly 0 on a PS4 and stays a denormal on a PC. Code of the form
`direction = v * rsqrt(dot(v,v))` then gives 0 on a PS4 (or a guarded zero) and a full-length unit vector, in a
frozen direction, on a PC. Constant direction, all particle systems, both ports (if the other port also leaves
MXCSR alone), every CPU maker. The one-line fix makes this the cheapest real experiment.

**3. Time seen by the particle code: raw TSC (point 6) or a wall-clock step.** If any particle or wind code
reads the TSC and converts with a baked 1.59 GHz, time runs 2-3 times fast. If it converts the raw count to
float, steps are 30 ms or more after days of uptime (24-bit mantissa at 1e15), and `tsc*1000000` overflows 64
bits after about 73 minutes of PC uptime. This predicts too fast, jerky or frozen noise more than one
direction, so it ranks below 1 and 2. The RPCS3 "60 fps" remark is the same family (a step that is not 1/30).

**4. Approximate ops (rcpps/rsqrtps) and exact math.** Low. The code is native; AMD hosts differ from the
Jaguar by at most low bits; the worker's Ryzen (exact math off) and Intel testers (exact math on) both have the
wind. One loose end: exact_math_sites.py covers vrcpps, vrsqrtps and vdpps only. Scalar vrcpss/vrsqrtss and
non-VEX encodings are skipped; relevant to co-op divergence more than to #43.

**5. Memory contents.** A wind or gravity value read from memory that a PS4 leaves non-zero (or that we zero).
Constant direction fits; no cheap test; keep as the fallback if 1-3 are all negative.

### Experiments, cheapest first

| # | Experiment | Code | Read | If it is the cause |
|---|---|---|---|---|
| E1 | LBPPC_TIME_SCALE=0.5 and =2 (exists) on the fire scene | none | signed mean drift per axis | drift scales with the clock: the step is wall-clock (cause 3). No change: clocks other than the TSC are out |
| E2 | LBPPC_FP_STATE=ps4: at every guest thread entry (main thread, pthread start, job threads) `ldmxcsr 0x9FC0`, `fldcw 0x037F`; also after host callbacks that return into guest code | ~10 lines in runtime_thread.c | signed mean drift; and by eye | drift's signed mean falls to noise; fire rises straight. Also log MXCSR once per thread to confirm it sticks |
| E3 | LBPPC_FPTRAP with the denormal-operand and underflow bits (0x100, 0x800) unmasked as well | 2 lines in probe.c | sites listed | sites inside the particle/spu.prx code name the instructions for E2 even before E2 is built |
| E4 | LBPPC_TSC_PS4=1: guest TSC = (rdtsc - start) scaled to 1,593,844,000 Hz, same value from the frequency call | ~8 lines in runtime_kernel.c | signed mean drift | wind changes or goes: cause 3 via the TSC |
| E5 | LBPPC_WIND_FILL=<byte>: when compute 7ad93aea is dispatched, memset its destination's guest memory (binding 1 address, 0x20000 bytes) on the GPU thread, before any later label is signalled; no download needed. Run 00, 80, ff | ~15 lines in vk_rasterizer.cpp | signed mean drift per axis | 80: wind gone. ff: wind reverses on all three axes. No change at ff: the field is dead, close cause 1 for good |
| E6 | Read trap on the exact byte range (hits outside it: open, single-step, re-arm), re-armed after every hit, first 16 distinct addresses | ~30 lines in probe.c | reader addresses, module (eboot or spu.prx) | a reader in spu.prx's particle job. Read the 20 instructions after its load: a `*2-1` or `-0.5` confirms the biased decode |

E1 needs no build. E2 and E5 are the two that can each end the bug in one launch; run both in the same build
with separate switches.

## Bug 2: gas in front of Sackboy and the front layer

Reading of the passes: 680522e4 and 6931948a draw the gas volume's faces into two full-res targets, culled by
scene depth. f790 marches the 256x128x64 volumes at 960x540 and fades by `clamp((scene depth - fragment z)*k)`.
ebb656d6 composites without depth, so all occlusion must come from those three passes.

### Ranked causes

**1. The gas really is nearer the camera: a consequence of #43.** Gas is a simulated volume plus particles.
Players report particles moving towards the screen. If the field of bug 1 pushes gas along z, the depth test is
right and the gas position is wrong. Do not spend a launch on gas depth before E2/E5 are read.

**2. f790's depth compare is in mixed units.** Scene depth is 0.9947-0.99995: all of the scene sits in the
last 0.5% of the range. The fade compares it with f790's own fragment z. That pass has no depth target; its
fragment z comes from the viewport's minDepth/maxDepth, which vk_rasterizer.cpp (lines 4235-4255) builds from
zscale/zoffset and the clip-space mode and then clamps to 0..1. If that pass uses a different zscale/zoffset
or clip-space mode than the prepass, the two z values differ by far more than 0.005 and the fade saturates to
1 (gas never hidden) or 0. Sign of k matters the same way.

**3. The depth f790 and the two full-res passes read lacks the front layer or is one frame old.** The gas is
drawn in the frame's tail (after ClearStuffWhileWaitingForMLAA). The depth must hold Sackboy and front-layer
objects at that moment. If they are drawn with depth writes after the prepass into another target, or the
depth is the previous frame's, gas passes where they stand. A4 could not check: no scene with Sackboy in gas.

**4. The two full-res targets carry old content.** 0x107b018000 and 0x107b818000 must be cleared every frame
(EarlyClears). The composite trusts them without depth; a skipped or reordered clear leaves gas where the test
rejected it this frame. A3's HTILE finding covers the depth target only, not these colour targets.

**5. Half-res sampling.** UV = 2*frag xy/resinfo(depth) is right at 1080p. It breaks only if the depth image
and the 960x540 target are scaled differently at other output sizes. Low: testers at 1080p see the bug.
Depth precision near 1.0 is not a cause: a 32-bit float still has about 90,000 steps across the scene's range.

### Experiments, cheapest first

| # | Experiment | Code | Read | If it is the cause |
|---|---|---|---|---|
| G1 | Re-check gas after E2/E5 of bug 1, same scene | none | by eye / tester | gas stays behind once the wind is gone: cause 1 |
| G2 | LBPPC_VOLUME_DRAW_LOG=0x107b018000 and 0x107b818000 (exists) on a frame with Sackboy in gas; LBPPC_IMAGE_LOG_DUMP of depth, same frame | none | gas vertex z against depth at Sackboy's pixels, both as distance d = 20/(1-z) | gas vertices nearer than Sackboy: position is wrong (cause 1). Farther, yet gas present in the target there: depth test or depth content (3, 4) |
| G3 | LBPPC_PASS_LOG on DrawGasClouds: add viewport zscale, zoffset, clip-space mode, minDepth/maxDepth for f790 and for one prepass draw | ~5 lines | the two sets side by side; k from f790's constants | sets differ, or (depth - z)*k is at 0 or 1 for every pixel: cause 2 |
| G4 | Same frame: count pixels where depth is in the nearest 5% and each of the three composite inputs has alpha above 0.05 | scratch script on existing dumps | one count per input | names the pass that leaks: full-res front, full-res back or f790. Splits 2 from 3/4 |
| G5 | LBPPC_PASS_LOG on EarlyClears: list clear draws by target address | none | are both gas targets cleared each frame | a target missing from the list: cause 4 |

G2-G5 need one launch into a place where Sackboy stands in gas; pick it once and reuse the save for all four.

## Results (A5, 2026-11-23/24, RTX 4090, movie route a5w.plan; logs out/runs/a5*)

Two measures, both numbers only:
- **Particle wind** (LBPPC_PARTICLE_LOG=1, BB_DRAW_PIPE=0): for each particle draw, the median change per vertex
  slot against the same draw of the previous frame. Windows are counted from the first particle frame, 150 frames
  each, so runs line up. Read over frames 301-1200 (windows 1-2 and 9 are scene cuts). Two baselines, all draws:
  x/y/z -4.40/-5.35/+0.85 and -3.13/-4.29/+0.75, so the noise is about 1.3 per axis. The steadiest key, 7f9b8d5d,
  gave -9.0/-16.9 and -8.6/-15.3.
- **Wind grid** (LBPPC_VOLUME_TRAP=1 LBPPC_READ_TRAP_EXACT=1): the mean of spu.prx's fluid velocity grids, read at
  the decode's first texel (about 100 samples per grid set per run). Four grid sets: two hold y = -0.1237 everywhere
  (mean abs 0.127), the other two hold about 0. x stays within +-0.001 and z is 0.

| # | Run | Particle wind, all draws x/y/z (key 7f9b) | Wind grid y, the two non-zero sets | Conclusion |
|---|---|---|---|---|
| base | a5base1/2, a5g_base | -4.40/-5.35/+0.85, -3.13/-4.29/+0.75 (-9.0/-16.9, -8.6/-15.3) | -0.1237 / -0.1237 | |
| E1 | LBPPC_TIME_SCALE=0.5 / 2 | -5.75/-5.59/+0.68 / -4.38/-5.06/+0.85 | -0.1241 / -0.1241 (0.5) | no change: neither the particle step nor the grid comes from the scaled clocks |
| E2 | LBPPC_GUEST_MXCSR=9fc0 (+x87 0x037f) | -2.97/-5.36/+0.49 (-8.7/-15.8) | -0.1241 / -0.1240 | no change; LBPPC_MXCSR_CENSUS shows all 51-52 guest threads at 0x9fc0/0x037f (49 host threads 0x1f80/0x027f). FTZ/DAZ is not the cause |
| E3 | not run | | | E2 was negative, so the denormal-site list was not needed (switch LBPPC_FPTRAP_DENORMAL=1 is built) |
| E4 | LBPPC_TSC_PS4=1 | -4.33/-3.65/+0.52 | -0.1242 / -0.1243 | no change (y in particle wind is 0.6 above the baseline range, within the movie's noise) |
| E5 | LBPPC_WIND_FILL=00 / 80 / ff | -4.58/-5.46/+0.39 / -4.96/-4.30/+0.98 / -4.00/-5.42/+0.82 | -0.1246 / -0.1244 (80) | no change on the movie route. Manor level, base vs 80: x -5.72 vs +0.51 (walking route, noise not measured) |
| E6 | exact read trap, re-armed | | | **one CPU reader: spu.prx +0xc7c0** (below) |
| E7 | LBPPC_WIND_ZERO_STORES=1 | -4.34/-5.90/+0.61 | | no change (expected, see below) |

What E6 showed (local disassembly of spu.prx; nothing copied out):
- spu.prx +0xc7c0 is the only instruction that reads the linear copy: about 130,000 traps per arming, all at one
  RIP. It is a fluid-sim job. Each texel's x, y, z bytes are decoded as **signed** bytes times the scale in xmm1,
  which is 1/60, into three float grids. The grids form a staggered velocity grid: x 65x32x16, y 64x33x16,
  z 64x32x17. A texel whose three bytes are all 0 is skipped, so the cell keeps its value.
- Earlier in the same job, each grid cell is first written -0.0 (spu.prx +0x1b9d8; watched cell 0x103cab8c00), then
  gets `+= a + b*T` (loop at +0xc090: a and b are per-sim parameters from the job's parameter block; T is a second
  grid that decays as T -= min(k*T^4, T)). For one sim, a = -0.125 on y. That is the steady downward wind seen in the
  grid. The field only adds to this, and only where its texels are not zero.
- The CPU-written slice constants (0,0,0,1) give zero texels, which correctly mean "no injection". The first frames'
  (1,1,1,1) decode to -1/60, which is negligible. So the GPU field is not the wind. Before injection, the grid is
  force terms only, and those do not move with clocks, MXCSR or the TSC.

Where #43 stands: the five ranked host-level causes are ruled out (1: field, 2: FTZ/DAZ, 3: time and TSC), or are
outside what a PC can change cheaply (4: approximate ops, 5: memory). The wind grid's force term a is a game
parameter that is the same in every configuration tried. Whether a PS4 has a = -0.125 there cannot be known without a
PS4 reference. The next step that could decide it: find the CPU writer of the job's parameter block (the -0x360/-0x350
pair read at spu.prx +0xbfc7). Watch the parameter memory (BB_WATCH_ADDR on the job's source address), and check
whether a comes from a value our runtime supplies (time step, frame rate, gravity scaled by a measured frame time).
The other port has set MXCSR 0x9FC0 per thread since its 0.1.1 (src/runtime.h, runtime_set_orbis_fpu, which cites
upstream shadPS4's ORBIS_MXCSR/ORBIS_FPUCW). If its players also see the wind, that confirms that FTZ is not the cause.

Gas:
- **G3 done.** f790 and the other gas passes (680522e4, 6931948a, 7c15a902) and all 11,670 logged "Opaque
  Foreground" prepass draws use the same z transform: z scale 0.5, offset 0.5, both enabled, clip space 0,
  zclip on, depth range 0..1. Cause 2 (mixed units from the viewport) is ruled out. 2,064 of those draws write the
  depth the gas samples (0x1078938000).
- G1: no #43 fix, so there is nothing to re-check. G2/G4/G5 not run: no route yet with Sackboy standing in gas.

## Results (A6, 2026-11-24, RTX 4090, movie route a5w.plan; logs out/runs/a6*)

Where the force a comes from (write watches and hooks; offsets only):
- The job's parameter pair is (a, b) = (-0.12499950 = 0xbdffffbd, 1.0). It was the same on all 904 hooked jobs
  (hook at spu.prx +0xbd92, where the job copies its 0xe0-byte parameter block out of its local store). spu.prx's
  job manager copies the block in with the guest memcpy from a per-frame job descriptor ring in main memory
  (the EAs change every frame).
- The ring entry is written by the eboot's generic job builder 0x7c510 (copy loop at 0x7da60). Its caller 0x8da6d0
  passes the stream EAs and sizes, a in xmm0 and b in xmm1. Its caller 0x933380 computes **a = (sim field +0) x
  (float argument)** and b = sim field +0x2d4. Hooked there (a6p5): one sim, field +0 = **-15.0**, argument =
  **0.0083333** (0x3c088865, the decimal 0.0083333 rounded to float, not 1/120 = 0x3c088889). The argument is
  constant through the run. The same literal 0.0083333 appears as an immediate store into a struct field (+0x2ac)
  in a constructor at 0xb5edb0. -15.0 is not loaded rip-relative by any code near the sim (five rodata -15.0
  constants are used elsewhere). It sits in the sim struct next to 1.0, 0.5, 0.25, 1/64 and 64.0.
- So **a = -15 x 0.0083333 is a game constant** (a gravity and a fixed step). It does not come from a clock, a
  frame time, a sys param or any HLE return we supply. That matches E1 (LBPPC_TIME_SCALE did not move it).
- The second stream T (b x T, the buoyancy term, sim field +0x120) is written on the CPU only by spu.prx's clear
  (+0x1b9d4) and by the job's own decay (+0xc0b8). That held on both grid sets over the whole movie (a6p4, a6p7;
  about 1 million trapped accesses). The GPU reads T: compute program f8ca5fa410806334 binds it, read-only. No
  program writes it. On this route T is about 0, so the force grid is a - (wall masking).

What consumes the grid (LBPPC_BUFFER_RANGE, a6p7/a6p8): compute programs 93470a9e331679a5 and f8ca5fa410806334
read the x, y, z force grids and T one at a time (slot 6), plus six 0x40000-byte grids. d3f1bde48a49461c writes
three x/y/z-sized outputs (0x103bbff400, 0x103bc1f400, 0x103bc3f400), and 8e534fb4593c4c58 writes one y-sized
grid. So the pressure solve runs on the GPU. Its output memory is pooled: spu.prx's sweep job (+0xa8c0), others
(+0x115e5, +0x1b4ce, +0xcb3a) and guest memcpys read and write the same addresses in the same frame (a6p10). A
second CPU pass over the y force grid (spu.prx +0xe810) scales faces next to solid cells by a per-cell byte mask
(walls).

The deciding test, E8: **LBPPC_FLUID_A_ZERO=1** (off by default) replaces the multiply at 0x933389 with a zero,
so a = 0:
| Run | Particle wind, all draws x/y/z (key 7f9b) | Wind grid y, the two sets that held -0.1237 |
|---|---|---|
| base (A5 a5base1/2, a5g_base) | -4.40/-5.35/+0.85, -3.13/-4.29/+0.75 (-9.6/-19.0, -8.9/-16.7) | -0.1237 / -0.1237 |
| a6az / a6azg, a = 0 | -4.09/-5.47/+0.64 (-10.8/-18.5) | +0.0001 / -0.0001 |

The grid's constant downward term is gone, but the particle drift is unchanged. **The fluid force grid is not what
moves the particles that this measure sees.** The y = -0.1237 lead is closed: it is a game constant, and removing it
does not change the drift.

What remains, ranked:
1. Check the measure itself. Nothing tried so far moves "Particle wind", including removing the only constant force.
   Either these particle draws do not sample the fluid at all, or the measure is dominated by emission, camera
   motion and the movie's own animation. Next: a test that must move the particles if they read the grid (for
   example a large a, such as 10x, through the same site). If the drift still does not change, find the CPU
   particle update (the writers of the vertex streams, BB_WATCH on one particle's position) and what it adds per step.
2. The GPU solve's output in pooled memory. d3f1's results land in memory that CPU jobs also use in the same frame.
   If our readback lands late (after the label), or a CPU job's write is lost against it, particles would sample
   stale or foreign data ("Loose ends" below). Check: the mean of d3f1's y output as the particle code reads it,
   against the GPU's own result for that frame.
3. Compute-queue timing for f8ca5fa4 / 93470a9e (the render notes saw compute-queue dispatches that wait on
   CPU-written counters): whether the solve runs before the CPU reads its output.

New diagnostics (off by default): LBPPC_TRAP_RANGE=addr:size[:s] (with LBPPC_READ_TRAP_EXACT=1; names each
accessor once with its guest stack, prints "Trap range mean"; GPU-written pages go through the GPU tracker first),
LBPPC_BUFFER_RANGE=addr:size (GPU buffer/image bindings over a range, by program, slot and address), BB_HOOK_XMM=1
(xmm0-3 at a hook), BB_WATCH_STACK=n (n stack entries plus the rbp chain). Test switch: LBPPC_FLUID_A_ZERO=1.

## Results (A7, 2026-11-24, RTX 4090, movie route a5w.plan; logs out/runs/a7*)

**The "Particle wind" measure of A5/A6 was wrong.** A write trap on one draw's position stream (LBPPC_PARTICLE_TRAP)
showed that all particle draws take their vertices from one 65534-record, 48-byte vertex ring, with a new base for
each draw. They are non-indexed quad lists of 4 (d0f4, 99c8), 43 (7f9b) or 160 (7158) vertices per draw. The measure
read 512 slots from the base, so 350-508 of every 512 slots belonged to whatever came next in the ring (other draws,
UI quads written by the eboot's immediate-mode emitter 0x410750). Fixed: only the draw's own vertices are read
(num_indices), and slots are paired over the count both frames have. Mean abs drift per frame fell from about 500 to
about 30. **Void:** every particle verdict in A5 and A6 (E1, E2, E4, E5, E7, E8 particle columns, and "the steadiest
key 7f9b gives -9/-17"). **Still valid:** the wind grid numbers, E6 (reader spu.prx +0xc7c0), the source of a (A6),
the MXCSR census and G3.

Fixed measure, frames 301-1200 (windows 3-8), mean of window means x/y/z per frame:
| Run | Switch | key 7158 (40 particles a draw) | key 7f9b | all draws |
|---|---|---|---|---|
| a7b1 / a7b2 | base | +10.6/-12.8/-0.5, +16.5/-11.6/-0.8 | -4.0/+0.7/+2.7, +0.9/+3.7/+1.4 | +3.3/-2.4/+0.5, +4.5/-1.6/+0.2 |
| a7f1 | LBPPC_FLUID_A=1.0 (grid y +1.0006/+1.0003 in a7f1g, base -0.1237) | -7.6/-10.2/-1.0 | +10.7/+3.5/+2.2 | +0.1/-1.0/+0.3 |
| a7mx | LBPPC_GUEST_MXCSR=9fc0 | +8.7/-11.3/+0.5 | +6.2/+1.4/+1.9 | +4.0/-1.8/+0.5 |
| a7t05 / a7t2 | LBPPC_TIME_SCALE=0.5 / 2 | +1.9/-12.0/-0.3, -1.8/-8.3/-1.1 | +8.2/+2.5/+2.2, +9.4/+2.9/+1.0 | +2.1/-1.9/+0.4, +2.2/-0.6/0.0 |
| a7tsc | LBPPC_TSC_PS4=1 | +22.9/-6.6/0.0 | +10.2/-0.3/+1.1 | +7.9/-0.8/+0.4 |

- Step 1 (forcing): a = +1.0 is 8 times the game's value with the sign flipped, and it reaches the grid. No particle
  key moves beyond the two baselines' spread. **The CPU-drawn particles in this movie do not read the fluid grid.**
  The grid's only consumers are the GPU programs 93470a9e/f8ca5fa4 (pressure solve, gas). A negative forcing run was
  not made: a = 0 (A6) and a = +1.0 already bracket the game's value.
- Camera: the positions are in world space. 99% of the single-quad draws (d0f4, 99c8) are exactly still while the
  movie's camera moves, so camera motion does not enter the measure.
- Only key 7158 has a steady sign: y is negative in every window of every run (about -12 per frame, in world units
  where the plume sits at y 6000-16000). Its per-slot second difference in y is +1.5 to +4 per frame^2 (a7acc): the
  fall is slowing. That is emission downward or sideways with drag, not a constant push. Its x second difference is
  20-70 with no steady x speed, so its slots are partly reordered from frame to frame. Time scale 2 and TSC_PS4 make
  the last window differ (+7 to +10 instead of -13 to -21), but the means stay inside 1.5 times the baselines' spread.
  Not a verdict.
- Where 7158's vertices come from: the writes into its ring range are host memcpys called from spu.prx jobs. One
  of them is a job near spu.prx +0x48a30 that copies count x 0x70 or 2 x count x 16 bytes. Because the ring is
  shared, a trap armed at the draw names the next user of that memory, not this draw's producer. Not finished.

Steps 2 and 3 (the GPU solve's pooled output and compute timing) were not run. Step 1 shows that the particles do
not depend on the fluid grid, so a fault there could affect only the GPU gas, not the CPU particles. A6's a6p10 shows
that the first CPU access to those addresses in a frame is a write (spu.prx +0x115e5 / +0x1b4ce). That is scratch
reuse, not a CPU consumer of d3f1's results.

Remaining, ranked:
1. Find the producer of 7158 (and of the other particle keys) and its per-step terms. Trap the whole vertex ring
   (about 3 MB, LBPPC_TRAP_SITES=96) for one frame, or hook the job at spu.prx +0x48a30 and match the values it
   copies against the draw's slot-0 position. Then read where its velocity, gravity and drag come from (a constant, dt,
   a frame count, a random seed, or a sys param).
2. Decide what the testers see. If their "smoke low to the floor" is the GPU gas (the fluid sim), the force a = -0.125
   on y is a game constant (A6), and the place to look is the GPU solve and advection on Intel and AMD GPUs. Their
   bugs are on those GPUs and this PC is an NVIDIA 4090, so the wind may not show here at all. A tester A/B with
   LBPPC_FLUID_A=0 (or =0.125) would tell whether the gas is what they mean, without anyone viewing our dumps.
3. Steps 2/3 of the brief, for the gas only: d3f1's output against what f8ca/93470a9e read in the next frame, and
   compute-queue order against the CPU's scratch writes into the same pool.

## Results (A8, 2026-11-24, Radeon iGPU (BB_GPU_ID=1, AMD proprietary 23.40) vs RTX 4090, movie route a5w.plan; logs out/runs/a8*)

New diagnostic, off by default: **LBPPC_GAS_STATS=<hash prefixes, comma-separated>** (+ LBPPC_GAS_STATS_EVERY=n,
default 32; LBPPC_GAS_STATS_MAX=n). For every n-th dispatch of a listed compute program, each buffer slot is copied to
host memory after the dispatch in GPU order (guest memory is not touched) and one "Gas stats" line gives the
program's dispatch index, slot, float count, mean, mean abs, non-finite / denormal / zero counts, a hash of the GPU
copy, and the hash of guest memory at bind time where the GPU holds no newer data. Runs: a8r1/a8n1 (with the wind
grid, particle lines, every 32nd dispatch), a8r2/a8r3 and a8n2/a8n3 (every dispatch, indices 0-63). The Radeon runs
at 18-20 FPS against the 4090's 30 FPS cap, so in the same 126 s it reaches d3f1 dispatch 640 against about 1,400.

What the numbers show:
- **Dispatch indices line up between GPUs.** The n-th dispatch of each program is the same sim step on both: the four
  sims take turns in the same order, and the per-index means agree. Addresses do not line up (pooled memory).
- **Uploads are right.** For every CPU-written input (the 0x40000-byte grids b2-b8 of 93470a9e/f8ca5fa4, d3f1's input
  b1, the constants b0) the GPU copy's hash equals guest memory's hash at bind time, on both GPUs.
- **Exact hashes differ between any two runs, even on the same GPU.** The CPU-written inputs at dispatch 0 already
  differ between two 4090 runs (thread timing). An exact first-differing-program search is therefore not possible
  from live runs. It would need a replay with frozen inputs. The comparison below is statistical, against the spread
  between runs on the same GPU.
- **d3f1bde4 (the projection) does the same thing on both GPUs.** Mean abs of its output over its input, per axis
  (indices 0-63): 4090 0.8052/0.8829/0.9171 and 0.8020/0.8828/0.9173; Radeon 0.8040/0.8825/0.9165 and
  0.7940/0.8938/0.9167. Signed mean out = signed mean in on every dispatch, on both.
- **Signed means (the "wind" direction) agree within the spread between runs.** d3f1 output x/y/z signed mean, indices
  0-63: 4090 +3.31e-3/-4.21e-4/+7.1e-5 and +3.39e-3/-4.73e-4/+6.9e-5; Radeon +3.28e-3/-3.67e-4/+1.04e-4 and
  +3.20e-3/-4.40e-4/+7.3e-5 (mean abs about 1-2.5e-2). 8e534fb4's y grid: -0.1240/-0.1240 vs -0.1239/-0.1239. Over the
  whole movie (a8n1/a8r1, matched indices up to 640): x +3.4e-4 vs +2.9e-4, z -4.0e-5 vs -2.7e-5 (7 samples each:
  noise). Radeon's mean abs is 1-9% higher in a8n1/a8r1, but its CPU-written input is higher by the same factor, and
  a8n2 vs a8n3 on the 4090 alone differ by up to 8%.
- **Wind grid** (a8r1/a8n1): the same on both GPUs, y -0.1245/-0.1251 vs -0.1245/-0.1244 in the two set pairs.
- The written b9 slot of 93470a9e/f8ca5fa4 (0x8200-0x8800 bytes, in a heap region away from the grid pool) has about
  100-200 ordinary floats at its start and is otherwise mostly zero, with a few huge or non-finite words. The
  non-finite count changes from run to run on both GPUs (4090: 0 or 589; Radeon: 598 or 1162 at f8ca index 2). Its
  read-only b1 (0x40000 bytes, same region) is CPU-written, mostly zero and not float data. So the slots are larger
  than what the program writes, and the rest is stale memory. They are not evidence of a GPU difference.

**Verdict (step 1): on this PC's AMD iGPU, the GPU gas solve gives the same numbers as on the 4090, within the
spread between runs.** No compute program in the solve was found to behave differently, so steps 2-3 (narrowing, a
fix) did not apply. Launches: six, about 15 minutes.

What remains, ranked:
1. Intel only, or AMD discrete / other driver versions. Nothing can be checked on this PC; it needs a tester. Cheapest
   A/B, no dumps leaving their PC: LBPPC_FLUID_A=0 (removes the gas's constant downward force; A6/A7). If "low to the
   floor" goes away, the testers see the gas sim, working as the game sets it. If not, it is something else (particles
   or the gas draw passes).
2. The gas draw passes (680522e4, 6931948a, 7c15a902, f790) and their depth/volume sampling on those GPUs. The solve is
   the same, so what differs would be in how the gas is drawn. LBPPC_GAS_STATS covers only buffer slots; image and
   sampler paths in those passes are unchecked.
3. Frame rate. The sim takes one fixed step per frame (a = -15 x 0.0083333, A6). On a GPU running at 18-20 FPS the gas
   evolves at two thirds of the speed it does at 30 FPS in real time. That is slower, not a wind, and unlikely to be
   the report.
4. A replay of d3f1/93470a9e/f8ca5fa4 with frozen inputs (synthetic or capture-based) on both GPUs, for an exact
   per-program comparison. This is only worth doing if a tester A/B points at the solve.

## Loose ends seen on the way (not ranked)

- 0x3d2889 was called "an interpreter's instruction fetch". If game code fetches bytecode from the pages next
  to a GPU download target, late downloads can also overwrite live arena data. Zeros hide that; E5/E6 will show it.
- Download timing in general: the game treats a label as "the data is in memory". Any CPU reader of GPU output
  (this field, anything behind WaitGasClouds) depends on the download landing before the label is signalled.
