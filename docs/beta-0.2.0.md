# LBPPC 0.2.0 beta 3: tester guide

Thank you for testing! 0.2.0 is LBPPC's biggest release yet. Everything from 0.1.6 beta 4 is still in it, plus a
60 fps mode, a bigger in-game menu, trophies, video recording, per-player controllers and more. Nobody has played all
of it on a real PC yet. That is your job: try the things below, tell us what you see, and send a report.

This is a beta. It can have new bugs. Keep your saves safe (step 1 below) and keep your normal LBPPC around.

**60 fps is the new default, online too.** To go back to 30: the launcher's Game page, **Frame rate: 30 (original)**,
or the in-game menu's **Frame rate** page (a 30 you choose stays 30). **Defaults since beta 2:** frame generation
**Off**, the **Upscaler on** where your GPU has a good one (DLSS at Quality on NVIDIA RTX; FSR 4 at Quality on AMD
Radeon RX 9000 where it runs; Off on other GPUs), Resolution 1920 x 1080 for a new install, and the **Create mode
mouse on** for everyone (turned on once for existing players too). Every other new extra (recording, the F12 report key, Discord status from the game) is off until you turn
it on in the in-game menu (Insert on the keyboard, or L3 + R3 on a controller) or in the launcher. You never need to
edit a file for them.

**The launcher's pages:** **Game** (game folder; resolution, display mode, **Frame rate**, **Frame generation**, low
latency, **Upscaler**, language, save file; Online with the Discord status),
**Controls** (controllers in the background, Create mode mouse, motion sensitivity, local co-op on / off, the keys
and buttons), **Extras** (the stats, video recording and the F12 report, trophies and the **Trophy key**,
the save list with pictures, mute in the background, the in-game menu look) and **Debug** (logs and fixes). The same
names as in the in-game menu; a change in one shows in the other, also a change you make in the
game while the launcher is open. **The launcher's new texts are in English for now** (translations come later).
Importing a PS4 save and opening the saves folder are in the Save file list; the log file opens from the log window
(Show log).

**What's new in 0.2.0 beta 3** (since beta 2):
- **The shader cache is rebuilt once** with this update, so the first start can stutter more than your last beta 2 one.
- **Frame rate "no limit"** (and other rates above 60) no longer stays locked at 60 after a hitch.
- **Sessions stuck at 30 fps: a fix is in, not proven in real game starts yet, please check.** Now and then a start could not set up the 60 fps mode and
  the whole session ran at 30 (the log says `LBP3 60fps: unavailable`). The memory it needs is now set aside before the
  graphics driver loads. If a session still starts at 30, make a report before you restart: the log now says what was
  in the way.
- **Local co-op without a count**: the "Players on this PC" box is gone. Press **Options / Start** (or PS / Guide) on
  another controller in the game and it joins. Its old setting is ignored. `LBPPC_LOCAL_PLAYERS=2` in `beta.env`:
  a fixed number, as in beta 2.
- **A second controller no longer takes over player 1.** Once player 1 used a controller, it stays player 1's while it
  is connected; another one waits for Options / Start (or PS / Guide), whatever else is pressed on it, and a short
  notice in the corner says so. To swap controllers yourself: unplug the first (or turn it off), choose the other one
  in Insert > Controls, or turn Local co-op off.
- **Local co-op on / off** (on by default): the launcher's Controls page, or Insert > Controls in the game (at once).
  Off: one player, nobody can join, and any controller plays as player 1. Players who had joined leave.
- **Controllers in the background** should now work for button presses too. Not tried with a real controller yet:
  please check.
- **Optional test: the shader list, off by default.** The package has a list of shaders (`lbp3-shaders.bin`, no game
  code) that your PC can prepare from your own game files at the first start. In our test (RTX 4090, Windows, DLSS
  Quality at 1080p, a new install up to the Pod, two runs each way) there were fewer shaders to build (about 330 instead
  of 543), but the hitch on first reaching the Pod was longer (about 0.7 s instead of 0.4 s). So it stays off. To try it:
  `LBPPC_SHADER_LIST=1` in `beta.env` (section 2).

