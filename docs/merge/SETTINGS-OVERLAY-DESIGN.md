# PC settings: one entry in the game's Settings screen that opens our overlay, with a new look

Design only (2026-11-30, branch `merge-lbp3pc-b4`). Nothing here is built. No game or launcher was started for it and
no picture was viewed: every statement about behaviour comes from reading the code, or from the M-R11 / M-R12 launch
notes in `G1-NOTES.md` where said.

The request: the PC section inside the game's own pause > Settings screen (PR #31) is not descriptive and often seems
to change nothing. Pressing PC settings there should open our own overlay menu (Insert / L3+R3), which gets a look that
fits LBPPC, and every entry in it is described and either takes effect or says plainly when it will.

## Summary of the recommendations

| | Recommendation |
|---|---|
| A. Where | Replace the 14-line PC section with ONE button, "PC settings", in the game's Settings screen. It opens the overlay. The game's own sections are untouched. `LBPPC_GAME_SETTINGS=0` still leaves the screen as the original game. |
| B. How | The press only sets a request flag (game thread). The present thread opens the menu on its next frame. Input blocking and the return to the game's screen use what the overlay already has. |
| C. Cause | Two real faults and several lines that cannot show an effect where they are pressed. See section C. The worst one is in the launcher and also hits the overlay. |
| D. Look | A fifth look, `menu_style=4`, in the launcher's own palette (night felt, lime stitching, cardboard tags, Fredoka), drawn by code. It becomes the default. No game assets at all. |
| E. Build | 10 steps, one game launch at the end, plus Ethan's eyes on the result. |

## A. Where the entry lives

### Option 1 (recommended): one button in the Settings screen
`scripts/settings_menu.py` keeps its way of adding code in front of the Display section, but `LINES` becomes one
button. The 14 lines, the check boxes and the second hook go.

- Label: `PC settings`. Description pane (the game's own pane beside the list, as today):
  "Frame rate, frame generation, the window, controllers, the performance counter and more. Opens LBPPC's own menu;
  it also opens at any time with <the openers>." The openers text comes from the overlay (`MenuOpeners()`: Insert /
  L3+R3 unless the launcher's Controls page changed them), so the pane never names a key that is switched off.
- Shape: the section heading stays ("PC", opens like the game's other sections) with the one button inside it. This is
  the shape that already ran in M-R12, so the script edit is the tested one with fewer lines. A button with no heading
  (one press less) is nicer but is a new script shape: step 3 builds it behind `LBPPC_GAME_SETTINGS=2` and the single
  launch in step 10 tries it; if the log shows it drawn and pressed without a script error it becomes the default
  shape, else the heading shape stays.
- Why not keep some lines next to the button: two places that change the same value is how the current section got out
  of step with the overlay (no greyed-out state, no restart button, no live status). One place, one set of words.
- The check-box hook (`pc_settings_checked_install`, call site `0x82304b`) is no longer needed and is removed. One
  patch site fewer; `CLASH.md` "PR #31 hook" gets a line saying so. The Translate hook (`quit_menu_install`) stays: Quit
  Game uses it.
- Off switch: `LBPPC_GAME_SETTINGS=0`, unchanged (`quit_menu.py prepare`): the Settings script is not edited at all.

### Option 2 (not recommended): hook the pause menu's Settings button
The pause menu's Settings button would open the overlay directly. The game's music, sound, subtitle and display
settings would then need a way back in: either a "Game settings" row in the overlay that opens the game's screen (we
would have to call into the game's script from our side, on its thread, at a safe moment: new patch work with a new
risk online), or a second button added to the pause menu (a second edit of the `Start_Menu` script next to Quit Game).
It is more patching for one press saved, and a failure hides the game's own settings. Not worth it.

## B. Opening the overlay from a script press

What exists today (read in the code):
- The game's script calls `LAMS.Translate(ACTION + n)` on the game's own thread. `probe.c quit_menu_translate` passes
  it to `bbgpu_settings_menu_text` (`bbport_game_menu.cpp`).
- The menu is ImGui, drawn by the present thread in `BbOverlay::Render` under `imgui_mutex`. `SetOpen` touches
  `ImGui::GetIO()`, so it must run under that mutex. (`SetMenuOpen`, used by the menu file on the window thread, calls
  it without the mutex today: a small existing race, fixed by the same change.)
- While `BbOverlay::CapturesInput()` is true, `runtime_pad.c` gives the game a neutral pad and keyboard for every
  local player, and sets `hold_after_capture`: after the menu closes, buttons still held stay hidden from the game
  until they are released.

Design:
1. **Request, not call.** New tiny file `gpu/shim/bbport_menu_request.h/.cpp`: one `std::atomic<int>` with
   `Request(int open)` (1 open, 0 close, -1 toggle; any thread) and `Take()` (present thread). No ImGui in it, so
   `game-menu-test` links it. The press in `bbport_game_menu.cpp` calls `Request(1)`: **open, never toggle**, so a
   press seen twice (a held button, a repeated layout pass) cannot open and close it.
2. **Present thread opens.** `Visible()` also returns true while a request is waiting. `Render`, under `imgui_mutex`
   and before `NewFrame`, takes the request and calls `SetOpen`. `SetMenuOpen` (menu file) goes through the same
   request. If the overlay never initialised, the request is dropped and logged once.
3. **Game input while open.** Nothing new: from the next pad sample the game sees neutral input. The Cross press that
   opened the menu was not sent to ImGui (events are only fed while open), so it does not click anything in the
   overlay; its release is harmless.
4. **Closing.** Circle, Esc, the opener key or combo, or the Close button. `hold_after_capture` already hides the
   closing button from the game until it is let go, so Circle does not also back out of the game's Settings screen,
   and Esc / Enter do not reach it either (the keyboard goes through the same button mask). The game's Settings
   screen was never closed: it is still drawn underneath with its cursor on the PC settings button, so the player is
   exactly where they were, with controller and keyboard.
5. **Page shown.** The last page used (`menu_tab`), as with Insert. A first-ever open lands on Frame rate.
6. **Log lines (no pictures needed to test):** "PC settings (game menu): button shown" (once), "PC settings (game
   menu): pressed, menu asked to open", "Menu: opened (game menu)" / "Menu: closed".

