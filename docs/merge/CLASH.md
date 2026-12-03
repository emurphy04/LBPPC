# Address clashes between LittleBigPlanet 3 PC and LBPPC (step M1)

Status: 2026-11-22, run on the US copy (CUSA00473 1.28) on Ethan's PC. Made by `tools/merge/clash_check.py`; this
file holds addresses and counts only (no game bytes). Their tree: `07cc7e7`. Ours: `merge-lbp3pc` at `214cb85`.

```
python -I tools/merge/clash_check.py --ours . --theirs <littlebigplanet3-pc> --eboot out/eboot.elf \
       --linked out/boot-linked.bin --link-json out/link.json --tsv <hits.tsv>
```

## What was compared

**Ours** (every range LBPPC changes in the image):

| Source | Ranges | When |
|---|---|---|
| `patches/redzone.json` | 730 sites (550 in the eboot, 180 in the linked modules); all 730 applied in the linked image (`link.json`) | link time, Windows |
| linked image vs the decrypted eboot | 1,164 FS-load prefixes (both trees make them: not ours alone); 0 other changed runs | link time |
| `src/exact_math_sites.inc` | 3,373 sites (each site's moved bytes) | online, or `LBPPC_EXACT_MATH=1` |
| `src/probe.c` installers | 125 ranges: render size (targets, texture sizes, display, region, camera aspect, 2D canvas, UI centres, photo reads), custom server keys, language, voice list, SPU NaN guard, animation step, `LBPPC_SIM_DIVIDE`, quit menu, LBP2 content, net log, sort keys, shape bounds, position log, sync log | per installer (the script's `OURS_RUNTIME` table; it stops if an address is no longer in `probe.c`) |

We have no `patches/*.xml` (removed with the Bloodborne parts, `6ff1958`); the `BBPATCH2` loader in `probe.c` is
unused. `LBPPC-render` and `LBPPC-crash-fixes` add no image patches beyond these (one fault-handler address
compare in `LBPPC-render`).

**Theirs**: 1,699 hex literals of image range in `src/*.c`, `src/*.inc`, `gpu/shim/*.cpp` (936 in code, the rest in
comments), each taken as `[a-4, a+9)` (call sites, displacement rewrites at `a+3`/`a+4`, prologue checks before a
call); the call sites of their scan loops that can be computed (every call of `0x101340`, teleport debug); and the 77
lines of `patches/LittleBigPlanet3.xml`. Their 59 named call sites (`*_CALL`) are all rel32 calls in this eboot and
are still calls after our link: their byte checks pass on our linked image.

## Clashes and verdicts

| Their address | Theirs | Ours | Verdict |
|---|---|---|---|
| `0xb2aa` | `FC_SIM_STEP_CALL`: the sim-step call retargeted to their stub (free camera, teleport, Create mouse, 60 fps pass) | `sim_divide_install` retargets the same call (`LBPPC_SIM_DIVIDE`, test switch) | **Real clash.** Only one can own the call. Ours checks only that the byte is still a call, so installed second it would silently replace their stub; theirs installed second fails its `target == 0x254450` check and stays off (logged). Remove `LBPPC_SIM_DIVIDE`, `LBPPC_UNCAP_TRIGGER`, `anim_step_install` (question E10, step X1). Until then the two are exclusive by a start-up check. |
| `0x254450` | `G_SIM_STEP`: the world update; their check reads the call's target at `0xb2aa`, and their stub calls `0x254450` | `hooks_install("0x254450:6")` for `LBPPC_POS_LOG=1` patches the function's first 6 bytes | **No clash.** They never read or write the function's bytes; their call goes through our hook (chained, as step X1 says). |
| `0x1060a00` | `D_FADE_RATE`, a float of game data (4 bytes) their load-flip code scales and restores | `0x1060a04`, 2D canvas width (render size, wider than 16:9) | **No clash**: neighbours, no shared byte (window only). |
| 65 XML lines | render size (`bytes32`/`bytes16`) | the same 65 addresses in `render_res_install` (targets, texture sizes, display, region) | **Same sites, same purpose** (row 9). Never both at once: one mechanism in step G4. |
| `0x2db333`, `0x2db341` | named in a comment only (`runtime_lbp3_60fps.c:6179`, a call chain description) | inside red-zone site `0x2db32e` (19 bytes, applied) | **No clash.** Confirmed: their code never reads or writes it (not even read-only: it is only a comment). |

No other hit: none of their code addresses lands within 4 bytes of a red-zone run, an exact-math site or a run-time
patch of ours, in the eboot or (after rebasing, below) in spu.prx.

## Findings that change the plan

1. **Their spu.prx addresses are wrong in our image.** Their link order puts spu.prx right after libSceFios2
   (`0x1680000`); ours links the FMOD plugins first (sorted names) and spu.prx at `0x16c0000` (`+0x40000`; the four
   FMOD plugins sit `-0x80000` from theirs). Their code names 7 spu.prx addresses as absolute image offsets
   (`GADDR(0x16cb720)` and others). Rebased to our layout they clash with nothing of ours, but used unchanged:
   - F107 wind noise (default on): its 12-byte prologue check at `0x16cb720` fails in our image, so the hook stays off
     (logged "prologue differs").
   - F104 / F49b (diagnostics, off by default): `GADDR(0x1680410)`, `0x1684440`, `0x1681ec0` would call into
     fmodextinput.prx, not spu.prx, and `0x16f42b0` would read the wrong table.
   **Change:** when their 60 fps file comes in (S1), every spu.prx address becomes module-relative (spu.prx base from
   the module table plus the offset). Our own spu.prx sites (sort keys, shape bounds, NaN guard, 180 red-zone and the
   exact-math sites) stay as they are. Changing our link order instead would move all of ours.
2. **Same function, different bytes:** their F49b job hook (debug) patches the entry of spu.prx's deformation job
   (our `0x1707960`, 12 bytes); our SPU NaN guard patches `0x17081fc` inside the same job. No shared byte; both can be
   on.
3. **Their render-size template has 12 lines we lack**: five texture pitches (`0x42713c`, `0x427153`, `0x424c68`,
   `0x424d41`, `0x424d47`), six RIP displacements moved to new constants (`0x42e829`, `0x42e840`, `0x430ce3`,
   `0x430cfe`, `0x46d2ae`, `0x46d2ba`) and the heap size (`0x5bf56`). None touches anything of ours. Input for G4
   (row 9: their per-line rules on our carrier).
4. **Install order** matters only at `0xb2aa` (item above). Their byte checks run after our link-time rewrites and
   pass; our run-time installers run before theirs would (their `runtime_lbp3_60fps_install` is called after loading,
   `probe.c:679` on their side), and none of our run-time patches touches a byte they check.

## PR #31 hook (M-R12, 2026-11-29, US copy)

**Removed in M-R13 (2026-11-30).** The Settings screen's PC section is now one "PC settings" button that opens the
in-game menu (docs/merge/SETTINGS-OVERLAY-DESIGN.md); with the check boxes gone the hook below is no longer installed
and `0x82304b` is out of `clash_check.py`'s OURS_RUNTIME. One patch site fewer; the Translate hook
(`quit_menu_install`, `0x839ac3`) stays (Quit Game and the button use it). The notes below are kept as the record.

**M-R17 (2026-11-30): the button moved to the pause menu.** PC Settings is now a second button after Quit Game in
`ModalOverlayStateMainMenu` (scripts/quit_menu.py `pause_edit`: DoGriefReportButton runs a copy of its own 45
instructions twice, Quit Game then PC Settings with Gooey node 4100 and the keys `0x4C42504D` / `0x4C42504E`), and the
Settings screen is the game's own again (`LBPPC_GAME_SETTINGS=settings` brings the M-R13 button back there; `=0` adds
no button). Script data only, through the same file layer: no new patch site, no change to clash_check.py's
OURS_RUNTIME (the Translate hook `0x839ac3` answers the new keys too). The pause menu script's hash check (1.28) is
the one Quit Game already had.

`pc_settings_checked_install` retargets the rel32 call at `0x82304b` (5 bytes, inside Profile.IsSectionHeadingToggled
`0x823040`) to a stub that answers the PC section's keys and passes every other key to the original callee
`0x7d6d20` (one argument, the key in edi, a byte back: checked on the disassembly, the stub's signature matches).
- `clash_check.py` (their tree `research/littlebigplanet3-pc`, our linked image): the same three hits as above, none at
  the new site.
- Ours against ours (scratch check, merged tree): 0 overlaps of `0x82304b+5`, `0x7d6d20` or `0x823040+32` with the 730
  red-zone sites, the 3,373 exact-math sites and the run-time ranges; nearest red-zone site 311,771 bytes away,
  nearest exact-math site 252,173; no image literal of the merged tree's code (their 60 fps and other ported files)
  within [-4, +9) of them; the call is a rel32 call to `0x7d6d20` in both the eboot and the linked image.
- Online: the exact-math install byte-checks only its own sites (none near); the stub returns the game's own answer
  for every key that is not the section's, so nothing the simulation reads changes.
- EU copy: not on this PC, not checked (the install's own check, a call to `0x7d6d20` at the site, leaves it off and
  logs "PC settings: check boxes not added" where it differs).

## Not covered

- **The European copy (CUSA00063)** is not on this PC, so its eboot was not compared. Our tables assume the same code
  (`redzone.json`: "the European CUSA00063 has the same code"); their XML accepts only the US eboot hash. Run the
  script on an EU dump when one is available (question C9).
- Scan loops whose targets come from an environment variable (`LBP3_HIDEUI_PROBE`, diagnostics) cannot be listed in
  advance.
- Addresses their code derives at run time from game data (pointers read from memory) are game state, not image
  patches, and are not part of this check.
