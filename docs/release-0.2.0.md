# LBPPC 0.2.0

**Draft: not published**

<!-- DRAFT for Ethan: check every line against the final 0.2.0 build and the 0.2.0 beta 1 to 3 test results before
     publishing, fill in the tester names, and delete this comment. -->

LBPPC 0.2.0 is our biggest release yet: a 60 fps mode, a much bigger in-game menu, trophies, video recording, local
players, the mouse in Create mode, and every fix from the 0.1.6 betas (0.1.6 was never released on its own, so all of
it is here).

The game now runs at **60 fps by default**, online too (30, as on the PS4, is one choice away: Frame rate **30
(original)** in the launcher or the in-game menu). DLSS, FSR 3.1 and FSR 4 upscaling are new: if you never chose an
Upscaler, DLSS starts on at Quality on NVIDIA RTX cards (FSR 4 on AMD Radeon RX 9000 where your driver offers it).
Frame generation starts Off, the mouse in Create mode On (for everyone, once); the other new extras are off until you
turn them on.

## Before you play

- **Set the game up again once.** In the launcher, press **Set up...** next to the game folder and go through it
  with your game (and 1.28 update) folder. The voice fixes below change files during setup.
- **The first start is slower.** The shader cache is rebuilt once, so the first minutes may stutter. After that it is
  back to normal.
- Your settings and saves are kept in your `user` folder. Back it up before you update, to be safe.

## What's new

### The in-game menu

Open it with **Insert** on the keyboard, or **L3 + R3** on a controller, or from the game's own pause menu: **PC
Settings**, under Quit Game (Circle or Esc brings you back to the pause menu). The pages are tabs along the top:

- **Frame rate:** 30 (the original game), 60 (the default), 120, match your display, or no limit. See "Higher frame
  rates" below.
- **Display:** display mode, window size, monitor and exclusive mode, changed while you play. These apply to the
  running game; the launcher's Display settings still choose how the game starts.
  The Picture rows (bloom) are on this page too.
- **Controls:** which controller is which player, the keyboard player, controllers that keep working while the game
  is in the background, motion sensitivity, button mapping, and the mouse in Create mode.