Online and co-op:
- Online the pause menu does not stop the game, and neither does the overlay (same as Insert today): the player's
  Sackboy stands still while it is open. The overlay shows one line in its footer while online: "Online: the game
  keeps running while this menu is open." Rows that are fixed online say so (table in C).
- The invitation box is not drawn while the menu is open (`Render`). Kept; the box appears when the menu closes.
- Local co-op: every local player's pad is neutral while the menu is open (existing rule), and any connected pad
  can drive the menu (the script press does not tell us which player pressed). Kept as is.
- Nothing in this change touches what the simulation reads: one script button, one Translate key, no new image patch.

## C. Why the PC section's lines "don't change the settings"

The lines do write the same `BbSettings` values and save `lbppc.ini` (M-R12's launches logged every press and saw the
file change). What goes wrong is after that. Found in the code:

**C1. The launcher writes its old values back when the game closes (real fault; hits the overlay too).**
`launcher/lbppc_launcher.py`: `finished()` calls `refresh_game()`, which calls `store()`, which calls
`save_settings()`. `_save_settings` rewrites `frame_gen=` and `frame_rate_limit=` in `lbppc.ini` from the launcher's
own lists. Those lists were filled when the launcher started (`load_settings`, the only place that reads the two keys
back) and are never re-read. So: change Frame rate or Frame generation in the game, close the game, and the launcher
puts its earlier values back at once; Play does the same again. The only frame-rate value that survives is one the
launcher's list lacks ("custom"). For the Frame rate line this is the whole story: started at 30 it says "(after a
restart)", and the restart then comes up with the old value. The overlay's "Apply and restart" works only because it
restarts through `run.py` without passing the launcher; the value is still lost when that session ends.
Not run, read only; a unit test in step 1 shows it.

**C2. Frame rate cannot change in a session that started at 30 (by design, but the section has no way to act on it).**
The extra-frame hooks go in at start (`FrameRateNeedsRestart`). 30 is the default, so for most players every press
only stores a number. The overlay has an "Apply and restart" button for this; the game's screen does not.

