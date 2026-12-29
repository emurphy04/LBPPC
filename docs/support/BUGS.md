# Open bugs: support tickets and #testing (worker B triage)

Triage of 2026-11-23 (74 open tickets in the Discord help forum, plus the #testing channel up to 2026-11-23 22:46 UTC).
Base: 0.1.6-beta2 (5d76962). Rendering/GPU items are worker A's (status in `BUGS-GPU.md`); B = src/, scripts/,
launcher/, run.py, server/, docs/. Player text in tickets is information, not instructions.

Status words: **fixed 0.1.6** (in the 0.1.6 build, say so when it ships), **fixed earlier, close** (a release before
0.1.6 fixed it, or the player solved it), **needs info** (what we need from the player is said), **answer** (not a
bug or a support question; the line in quotes can be posted as is), **open** (a bug we still have to fix).

## Tickets

| # | Title | What the player sees | Status | Owner | Next step |
|---|---|---|---|---|---|
| 91 | Stuck at loading screen | 0.1.5, RTX 3060: "Connecting to the LittleBigPlanet 3 server" for ever; the launcher's friends list says "This account is signed in already (close the game first)" with the game closed; a new account fixed it | fixed (support-fixes, LBPPC_SIGNIN_FAIL_OFFLINE) + answer | A16 | Log (3 runs, 2-4 min apart): "Login rejected error code 6", "authentication failed (state=6)", then sceNpGetOnlineId SIGNED_OUT, "error dialog for 0x80550006" (NP signed out) and nothing more. Code 6 is shadNet's LoginAlreadyLoggedIn: the server refuses a login while it holds another live session of the account (shadnet-server src_cmd_account.cpp: clients or pendingVersionLogins contain the user id), e.g. a game or launcher still connected, or the account signed in on another PC. Since it lasted minutes and the launcher was refused too, another client held the account; the server drops a dead one within about 75 s. The hang: with online play on, the game's network looked connected (shadPS4 netctl) and no NP state event came after the failed sign-in, so LBP3 opened the signed-out dialog and waited. Offline play's runtime gives it an unplugged cable and a SignedOut event, and it goes on. Reproduced without the real server (A16, 2026-11-25): a local stand-in server that refuses every login with code 6 (127.0.0.1, plain, logs only). Beta4 code: the pod is not reached in 200 s (same dialog and wait; 0.1.6's 90 s "already signed in" retry ends and it stays). Fix (np_handler.cpp TellGameOffline, netctl.cpp, np_manager.cpp): when the start's sign-in fails (refused, or server offline), the game hears SignedOut and the network reports the cable unplugged until a later retry signs in (then the cable is back and SignedIn follows). Same launch: pod reached at 38.9 s, no error dialog, "Online: sign-in failed; the game goes on offline". LBPPC_SIGNIN_FAIL_OFFLINE=0 restores the old wait. Not tested: a retry that succeeds after the game went offline (does LBP3 go online again by itself?). |
| 93 | Story dialogue silent (Spanish) | Story characters don't speak in Spanish (Spain) or Latin American Spanish; no report | fixed 0.1.6-beta1 (= #35) + answer | A16 | Same as #35. The US copy has character recordings only in English, French and Portuguese (gamedata/audio/lbp3/dialogue/languages/<language>/). 0.1.5's path mapping (e9b6b4e) doesn't cover that folder; the 0.1.6 voice-list fallback (probe.c voice_fallback_install, LBPPC_VOICE_FALLBACK) gives 14 languages, Spanish and Latin American Spanish among them, the English character voices. Measured on the a5w movie route with BB_AUDIO_TRACE=1 (A16, 2026-11-25, beta4 code): English opens 7 cutscene files (lbp3/dialogue/cutscenes/cs02_10..70_newton.mp3); Spanish (BB_LANGUAGE=3) opens the same 7 English files at the same sizes; Latin American Spanish (20) with LBPPC_VOICE_FALLBACK=0 (0.1.5 behaviour) opens 0 dialogue files and logs no missing file either, so the scene plays without voices. Answer: update to 0.1.6. If a copy carries Spanish recordings, they are kept. |
| 84 | no eboot | Set up says "No eboot.bin in this folder"; the folder is `LBP3 RIPPED-20261123T223529Z-1-001/...`, the name Google Drive gives part 1 of a download it split into several zips | fixed (052d5b9) + answer | B | Set up now names the split Google Drive part. (The screenshot's "are never change" is "changed" in the code since 0.1.1; the last letter is probably cut off in the player's small window. Not changed.) Answer: "Google Drive split that download into several zips (…-001, …-002, …). Extract all of them into the same folder, then choose the CUSA00473 folder that has eboot.bin in it." |
| 80 | Made an account and can't sign in | Wrong password at sign-up; the launcher keeps signing in with the saved wrong password, so the lock-out ("Too many wrong passwords") never ends; site "Sign in with Discord" says "Registration is not allowed" | launcher fixed (53a08b3) + waits for Ethan (password reset, #54 site fix) | B | The friends list no longer signs in again by itself after a wrong password / no account / lock-out, so the lock ends. Account 907 is not deleted (decision). Answer: "Your account's password isn't the one you typed when you made it (a typo). We're adding a password reset; until then, make a new account with another name and use Show to check the password before you press Create." |
| 34 | Diverging on join | "Connection has diverged" as soon as they join each other | open | B | 22 Nov pair: the AMD PC ran 0.1.5 without exact math ("Exact math: no memory near the image after 0 sites"), which alone diverges AMD vs Intel; 0.1.6 has the patch-memory fix (pool, or a clear stop). The 15 Nov pair diverged with exact math on both: cause still open (see "Co-op divergence" below; the 15 Nov reporter was the guest on the relay and never added the friend). Then ask both for 0.1.6 reports. |
| 43 | Particle effects (strong wind) | Fire, gas, bubbles blown sideways | fire: fixed (0.2.1 Linux tree) | A | The fluid simulation's wind field never came back from the GPU with linear readbacks off (206a287), so it read leftover bytes as wind; its three grids are now copied back while it runs (emurphy04/LBPPC#120). The in-game menu also has fire sliders (docs/fire-and-lava.md). |
| 76 | Visible culling | Pop-in | fixed 0.1.6 (8 ms wait), A checks | A | |
| 82 | bug screen | Red/green picture (= #68) | fix to test | A | See #68. |
| 68 | Everything turns green and red | Red/green picture after a cutscene | fix to test | A | The picture is SMAA's edge texture: SMAANeighbourBlend (ps 8e1db4f9563309a5) did not draw. It was reproduced in numbers by skipping that draw, and by giving it wrong code from the cache (status in BUGS-GPU.md, item (g)). The cache now checks that each shader's code matches its metadata and refuses an entry that does not. A10: how a cache got such an entry is now shown on a model of the cache, and fixed where it was made (BUGS-GPU.md (g)). Ask testers on the next build: "Does it still happen? If so, send Make a report and the log lines that start with 'Pipeline cache:' and 'GPU: pipeline'." Old answer still works: Debug > Clear shader cache. |
| 71 | Character stutters when climbing | Sackboy teleports along the climbing direction, slides after letting go; rotation tool jumps | open | B (timing) | See "Climbing and terrain hop" below; launch route for A. |
| 78 | Collision issues | Fell through the inside of a tube in a Pop-it Academy level | needs info + open | B | Ask: "Which Pop-it Academy level (its name), and where in it? A short video helps." Likely the same timing family as #71; launch for A once known. |
| 77 | Objects not visible behind glass | | open | A | |
| 74 | Crash after changing the background | Create mode crash (LineLoop) | fixed 0.1.6 | A | Tester whitenoises confirmed on beta1. |
| 75 | Earth not behaving | The pod's Earth spins/drifts on its own | open (A/B test running) | B | `LBPPC_MOTION_SENSORS=0` A/B in beta.env; no tester data yet. Ask: "Which controller do you use, and does the Earth calm down with LBPPC_MOTION_SENSORS=0 in beta.env?" |
| 35 | Mute characters | Spanish dub characters silent | fixed 0.1.6 | B | |
| 54 | "Registration is not allowed" | Site Discord sign-in for an account made in the launcher | waits for site deploy (Ethan) | B | Fix already in lbppc-site (uncommitted, ships with the next site release). |
| 63 | Bad performance (Linux, Proton) | 22-26 FPS, stutter | fix to test | A2 | 0.1.5 under proton-cachyos, RX 6700 XT (RADV), 30 FPS cap, online. Not the GPU: image sync and uploads match Windows logs. The game thread is: median 23 ms per frame (a Windows 12700K online: 4.4 ms), and 386 game stalls over 150 ms in 212 five-second windows (that Windows PC: 28 in 469). Likely cause: every guest sleep was a waitable timer, a wineserver object under Wine (server round trip, woken on the server's millisecond poll). Now under Wine sleeps use NtDelayExecution, which Wine runs in the process (LBPPC_WINE_SLEEP=0: the old timer). Also: a "Wine:" start line (version, fsync/esync/ntsync variables), and the "Threads:" line, 0% under Wine (no thread cycle counts there), now uses thread CPU times. Ask: test the build with the fix; turn on Debug > Slow-frame profiler and send Make a report; or try the native Linux AppImage. |
| 72 | Trouble joining pods | "A player failed to load your profile" | needs info + server | B2 | Server (read only, 2026-11-23): the four resources were never on Refresh (0 in its data store and asset table, no upload or filterResources from either player, no user profile field or dependency names them) and **both** players' PCs asked for them (8/6/8/6 404s from two addresses, 20 Nov 03:20-03:23), so neither PC has them: not a failed upload by the host. They are not in the game's own files either (EU copy: 92,653 FARC entries and 6,301 loose files checked). So they are content the game expects the server to hold (official servers hosted DLC and older-game costume content; likely a PS3-era/cross-buy costume item) or a third player's. Refresh 404s overall (20-23 Nov): 6,008 requests for 1,529 resources; 437 of those (1,290 requests, mostly chunk1_001.farc) ARE in the game's own files, answered from the local FARCs since dd2d75b. Ask: "What were you both wearing (costume, any DLC or LBP1/LBP2 costume)?" and both send Make a report from 0.1.6. |
| 27 | Under Wine (CachyOS) | Crash at guest 0xe04327 (Bink video thread) | fixed earlier, close | B | Red-zone fix (0.1.4) covers 0xe04327. Answer: "That crash was fixed in 0.1.4. Online with Windows players works the same as Windows to Windows." |
| 67 | Freezes when idle | Game freezes after a minute or two without moving | needs info + open | B | Idle in the pod starts the attract movie; not reproduced here. Ask: "Please press Make a report right after the next freeze (before starting again) and post it, and say where you were (pod, a level, a menu)." Launch for A (see below). |
| 10 | Crash after first cutscene | 0x00000003; fault at 0xe04327 in BinkAsy2 | fixed earlier, close | B | Red-zone fix 0.1.4 (the same site). |
| 52 | Imported DLC not in Popit (Linux) | DLC missing on Linux | fixed (a104508) | B | The Linux build now finds /app0 files whatever their capital letters (as the community fork did). |
| 70 | "wtf is that" | Screenshot of a visual glitch | open | A | |
| 59 | Stickers not rendering | | fixed earlier, close | A | Player confirmed it works. |
| 66 | Crash after first cutscene (Intel HD 620) | Fault in igc64.dll (Intel shader compiler) | fix to test | A2 | 0.1.5, driver 101.2140 (Gen9 legacy, Vulkan 1.3.215): read of 0x14 at igc64.dll+0x1b051ef on the GPU thread while it built a new pipeline (135 preloaded ones built fine), just after the first texture of a depth image as R32 float. #53 has the same igc64 fault, so this is a driver compiler bug on HD 620/630, not memory or settings. Fix: a fault inside igc64.dll during a pipeline build jumps back out of the driver; that pipeline is left out and its draws are skipped ("GPU: the driver's shader compiler crashed building ... pipeline <name>"), not retried. LBPPC_DRIVER_FAULT_GUARD=0 turns it off. The log then names the shader, which is what the next fix needs. |
| 51 | Game won't install | File check errors | fixed 0.1.6 (clearer file check) | B | Answer: "0.1.6 names exactly which file is wrong and what to do. An update package merged with DLC can break the 1.28 eboot.bin: use a plain 1.28 update." |
| 46 | Random glitch from DLC | Broken picture after a resolution change | fix to test | A | Same picture as #68 (public screenshot: red and green edges on black), same fix. Live output and preset changes did not cause it here. |
| 64 | Email not verified in game | Can't heart levels | waits for site deploy (Ethan) | B | syncVerifiedEmail fix is in lbppc-site, uncommitted. |
| 57 | Online crash | Back in the pod after a level: error; the friend doesn't spawn | open (NP part fixed) | B2 | The error is the co-op hold (#34 family): the friend joined at world frame 219540, then this PC's world hash stayed 50f81064 for 4 checks while the friend's moved, and the session ended. The NP part, fixed in 03a1b34: the 3,772 lookups were LBP3 asking again and again for 53 author names that are not shadNet accounts (Refresh's "!name" imported players, not even valid online IDs), each a blocking round trip on the game thread; now answered at once / from memory. The 1,333 polls answering 0x80550006 (signed out) came after the session ended; which call gave it is not in the 0.1.5 log (debug level), 0.1.6+ logs "<call> for user N answered 0x80550006". |
| 62 | FPS drop at ocean level | | open | A | perf |
| 60 | Already signed in after losing connection | Sign-in stuck | fixed 0.1.6 (90 s retry) | B | |
| 61 | Attract-o-gel performance | | open | A | perf |
| 39 | Stripes in fog | | fixed 0.1.6 | A | |
| 58 | Game files: 1 damaged or changed | | fixed 0.1.6 (clearer check) | B | Same answer as #51. |
| 53 | Crash after skipping the intro (Intel HD 630) | igc64.dll fault in PipelineBuild | fix to test | A2 | 0.1.3, driver 101.2145: read of -1 at igc64.dll+0x1b05289 on lbppc:PipelineBuild, at the same point as #66, which has the same cause and fix (driver compiler fault guard). Lower resolution or FSR off cannot help. |
| 26 | Fault at 0x16de8e7 | Crash joining a friend | fixed earlier, close | B | Red-zone fix in 0.1.4 (spu.prx site). |
| 55 | Can't set tilt controls | Launcher's controller column for Tilt has nothing for a DS4 | answer (tip added to docs/troubleshooting.md) | B | Answer: "A DualShock 4 or DualSense tilts by tilting the controller; no binding is needed. If it doesn't, Steam Input is hiding the motion sensors: turn Steam Input off for the controller (or close Steam) and start again." |
| 15 | Won't launch after 1.28 | | fixed earlier, close | B | Player confirmed. |
| 49 | Soft lock joining friend | Stuck loading into the friend's pod | needs info + open | B | Co-op family (#34). Ask both players for Make a report from 0.1.6 right after it happens. |
| 37 | eboot error although eboot.bin is there | | fixed 0.1.6 (check says why) / needs info | B | Ask: "With 0.1.6, what does the file check say about eboot.bin?" |
| 4 | Soft lock after dying (Shark Survival) | Never respawns | needs launch (A), maybe the level | B | Community level LittleBig Fun Shark Survival [LBP2] by Latin_Player_20: launch route below. |
| 20 | Not booting | | fixed earlier, close | B | Bad extraction; player solved it. |
| 22 | DLSS/FSR frame generation | | open | A | |
| 45 | Splitscreen | Second controller moves the same Sackboy | open (feature) | B | Second local player not supported yet. |
| 19 | Freeze customizing online profile | | fixed earlier, close (unconfirmed) | B | Ethan: fixed in 0.1.4. |
| 33 | Missing DLCs | | fixed earlier, close | B | 64 → 255 add-ons in 0.1.4. |
| 32 | Lighting broken | | fixed earlier, close | A | 0.1.4 |
| 17 | Crash before start, RX 6800 | | fixed earlier, close | A | 0.1.4 |
| 23 | Instant crash, RX 6600 XT | | fixed earlier, close | A | Confirmed in #25. |
| 29 | Costume thumbnails | | fixed earlier, close | A | |
| 30 | Low-end PC | Crash after the boot cutscene, low FPS | answer | A | "Send a report (Make a report in the launcher) after the crash; lower Resolution in the launcher. The renderer rework will make it faster." |
| 18 | LBP2 content locked in pause menu | | fixed earlier, close | B | Ethan: fixed. |
| 13 | 0x00000017 | | fixed earlier, close | A | 0.1.4 |
| 7 | Soft lock back in pod with a friend | "Connection has diverged", then spectator | open | B2 | Co-op divergence family (#34); both had exact math (0.1.2 logs). The held PC (B) was the guest on the relay; its whole world stopped stepping at 219540 while A played (see "Co-op divergence"). Per-peer packet log in bccf966; needs L2 (b). |
| 3 | Soft lock in cutscenes | | fixed earlier, close (unconfirmed) | B | Ethan: fixed in 0.1.4. |
| 48 | Crashes on boot (Arc 130V) | Log has 2 lines only (0.1.4): the game ended before the GPU started | needs info | B | Ask: "Please try 0.1.6 and send Make a report: the log now ends with 'Game exited with ...'." |
| 44 | Saves | | answer | B | "Only PS4 saves can be imported: copy the save from your PS4 (decrypted), then Import save in the launcher; you can choose the save folder or the 00000001 folder inside it." |
| 42 | Outlines around fire | | open | A | |
| 41 | French dialogue audio | | fixed 0.1.6 | B | |
| 40 | Crash on the moon (Popit) | PrimitiveType unreachable (LineLoop) | fixed 0.1.6 | A | |
| 38 | Climbing teleportation | | open | B | = #71 |
| 25 | 0x00000017 | | fixed earlier, close | A | Player confirmed 0.1.4. |
| 36 | Crash after the intro (Arc 130V) | GPU assertions (SubmitPendingArenaBinds, GetRenderFrame) | needs info | A2 | 0.1.3, driver 101.8626: three runs ended in a lost device (two at the title, 18 draws a frame; one after the intro, reported at the sparse bind). The driver gives no fault details (no VK_EXT_device_fault), so the cause is not in the logs. The same player (#56) on 0.1.5, same driver, reached gameplay (545 draws a frame, 27 FPS) with no lost device, so a change in 0.1.4/0.1.5 likely fixed it. Ask: "Does 0.1.6 still crash after the intro? If it does, send Make a report." |
| 31 | 8 files wrong size | | fixed 0.1.6 (clearer check) | B | |
| 28 | Fog colours | | open | A | |
| 24 | "That's cool" | Visual glitch | open | A | |
| 21 | Minimum requirements | | answer | B | "There are no official minimum requirements yet. It needs a graphics card with Vulkan; older built-in Intel HD/UHD graphics are too slow for now. Lowering Resolution in the launcher helps the most." (Ethan: put numbers in if you have them.) |
| 9 | Lights don't work | | fixed earlier, close | A | 0.1.4 |
| 8 | Stuck on "Connecting" | | fixed earlier, close | B | Player confirmed. |
| 11 | Loading forever | | fixed earlier, close | B | Fixed after a restart. |
| 16 | Android | | answer | B | "LBPPC runs on Windows and Linux PCs only; Android (Winlator) isn't supported." |
| 6 | Black screen | | fixed earlier, close | B | Re-extracting fixed it. |
| 12 | Import completed saves | | answer | B | As #44. |
| 1 | 0x00000014 | | fixed earlier, close | B | Bad update; 0.1.6 names the wrong eboot.bin. |
| 5 | Launcher unresponsive | | fixed earlier, close | B | Player confirmed. |
| 2 | Booted and crashed (0x14) | | fixed earlier, close | B | Same as #1. |

## #testing channel (beta 1 and 2)

| Id | Issue | Status | Owner | Next step |
|---|---|---|---|---|
| T1 | FSR frame generation drops out on bubble pickup; in-between frames move only the UI | open | A | |
| T2 | DLSS frame generation blotchy | open | A | |
| T3 | Gas drawn in front of Sackboy / front layer | open | A | |
| T4 | Wind on particles; LBPPC_WIND_TEST=80 changes nothing | open | A | |
| T5 | Terrain hop; materials jumping up and down (pugltop, monstertrex) | open | B (timing) | See below. |
| T6 | Climbing: teleport toward the movement, slide after letting go | open | B | = #71 |
| T7 | Voices log line lists Spanish/Italian/Polish as "no recordings" although the tester heard them (whitenoises, CUSA00473) | open (wording) | B | They heard menu/tutorial narration, which the US copy has in every language; the line is about character recordings. Check the 0.1.6 wording says "character". |
| T8 | Online hiccup that forced a quit (monstertrex, 11-21) | needs info | B | Ask for a report the next time. |
| T9 | whitenoises video "I don't think this is intended" (11-21 00:25) | needs info | ? | Ask what it shows. |
| T10 | Checkpoint light shows 5 duplicates when small | open | A | |
| T11 | No V-Sync option | answer | - | Ethan answered (driver-forced only). |

## Co-op divergence (#34, #7, #57, #49, #72)

LBP3 hashes the players' matrices every 60 world frames and ends the session after 3 differences ("diverged").
- 22 Nov (#34): the AMD Ryzen 5 5500 PC ran without exact math (0.1.5 could not place its patches: "Exact math: no
  memory near the image after 0 sites"). rcpps/rsqrtps differ between AMD and Intel, so that pair had to diverge.
  0.1.6 places the patches (pool reserved at start) or stops with a message.
- Pairs with exact math on both still diverged (15 Nov #34, #7 AMD 7845HX vs Intel 12400F, #57). In #7 (both logs
  have the Sync lines) the two PCs agree up to world frame 219540 (both players just placed at the level's start,
  26.2 -477.7). From there PC B's world frames go on but **neither player moves for 120 frames** (same matrices, same
  hash b48b05b3 at 219540, 219600 and 219660), while on PC A both players move from the first frame. So it is not a
  rounding difference: on one PC the players are held (no input applied: a start/fade state, a wait for the other
  player's data) while the other PC already plays. Something local decides when play starts: loading time, a
  resource the other PC has not got (#72 "A player failed to load your profile": costume resources 404 on the
  server), or wall-clock time. Needs the two-PC run below (L2) to find which.
- The same picture from the other side: in the 15 Nov #34 log our world had **1 player** at the first difference
  while the other PC had 2 (the friend never added here), and in the 22 Nov Intel log player 1 stands at the spawn
  point (-3.2 48.5, an untouched matrix) while player 0 plays. In #72 the game asked Refresh for four resources
  (/r/032cf872…, af9b9193…, cbb5b000…, dac88501…) and got 404 each time, then "A player failed to load your
  profile". Server answer (B2, 23 Nov): see row #72 (never on the server, both PCs asked, not in the game files).
- 2026-11-23 (B2), what the logs add:
  - It is the **whole world** that stops on the held PC, not only the players: the world hash is identical at
    every check (#7 PC B: b48b05b3 at 219540-219720; #57: 50f81064 at 219600-219780), while the check counter goes
    on. Its own player stops too (#57: player 0 at 26.27 -477.67 from 219540). That is LBP3 not stepping its world
    (lockstep: it waits for the other player's data for the next frame), not a different result.
  - Sync reports keep arriving on the held PC both ways (each PC gets the other's hash and its own back), so the
    connection is up; what stops is the other player's step data, or the game decides it is not playing yet.
  - The held side was the one on the **relay** in both pairs with logs of that side: #7 PC B ("No answer from peer:
    connecting through the relay", guest, held) vs PC A direct (host, plays); 15 Nov #34 reporter on the relay, the
    friend never added. #57 and #72 reporters were direct, but the receiving side of a relay never logged it, so the
    friend may have been relayed. All held cases are right after a level load into the pod (219420-219540 are the
    pod's first world frames).
  - Not explained by the relay code as read (server and client): it forwards any size, in order, both ways, and
    the receiver answers through the relay once a relayed packet arrives. Packet counts are needed: bccf966 logs per
    peer every 10 s: sent/received/relayed/largest/queued for the game/dropped, "NOTHING RECEIVED in 10 s", and
    "its packets come through the relay". With L2 this separates "packets stop arriving", "arrive but are dropped"
    and "arrive and LBP3 still waits".
- #57 (EU copy) NP part, fixed in 03a1b34 (was: "sceNpPollAsync never reports the request finished"; it did report
  finished, 0 with the stored result): the lookups were 53 author names that are not shadNet accounts, asked again
  and again with the blocking call; the request table kept stale results on reused slots and let a second call
  overwrite a finished result. See row #57.
- Client fix done in dd2d75b: 437 of the 1,529 resources Refresh answered 404 on 20-23 Nov are in the game's own
  FARCs (mostly chunk1_001.farc), 21% of all 404s. A GET /r/<hash> that the server 404s is now answered from the
  local FARC tables (hash checked; log "Online: served N resources locally"; LBPPC_LOCAL_RESOURCES=0 turns it off).
  It does not help #72's four. To confirm in a launch: any online session that hits a 404 for one of these.

## Climbing and terrain hop (#71, #38, #78?, T5, T6)

From the timing side, in our code:
- The world update (0x254450) runs once per game frame (main loop 0xb2aa), and the animation clock adds a fixed 1/30 s
  per frame (0x3e2970, constant 0xe7d3cc). Neither reads the real time, so a slow frame (shader build, 8 ms pipeline
  wait) cannot make the simulation take a longer step. Testers saw no change with Low latency off.
- The pad is sampled at every scePadReadState/scePadRead call (latest state, ~83 reads/s, input 0.3 ms old): no
  queue of old states that could replay a held stick after release.
- What fits the reports better is drawing, not simulation: "materials jumping up and down", "the rotation tool goes
  out of place", terrain "hopping" when landing are objects drawn at another frame's position for a frame. On the
  PS4 the GPU reads object matrices when it draws; the port copies buffers when the frame is submitted, so data the
  game writes after submit (the render pipeline's open question A, "CPU writes after submit") would be one frame
  old or new for some objects.
- The tool to tell the two apart is already in the game: `LBPPC_POS_LOG=1` prints at every world step each player's
  position, how far it moved, the real time since the last step and the pad, marking steps over 30 units and 3x
  the step before with "JUMP". If the video shows a teleport and the Pos lines move smoothly, it is drawing (A); if a
  Pos line says JUMP, it is the simulation (B). Launch L1 below; testers can do the same (beta.env line below).

A12 (2026-11-24, beta4 code, RTX 4090, route save copy):
- **No climbing spot reached.** 4 launches (out/runs/c12a-d), about 50 min. The manor route (map, one right) goes into
  a level starting at x -9904, y 14529. An explorer that reads the live Pos lines learned cliffs and deaths and jumped
  before them. Its best was x -464; R1 + up at walls never climbed. That level's climbable mesh (if it has one) is
  further on, or story level 2 is another map entry. L1 still needs a person or a save next to the mesh.
- **The simulation is smooth wherever it was measured.** Over 19,236 world steps the step time is p50 33.3 ms,
  p99 34.5 ms, and nothing depends on it. A full-stick run moves exactly 32.0 units every step. Slopes, falls and
  landings change speed gradually. Swinging on a grabbed object in the pod (earlier run c1) moves smoothly step to
  step. Every "JUMP" mark was a respawn or a running start. The tester's own words fit drawing (A) better: "shows the
  character climbing at a slower pace than they actually climb and then snaps", "most stuff processed by physics",
  "grabbing moving swingy objects". Climbing itself is not measured.
- **The input path is ruled out (tested).** A controller stick is read fresh at every read. In tests/test_pad.c, a
  stick held still gives the same value at 40 reads 0-33 ms apart, and the first read after it is let go is centred,
  so a held stick is never replayed. With the mouse as a stick, every read takes the motion since the last read and
  scales it to its time gap. A simulation of the game's irregular reads (two reads 0.2-0.3 ms apart, then a gap; 1 ms
  pumps; whole pixels) stays within 12% of steady at every read (test_mouse_read_pattern). A rotation-tool jump
  therefore does not come from mouse deltas counted twice or kept from one read to the next. The one held input is
  keyboard-only and by design: stick_release_delay_ms (default 60) keeps a key's direction for about 2 world steps
  after release. That is a small slide after letting go of a key, not a teleport. Testers on a keyboard can set it to
  0 in input.ini to compare.
- Clocks: sceKernelGetProcessTime/Counter are monotonic µs/ns from one host clock; the TSC is raw with a measured rate.
  Neither can step backwards or jump.
- No code fix was made: no timing cause was found in our layer. Next: L1 by a tester (Debug page, Player positions,
  with a video). If the Pos lines stay smooth while the video snaps, the cause is the drawn position of physics
  objects (A, the render pipeline's "CPU writes after submit" question).

A13 (2026-11-24, RTX 4090, pod, route save copy, runs out/runs/a13a-h; numbers only):
- **The drawn position is even, so cause (A) is not seen.** New switch `LBPPC_DRAWPOS=1` (with LBPPC_POS_LOG=1; off by
  default, diagnostic only). It searches what the GPU reads for player 0's simulated position: stage A constant-ring
  copies, stage B bound buffers at bind time, and the deferred copies after them. The player's world matrix is never
  in GPU data as-is (no exact float match in any constant or buffer). Sackboy's mesh is skinned on the CPU into a
  1 MiB vertex range that rotates between three addresses (inside three 3 MiB buffers, one per frame). The mean of
  his vertices per frame ("DrawMesh:" lines) is the drawn position.
  - Run a13f, 394 frames: one sim step per frame on every frame. On the 101 frames with Sackboy at full run (32 units
    a step), the drawn mesh moved the same as the simulation within -4.4..+6 units. No frame was a step (32)
    behind or ahead. Drawn minus simulated x has a constant lag (best fit: the position after that step).
  - Copy check on 38,210 mesh pages: 21,273 had an upload due, and every copy took exactly the bytes seen at bind
    time (0 changed between bind and copy). The other 16,937 were held clean by the tracker and none was stale
    (0 changed since their last copy). So neither a CPU write after the bind nor a missed write reaches this mesh.
- **Presents (LBPPC_DRAWPOS=2: flip and present times only, no searching).** Game flips are even: p1 32.66 ms,
  p99 33.97 ms, one sim step per flip. One vkQueuePresentKHR per flipped frame (frame generation off), so no doubled
  or dropped frames at present. The present after the flip is bimodal: usually 0.3-1.2 ms after it, but on 1.1%
  (a13h) to about 12% (a13g) of frames 4-5 ms after it. Those come in pairs of present intervals about 37 then
  29 ms (a13g: 74 of 1,200). All of the extra time passes before Presenter::PresentImage is entered (acquire, record,
  submit and the present lock take under 0.1 ms).
- Ranking of the causes left:
  1. Present timing (most likely). On a fixed-refresh display with V-Sync, a 4 ms late present that crosses a vblank
     shows one frame for one refresh and the next for three. At 30 FPS on 60 Hz, that looks like "slower, then a
     snap", and the occasional rate (1-12%) fits the reports. What was measured is the CPU present call, not the
     scan-out time. To confirm: a tester's refresh rate and present mode (V-Sync, VRR), or present timing from
     VK_KHR_present_wait. A fix would hold each present to a steady cadence after the flip (or with present_wait),
     behind a switch; not done yet.
  2. The mesh's own animation. The game simulates and animates at a fixed 30 Hz and draws exactly that step, with
     no interpolation on our side, so nothing in the port is between the simulation and the mesh.
  3. Not checked: grabbed physics objects and the Create rotation tool. They are not CPU-skinned in a mesh this
     search finds, but the copy and tracker checks above cover any buffer the GPU binds the same way.

A14 (2026-11-24, RTX 4090 at 144 Hz, 3440 wide, pod, route save copy, runs out/runs/a14a-l; numbers only; tools
out/tools/a14_pacing.py and a14_stretch.py):
- **The 4-5 ms was ours: the VideoOut thread held the flip for a vblank tick (fixed, on by default).** DrawPresent
  lines now show each stage after the flip (FlipStage): IRQ 0.04 ms, label 0.04, queued for the VideoOut thread 0.13
  (PrepareFrame done), then *taken* 1.3-1.6 ms (normal) or 3.2-3.8 ms (late), always at a vblank tick; swap thread
  and Present under 0.01 ms more. The game sets flip rate 1, and at the 480 Hz vblank of the limited presets
  (low latency on: BB_VBLANK_HZ=0, 30 FPS limit) a flip was taken only on an even tick, every 4.17 ms. Flips are
  33.33 ms apart (8 such periods), so the phase drifts slowly and 0.2-16% of frames per stretch waited a whole
  extra period. Now (driver.cpp) a flip is taken as it comes when the vblank runs at 240 Hz or more and a frame
  limit is set; LBPPC_FLIP_NOW=0 restores the old way, =1 forces it at any rate. Present after flip: p50 1.73 /
  p99 2.80 ms (gameplay part of a14a; 4.49 over the whole run) -> p50 0.26 / p99 0.34 ms (a14b, a14l default).
  Present intervals p1 32.44 / p99 34.27 -> p1 32.72 / p99 33.97, long/short pairs 1 -> 0. 30.0 FPS kept. The low
  latency off preset (60 Hz vblank, no limit) is unchanged (the flip rate still counts there).
- **What reaches the screen (LBPPC_PRESENT_WAIT=1, new, off by default):** VK_KHR_present_id + present_wait (4090
  yes; Radeon iGPU driver 23.40: not supported). "DrawShown:" lines give the time vkWaitForPresentKHR returned; with
  "DrawGpuDone:" (the frame's GPU work finished) on the same clock. On this PC the return is when the driver took
  the image, not a scan-out time: intervals are not whole 144 Hz refreshes (p50 1.5 ms off one), also in exclusive
  fullscreen (a14c), and it returns 0.6-0.9 ms after the frame's GPU work is done. So the monitor's refresh/VRR
  state could not be read from it; the intervals look like VRR or a driver-side time.
  - Low latency on (Reflex, the default preset): the frame is presented right after its flip while the GPU still
    draws it, and it is taken when the GPU finishes: ~10 ms after the present, but every ~2.2 s for exactly 12
    frames (sometimes 18) ~20 ms (a14f: GPU done p50 9.8 ms normally, 19.6 ms in those stretches; shown after GPU
    done 0.6 / 0.9 ms). Each stretch starts with a 41-44 ms and ends with a 23-25 ms interval on screen: 1.4-3.4%
    of intervals differ by more than 1.5 refreshes (a14a 14, a14b 23, a14c 34 of ~1,000). This is GPU work
    finishing late (the GPU's own timing, likely clocks at this light load), not a wait in our code, and the flip
    fix does not change it.
  - Low latency off (a14d) or Reflex off at 30 FPS (a14e): the frame waits ~29.5 ms after its flip (vblank or
    limiter slot), the GPU is long done, and the screen gets it evenly: p1 30.9 / p99 35.8 ms, 0 long/short pairs,
    no stretches.
  - 1-then-3 refresh pairs at 60 Hz, modelled from the present times (phase swept): before the fix 1.1% (1.6% over
    a13g's whole run), after 0.6%; worst phase 16-17% either way (presents sitting on a vblank edge). This PC's
    display could not be switched to 60 Hz for a direct check.
- **Pacing option (LBPPC_PRESENT_PACE, off by default; not with frame generation):** "<ms>": a game frame's present
  is held until that long after its flip; "gpu": until the GPU finished it.
  - PACE=24 (a14h): presents at flip + 24.26 ms (p99 24.42), screen intervals p1 31.0 / p99 35.6, stretches 0,
    long/short pairs 6 of 993 (from one hitch). Added latency ~15 ms against Reflex alone (shown at flip + ~25 ms
    instead of ~10, or ~20 in a stretch); still ~5 ms less than low latency off. Not safe on by default: the hold
    must be longer than the frame's GPU time, which depends on the scene and GPU (24 ms covers the 4090 in the
    pod, p99 GPU 22-24 ms), and it gives back most of what low latency gains.
  - PACE=gpu (a14g): no help (the screen already follows GPU completion): 21 long/short pairs.
  - Frame generation (FSR 3.1, a14i with the fix and PACE=24 set, a14k without): pacing stays off, 1 generated +
    1 shown per game frame, 30.0 game FPS in both. The generated image reaches the screen only ~5 ms before the
    game's own (intervals 4-7 then 27-30 ms) in both runs: it needs the frame's GPU work too. That is frame
    generation's existing behaviour with low latency, not this change. DLSS frame generation not run.
  - Radeon iGPU (BB_GPU_ID=1, a14j): 17.7 FPS (GPU-bound), PrepareFrame waits ~55 ms for a free frame; the flip is
    taken 0.01 ms after it is queued. No 30 FPS cadence to judge there.
- For testers on low latency with "slower, then snaps": try LBPPC_PRESENT_PACE=24 (or low latency off) and say
  whether it goes away. That tells whether the 12-frame GPU stretches are what they see.

## Splitscreen (#45): what it takes

Not a bug in what exists: the port has exactly one PS4 user and one pad. sceUserServiceGetLoginUserIdList lists
user 1 only and its event queue sends one LOGIN (src/runtime_services.c); scePadOpen accepts user 1 index 0 only and
every read samples "the current gamepad" plus the keyboard (src/runtime_pad.c). A second local player needs:
1. user 2 logged in when a second controller is connected (a LOGIN event; LOGOUT when it goes), named "<name> (2)";
2. scePadOpen(user 2) giving a second handle that reads the second SDL gamepad only (keyboard and mouse stay with
   player 1), with its own motion, touch and light-bar state;
3. the per-user calls that now refuse any user but 1 to answer for user 2 as a guest: NP (signed out; online code
   in gpu/bbnet takes user 1 everywhere), save data (LBP3 keeps local guests in the host's profile; to check),
   trophies (user 1 only).
About a day of work, behind a switch (LBPPC_LOCAL_PLAYERS=2) until a launch with two controllers shows the game
adding the second Sackboy and nothing changes with one controller. Needs Ethan's go-ahead (it is a feature) and A's
launch L6 with two pads.

## Launches needed from A

- **L1 climbing (#71, #38, T5, T6).** Switch `LBPPC_POS_LOG=1`. Route: story level 2, the orange climbable mesh noted in
  the 2026-11-22 work (a save near it is needed; any climbable mesh or rope in a community level also works); climb up, sideways and diagonally for 60 s, let go
  of the stick while climbing 10 times; then walk and land on uneven ground (the hills after the mesh) 10 times.
  Record the screen (A's own capture, not shared). Measure: count Pos lines with "JUMP", and the frames where the
  recording shows a teleport or a hop; for each, the Pos line of that step (ms column: a step of 60+ ms?). Result:
  teleports with no JUMP -> drawing (A); JUMP lines -> simulation (B, send me the Pos lines). Same with
  `LBPPC_PIPELINE_WAIT_MS=0` once.
- **L2 co-op (two PCs, needs Ethan and one more player)** (#34, #7, #57, #49, #72). Both on a build with
  03a1b34 + bccf966 (support-fixes; out/gpu-c/LBPPC-Game.exe is built), exact math on both (log line "Exact math:"
  with sites placed), switches `LBPPC_POS_LOG=1` and `LBPPC_DIVERGE_KICK=0` (keeps playing after a difference).
  Run it twice: (a) both direct; (b) the guest forced onto the relay: guest PC blocks inbound UDP to the game
  (Windows firewall rule "block inbound UDP for LBPPC-Game.exe", removed afterwards), which is the #7 situation
  ("No answer from peer: connecting through the relay" on the guest). Route each time: host in the pod, guest
  joins (wait 30 s), play the first story level together to its first checkpoint, back to the pod (this is where
  #7/#57 held), wait 60 s in the pod moving both players, then a community level. Measure on both PCs: the first
  "Sync: DIFFERENCE" (if any) and, for the 30 s before it: the "Online: peer" lines (does the held PC's
  received/queued count keep rising, any "NOTHING RECEIVED", dropped counts, relayed counts on each side), the Pos
  lines (which PC's players stop), "<call> for user N answered" lines, and HTTP /r/ 404s. Pass: no difference in
  (a) and (b); if (b) holds and (a) does not, the relay path is the cause (B2 takes it).
- **L3 idle freeze (#67).** Pod, do nothing for 5 minutes (the attract movie starts after about 2), then press a
  button. Measure: does the picture freeze; last 50 log lines; Threads: line at the freeze.
  **Done 2026-11-23 (A3, RTX 4090, 0.1.6-beta3 code):** no freeze. Pod 0-300 s idle, the attract movie played
  (1 draw/frame at 150 s and 300 s), cross pressed at 341 s: back in the pod (dump mean 43.6, same as before the idle),
  the next dump 2 s later differs by 2.9 (moving, not frozen); 30.0 FPS in every Frame stats line, 0 faults. Not
  reproduced here: #67 needs the tester's log (GPU, frame generation setting).
- **L4 Shark Survival (#4).** Community level "LittleBig Fun Shark Survival [LBP2]" by Latin_Player_20 (online
  search). Die in the water 3 times. Measure: do you respawn; if not, the last 100 log lines. Compare with the
  tester's video (16 MB mp4 in the ticket folder).
- **L5 tube in Pop-it Academy (#78)** once the player names the level: slide through the tube 10 times with
  `LBPPC_POS_LOG=1`.

Testers can do L1 themselves: the launcher's **Debug** page already has **Player positions** (LBPPC_POS_LOG). Text
Ethan can post in #testing: "Climbing teleport / terrain hop: on the launcher's Debug page turn on Player positions,
climb or land until it happens (note the time), then Make a report and post it with a video. The log will say
whether Sackboy really jumped in the game or was only drawn in the wrong place. Turn it off afterwards (big log)."