**New defaults in 0.2.0 beta 2:**
- **Frame generation Off.** The game's own extra frames already give 60, and frame generation made Sackboy look a
  little blurred when he stands still. If your launcher still had the old default (DLSS frame generation) it is
  turned Off once; FSR 3.1 or Off you chose stays. Want it back? Pick it again in the launcher or the in-game menu:
  from then on it stays.
- **Upscaler on, at Quality:** DLSS on NVIDIA RTX, FSR 4 on AMD Radeon RX 9000 where your driver offers it
  (from the second start: the first start checks what your GPU runs), Off on other GPUs. Quality draws the scene at
  two thirds of the Resolution (1280 x 720 at 1920 x 1080) and the upscaler brings it up to the full size; the menus
  and text stay at the full size. Only for players who never chose an Upscaler or a Quality: a choice you made stays.
- **DLSS sharpness 0.50** (DLSS has its own Sharpness now; FSR 3.1 and FSR 4 keep 0.30).
- **Resolution 1920 x 1080** for a new install (as before).
- **Create mode mouse on**, offline and online, for everyone: if you had it off, it is turned on once with this
  update (beta 1's game saved "off" even when you never chose it). Don't want it? Turn it off on the Controls page
  (launcher or in-game menu): from then on it stays off.
- **Setup asks about trophies:** after the game folder is set up, an optional step explains that trophies unlock
  without a key and offers the Trophy key field (the same as Extras > Trophy key). **Skip** is fine.

**What was new in 0.2.0 beta 2** (fixes from your beta 1 reports):
- **DLSS / FSR smear in motion**: grass, cloth and other things that move by themselves smeared into themselves with
  an upscaler on. They now give the upscaler their own motion (before, only the camera's motion was passed on).
  `LBPPC_LBP3_OBJECT_MOTION=0` in `beta.env`: as in beta 1.
- **DLSS 4.5**: DLSS now uses NVIDIA's DLSS 4.5 model (keeps more detail). `dlss_model=1` in `lbppc.ini` (beside
  `beta.env`, game closed): NVIDIA's own choice, as in beta 1. DLSS 4.5 costs a little more GPU time; tell us your
  frame rate at 4K.
- **DLSS sharpening**: DLSS is sharpened now (it was not before), with its own Sharpness, 0.50 by default
  (`dlss_sharpness` in `lbppc.ini`). `LBPPC_DLSS_SHARPEN=0`: no sharpening with DLSS, as in beta 1.
- **Gas in front of Sackboy**: gas and smoke behind Sackboy (or another creature) were drawn over him. They now stop
  at his outline; gas really in front of him still shows. `LBPPC_GAS_SCENE_DEPTH=0`: as in beta 1.
- **Fewer texture reloads** each frame (about 2 ms a frame less GPU work at 4K). `LBPPC_FILL_SYNC_SKIP=0`: as in
  beta 1.
- **Shorter hitch when the game takes a picture** (for example when you collect a prize bubble).
  `LBPPC_CAPTURE_COPY_THREADS=1`: as in beta 1.
- A possible crash while the game closes with DLSS: DLSS is now shut down before the graphics device.

**What was new in 0.2.0 beta 1**:
- **60 fps mode, now the default, online too**: launcher **Frame rate**, or the in-game menu's **Frame rate** page:
  30 (the original game), 60 (default), 120, match the display, or no limit. The game itself still steps 30 times a
  second; the extra frames are drawn in between. If you picked 30 yourself it stays 30; a 30 that an earlier beta's
  launcher wrote by itself becomes 60 once. Online trouble at 60: `LBPPC_60FPS_ONLINE=0` in `beta.env` keeps online
  games at 30.
  **Going from 30 to a higher rate in the in-game menu needs a restart** (the menu says so and has an Apply and
  restart button); between higher rates, and back to 30, it changes at once.
- **Frame generation together with 60 fps**: frame generation (FSR 3.1 or DLSS) can now run on top of the game's own
  60 or 120: it adds its frames between the drawn ones (60 becomes 120 on a fast enough display).
- **Upscalers: DLSS, FSR 3.1 and FSR 4** (new): the launcher's **Upscaler** list (Off, FSR 1, FSR 3.1, FSR 4, DLSS)
  with **Quality** beside it (Native AA, Quality, Balanced, Performance), also in the in-game menu (Display page). The
  game draws the level smaller and the upscaler brings it up to your Resolution, so it runs lighter; Native AA keeps
  the full size and only smooths the edges. FSR 3.1 runs on any GPU, DLSS on NVIDIA RTX, FSR 4 on AMD Radeon RX 9000:
  what your PC cannot run is named so in the list, with the reason. FSR 1 is the old sharpening of a lower resolution.
  Between FSR 3.1, FSR 4 and DLSS the menu switches at once; the others after a restart.
- **New logo** (new): the stitched globe, on LBPPC.exe, the launcher's title bar and taskbar button, the game window
  and the Linux AppImage.
- **Local co-op, no setup** (new; replaces beta 2's "Players on this PC" box, #45): up to 4 players. Press
  Options / Start (or PS / Guide) on another controller in the game and it joins as the next player; unplug it (or
  turn it off) and that player leaves after 5 seconds, unless the controller comes back first.
- **New in-game menu look and seven pages**: LBPPC's own look (the launcher's night blue, lime stitching and
  cardboard tags) is the default, with seven pages in a tab bar along the top (L1 / R1 or Q / E, or click a tab):
  Frame rate, Display, Controls (with Players), Stats, Game, Capture and About. Free camera and teleport, per-player
  controllers, trophies with pictures, video recording, the bug report and more are on them. **Display** changes the
  display mode, window size, monitor and exclusive mode live. Other looks: Game page, **Menu look**: LBPPC,
  Blueprint, Plain.
- **PC Settings in the pause menu**: pause the game; under **Quit Game** there is **PC Settings**. It opens LBPPC's own
  in-game menu (the one Insert or L3 + R3 opens) with every PC setting in it; close it with Circle or Esc and you are
  back in the pause menu. The game's own Settings screen is as the game has it. The same settings as the launcher (a
  change in one shows in the other).