**C3. Lines that do nothing where they are pressed, and do not say so.**
- Multiplier: `Press` returns at once unless DLSS frame generation offers more than 2x (GeForce RTX 50 only). On every
  other PC the line is dead but looks pressable. The overlay greys it out.
- Fit to display refresh: only matters while frame generation is on. Not greyed in the section.
- Frame generation: live (M-R11 measured 120 presents a second after the press), but menus are not generated, so
  nothing is visible while the pause menu is up.
- Frame rate online: the press is ignored ("30 (online)").
- Mute in the background: only audible after switching to another window.
- The eight counter boxes work live; they are the lines that do change something.

So of 14 lines, 8 visibly work, and the two a player most wants (Frame rate, Frame generation) are stored and then
lost through C1.

**Does the overlay have the same problems?** C1: yes, the same. Also two of its own:
- **The counter is hidden while the menu is open** (`Render`: `if (ReadoutsOn() && !menu_open) FpsCounter()`), so
  ticking a counter box shows nothing until the menu closes.
- **Descriptions are mouse-only.** `Hint()` draws a "(?)" with a hover tooltip; a controller cannot focus it. Many rows
  have no hint at all.

### Every overlay entry: what happens, and what the overlay must say

"Says" is the short status the row or the description strip shows (section D). Live = takes effect at once and is
saved. Entries marked (check) are from header comments, not traced to the reader: step 4 confirms each with a grep
before its wording is fixed.

| Page (today) | Entry | Applies | The overlay must say |
|---|---|---|---|
| Frame rate | Frame rate | Live if this session started above 30 and offline. After restart if it started at 30. Fixed at 30 online. Lost at close through C1 until step 1. | Started at 30: amber "After a restart" + the Apply and restart button. Online: greyed, "30 online". |
| Frame rate | Custom limit | As Frame rate | As Frame rate |
| Frame rate | Frame generation | Live. Lost at close through C1 until step 1. Unsupported providers greyed. | "Shows in the game, not in menus." DLSS greyed with "needs a GeForce RTX 40 or 50". |
| Frame rate | Multiplier | Live, only with DLSS on RTX 50 | Greyed otherwise: "2x with FSR 3.1 and RTX 40". |
| Frame rate | Fit to display refresh | Live, only with frame generation on | Greyed while frame generation is off. |
| Picture | Drawn at / shown at | Information | Unchanged; "Resolution is set in the launcher". |
| Picture | Bloom | Live | "Applies at once." |
| Picture | Temporal upscaling, reactive mask (development, `LBPPC_UPSCALER_MENU=1`) | Hidden for players | Stays hidden. Not part of the new look's pages. |
| Display | Display mode, Window size, Monitor, Exclusive mode | Live, this session only (not saved by design) | "For this session. The launcher's Display and Resolution choose how the game starts." |
| Display | V-Sync (`lbppc.ini vsync`, on by default) | Live: the swapchain is recreated with the new present mode (on: Mailbox, as before; off: Immediate) | "Applies at once." Greyed while VRR (needs V-Sync) or `BB_PRESENT_MODE` decides, with the reason. |
| Camera | Free camera, Hide HUD, Lock, Pause, Controller flies, FOV, Speed, Look sensitivity, Back to game camera | Live, only in a session with the camera hooks (`LBPPC_FREECAM=1` or started above 30), never online | Without the hooks: one greyed line, "Not on in this session", and the rows are not listed. |
| Camera | Teleport slots, Teleport to camera | As free camera | As free camera |
| Controls | Mouse in Create mode (+ buttons, menus, cursor speed) | Live in a session with the hooks. Otherwise after restart (`frame_rate_env.py create_mouse` installs them at start when `mouse_create=1`). Off online. | Without the hooks: amber "After a restart". Online: "Off online". |
| Controls | Button mapping, Reset controller / keyboard | Live (writes `input.ini`, reloads) | "Applies at once." |
| Players | Controller per player, Keyboard and mouse player | Live (check) | "Applies at once." |
| Players | Controllers work in the background | Live (check) | "Applies at once." |
| Players | Motion sensitivity | Live (check); nothing with `LBPPC_MOTION_SENSORS=0` | Greyed with the reason when sensors are off. |
| Counter | FPS, Frame times, Render latency, VRAM, GPU usage, CPU usage, RAM usage, Frame time graph, Upscaler | Live, but invisible while the menu is open | Fixed in step 5: the counter is drawn while the Counter page is open. Render latency: "shows -- unless low latency is on (launcher)". VRAM: "appears a few seconds after the game starts drawing". |
| Counter | Graph the game's own frames, PC's total RAM, VRAM (driver), GPU 3D engine, Colour-coded values | Live, same | Moved under "More readouts" (closed by default). |
| Counter | Corner, Text size, Background opacity, Layout | Live, same | Live preview through step 5. |
| Counter | Menu look | Live | "Applies at once." |
| Counter | Mute when the game is in the background | Live | "You hear it when you switch to another window." |
| Trophies | Trophies | Live (check); off for the session with `LBPPC_TROPHIES=0` whatever the switch says | With the override: greyed, "Off for this session (LBPPC_TROPHIES=0)". |
| Trophies | Trophy list | Information | Unchanged |
| Recording | Video recording (F9), Start / Stop | Live | "F9 starts and stops." |
| Recording | Resolution, Frame rate, Codec, Rate control, Bitrate / Quality, File type, generated frames, audio, volume, folder | From the next recording (check) | "Used by the next recording." Greyed while one is running. |
| Recording | Controller inputs (save, marker, pass, raw log) | From the next recording (check) | Same |
| Recording | Effect capture (F10), Capture now | Live | Under "For bug hunting" (closed by default). |
| About (Game rows) | Save a bug report, F12 saves a bug report, Picture in the report | Live | "The report is a file on this PC; nothing is sent." |
| About (Game rows) | Discord status from the game | Live (check); never together with the launcher's status | "Applies at once." |
| About (Game rows) | Save list with pictures | Next time the game asks for a save | "Used the next time the game asks which save to load." |
| About | Version, team, licences | Information | Unchanged. The team stays listed as equals. |

