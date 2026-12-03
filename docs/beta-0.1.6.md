# LBPPC 0.1.6 beta 4: tester guide

Thank you for testing! This is a test build of the next LBPPC update. It fixes a lot of the problems you reported,
but nobody has been able to check every fix on a real PC yet. That is your job: try the things below, tell us
what you see, and send a report.

This is a beta. It can have new bugs. Keep your saves safe (step 1 below) and keep your normal LBPPC around.

**What's new in beta 4** (install it the same way, in a new folder; no new setup is needed):
- A crash right at boot (`Game exited with 0x...` a few seconds after start, at `LBPPC-Game.exe+0x4c2b2`) is fixed.
- Red/green picture (#68, #82, #46): the shader cache could pair one effect's settings with another effect's code,
  and the picture then showed the anti-aliasing edge mask (red and green) until the cache was deleted. The cache
  now checks every effect's code when it loads it and never saves such a pair. The shader cache is rebuilt once
  on the first start of beta 4, so the first minutes may stutter.
- Frame generation: the black bars of cutscenes no longer get huge wrong motion.
- New A/B switch for smoke and gas that hug the floor (#43): `LBPPC_FLUID_A=0` (see section 4).
- Climbing and swinging objects that move slower, then snap (#71, #38): with low latency on, a finished frame
  could wait an extra few milliseconds before it went to the screen. Frames now reach the screen on time
  (`LBPPC_FLIP_NOW=0` brings the old timing back). New A/B switch `LBPPC_PRESENT_PACE=24` (see section 4).
- Online (#91): when signing in fails at start (for example the account is still signed in somewhere else, or the
  server is offline), the game now goes on offline instead of saying "Connecting to servers" for ever
  (`LBPPC_SIGNIN_FAIL_OFFLINE=0` brings the old wait back).

**What was new in beta 3**:
- Frame generation (FSR 3.1 and DLSS): the in-between frames are really in between now. Until beta 2 the FSR 3.1
  in-between frame was almost a copy of the next frame (only the UI moved), because the picture without the UI had
  red and blue swapped and the game took nearly all of it for UI. DLSS got the same wrong picture, and its motion
  vectors were far too long. Switches to turn the fixes off: `LBPPC_FG_HUDLESS_ORDER=copy` (the old picture),
  `LBPPC_DLSS_FG_MVEC=pixels` (the old DLSS vectors). Also new since beta 2: the picture before the UI is taken at
  the end of the game's final pass, the depth before the game clears it, and FSR 3.1's own steps wait for each
  other (`LBPPC_FG_HUDLESS_AT=draw`, `LBPPC_FG_DEPTH_AT=display`, `LBPPC_FSR3_BRIDGE_BARRIERS=0` turn those off).
- Launcher friends list: no more automatic sign-ins after shadNet refused the account (#80).
- Set up: a split Google Drive download (eboot.bin missing) now tells you which part is missing (#84).
- Linux: game files are found whatever their capital letters (#52).
- Online: name lookups answered from memory, and requests say what failed (#57).
- Online: levels whose resources the server is missing (Refresh, 404 errors) get them from your own game files
  (`LBPPC_LOCAL_RESOURCES=0` turns it off) (#72).
- Intel HD graphics: a guard against the driver's shader compiler crash (#66, #53) (`LBPPC_DRIVER_FAULT_GUARD=0`
  turns it off).
- Linux (Wine/Proton): sleeps and thread times fixed (#63) (`LBPPC_WINE_SLEEP=0` turns it off).
- The wind test switch from beta 2 (`LBPPC_WIND_TEST`) is gone: it changed nothing the game uses.

**What was new in beta 2** (if you tested beta 1, install beta 2 the same way, in a new folder, and set the game up
again for the Portuguese voices):
- Switching frame generation inside a level no longer crashes.
- Save import accepts the `00000001` folder itself.
- Online page: Show / Hide for the password.
- Portuguese: the story characters speak European Portuguese (new switch `LBPPC_VOICE_PATHS=0` turns it off).
- FSR frame generation no longer pauses itself after a single stutter, or with V-Sync on a 60 Hz screen.
- Launcher translations for the new texts, in all launcher languages.
- The slower-GPU-clock test switch is gone.

## 1. Install it next to your normal LBPPC

Do **not** unzip it over your normal LBPPC folder.

1. **Back up your saves first.** Open your normal LBPPC folder and copy the `user` folder somewhere safe
   (for example your Desktop, renamed to `user-backup`). That folder holds your saves and profile.
2. Unzip `LBPPC-0.1.6-beta4-windows.zip` into a **new** folder, for example `C:\LBPPC-beta`.
   You will get a folder called `LBPPC` with `LBPPC.exe` inside.
3. To play with your own saves, copy your `user` folder (a copy, not the original) into the new `LBPPC` folder,
   next to `LBPPC.exe`.
4. Start `LBPPC.exe` from the new folder. The title bar should say **0.1.6-beta4**.
5. Choose your game folder (and the 1.28 update folder, if yours is separate) and let it set up, the same way you
   did the first time. Sign in again on the Online page if you play online.

Your normal LBPPC is not changed. To go back, just start `LBPPC.exe` from your normal folder.

**Linux (AppImage):** run `LBPPC-0.1.6-beta4-linux-x86_64.AppImage`. Your files live in `~/.local/share/LBPPC`,
the same place as before, so back up `~/.local/share/LBPPC/user` before you start it.

## 2. Test switches (A/B tests)

Some fixes are experiments. For those we want you to play the same thing twice: once normally, once with a switch
flipped, and tell us which one is better. No terminal is needed:

1. In the new `LBPPC` folder, open **`beta.env`** with Notepad (right-click, Open with, Notepad).
   On Linux it is `~/.local/share/LBPPC/beta.env`.
2. Every switch is a line starting with `#`, which means "off". To turn one on, delete the `#` at the start of
   its line. Save the file.
3. Start the game from the launcher as usual. The switch is used from that start on.
4. To go back to normal, put the `#` back (or delete the line), save, and start the game again.

Turn on **one switch at a time**, so we know which one made the difference. You can check which switches were on:
the first lines of the log (Show log, at the bottom of the launcher) say `Test switches: ...`, and that line is in every report.

## 3. Sending reports

After each test, click **Make a report** at the bottom of the launcher. It saves a zip of the game's logs (your
name, IP address and Windows user are taken out) and opens its folder. Send that zip in the beta channel with a
few words: which test, which switch was on, what you saw. Screenshots or a short video help a lot.

## 4. What changed and what to test

### Create mode crash (#40, #73, #74)
Some things in Create mode closed the game. **On, no switch.**
- [ ] Play in Create mode for a while: place and edit things, especially tools and gadgets that draw lines or
      outlines (the ones that crashed for you before).
- [ ] Tell us if the game still closes, and if any line or outline looks wrong.

### Fog stripes at 1440p and above (#39), fire outlines (#42)
At 1440p, 4K and other resolutions above 1080p, fog and glow had stripes. **On above 1080p.**
- [ ] Set the resolution above 1080p, go to the pod and to a foggy or glowing level. Are the stripes gone?
- [ ] A/B: turn on `LBPPC_SCREEN_CONSTANTS=0` (fix off) and compare. Is the fix better?
- [ ] Fire outlines (#42): turn on `LBPPC_SCREEN_CONSTANTS=all` (only that one line) and look at fire. Does the
      outline look right now? Do heat haze or blurs look worse anywhere?

### Pop-in (#76)
Things appearing late, a moment after the rest of the picture. The game now waits a little (up to 8 ms a frame)
for an effect to be ready instead of skipping it. **On.**
- [ ] First, on the launcher's **Debug** page, click **Clear shader cache**, so you see the worst case.
- [ ] Play the same level twice. Is there less pop-in than in 0.1.5? Any new stutter?
- [ ] A/B: turn on `LBPPC_PIPELINE_WAIT_MS=0` (the old behaviour), clear the shader cache again, play the same
      level. Which felt better?

### Missing effects / pipeline problems (#68)
We found a possible cause: an effect that failed to build stayed broken for the whole session. Now it is built
again once, the effects in use are built first, and old shader caches are rebuilt once. **On, no switch.**
- [ ] The first start after installing can take a little longer (shader caches are rebuilt once). That is normal.
- [ ] If you had #68 before: play the same place. Does it still happen?
- **Red/green picture (#68, #82, #46, new in beta 4):** the shader cache now checks each effect's code against
  the settings it was saved with, and the cache is rebuilt once on the first start (the first minutes may stutter).
  - [ ] If the red/green picture still happens: click **Make a report**, and also copy the log lines that start
        with `Pipeline cache:` (Show log) into your message.

### Particles, smoke and gas in strong wind (#43)
Particles behaving strangely in strong wind, smoke and gas that hug the floor. **Not fixed yet.** New A/B switch
in beta 4: `LBPPC_FLUID_A=0` removes the gas clouds' built-in downward pull.
- [ ] If you see it, send a report with the level name and a short video, and say which GPU and driver you have.
- [ ] A/B: play the same place with `LBPPC_FLUID_A=0` turned on. Does the smoke or gas still hug the floor?
- (The slower-GPU-clock switch from beta 1 is gone from `beta.env`: your tests showed it made no difference.
  Thank you!)

### Climbing and swinging objects: slower, then snap (#71, #38, new in beta 4)
With low latency on, a finished frame could wait an extra few milliseconds before it went to the screen, so
climbing, swinging or physics objects looked slower for a moment and then snapped ahead. Frames now reach the
screen on time. **On.**
- [ ] Climb, swing and push physics objects. Do they still move slower, then snap?
- [ ] A/B (if it still happens): turn on `LBPPC_PRESENT_PACE=24`. It holds each frame a little before it is shown
      (evens the timing, adds some input delay). Did it help? Tell us your monitor's refresh rate and whether
      V-Sync, G-Sync or FreeSync is on.
- [ ] A/B (only if something got worse in beta 4): `LBPPC_FLIP_NOW=0` brings back the old frame timing.

### Switching frame generation inside a level (crash)
Changing frame generation (Off / FSR 3.1 / DLSS) in a level could crash, most often going from DLSS to Off.
**Fixed in beta 2, on, no switch** (we could make it crash here, and it no longer does; it still needs your long
runs to be sure).
- [ ] In a level, switch between Off, FSR 3.1 and DLSS several times. Any crash? Send a report if so.

### Frame generation in-between frames (new in beta 3)
The frames that frame generation adds were nearly copies of the next real frame: on a recording at quarter speed
only the UI moved in between. Now they are real in-between frames. **On.**
- [ ] Turn on FSR 3.1 frame generation and play a level with camera movement (or the Stitchem Manor movie).
      Does motion look smoother than in beta 2? Any ghosting (double edges), flicker or wrong colours?
- [ ] Same with DLSS frame generation (GeForce RTX 40 or newer). Is it still blotchy? Where?
- [ ] A/B (only if something looks wrong): `LBPPC_FG_HUDLESS_ORDER=copy` (both FSR and DLSS as in beta 2),
      `LBPPC_DLSS_FG_MVEC=pixels` (DLSS vectors as in beta 2).
- [ ] Does frame generation still switch off when you pick up a bubble or a speech bubble shows?
- Known: with FSR 3.1, fast moving things are blended between the two frames (a little ghosting) rather than moved;
  better motion vectors are still being worked on.

### Online: missing level resources, names (#72, #57)
- [ ] Play community levels that showed missing objects or 404 errors on Refresh. Do they load now?
- [ ] A/B: `LBPPC_LOCAL_RESOURCES=0` (as in beta 2).

### Intel HD graphics, Wine (#66, #53, #63)
- [ ] Intel HD graphics: does the game get past the start now? `LBPPC_DRIVER_FAULT_GUARD=0` turns the guard off.
- [ ] Linux with Wine/Proton: smoother timing? `LBPPC_WINE_SLEEP=0` turns the fix off.

### FSR frame generation pausing itself (new in beta 2)
FSR frame generation could switch itself off for a while after one stutter, or all the time with V-Sync on a
60 Hz screen. Now it only pauses when the picture stays behind for 2 seconds (with V-Sync: only when the game
falls below its frame cap). **On, no switch.**
- [ ] Play with FSR 3.1 frame generation for a while. Does it stay on through a single stutter (loading, a
      busy moment)?
- [ ] If you have a 60 Hz screen: turn V-Sync on, FSR 3.1 frame generation on. Does it stay on?

### The pod's Earth (#75)
The Earth in the pod moving or behaving oddly. **Experiment.**
- [ ] Look at the Earth in the pod normally, with your controller lying still on the desk.
- [ ] A/B: turn on `LBPPC_MOTION_SENSORS=0` (the controller's motion sensors off). Does the Earth behave now?
      Tell us which controller you use.

### Voices: French (#41) and other languages (#35)
French voices were missing or wrong. In Spanish, German and 13 more languages the characters were silent when
your copy has no recordings for that language; now they speak English, with the text still in your language.
**On.** These two fixes change files during setup, so **set the game up again** after installing (or after
flipping their switches): in the launcher press **Set up...** next to the game folder and go through it again
with your game (and 1.28 update) folder.
- [ ] Play in French: do the characters speak French?
- [ ] Play in another language your copy has no voices for: do the characters speak (in English)? Listen to the
      characters in the story (Newton, the Marlowe cutscenes), not the menus or tutorial videos: the US copy has the
      narrator and tutorial voices in every language, so those stay in your language.
- [ ] Portuguese (new in beta 2): play in Portuguese. Do the story characters speak European Portuguese? A few
      lines (from the character pack) stay in English; that is expected.
- [ ] A/B (only if something sounds wrong): `LBPPC_VOICE_HASH_FIX=0` turns the French fix off,
      `LBPPC_VOICE_FALLBACK=0` the English-voices fix, `LBPPC_VOICE_PATHS=0` the Portuguese fix. Set the game up
      again after changing them.

### Online: "error 6" (#60)
Signing in could fail with shadNet error 6, and stay stuck saying you were already signed in. Now the game and the
launcher's friends list quietly try again for up to 90 seconds. **On, no switch.**
- [ ] Play online, quit, start again quickly. Does it sign in (maybe after a short wait)?
- [ ] Is the friends list in the launcher OK?

### Online: stuck on "Connecting to servers" (#91, new in beta 4)
When signing in failed at start (the server said the account was already signed in, or the server was offline),
the game showed "Connecting to the LittleBigPlanet 3 server" and never got past it. Now it goes on offline, as if
you had chosen to play offline, and signs in later when a retry works. **On.**
- [ ] If sign-in fails for you: does the game reach the pod and play offline now?
- [ ] A/B (only if something got worse): `LBPPC_SIGNIN_FAIL_OFFLINE=0` brings back the old wait.

### Crash fixes
Three crash fixes, all **on**: a crash right at start on some PCs, a rare crash in the game's event handling, and
extra checks for crash reports. Nothing to test on purpose: just play, and send a report if the game closes.

### Launcher
- **Save import (fixed in beta 2):** choosing the `00000001` folder itself (the one with the `bigfart`,
  `littlefart` and `playfart` files) used to say there was no save in it. Now it finds the save around it.
  - [ ] If you import a PS4 save: try choosing the save folder, and the `00000001` folder inside it. Both should
        work.
- **Online page, Show / Hide:** shows the password you typed, to check it for typos.
- **Debug page, Clear shader cache:** deletes the game's shader cache; the game builds it again on the next start
  (slower first minutes, then normal).
- **Game file check:** clearer messages when the game files are not right. When the game starts, the first lines of
  the log say what was found. What they mean:
  - `Game files: all present`: all good.
  - `... voice files are missing or different`: voices in a language other than English. Only a note, the game
    plays, and speaks English where a recording is missing.
  - `Game files: N missing, N the wrong size ...`: the lines below name each file. Extract the game and the 1.28
    update again.
  - `... named with other capital letters`: rename the files as the game names them (Linux tells capital letters
    apart), or extract with a tool that keeps the names.
  - `eboot.bin is still encrypted`: the game came straight from the PlayStation Store; dump it from your own PS4.
  - `eboot.bin isn't the one of LittleBigPlanet 3 1.28`: choose the 1.28 update folder.
  - Also tell us if the check complains about a copy that you know is fine.
- **When the game closes by itself**, the log now ends with `Game exited with 0x...`. That code helps us a lot:
  please always send a report after a crash.

## 5. Quick checklist

- [ ] Backed up `user`, installed in a new folder, title bar says 0.1.6-beta4
- [ ] Set up the game again (voices)
- [ ] First start: the log says `Game files: all present` (or a note you understand)
- [ ] Create mode: no crash
- [ ] Above 1080p: fog without stripes (A/B `LBPPC_SCREEN_CONSTANTS`)
- [ ] Clear shader cache, then pop-in test (A/B `LBPPC_PIPELINE_WAIT_MS=0`)
- [ ] Pod Earth (A/B `LBPPC_MOTION_SENSORS=0`)
- [ ] Smoke or gas hugging the floor (A/B `LBPPC_FLUID_A=0`)
- [ ] Climbing/swinging objects: no slower-then-snap (A/B `LBPPC_PRESENT_PACE=24`; refresh rate and sync)
- [ ] No red/green picture (if you had it: report plus the `Pipeline cache:` lines)
- [ ] Voices in your language
- [ ] Online sign-in and friends list; a failed sign-in goes on offline (no endless "Connecting")
- [ ] Frame generation switched a few times inside a level: no crash
- [ ] FSR frame generation stays on after a stutter, and with V-Sync on a 60 Hz screen
- [ ] Frame generation (FSR 3.1, DLSS): smoother, no wrong colours; DLSS not blotchy
- [ ] Community levels that had 404s on Refresh
- [ ] Save import (if you have a PS4 save): the `00000001` folder works too
- [ ] One report per test, with which switch was on