- **Create mode mouse** (on since beta 2): point, click and scroll in Create mode with the mouse, offline and online. The free
  camera works online too (its Pause stays off online). Online is new for the mouse: it moves the cursor on your PC,
  which could put co-op out of step, so the launcher and the menu say "Online: new, tell us if co-op goes out of
  step". If it does, `LBPPC_MOUSE_ONLINE=0` in `beta.env` makes the mouse offline only, and
  `LBPPC_MOUSE_FREECAM_OFFLINE_ONLY=1` the free camera too; please tell us. Teleport stays offline only (it moves
  Sackboy through the game on your PC only); `LBPPC_TELEPORT_ONLINE=1` on both PCs is a co-op test of it.
- **Trophies** (on): earned in the game, shown in the corner and listed on the Trophies page. For names,
  descriptions and grades, paste your own PS4 trophy key under Extras > Menus and trophies > **Trophy key** and press
  Save (a shadPS4 `keys.json` beside `lbppc.ini` works too). The line beside it says what the key does: "Trophy
  names: on", "No key: trophies still unlock, without names" or "This key doesn't open your game's trophy file". It
  stays on your PC and is never in logs or reports.
- **Video recording** (off): F9 starts and stops; the video goes to the `videos` folder in your user folder.
- **F12 bug report** (off): saves one zip with what the game was doing (no logs, no passwords; a picture only if you
  ask for it). Nothing is sent anywhere.