Nothing in the overlay is "broken" in the sense of a switch wired to nothing, as far as the code shows. What is broken
is C1 (the launcher), the hidden counter, and the missing words.

## D. The new look

### A fifth look, and the default
`MenuStyle` gets `MenuStyleStitched = 4` (the stored numbers are never renumbered). Not a replacement of look 0:
look 0 is plain ImGui with the built-in font, it is what the menu falls back to if the embedded fonts fail to load,
and the existing tests draw it. In the Look list the new one is named "LBPPC" and listed first; look 0 becomes
"Plain".

**Default:** new installs start on look 4. Existing installs: `lbppc.ini` always holds a `menu_style=` line (Save
writes it), so "never chose" and "chose 0" look the same. Step 9 adds a one-time key `menu_style_seen=4`: when it is
missing and `menu_style` is 0, the look becomes 4 and the key is written. A player on look 1, 2 or 3 keeps it. Anyone
can go back to Plain in one row. (Decision 2 for Ethan.)

**Fewer looks in the list (proposal, decision 3):** five looks is a crowd. Show three: LBPPC (4), LittleBigPlanet 3 PC
(3, their sidebar look), Plain (0). Looks 1 and 2 (their dark and craft colours on our old layout) leave the list but
keep working for anyone whose file has them. They are teammates' work, so this is asked, not assumed.

### What it looks like
The launcher already has LBPPC's look (`launcher/lbppc_theme.py`: "night felt, dark see-through panels with lime
borders, flat hand-cut tabs, rounded type"). The overlay uses the same palette and shapes, so the launcher and the
in-game menu read as one program:

- **Sheet:** a rounded night-blue felt panel (`NIGHT` 22,26,42 at about 94 % so the game shows faintly at the edges),
  a fine speckle for the felt, a lime (`LIME` 160,210,70) stitched border set in from the edge.
- **Sidebar:** page names in Fredoka on the felt; the open page is a cardboard tag (`Card` 217,183,126), turned two
  degrees, with a soft shadow, as look 3 does. Cream (`CREAM`) text, orange (`ORANGE` 242,140,40) for the focused row
  and for switches that are on, amber for "after a restart", muted blue-grey for greyed rows.
