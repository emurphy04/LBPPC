# Troubleshooting and reading the log

## Reporting a problem

1. Play until the problem happens, then close the game.
2. In the launcher, click **Make a report**. It saves `out/reports/LBPPC-report-<date>.zip` and opens
   the folder.
3. Attach the zip to your report and say what you were doing, which level, and roughly when it went
   wrong.

The report holds the last game logs, `lbppc.ini`, `input.ini`, the launcher's settings and
`file_check.json` (the game file check's result: its codes and the names and sizes of any problem files), and no
game files.

The launcher keeps the last ten logs in `out/logs/` (`run-<date>-<time>.log`). The current one is
`out/last_run.log`.

Logs are safe to share as they are, report or not: personal details are left out while the log is
written. In their place you'll see labels, the same one every time for the same thing:

| Label | Stands for |
|---|---|
| `<me>` | your online name |
| `<player-1>`, `<player-2>`, ... | other players' names |
| `<ip-1>`, `<ip-2>`, ... | internet (IP) addresses: yours, other players', the server's |
| `<home>`, `<user>`, `<pc>` | your Windows user folder, user name and PC name |
| `<account>`, `<password>` | account numbers, and your password if it ever showed up |

Addresses on your own network (192.168..., 10...) stay: they say nothing about who you are. Logs
from before 0.1.1 are cleaned the first time the new launcher starts.

## The log, line by line

The first line says which LBPPC build ran on which PC:

```
System: LBPPC 0.0.1; Windows 11 (10.0.26200); AMD Ryzen 7 7800X3D 8-Core Processor, 8 threads; 31 GB RAM
GPU: NVIDIA GeForce RTX 4090, 24138 MiB VRAM, driver NVIDIA 617.14.0.0 (617.14), Vulkan 1.4.351
```

Every 5 seconds the game writes how it is running:

| Line | What it says |
|---|---|
| `Frame stats: 30.0 FPS, worst frame 37.8 ms` | The game's frame rate (it runs at 30; frame generation shows 60) and the longest frame. `shader/pipeline compiles` above 0 means new shaders were built, which can cause a short hitch the first time you see something. |
| `Frame pacing: median 33.33 ms ... p99 ...` | How even the frames are. `frames over 1.5x median` counts visible stutters. |
| `Latency: 23.9 ms from the game starting a frame to its present` | The delay between the game reading your controller and the picture being shown, and where it went. |
| `Input: 83 pad reads/s` | How often the controller is read. |
| `Memory: VRAM ...` | Graphics memory in use. |

For every frame longer than 40 ms there are two more lines:

```
Slow frame: 62.2 ms after the last one; ...; game 28.4, GPU thread 6.3, waiting to present 21.2, present 0.2 ms
Stall: 62.2 ms frame; GPU thread on CPU 15.6 ms, waited for the game 59.4, recorder 0.0, host copies 0.2, ...
```

`Slow frame` splits the frame into its stages:

- **game**: the game's own work. A large value with "waited for the game" in the `Stall` line means
  the game itself was busy (loading, or a heavy moment). Loading screens normally run slower.
- **GPU thread**: translating the game's graphics commands. Large values point at the port; the
  `Stall` lines below it say what that thread did: textures created (`image create`), uploads
  (`MB image uploads`), memory protection changes (`protect`) and waits for the graphics card
  (`GPU ticks`, with `longest GPU tick wait:` naming the code that waited).
- **waiting to present / present**: the frame waiting for its turn on screen. About 20 ms of
  waiting is normal with frame generation.

A single long frame when a level starts is normal: the level's textures are uploaded at once.

## Common messages

| Message | Meaning |
|---|---|
| `Game exited with 0xC0000005` | The game crashed (access violation). Please send a report. |
| `Game files: ... (FC-06)` and other `FC-` codes | The game file check's result: see [Game file check codes](#game-file-check-codes) below. The lines under it name each problem file with the size expected and found. |
| `Watchdog: N s passed; threads:` | A test run reached its time limit (`--timeout`), or the game hung. |
| `(STUBBED) called` | The game used a PS4 function the port does not implement yet. One-off lines are harmless; send a report if one repeats constantly. |
| `DLSS: ... missing` / `frame generation uses FSR 3.1` | The DLSS files are not installed; FSR 3.1 frame generation is used instead. |
| `Quit Game: not added (...)` | The pause menu's Quit Game couldn't be added to this copy of the game. Everything else works; close the window to quit. |
| `Online: refused a connection from <name>` | Someone who isn't your friend tried to join (see [join protection](online.md#join-protection)). |
| `Sync: DIFFERENCE 1 of 3` | Online, the two players' worlds didn't match at one check (every 2 seconds). The game carries on; `worlds match again` means it was only a moment. |
| `Sync: worlds still differ after 3 checks` | The worlds have really split, and the game says it diverged. Please send reports from **both** players, made right after it happens. |
| `Image sync in the last 30 s: ...` | Normal. The game wrote over memory that also holds pictures, and the pictures were updated to match, as on the PS4. |
| `Clear: target ... dropped (blended: check this one)` | Only appears with the image sync switched off for testing. If effects build up or leave trails, send a report. |
| `Clear warning: shader ...` | The same: only worth a look if something draws wrongly. |

Two graphics messages need no action in the normal case:

- `Window mode margins top = ..., bottom = ...` means the game set the margins for the PS4's
  windowed output mode. The port records them but always presents the picture full-screen, so this
  does not change the image. A negative margin is rejected and logged as invalid.
- `Coercing copy source layers ... and destination layers ... to minimum` means an image copy had
  different layer counts. A destination with more layers is normal when an image grows a layer at a
  time; only the source's layers are copied, and this is now logged at debug level. A warning means
  the source had more layers than the destination, so those extra source layers were dropped.

## Game file check codes

Set up, the launcher and every game start check the game's files against a list made from a complete, untouched
LittleBigPlanet 3 1.28 (US). Every result has a code, shown with it ("Can't play (FC-06): ..."), so a player can
quote it and support can answer in one line. **Copy details** in Set up copies the whole result (every code, file
and size, in English) for a help post; **Make a report** puts it in the zip as `file_check.json`.

Two depths:

- **Quick check** (a second or two, automatic): every file is there at the right size, the game's programs (eboot.bin,
  .prx) hold 1.28's code, and every file of 1 MiB or more (95% of the game's bytes) has its middle and last 64 KiB
  compared. It catches missing files, cut-short files, another version, an encrypted or modified program, and a
  copy that stopped partway on a drive that sets the file's size first (zeros at the end).