- **Discord status from the game** (off): the game itself tells Discord where you are.
- **Save list with pictures** (off): the game's save chooser with pictures.
- **Import from LittleBigPlanet 3 PC**: the launcher can take your settings and saves from an install of
  LittleBigPlanet 3 PC (0.1.1 and older; the launcher's save file list: "Import from LittleBigPlanet 3 PC...").
- Fixes found while testing: a crash (GPU device lost) a few seconds after the Trophies page was opened, and
  a timing clash between NVIDIA Reflex and the presenter during window resizes.

## 1. Install it next to your normal LBPPC

Do **not** unzip it over your normal LBPPC folder.

1. **Back up your saves first.** Open your normal LBPPC folder and copy the `user` folder somewhere safe
   (for example your Desktop, renamed to `user-backup`). That folder holds your saves and profile.
2. Unzip `LBPPC-0.2.0-beta3-windows.zip` into a **new** folder, for example `C:\LBPPC-merge-beta`.
   You will get a folder called `LBPPC` with `LBPPC.exe` inside.
3. To play with your own saves, copy your `user` folder (a copy, not the original) into the new `LBPPC` folder,
   next to `LBPPC.exe`. Your 0.1.6 settings come along with it.
4. Start `LBPPC.exe` from the new folder. The title bar should say **0.2.0-beta3**.
5. Choose your game folder (and the 1.28 update folder, if yours is separate) and let it set up, the same way you
   did the first time. Sign in again on the Online page if you play online.
6. The first start builds the shader cache once (the first minutes may stutter). That is normal, also when you bring your `user` folder from beta 2.

**Linux (AppImage):** run `LBPPC-0.2.0-beta3-linux-x86_64.AppImage`. Your files live in `~/.local/share/LBPPC`,
the same place as before, so back up `~/.local/share/LBPPC/user` before you start it.

## 2. Test switches (A/B tests)

A few tests need a switch. As in beta 4: open **`beta.env`** in the new `LBPPC` folder with Notepad, delete the `#` in
front of one line, save, start the game from the launcher. Put the `#` back to go back to normal. One switch at a
time. The log's first lines say `Test switches: ...`. On Linux, a `beta.env` you already have in
`~/.local/share/LBPPC` is kept as it is: add the line yourself.

New in beta 3 (only if something got worse):
- `LBPPC_LOCAL_PLAYERS=2`: a fixed number of local players, as beta 2's "Players on this PC" box (1: no joining).

To try in beta 3 (off by default):
- `LBPPC_SHADER_LIST=1`: the shader list. To compare, use **Clear shader cache** (launcher, Debug page) before each
  start, with and without the line. It covers the intro, the Pod, the menus, the Introduction and The Legend of
  Bunkum. Tell us which one stutters less, and where.

New in beta 2 (each brings back beta 1's behaviour for one fix; use them only to compare, or if something got
worse):
- `LBPPC_LBP3_OBJECT_MOTION=0`: moving things' own motion vectors off (DLSS / FSR smear test).
- `LBPPC_DLSS_SHARPEN=0`: no sharpening with DLSS. The DLSS model of beta 1: `dlss_model=1` in `lbppc.ini`.
- `LBPPC_GAS_SCENE_DEPTH=0`: gas drawn as in beta 1 (over Sackboy).
- `LBPPC_FILL_SYNC_SKIP=0`: every texture reload as in beta 1.
- `LBPPC_CAPTURE_COPY_THREADS=1`: the picture copy on one thread, as in beta 1.

To try in beta 2 (off by default):
- `LBPPC_ASYNC_DOWNLOADS=1`: at 4K, or when your GPU is the limit (GPU usage near 100 %), the pictures the game reads
  back each frame are copied without the game waiting for the GPU. A few more frames in a gas-heavy level in our
  test, but less even frames in a level where the GPU was not the limit, so it stays off by default in beta 3. Tell us if it helps, or if anything flickers, shows an old picture or stops.

New in beta 1:
- `LBPPC_60FPS_ONLINE=0`: online games at 30 again (as before 0.2.0), if co-op at 60 gives you trouble.
- `LBPPC_FLIP_RATE_LATCH=1`: 60 fps only, if the frame rate falls back to 30 by itself in a busy level and stays there.
- `LBPPC_F103_HOTENV=0`: only if something with bloom or glow looks different from 0.1.6 (a speed fix off).

All beta 4 switches are still there.

## 3. Sending reports

After each test, click **Make a report** at the bottom of the launcher, and send the zip in the beta channel with a few
words: which test, which switch was on, what you saw. With **F12 saves a bug report** on (menu, About page), F12
in the game also saves a zip (in `out/reports`); add it if it shows the moment you mean.

## 4. What to test

### New in beta 3
- [ ] Local co-op with two or more **real** controllers, in a level, not only the Pod: see "Local co-op, no setup" below
      (join with Options / Start, unplug mid-level, plug back within and after 5 seconds, turn a wireless one off).
- [ ] Frame rate "no limit" (or above 60): after a hitch or a prize bubble, does the rate climb back above 60 within a
      few seconds, or does it sit at 60? The log's `F94: ... F120:` lines show it.
- [ ] First start (new folder, or your beta 2 `user` folder): how much does it stutter in the intro, the Pod, the
      Introduction and Bunkum, compared with beta 2's first start? Is the second start smoother? Any missing or wrong
      objects? Make a report after the first session. Up for more: the same with `LBPPC_SHADER_LIST=1` (section 2).
- [ ] Does every start run at the frame rate you chose? A session stuck at 30: make a report before you restart.
- [ ] Anything worse than beta 2.

### New in beta 2
- [ ] DLSS or FSR 3.1 at Quality, best at 4K (or 1440p): run through a level with grass, cloth and baskets. Is the
      smear on them gone or much less? Any new ghost trails behind moving things or around Sackboy's outline? Your
      frame rate compared with beta 1? A/B with `LBPPC_LBP3_OBJECT_MOTION=0`.
- [ ] DLSS: sharper than beta 1? DLSS's Sharpness is 0.50 now; try `dlss_sharpness=0.30` in `lbppc.ini` (game
      closed) while moving: which looks better? Shimmering on a still picture?