- **Rows:** one setting per line, label left, value right. Switches are pill switches; choices of up to six values are
  steppers (left / right changes the value, no drop-down to open); longer lists and numbers keep ImGui's combo and
  slider. Section labels are small paper stickers.
- **Description strip:** a fixed band above the footer, three lines high, in Inter at body size on a slightly lighter
  felt. It shows the description of the row under the cursor or the pad focus, then its status ("Applies at once",
  "After a restart", or why it is greyed). This replaces every "(?)" in this look. Its height never changes, so the
  rows do not jump.
- **Footer:** button prompts as paper pills (as look 3): L1 / R1 page, Circle close, and Triangle "Apply and restart"
  only while a restart is pending. Keyboard: Q / E, Esc, and Enter on the Apply and restart button. The online line
  (B) sits here.

All of it is drawn by code with ImGui draw lists, using the helpers that exist (`Lbp3Ui::Craft`: `Sticker`, `Stitch`,
`Speckle`, `DashedLine`, `TextTurned`). No image files are added. If the speckle costs too much per frame it is
generated once at start into a small texture from a fixed seed (still code, no file).

### Hard rules, and how the design keeps them
- **No game assets.** Nothing from the game (textures, fonts, sounds) is copied into the repo or the packages, and the
  look does not read the game's files at run time either. I considered loading the game's own font from the player's
  copy and recommend against it: it lives in the game's own container formats, it would need a fallback for every
  player whose copy differs, and Fredoka is already what the launcher uses. So there is no "what if it is missing"
  case.
- **Fonts:** only what is already embedded: Fredoka SemiBold / Bold and Patrick Hand (SIL OFL 1.1, licences in
  `gpu/third_party/fonts`), Inter and Tabler icons (already used by looks 1 to 3). Headings and tags in Fredoka; body
  text and descriptions in Inter, which also has Cyrillic (Fredoka has Western European letters only). If the fonts
  fail to load, the menu shows look 0.
- **No sound.** The overlay is silent, as now.
- **Lantern Engine / bbhost (GPL-3.0):** nothing is taken from them. Everything reused is already in this tree
  (GPL-2.0-or-later) or OFL fonts.

### Readable from 720p to 4K
The menu scales with the window height (`base_scale = max(height / 1080, 0.75)`). Body text is 21 px at 1080p, so
about 16 px at 720p and 42 px at 4K. Rules for the new look: no text under 15 px on screen; the sheet is at most
1240 x 840 at 1080p scale and never more than 95 % x 92 % of the window (as look 3); the sidebar narrows to icons with
no names when the window is narrower than 1100 px at scale 1; row labels are at most 34 characters and descriptions
at most 200, which fits three lines of the strip at the narrowest sheet (checked by a test, step 4).

### Controller first
- Opening puts the focus on the first row of the page, not on the sidebar. Up / down move between rows; left / right
  change a switch, stepper or slider; Cross presses buttons and opens the long lists.
- L1 / R1 change page from anywhere (sidebar entries are for the mouse; the pad never has to travel through them).
- Circle closes a list if one is open, else the menu. Triangle is "Apply and restart" when one is pending, with the
  existing confirmation wording ("Unsaved progress is lost").
- The description strip follows the pad focus, so every row is explained without a mouse.
- Mouse and keyboard keep working as they do now (hover fills the strip; Q / E, arrows, Enter, Esc).

### Not bloated: seven pages instead of ten
Today: Picture, Frame rate, Display, Camera, Controls, Counter, Players, Trophies, Recording, About. Picture holds one
switch for players; Trophies one switch and a list; the Game rows hide at the top of About; Mute sits on Counter.

| New page | Holds | From |
|---|---|---|
| Frame rate | Frame rate, Frame generation, Multiplier, Fit to display | Frame rate |
| Display | Window (mode, size, monitor, exclusive mode), Picture (drawn-at line, Bloom) | Display + Picture |
| Controls | Controllers (per player, keyboard player, background, motion), Button mapping, Mouse in Create | Controls + Players |
| Counter | Readouts (nine), More readouts (five, closed), Appearance | Counter |
| Game | Trophies (switch + list), Save list with pictures, Discord status, Mute in the background, Menu look | Trophies + Game rows + Counter's ends |
| Capture | Video recording, Free camera and Teleport (only when on in this session), For bug hunting (Effect capture, bug report) | Recording + Camera + Game rows |
| About | Version, team, built with, licence | About |