- **Stats:** new items (GPU 3D engine, driver video memory, upscaler, your PC's total RAM), plus the stats'
  corner, size, opacity and layout. The stats show while this page is open, so you see each change at once.
- **Game:** your trophy list with pictures (a notice shows in the corner when you earn one), the save list with
  pictures, Discord status, mute in the background, and the menu look.
- **Capture:** video recording (F9), the free camera (online too) and teleport (offline for now), and, for bug hunting, the F12 bug
  report and effect capture (F10).
- **About:** the version and the credits.

**A new look.** The menu now looks like the launcher (night blue felt, lime stitching, cardboard tags) and is made
for a controller: up / down moves between settings, left / right changes them, L1 / R1 changes page, Circle closes.
A strip at the bottom explains the setting under the cursor and says when it applies (at once, after a restart, or
why it is greyed out). Other looks: Game > Menu look has LBPPC, Blueprint and Plain.

The menu is in English for now.

### Higher frame rates (60 by default, online too)

- **60 is the default.** Choose 30 (the original game), 120, your display's rate or no limit on the **Frame rate**
  page. The game itself still steps 30 times a second, so it plays at the right speed; the extra frames are drawn in
  between. If you chose 30 yourself, it stays 30.
- **A change from 30 to a higher rate applies after you restart the game.** The menu tells you when a restart is
  needed.
- **No limit** climbs back after a hitch instead of staying at 60.
- **If a session starts at 30** although you chose 60 ("LBP3 60fps: unavailable" in the log), close the game, start it
  again and send the log. <!-- a fix is in since 56a01b1, after the d657f0c packages (2 of 5 starts failed); proven by the
  deterministic test only, real starts not run yet: remove this line once they pass -->
- **Frame generation works on top of it:** at 60 with FSR 3.1 or DLSS frame generation you get up to 120 frames a
  second on a fast enough display. Frame rate and frame generation are two separate settings, in the launcher and in
  the menu. **Frame generation is now Off by default** (the game's own 60 needs no generated frames, and those made
  Sackboy look slightly blurred when idle).
- **Online too:** co-op runs at your frame rate. If online play at 60 gives you trouble, the line
  `LBPPC_60FPS_ONLINE=0` in `beta.env` keeps online games at 30.
- **Your in-game choices stay:** a frame rate or frame generation you change in the game's menu is what the launcher
  shows and uses after the game closes.

### Upscalers: DLSS, FSR 3.1 and FSR 4

- One **Upscaler** choice in the launcher's Game page and the in-game menu's Display page: Off, FSR 1, FSR 3.1, FSR 4
  or DLSS, with **Quality** beside it (Native AA, Quality, Balanced, Performance).
- With FSR 3.1, FSR 4 or DLSS the game draws the level smaller and the upscaler brings it up to your Resolution, with
  the game's menus and text drawn sharp at full size. It runs lighter, and it smooths edges. Native AA keeps the full
  size and only smooths.
- **FSR 3.1** runs on any GPU, **DLSS** on NVIDIA RTX, **FSR 4** on AMD Radeon RX 9000. What your PC can't run is
  named so in the list, with the reason.
- In the menu you can switch between FSR 3.1, FSR 4 and DLSS while you play; Off and FSR 1 apply after a restart.
- It works together with frame generation and 60 / 120 fps. FSR 1 is still there, as before.
- **On by default where your GPU has a good one:** if you never chose an Upscaler, DLSS on NVIDIA RTX and FSR 4 on
  AMD Radeon RX 9000 (where your driver offers it; the game checks at its first start) start on at **Quality**: at
  the default 1920 x 1080 the scene is drawn at 1280 x 720 and brought up to 1920 x 1080. Other GPUs start with it
  Off. Any choice you make stays.
- **DLSS uses the DLSS 4.5 model** by default and is now sharpened, with its own Sharpness (0.50; FSR keeps 0.30).
  `dlss_model=1` in `lbppc.ini` gives NVIDIA's own model choice instead.
- With FSR 3.1, FSR 4 or DLSS on, things that move by themselves (Sackboy, grass, cloth, moving objects) give the
  upscaler their own motion, so they no longer smear while you move.

### Other new features

All of these but the Create mode mouse and trophies are **off by default**. Turn them on (or off) in the in-game menu
or in the launcher (its Extras and Controls pages). You never need to edit a file.

- **Create mode mouse** (on by default): point, click and scroll in Create mode with the mouse, offline and online.
  Online is new: if co-op goes out of step with it, tell us (`LBPPC_MOUSE_ONLINE=0` in `beta.env` makes it offline
  only). Turn it off on the Controls page.
- **Video recording (F9):** F9 starts and stops. Videos go to the `videos` folder in your LBPPC `user` folder.
- **Effect capture (F10):** saves a capture of what the game drew, for bug reports. It goes to the `captures`
  folder in your `user` folder.
- **F12 bug report:** saves one zip of what the game was doing. It has no logs and no passwords, and a picture only
  if you ask for one. Nothing is sent anywhere.
- **Discord status from the game:** the game itself tells Discord where you are.
- **Save list with pictures:** the game's save chooser shows your saves with pictures.
- **Two to four players on one PC** (#45, new and still being tested), no setup: press **Options / Start** (or
  PS / Guide) on another controller in the game and it joins as the next player, as on a PS4; unplug it or turn it
  off and that player leaves after 5 seconds, unless it comes back. Player 1 keeps the keyboard, the mouse and
  the first controller used, as long as it is connected (a notice tells the second player how to join), and the in-game **Players** page chooses which controller is whose. Online, the extra players
  play as guests of player 1's account (as on PS4); their own scores and trophies are not kept online. **Local co-op**
  (launcher: Controls; in the game: Insert > Controls) turns joining off; any controller then plays as player 1.
- **Trophies** are on: you earn them in the game and see them on the Trophies page. Your own PS4 trophy key
  (launcher: Extras > Menus and trophies > **Trophy key**) adds their names, descriptions and grades; the launcher
  says whether the key fits your game. It stays on your PC and is never in logs or reports. The setup now ends with
  an optional Trophies step that explains this and offers the same key field (Skip is fine).

### Coming from LittleBigPlanet 3 PC 0.1.1 or older?

The launcher can bring over your settings (`lbp3.ini`) and saves from such an install: in the launcher's save file
list, choose **Import from LittleBigPlanet 3 PC...**.

## Fixes

### Crashes

- **Create mode:** some tools and gadgets that draw lines or outlines closed the game (#40, #73, #74). They now
  draw normally.
- **Switching frame generation inside a level** (Off, FSR 3.1, DLSS) could close the game, most often going from DLSS
  to Off.
- **A crash right at boot**, a few seconds after the start.
- **A rare crash in the game's event handling**, and a crash at start on some PCs.
- **Intel HD 620/630** (#66, #53): the graphics driver's shader compiler could crash the game at the first gameplay.
  The game now catches that crash and goes on; the effect it was building is left out.
- **The game could stop with a graphics error a few seconds after opening the Trophies page.**
- **A possible crash while the game closes** with DLSS: DLSS is now shut down before the graphics device.
- **A timing clash with NVIDIA Reflex while resizing the window.**

### Picture

- **Red and green picture** (#68, #82, #46): the shader cache could mix up two effects, and the picture then showed
  red and green edges until the cache was deleted. The cache now checks every effect when it loads it and never saves
  such a mix-up.
- **Striped fog and glow** at 1440p, 4K and other resolutions above 1080p (#39).
- **Pop-in** (#76): effects that appeared a moment late now wait a little (at most 8 ms a frame) until they are
  ready, instead of being skipped.
- **Missing effects** (#68): an effect that failed to build once stayed missing for the whole session. It is now
  built again, and the effects in use are built first.
- **Gas in front of Sackboy:** gas and smoke behind Sackboy and other creatures were drawn over them. Gas now stops
  at their outline; gas that is really in front of them still shows.
- **Fewer texture reloads:** the game no longer copies images back and forth that a clear overwrites anyway (about
  2 ms of GPU work a frame less at 4K).
- **Shorter hitch when the game takes a picture**, for example when you collect a prize bubble.
- **Climbing and swinging objects that moved slower, then snapped** (#71, #38): with low latency on, a finished frame
  could wait a few extra milliseconds before it reached the screen. Frames now reach the screen on time.

### Frame generation

- **The in-between frames are real in-between frames now**, with FSR 3.1 and DLSS. Before, they were almost copies of
  the next frame, so motion did not look smoother. DLSS also got motion that was far too long.
- **FSR 3.1 frame generation no longer pauses itself** after a single stutter, or all the time with V-Sync on a 60 Hz
  screen. It now pauses only when the picture stays behind for 2 seconds.
- **Cutscene black bars** no longer get huge wrong motion.

### Voices

- **French** (#41): in the US copy, French voices were missing or wrong. The characters now speak French.
- **Portuguese:** the story characters now speak European Portuguese. A few lines from the character pack stay in
  English.
- **Spanish and other languages** (#35, #93): when your copy has no character recordings for your language, the
  characters now speak English, with the text still in your language. Menus and tutorial videos keep the narrator in
  your language, as on the PS4.

### Online

- **Stuck on "Connecting to the LittleBigPlanet 3 server"** (#91): when signing in failed at start (for example the
  account was still signed in somewhere else, or the server was offline), the game waited for ever. It now goes on
  offline, and signs in later when a retry works.
- **"Error 6"** (#60): signing in could fail and stay stuck saying you were already signed in. The game and the
  launcher's friends list now quietly try again for up to 90 seconds.
- **Missing objects in community levels** (#72): when the server is missing a level's resources and your own game
  files have them, the game now uses yours.
- **Author names** (#57) are looked up much less often, so the game no longer waits on the server for names that
  don't exist.

### Launcher

- **Friends list lock-out** (#80): after a wrong password, the friends list kept signing in with it, so the lock-out
  never ended. It now waits until you change the account, the game closes, or you add or remove a friend.
- **Split Google Drive downloads** (#84): when `eboot.bin` is missing because Google Drive split the download into
  several zips, Set up now says which part you have. Extract all the parts into the same folder.
- **Clearer game file check:** when something is wrong with your game files, the launcher says what and what to do.
  Voices missing in a language other than English are only a note now.
- **Save import** works when you choose the `00000001` folder itself, too.
- **Clear shader cache** on the Debug page: if effects look broken, this deletes the shader cache, and the game
  builds it again on the next start.
- **Show / Hide** next to the password on the Online page.
- **"Game exited with ..."**: when the game closes by itself, the log now ends with a code that tells us how it
  ended. Please send a report (**Make a report**, at the bottom of the launcher) after every crash.

### Controllers

- **Controllers in the background** should now work for button presses while another window has the focus. <!-- not
  tried with a real controller: check the beta 3 reports --> Please check.

### Linux

- **Game files are found whatever their capital letters** (#52), so imported DLC shows up in the Popit.
- **Wine / Proton** (#63): smoother timing.

## Changes

- The default frame rate is now 60, online too. If you chose 30 yourself it stays 30 (a 30 that an earlier beta's
  launcher wrote by itself becomes 60 once).
- **Frame generation is Off by default.** The DLSS frame generation every launcher before 0.2.0 picked by itself is
  turned Off once; FSR 3.1 you chose stays, and DLSS you pick again after the update stays too.
- **The Upscaler starts on where your GPU has a good one** (DLSS on NVIDIA RTX, FSR 4 on AMD Radeon RX 9000 where it
  runs; at Quality), if you never chose one; otherwise Off. Your own choice, FSR 1 and its Quality included, stays.
- **The mouse in Create mode is on for everyone:** on by default, and turned on once for existing players (the
  game before 0.2.0 saved it off whether you chose that or not). Turn it off on the Controls page and it stays off.
- **Local players:** player 1 plays from the start; others on the same PC join by pressing Options / Start (or
  PS / Guide) on their own controller. There is no number of players to set.
- Dive In stays off, and Discord status from the game, recording and the F12 report are all off. The Resolution of a new install is 1920 x 1080, as before.
- The in-game menu is bigger, has seven pages and a new look (see above). If you used the old default look you are
  moved to the new one once; Plain is the old one.
- **A new logo:** a stitched globe, on LBPPC.exe, the launcher, the game window and the Linux AppImage.

## Known issues

These are still open. Reports help:

- **Laptops and built-in graphics** may not keep up at 60. Lower your settings on the launcher's Game page: Frame
  rate **30 (original)**, Frame generation **Off**, and a lower Resolution (an Upscaler brings the picture up to your
  screen). A lower Resolution helps the most. An Upscaler at **Balanced** or **Performance** runs lighter than the
  default Quality.
- **Particles, smoke and gas in strong wind** (#43) can behave strangely.
- **Climbing:** Sackboy can sometimes jump to another spot while climbing, and hop on some ground. The timing fix
  above may help; tell us if it still happens.
- **FSR 3.1 frame generation:** fast-moving things can show a little ghosting.
- **Co-op:** a session can still end with "Connection has diverged" (#34), or get stuck joining a friend.
- **Two to four players on one PC** (#45) is new: tell us how it goes. Online with more than one player on a PC is
  not tested yet.
- **Ultrawide** (#98): the button prompts at the bottom of the screen are still stretched sideways on 21:9 and 32:9
  screens. The rest of the interface is laid out for the wide screen.
- **Upscalers** are new: ghosting behind fast movement and FSR 4 (only tested without an RX 9000 so far) need your
  reports.
- **New launcher texts** are in English until they are translated.
- **The save list with pictures** is new and has had little testing.

## Credits

LBPPC is made and owned together by its team, as equals: **Ethan**, **sethlikepie** and **Emre_exe**.

Thank you to the testers of the 0.1.6 and 0.2.0 betas, and to everyone who sent reports, screenshots and videos:
<!-- names -->.

LBPPC builds on the work of **sgdc3**, **FelipePrado0**, **cuesta4**, **eltutz** and **IFreemz**, and of the
projects listed in the README's credits: bbport, the Bloodborne PC port, shadPS4 and shadNet, Awaken's online code,
and Refresh. Their licences and notices are in the README and LICENSE files.