- [ ] New defaults: with your beta 1 folder, is frame generation Off after the update (if you never picked it) and
      your other choices kept, and is the Create mode mouse on? On a new folder (or a friend's PC): which Upscaler
      does it start with (NVIDIA RTX: DLSS Quality; Radeon RX 9000: FSR 4 Quality from the second start; others
      Off)? The log's first lines say "Upscaler: ... (default for this PC)". Frame rate and smoothness compared with
      beta 1?
- [ ] Setup's Trophies step (a new folder, or Set up... with no key saved): does it explain clearly, does Skip go on,
      does a key you paste (only your own; never post it) show "Trophy names: on" in Extras afterwards?
- [ ] `LBPPC_ASYNC_DOWNLOADS=1` (`beta.env`) at 4K or with your GPU near 100 %: more frames, fewer hitches? Anything
      wrong in the picture?
- [ ] Gas and smoke around Sackboy: stand in, behind and in front of gas. Does gas now stop at his outline when it is
      behind him? Gas along floors and walls: as before? A/B with `LBPPC_GAS_SCENE_DEPTH=0`.
- [ ] Prize bubbles: collect some. Is the drop shorter than in beta 1? Do the pictures in your collected items look
      right?
- [ ] Anything worse than beta 1: missing or flickering surfaces, a wrong picture, a crash when the game closes.

### 60 fps (offline)
- [ ] A new install starts at 60 (the launcher's Frame rate says 60 (beta)). Smooth? Then try Frame rate 30
      (original) in the launcher: back to 30 at the next start, and it stays 30?
- [ ] Change the frame rate or frame generation in the game's menu, close the game: does the launcher show your new
      choice, and does the next start keep it?
- [ ] Menu, Frame rate page: try 60, 120 and "no limit" in the pod, a story level and Create mode. Smooth? Does the
      game run at the right speed (not faster, not slower)?
- [ ] Start at 30, choose 60 in the menu: it should say "Restart the game to apply". Apply and restart: 60 now?
- [ ] At 60, switch to 120 and back to 30 inside a level. Any crash or stutter?
- [ ] At 60 and at 120, turn frame generation (FSR 3.1, DLSS) on and off. Smooth? Ghosting? The counter shows the
      frames per second with the generated ones.
- [ ] Laptops and integrated graphics: does 60 keep up? If not, does Frame rate 30, a lower Resolution or an
      Upscaler help? Tell us your GPU.

### Co-op at 60 fps (two PCs, F2)
This needs two players on two PCs, both on this beta, both signed in. Online games now run at your frame rate (60 by
default); nothing to turn on.
1. Both players at 60: play the reset tutorial, then one story level together, about 15 minutes.
2. One player at 60, the other at 30 (Frame rate page): the same again, about 15 minutes.

What to look for and tell us: does the session stay together (nobody thrown out, nobody frozen)? Is a wheel or
object stuck for one player and not the other? Does it stutter more than at 30? After each part, both players click
**Make a report** and send the zips together (say which one was at 60). The sync log we need is in them: the
`Sync:` lines of the game log, `out\last_run.log` in your LBPPC folder (the runs before are in `out\logs`). Lines
with `Sync: DIFFERENCE` or `Sync: WATCH` are the interesting ones.

### The in-game menu
- [ ] Open every page (Insert, or L3 + R3). Anything that does not work, looks broken, or does not stay changed after
      a restart?
- [ ] Game page, **Menu look**: try all three (LBPPC, Blueprint, Plain). Readable? Anything cut off?
- [ ] Display page: change display mode and window size while playing. Any crash?
- [ ] Trophies: does the list show your trophies with pictures? Earn one: does the notice show?

### The menu's LBPPC look and seven pages
The in-game menu has **LBPPC's own look** (the launcher's night blue, lime stitching and cardboard tags) and **seven
pages** in a tab bar along the top: Frame rate, Display (with the old Picture page and the Upscaler), Controls (with
Players), Stats, Game (Trophies, the save list, Discord, mute, the menu look), Capture (Recording, free camera, bug
hunting) and About. If you were on the old default look you are moved to the new one once; **Game > Menu look** has
LBPPC, Blueprint and Plain.
- [ ] With a controller only: open the menu, move with up / down, change switches and choices with left / right
      (Cross on a switch), change page with L1 / R1 (shown at the ends of the tab bar), close with Circle. Could you
      reach and change everything without the mouse? The Stats page's switches too?
- [ ] With the mouse: click the tabs, the L1 / R1 marks, switches and their names.
- [ ] The strip above the buttons: does it explain the setting under the cursor and say when it applies ("Applies at
      once", "After a restart", why something is greyed)? Any text cut off?
- [ ] Stats page: tick a readout. Do the stats show it at once, while the menu is still open?
- [ ] Change the frame rate from 30: does the footer say "Frame rate: after a restart", and does Triangle offer
      Apply and restart?
- [ ] At your resolution (720p, 1080p, 1440p, 4K): readable? Anything cut off? Tell us your resolution.

### PC Settings in the pause menu
- [ ] Pause, **PC Settings** (under Quit Game): does LBPPC's menu open, with a controller and with the keyboard? Do
      the pause menu's other buttons still fit and work (Quit Game, Settings)?
- [ ] Close the menu with Circle (or Esc): are you back in the pause menu, and did the press not also close it?
- [ ] Online: open it from the pause menu in an online game. Does the game keep running normally underneath?
- [ ] Local co-op: open it with the second player's controller. Can that controller move through the menu?
- [ ] The game's own Settings screen: as the game has it (no PC section)?

### Upscalers (DLSS, FSR 3.1, FSR 4)
- [ ] Launcher Game page, **Upscaler**: is the list right for your GPU (DLSS only on NVIDIA RTX, FSR 4 only on AMD
      Radeon RX 9000; the others named "not on this GPU" with the reason under the list)? The in-game menu's Display
      page the same (greyed, with the reason)?
- [ ] DLSS (NVIDIA) or FSR 3.1 (any GPU) at **Quality** (the default), in the pod and a story level: sharper or softer than Off?
      Ghosting or smearing behind moving things (Sackboy running, the pod's globe)? Shimmering? Frames per second
      compared with Off (the counter's FPS)?
- [ ] Try Native AA, Balanced and Performance too, and with frame generation on. Any crash or a black picture?
- [ ] AMD Radeon RX 9000 only: FSR 4 at Quality. Does it start, and how does it look next to FSR 3.1?
- [ ] In the menu, switch between FSR 3.1, FSR 4 and DLSS while playing (live), and to Off or FSR 1 (after a
      restart). Does it do what the menu says?

### The new logo
- [ ] The stitched globe on LBPPC.exe (Explorer), the launcher's title bar and taskbar button, a desktop shortcut and
      the game window's title bar and taskbar button. Sharp at your Windows display scaling (100%, 125%, 150%, 200%)?

### Trophy key
- [ ] With no key: Extras > Menus and trophies says "No key: trophies still unlock, without names". Earn a trophy:
      unlocked, without its name?
- [ ] With your own PS4 trophy key (only yours; never post it): paste it, Save. "Trophy names: on"? Next start: do the
      trophies have their names? Make a report: the key must not be in it (search the zip's text for it).

### Controllers and players
- [ ] Players page: with two controllers, choose which is player 1 and 2. Does it stick after a restart?
- [ ] **Local co-op, no setup** (#45): start with two controllers. Does only player 1 play until you press
      Options / Start on the second one, and does a second Sackboy then join? Does player 1 still have the keyboard
      and mouse? Unplug the second controller mid-level and plug it back within 5 seconds: is it still player 2?
      Unplug it for longer: does player 2 leave cleanly? Plug it in again and press Options / Start: does it join
      again? With one controller and DS4Windows or Steam Input running: no ghost player 2? Online with two players:
      does the game still sign in and connect (players 2-4 play as guests of player 1, named "you(2)")? Can you join
      a friend? Send a report either way (the log says "player 2 joined" / "left").
- [ ] **The second controller, in any order**: play with the first, then press Cross, Square and the stick on the second
      one. Does player 1 stay player 1? Does a notice in the corner say how to join? Then Start on it: does player 2
      join, and does the game go on (no pause)? Player 1's Bluetooth controller off and on again within 5 seconds, and
      after it slept: is it still player 1's? With DS4Windows or Steam Input: no notice, no ghost player, player 1
      never loses control?
- [ ] **Local co-op off and on** (Insert > Controls): with player 2 in a level, turn it off, once with player 1's and
      once with player 2's controller. Does player 2 leave cleanly and the game go on? Turn it on: can player 2 join
      again? Close the game: does the launcher's Controls page show the same choice?
- [ ] Keyboard player, "controllers work while the game is in the background", motion sensitivity.
- [ ] Controls page, Button mapping: change a button, play, change it back.

### Create mode mouse
- [ ] **Mouse in Create mode** is on by default (Controls page, in the menu and the launcher). In Create mode, point at
      things, click, use the wheel, point at the Popit menus. What works, what doesn't?
- [ ] Online co-op (both PCs on this beta): fly the free camera. Does play stay in step for both players?
- [ ] Online co-op in Create: with Online ticked the switch stays usable (the note says "Online: new"). Use the mouse
      to move the cursor and place things. Does the other player see the same (where things land, your Popit
      cursor)? Any "out of step" message or a player dropped? Tell us either way. Up for more:
      `LBPPC_TELEPORT_ONLINE=1` in `beta.env` on both PCs and try teleport: is Sackboy where you sent him for both?

### Recording, F12 report, Discord, save list (all off by default)
- [ ] Recording page: turn on **Video recording (F9)**, press F9, play a bit, F9 again. Does the video play? Sound?
- [ ] About page: turn on **F12 saves a bug report**, press F12 in a level. A zip in `out\reports`?
- [ ] About page: **Discord status from the game** (or the launcher's Discord status, "Playing + where I am")
      with Discord open. Does your status show the place you are in?
- [ ] About page: **Save list with pictures**. Does the save chooser show your saves?

### Intel graphics and laptops (#53, #66, #92, #86, #36)
- [ ] Intel HD / UHD / Iris Xe / Arc: does the game get past the intro and into the first level? Send a report either
      way. If it crashes: first with Frame generation **Off**, then also with the newest driver from Intel's site
      (Windows Update often has an old one), and say which driver version you have.
- [ ] If it runs too slowly: lower the settings on the launcher's Game page (Frame rate 30, Frame generation Off, a
      lower Resolution, an Upscaler). Playable? Turn on **Slow-frame profiler** (Debug page) for the report.

### Upgrading from 0.1.6
- [ ] With a copy of your 0.1.6 `user` folder: are your settings (resolution, upscaler, frame generation, counter)
      kept? Do your saves load?

### Everything from beta 4
All of beta 4's tests still apply (docs/beta-0.1.6.md): fog stripes at 1440p and above, pop-in after Clear shader
cache, frame generation switching, the pod's Earth, voices, online sign-in. Most useful now: does anything that was
right in beta 4 look or behave worse in this beta? Tell us what and where.

## 5. Quick checklist

- [ ] Backed up `user`, installed in a new folder, title bar says 0.2.0-beta3
- [ ] Settings and saves from 0.1.6 still there
- [ ] Starts at 60; Frame rate 30 (original) in the launcher brings 30 back
- [ ] 60 fps offline: smooth, right game speed, switching live works, 30 -> 60 asks for a restart
- [ ] Frame generation on top of 60 / 120
- [ ] A change in the game's menu shows in the launcher after the game closes
- [ ] Upscaler: the list fits your GPU; DLSS / FSR 3.1 (/ FSR 4) at Quality look and run right
- [ ] The new globe logo: sharp on LBPPC.exe, the launcher and the game window
- [ ] Launcher pages (Game, Controls, Extras, Debug): every switch there matches the in-game menu
- [ ] Every menu page opened (tab bar along the top); nothing cut off at your resolution; every row reachable with a
      controller; the three looks
- [ ] PC Settings in the pause menu opens the menu
- [ ] Trophies list and notice; the Trophy key status (with no key, and with your own)
- [ ] Two controllers: player choice sticks; Options / Start on the second adds a second Sackboy, unplugging it
      removes it
- [ ] Create mode: paint with the advanced colour selector, change the background, open the Popit on the moon (#104,
      #40, #74): no crash? Do outlines look closed?
- [ ] Create mode mouse offline and online; the free camera online (tell us if co-op goes out of step)
- [ ] Recording (F9), F12 report, Discord status, save list
- [ ] Co-op at 60 (two PCs, the default), reports from both players
- [ ] Beta 3: real controllers joining and leaving, "no limit" after a hitch, the first start's stutter, every start at
      your frame rate
- [ ] Beta 2: smear with DLSS / FSR in motion, DLSS sharpness, gas around Sackboy, prize bubbles
- [ ] Beta 2 defaults: frame generation Off, the Upscaler your GPU starts with, the setup's Trophies step
- [ ] Anything worse than beta 2, beta 1 or 0.1.6 beta 4
- [ ] One report per test, with which switch was on