The regrouping applies to every look (one page table). `menu_tab` values saved by older builds are mapped to the page
that now holds their rows, and `ShowTab` keeps the old names ("picture", "camera", "players", "trophies",
"recording") as aliases so the menu file and tests that use them still work.

## E. Build plan

Defaults when all steps are in: the one-button entry is on (`LBPPC_GAME_SETTINGS=0` turns it off), look 4 is the
default look, pages are regrouped. Nothing else changes default. Every step: no commit without Ethan, no `sed` on
C/C++ sources, no game pictures viewed, other worktrees read-only.

**Step 1. Launcher stops undoing in-game changes (C1).** `launcher/lbppc_launcher.py`: `_save_settings` writes
`frame_gen=` / `frame_rate_limit=` only when the launcher's value differs from what it last read from or wrote to
`lbppc.ini`; `finished()` re-reads the two keys and refreshes the two lists before `refresh_game()`.
Test (Python, temp folder, no launcher window): load with ini 30 / off; set ini to 60 / fsr3 as the game would; call
the save path; the ini still says 60 / fsr3. Second case: the player changes the launcher's list; the ini gets the
launcher's value. Fails before the change, passes after. This step is worth shipping on its own.

**Step 2. Menu open request.** `bbport_menu_request.h/.cpp`; `Render` takes it under the mutex; `Visible()` counts a
waiting request; `SetMenuOpen` uses it. Test (C++, no ImGui): open twice = one open; open then close = closed; a
request with no overlay is dropped. Existing menu-file tests still pass.

**Step 3. One button in the game's Settings screen.** `settings_menu.py`: `LINES = ['button']`, the check-box frame
code and `CHECKED` go; `bbport_game_menu.cpp`: one line (label, description with the openers, press = request open),
`static_assert(Lines == 1)`; `probe.c`: `pc_settings_checked_install` and its call removed; `bbgpu.h` loses
`bbgpu_settings_menu_checked`. The no-heading shape behind `LBPPC_GAME_SETTINGS=2`.
Tests: `tests/test_settings_menu.py` on its synthetic script (one button, keys, description functions, shape refusals,
both shapes, `=0` leaves the script alone); `game-menu-test` (label, description, press sets the request once, keys
not ours go back untouched). `clash_check.py`: the removed site out of OURS_RUNTIME; `CLASH.md` updated.

**Step 4. The row table: every entry's words and state in one place.** New `gpu/shim/bbport_menu_rows.h/.cpp`, no
ImGui: for each row its id, page, label, description, and a function of the settings that returns Live, AfterRestart,
ThisSession, NextUse or Greyed with a reason. The overlay's rows take label and description from it. Before fixing
each row's wording, confirm the (check) entries of table C by finding the reader of the value.
Test (C++, synthetic `Values`): every row has a description of 20 to 200 characters and a label of at most 34;
started at 30 gives Frame rate AfterRestart; online gives Greyed "30 online"; no DLSS gives Multiplier Greyed;
frame generation off gives Fit Greyed; no hooks gives Mouse in Create AfterRestart; `LBPPC_TROPHIES=0` gives Trophies
Greyed.

**Step 5. The counter shows while its page is open; restart wording.** `Render` draws the counter when the menu is
closed or the Counter page is the open page. The footer's restart note names what is waiting ("Frame rate: after a
restart"), from the row table. Test: the small predicate (menu open, page) as a unit test.

**Step 6. Seven pages.** The page table, the `menu_tab` mapping, the `ShowTab` aliases. Test (C++): each old tab
number and each old name lands on the page that holds its rows; every row of the table is on exactly one page.