- **Check files** in Set up (about a minute): every byte. Run it when the quick check passes but the game crashes or
  draws wrongly: only it finds a few changed bytes in the middle of a large file (a failing drive, a mod).

Severity: **Can't play** (Set up stops; fix it first), **May crash** (Set up goes on; the game may misbehave),
**Warning** (Set up goes on; the game plays, something is missing), **Note** (nothing to do), **Not checked** (no
verdict).

| Code | Severity | The player sees | What it means / what to answer |
|---|---|---|---|
| FC-00 | OK | Your game copy is complete. / Your game copy is fine: every file matches LittleBigPlanet 3 1.28. | All good. If the game still crashes, it isn't the files: ask for a report. A plain-ELF or re-wrapped eboot.bin/.prx (another size, same code) passes. Extra files (DLC put into the game folder) are never counted. |
| FC-01 | Note | Some voice recordings in French ... are missing or different. | Some voice files in another language than English, not the whole language (that is FC-17). Only used when the game is played in that language; English plays instead. Nothing to do. |
| FC-02 | Can't play | The 1.28 update is missing from this copy. | Only the base game was chosen (no patch_001.farc). Choose the complete 1.28 update folder (about 1.3 GB, eboot.bin and patch_001.farc inside), not a delta or system-files-only update. |
| FC-03 | Can't play | The update in this copy is not version 1.28. | eboot.bin's code is another version's (most of its 64 KiB code blocks differ; the details say how many). Wrong update, or an older eboot.bin over the 1.28 one. Re-dump the 1.28 update. |
| FC-04 | Can't play | This copy is still encrypted, so it can't run on a PC. | eboot.bin/.prx still encrypted: a PlayStation Store .pkg extracted on a PC. It must be dumped from a PS4 (which decrypts it). |
| FC-05 | Can't play | The game's main program has been modified. | eboot.bin is 1.28's code with some places changed (patch, mod, backport, a tool that rebuilt the package). Changed copies crash at the start. Use an unmodified 1.28 eboot.bin. |
| FC-06 | Can't play | Your game copy is incomplete. Missing files: N. | Files the game needs aren't there: an interrupted copy or extraction, a full drive. Re-copy the game. (Many missing and nothing else: check it's the right folder.) |
| FC-07 | Can't play | Some game files are incomplete or don't belong to this game. | Files of the wrong size: cut short, from another version, or tiny stand-ins (a few hundred bytes in place of a large video: a copy with files removed to make it smaller, #150). The details give both sizes. Re-copy. |
| FC-08 | Can't play | Some game files are damaged. | Right size, wrong contents (the samples or, after Check files, the full hash differ; or a program that can't be read as one). An interrupted copy with zeros at the end, a failing drive, a mod. Re-copy; if it comes back, check the drive. |
| FC-09 | Can't play / May crash | This copy (may) mix(es) two regions: a US update with European game files. | The update's param.sfo names one edition and the game's own sku.txt the other (#140). Can't play when the region's own files (SPU plugins, maps) differ too; a warning when only sku.txt says so. Use game and update of the same region (CUSA00473 + its update, or CUSA00063 + its update). |
| FC-10 | Can't play | Your PC wouldn't let LBPPC read some game files. | Access denied, a file in use (antivirus scanning, another emulator), or blocked as a virus. Close other programs, check again; move the game out of protected folders (Program Files). |
| FC-11 | Can't play | Some game files can't be read because of a drive error. | Read errors (I/O, CRC), or the drive went away during the check. Copy the game to another drive. |
| FC-12 | May crash / Can't play | Some game files are stored only online in OneDrive. | OneDrive "online-only" files (not read by the check: that would download them). The game downloads them as it reads them (stutters; fails offline). Can't play when OneDrive couldn't fetch a file. Answer: right-click the folder, "Always keep on this device", or move it out of OneDrive. |
| FC-13 | Can't play | The game folder is too deep for Windows to open some files. | A path over 260 characters while Windows' long paths are off. Move the game to a short folder such as C:\Games\LBP3. |
| FC-14 | Can't play | Some file names differ from the game's in capital letters only. | Windows folder made case-sensitive (WSL). Copy the game into a normal folder. (On Linux such names are fine: the game finds them, and the check only logs them.) |
| FC-15 | Not checked | This edition of the game (CUSA...) can't be checked. | An edition with no reference list (only US CUSA00473 and European CUSA00063 are supported). Set up already refuses other editions. |
| FC-16 | Can't play | The game folder can't be reached. | The folder or drive disappeared (USB drive unplugged, folder renamed). Reconnect it or choose the folder again. |
| FC-17 | Warning | French voices are missing from your copy. | All (90% or more) of one language's voice files are missing: copies that report 2,109 missing files are exactly the French voices (FTP dumps often leave them out). The US copy has character voices in French (2,109 files) and Portuguese (1,916); other languages have one menu voice file each, and those stay FC-01. The game plays; in that language characters speak English instead (the voice fallback, `LBPPC_VOICE_FALLBACK`), and some lines may be silent. To get them, copy the game again from the player's own PS4 or disc. |
| FC-18 | Warning | French voices are missing from your copy, and your game is set to French. | FC-17 for the language the launcher starts the game in (its Language setting, or Windows' language on Automatic; run.py: `BB_LANGUAGE`). Only said when that language is known; same answer as FC-17. |
| FC-19 | Warning | French voices in your copy are placeholders. | The language's voice files are there with the right names, but 90% or more of them are not audio (`scripts/voice_audio.py`: an MP3 must be an ID3 tag and chained MPEG frames, a sound bank a consistent FSB4/FSB5 header and audio data). On a PS4 a language's voices are a downloadable language pack; a copy made without it has placeholders, and the game played gibberish in that language. Now that language falls back to the English voices (`quit_menu.py` counts placeholders as missing). Answer: install that language pack on their own PS4 and copy the game again. The check reads the start of each voice file (about 0.45 s more for a complete copy, every quick check). What the real placeholders hold has not been seen. |
| FC-20 | Warning | French voices in your copy are placeholders, and your game is set to French. | FC-19 for the language the game is set to (as FC-18). |
| FC-99 | Not checked | The game files couldn't be checked. | A fault in the checker itself (the error is shown). Ask for a report; it never stops Set up. |

What the check can't promise: the European edition's own files (its French and Portuguese voices, sku.txt, SPU
plugins, maps) are only checked for being there, since there is no list made from a European copy; and the quick
check reads two 64 KiB samples of each large file, so a change between them is only found by Check files.

## Game crash codes

When the game closes by itself, the launcher shows **The game closed unexpectedly** with the likely reason, read from
the last log (`scripts/crash_reasons.py`), and a code (GC-..) a player can quote. Its buttons: **Create report** (the
same zip as Make a report), **Copy details** (the code, the reason, how the game exited, the log line that showed it,
and the LBPPC and game versions, in English) and, when extra frames or frame generation are on, **Start once with safe
settings** (one start at 30 FPS with frame generation off, run.py `LBPPC_SAFE_START=1`; the saved settings stay as they
are, unless the player changes another setting in the in-game menu during that start: the menu then saves frame
generation off with it).

It is not shown for a normal quit (Quit Game, the window's close button: the game ends with 0), after Stop in the
launcher, for a crash while the game was closing after Quit Game or the close button, or for exits from outside the
game: 0xC000013A (Ctrl+C or the console closed), 0x40010004 (Windows or a debugger ended it), 0x00000001 with nothing in
the log (Task Manager's End task), and on Linux SIGTERM, SIGKILL, SIGINT and SIGHUP. Only the last session after an
in-game "Apply and restart" is read.

The first cause in this order that the log shows is the one given:

| Code | The player sees | What the log shows / what to answer |
|---|---|---|
| GC-01 | The graphics card stopped responding, and its driver reset it. | `STOP: Vulkan device lost`, `GPUFAULT: device lost` or `GPU: device lost` (exit 0x18; `gpu_fault_report.txt` beside the log). Driver update, restart; lower Resolution. Ask for a report if it repeats on a current driver. |
| GC-02 | The graphics card ran out of memory. | `... with error ErrorOutOfDeviceMemory`, `vk::Result=ErrorOutOfDeviceMemory` or `GPU: video memory full: no memory/room ...` (exit 0x17). A lower Resolution or upscaler preset, other GPU programs closed. "video memory full: ... freed" alone is the port making room, not a cause. |
| GC-03 | Your PC ran out of memory. | `Runtime: cannot commit N MiB more guest memory` / `cannot create N MiB of guest memory` (page file), `Out of memory`, `ErrorOutOfHostMemory`, or exit 0xC0000017 / 0xC000012D. Close other programs; let Windows manage the page file. |
| GC-04 | This processor can't run the game. | `STOP: unsupported CPU` (exit 0x18): no AVX, POPCNT or SSE4.2. Intel Core 4th generation or newer, or AMD Ryzen. |
| GC-05 | A file the game needs is too old or missing, most often the graphics driver. | Exit 0xC0000139 (entry point not found) or 0xC0000135 (DLL not found). Driver update and restart; if it stays, LBPPC's own files may be incomplete (unzip the whole release again). |
| GC-06 | This copy of the game isn't version 1.28. | `eboot.bin isn't LittleBigPlanet 3 version 1.28` (exit 3). Set up with the 1.28 update folder. |
| GC-07 | Some of the game's files are missing or damaged (FC-..). | The log's `Game files:` line has a can't-play or may-crash FC code (FC-02 to FC-16; see the file check codes above). Check files in Set up; re-copy from their own PS4 or disc. |
| GC-08 | The game couldn't set itself up in memory as it started. | `LBPPC: stopped at start: no memory for the game's patches` (exit 6). Start again; restart the PC if it repeats. |
| GC-09 | The game crashed inside the graphics driver (nvoglv64). | `Fault: ... at <driver>.dll+0x...` (NVIDIA nvoglv64/nvgpucomp64, AMD amdvlk64/amdxc64, Intel igvk64/igc64, or a Linux driver library). Driver update; a report if it repeats. |
| GC-10 | The game crashed inside another program's overlay (RTSSHooks64). | `Fault: ... at <overlay>.dll`, or on Linux `Host fault (signal N) in .../<overlay>.so` (MangoHud, vkBasalt, OBS's Vulkan capture; RivaTuner, Steam, Discord, OBS, Overwolf, MSI Afterburner, NVIDIA's camera, ReShade). Turn that overlay off for LBPPC. |
| GC-11 | The game froze before it closed. | `CP watchdog: a wait has lasted N s` with no `the wait reported ended` after it: the GPU command processor waited for something that never came. Ask for the report: the watchdog's lines say which wait. |
| GC-12 | The game's graphics hit an error they couldn't recover from. | `STOP: GPU library assertion failed` (exit 0x17) with none of the causes above. The `<Critical>` line above it says which; driver update, then a report. |
| GC-13 | The game used a PS4 feature LBPPC doesn't support yet. | `STOP: first unsupported PS4 import` (exit 0x14). Always a report: the line names the function. |
| GC-14 | The game crashed. | `Fault: ...` in the game or the port (exit 3; the registers and stack follow; `non-canonical pointer` under it is the kind in tickets #122/#137), or exit 0xC0000005, 0xC00000FD, 0xC0000374, 0xC0000409 or 0xC000001D. On Linux: `Guest fault (signal N) ...`, `Host fault (signal N) in <library>...` or `Fault (signal N) ...`, exit 0x8B (SIGSEGV), 0x87, 0x84, 0x86 or 0x88 (128 + the signal). A report with the level and what they were doing. |
| GC-99 | The log doesn't show a known cause. | None of the above. Copy details quotes the last `Fault:`/`STOP:`/`ERROR:`/`GPUFAULT:` line if there is one. Ask for a report. |

## Debug page switches

The launcher's Debug page has diagnostics that add to the log. Only switch one on when asked to: they make logs
larger.

| Switch | Adds |
|---|---|
| Frame log (on) | The 5-second lines above. |
| Slow-frame profiler | `Profile:` and `Threads:` lines: where the game waited in each slow frame, CPU per thread. |
| Player positions | Every player's position and buttons at every step, and online the game's network messages (`Net:` lines). Large. |
| Skip GPU readbacks (on) | Not a log: faster busy levels. Turn it off if something flickers or draws wrongly. |
| Optimization switches | Reads `user/toggles.txt` while the game runs; each bit turns an optimization off. |
| Friends menu log | `Friends (menu):` lines while online: what the game's Friends page holds. |

## Tracing file access

To see which files the game opens or checks, and where they are on this PC, start the game with
`LBPPC_FILE_TRACE` set. The launcher passes the environment through, so on Linux:

```
LBPPC_FILE_TRACE=1 ./LBPPC-*.AppImage
```

| Value | Adds |
|---|---|
| `1` or `paths` | A `Runtime: file trace:` line for every open, stat and access check. |
| `reads` or `all` | The same, plus every read and pread with its offset, size and result. |
| unset or `0` | Nothing. |

Each line shows the PS4 path the game used, the file on this PC, and the folder holding it:

```
Runtime: file trace: open /app0/data/.../base_001.farc -> /home/me/Games/LBPPC/base_001.farc [game folder /home/me/Games/LBPPC]
Runtime: file trace: open /app0/craftworld.ini -> /home/me/Games/LBPPC/craftworld.ini [game folder /home/me/Games/LBPPC] (No such file or directory)
Runtime: file trace: read /app0/data/.../base_001.farc -> /home/me/Games/LBPPC/base_001.farc offset 4096 size 65536 -> 65536
```

`[update folder ...]` means the file came from the update folder instead of the game's folder.
`reads` makes the log large quickly, so use it for short runs.

Game files are matched ignoring case when the exact spelling is missing, because the PS4 mounts are
case-insensitive and a dump may not preserve the spelling (LBP3 asks for `Chunk1_001.farc` while an
extracted copy is `chunk1_001.farc`). The trace then shows the match with a `(case differs)` note:

```
Runtime: file trace: /app0/Chunk1_001.farc matched /home/me/Games/LBP3/chunk1_001.farc (case differs)
Runtime: file trace: open /app0/Chunk1_001.farc -> /home/me/Games/LBP3/chunk1_001.farc [game folder /home/me/Games/LBP3]
```

Save files and other writable paths still use their exact names.

## Tips

- **Quitting:** the pause menu has **Quit Game**; press it twice. It waits for a save in progress to finish.
- **Display: Borderless.** In windowed mode at your screen's own size, Windows shrinks the window
  slightly and the picture is scaled down.
- **Tilting Sackboy's head with a DualShock 4 or DualSense:** tilt the controller, as on the PS4; the Controls page's
  Tilt rows are for keys and pads without motion sensors. If tilting does nothing, Steam Input is hiding the
  controller's sensors: turn Steam Input off for it (or close Steam) and start the game again.
- **The first time you see something new** the game may hitch briefly while its shaders are built;
  the next time they come from the cache.
- **Fire looks too strong, too weak or too fast:** open the in-game menu (Insert, or L3 + R3 on a controller), page
  **Display**, section **Fire and wind**. The sliders apply at once; **LBPPC's fire** brings the defaults back.