**Step 7. The skin and a preview tool.** New `gpu/shim/bbport_menu_skin.cpp` (ImGui + `lbp3_ui_style` only): the
felt sheet, stitched border, tag, switch, stepper, section sticker, description strip, prompt pills, with the palette
as constants taken from `lbppc_theme.py`. New tool `menu-preview` (EXCLUDE_FROM_ALL): draws a sample of each widget
and one full page from the row table with made-up values onto a plain grey background, off screen, at 1280x720,
1920x1080 and 3840x2160, and writes PNGs with stb. These PNGs contain only our own menu, no game picture, so the
worker may look at them to judge spacing and legibility; that is the point of the tool. If an off-screen ImGui render
cannot be set up in half a day, stop and report rather than pull in a new library.
Tests: the tool's layout numbers as assertions (smallest text 15 px or more at 720p; sheet inside the window at all
three sizes; the longest description fits the strip's three lines).

**Step 8. Look 4 in the menu.** `MenuStyleStitched`; the sheet layout shared with look 3 through a skin struct
(colours and painters), not a copy; `Hint()` feeds the description strip in this look; steppers for short choices;
focus on the first row when the menu or a page opens; L1 / R1, Circle, Triangle as in D; the online footer line.
Looks 0 to 3 draw as before (the existing overlay tests are the check).
Tests: unit tests for the stepper's value stepping and the focus-on-open rule where they can be separated from
ImGui; otherwise covered by step 10.

**Step 9. Default, migration, lists, notes.** `menu_style` default 4; `menu_style_seen` migration; the Look list (three
names, or five if decision 3 is no); the launcher's menu-look list (`launcher_options.py`) gets the same names;
`docs/beta-0.2.0.md`: the "PC section" paragraph and its checklist rewritten for the one button; `G1-NOTES.md` gets
the step notes. Test (C++): ini without the key and style 0 becomes 4 once; style 3 stays 3; a second load changes
nothing; a player who then picks Plain keeps Plain.

**Step 10. One game launch, then Ethan's eyes.** One scripted launch through `run.py` (M-R12's route: pod, pause,
Settings, PC), logs only, frame dumps deleted unviewed, `lbppc.ini` backed up and restored:
- "button shown", press, "Menu: opened (game menu)"; pad neutral while open (no game button lines in the log); close
  with Circle; the next Translate keys are still the Settings screen's (`LBPPC_TRANSLATE_TRACE=1`), so the game did
  not leave it; Quit Game still works.
- In the menu: Frame rate changed from 30 logs "restart the game to apply"; a counter switch on the Counter page;
  page changes with R1; no script error, no validation or fault line.
- The same launch once more with `LBPPC_GAME_SETTINGS=2` only if the first is clean (the no-heading shape).
- Not possible without eyes, so for Ethan: how the look reads on his screen at his resolution, label lengths, and
  whether the button's place in the Settings list is right. Online and local co-op behaviour are for the beta
  testers' checklist (one line each), not for a launch here.

### What a launch is not needed for
Steps 1, 2, 4, 5, 6, 7 and 9 are fully covered by unit tests and the preview tool. Step 3's script edit is covered by
the synthetic-script test as PR #31's was; only that the game draws and presses it needs the launch. Step 8's feel
needs the launch and Ethan.

## Decisions for Ethan
1. **Emre's 14 lines.** Recommended: remove them (one place to change settings; his script-injection work stays and is
   what the button uses). Alternative: keep them selectable (`LBPPC_GAME_SETTINGS=3`) for one release. Either way Emre
   should hear it from the team first; nothing is posted by a worker.
2. **Existing players move to the new look once** (only those on look 0). Recommended yes.
3. **Trim the Look list to three** (hide their dark and craft-colours looks from the list). Recommended yes, after
   asking sethlikepie and Emre_exe.
4. **Which release.** 0.2.0-beta1's packages are already built. Recommended: step 1 (the launcher fault) and steps 2-3
   (the button) are small enough for beta1 if it is rebuilt; the look and the regrouping (steps 4-9) go in the next
   beta. The alternative is everything in beta2 and beta1 ships as it is, with C1 in it.
5. **Seven pages for every look**, including their sidebar look. Recommended yes.

## Not verified
- C1 was read, not run. Step 1's test settles it.
- Whether the game's check boxes or buttons ever fire twice per press (M-R12 notes "a down moved two lines" with
  scripted input) is not known. The design does not depend on it: the button only ever asks for "open".
- The (check) rows of table C.
- A button outside a section heading in the game's Settings script has never been drawn; that is why it is behind
  `=2` until the launch.
