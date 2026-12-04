# Running the game in an AppContainer: the broker (design)

Status: in (`src/runtime_container.c`, `src/runtime_broker.c`), on by default, off with the launcher's Debug switch
"Game isolation" (`LBPPC_APPCONTAINER=0`): the game runs inside, controllers and the overlay's GPU usage through the
broker. What is left is the test plan below. It comes from a prototype that ran LBP3 1.28 inside an AppContainer on 2026-11-14 (RTX 4080 Laptop,
Windows 11): Vulkan, the window, FSR 3.1, NVIDIA Reflex, WASAPI audio, save data and the shader caches all worked.
Two things did not: the controller (no DualSense) and the overlay's GPU usage (empty). This document is how LBPPC
would fix both with a broker, and everything else an AppContainer needs.

## Why

`src/runtime_sandbox.c` already stops the game process from starting programs and from writing outside its own
folders. It can still **read** everything the user can (documents, browser data) and send it away. An AppContainer
can read only what it is granted. Since LBP3's code parses levels and resources from the server and from other
players natively, this is the remaining way a parser bug could hurt the player.

## What the prototype found

| Area | Inside an AppContainer |
|---|---|
| Memory range | AppContainer forces high-entropy ASLR, which put the first thread's stack inside the PS4 range (`0x10_0000_0000`–`0xfc_0000_0000`) every time, and the range could not be reserved. Fixed by creating the process with `PROCESS_CREATION_MITIGATION_POLICY_HIGH_ENTROPY_ASLR_ALWAYS_OFF \| BOTTOM_UP_ASLR_ALWAYS_OFF` (LBPPC-Game.exe is linked without high-entropy VA anyway). |
| Files | Only what is granted to the container's SID: what the install folder holds (not the bug reports and logs kept there), the DLLs it loads (each file), the game and update folders (read), its folders in `user/` (some read only) and four files: `trophies.log`, `lbppc.ini`, `input.ini`, `upscalers.ini` (write; they also need the low label `runtime_sandbox.c` gives them). |
| Vulkan, window, FSR, Reflex, audio, saves, caches | Work. |
| Controllers | Not seen. SDL reads DualSense, DualShock 4 and Switch Pro through HID, which an AppContainer cannot open: neither device capabilities (`humanInterfaceDevice`, `lowLevelDevices`, `usb`, `bluetooth`) nor SDL's Windows.Gaming.Input backend helped. |
| GPU usage (overlay) | Empty: it reads Windows' performance counters (PDH, `\GPU Engine(*)\Utilization Percentage`), which an AppContainer cannot query. |
| DLSS | Unavailable at first: Windows refuses an AppContainer `SHGetKnownFolderPath(FOLDERID_ProgramData)` (`E_ACCESSDENIED`), and NGX's core (`_nvngx.dll`) then refuses every feature (`0xbad00002`). The DLSS bridge answers that one import of `_nvngx.dll` with the `ProgramData` variable inside the container: DLSS and its frame generation then work. |
| Not tried | Online play, overlays injected into the game (Discord, Steam, OBS). |

## Shape

One executable, two processes, nothing in `probe.c`:

```
run.py ──starts──> LBPPC-Game.exe (outer: the broker, the user's own rights)
                      │  grants the container its folders, makes the shared memory,
                      │  starts the same command line inside the AppContainer,
                      │  then only: controllers in, rumble out, GPU usage, until the game ends
                      └──> LBPPC-Game.exe (inner: the game, AppContainer "LBPPC.Game", low integrity)
                              runtime_sandbox.c as today; controllers are SDL virtual gamepads fed by the broker
```

- A new runtime module, `src/runtime_container.c`, picked up by both builds (`src/runtime*.c`). It is called first
  thing from `runtime_memory_reserve()`, before the PS4 range is reserved, as `restart_with_range()` already is.
  The outer process never runs game code: it becomes the broker and exits with the game's exit code (so the in-game
  "Apply and restart", exit 75, still reaches `run.py`).
- On by default; the launcher's Debug page switch "Game isolation" turns it off (`LBPPC_APPCONTAINER=0`). If any
  step of the setup fails, the game does not start: without the container it could read all of the player's files,
  and a line in the log is easy to miss. It ends with exit code 22 and a `STOP: Game isolation could not start: <why>`
  line; `run.py` passes the code on, and the launcher shows the reason and how to play without isolation. A 22 from
  the game inside is passed on as it is: a game taken over could print the same line, but the dialog only says how
  to turn isolation off, which the Debug page shows anyway (accepted). When the game ends with any other error while
  isolation is on, the launcher's status and log say to try it with isolation off.
- The game gets only part of the environment (`env_allowed`, `runtime_container.c`): its own and LittleBigPlanet 3
  PC's switches, SDL, Vulkan, the GPU drivers, overlays, and what Windows and the C library need. Not the rest of the
  user's (tokens other programs keep there), nor the trophy key (`LBPPC_TROPHY_KEY`) and the friends' names
  (`LBPPC_LOG_NAMES`), which only run.py and the launcher use. When it is
  off, the grants are taken back (`take_back`): Windows
  denies a low-integrity process (the sandbox without the container) anything whose DACL names a specific package
  SID, even with Everyone allowed, so the game could no longer read its saves, lbppc.ini or its own files (an
  error-dialog loop on a black screen). The first run after a switch either way spends a few seconds on it.

## Outer process: setup

1. **Profile**: `CreateAppContainerProfile("LBPPC.Game")` (or `DeriveAppContainerSidFromAppContainerName` when it
   exists). Capabilities: `internetClient`, `internetClientServer` (peers connect to us), `privateNetworkClientServer`
   (players on the same network).
2. **Loopback**: an AppContainer cannot reach this PC (`127.0.0.1`, `::1`, or its own LAN addresses) without an
   exemption that needs administrator rights. If `LBPPC_SERVER` or shadNet names this PC (its host, resolved, is a
   loopback, unspecified or own address, `localhost`, or the computer's name), the game does not start (exit code 22,
   the launcher says why): never quietly outside the container. Game isolation off plays with such a server.
3. **Grants** (one ACE for the container's SID, inheritable on a granted folder and not on files, `out\` itself or
   `user\`; added only when missing):
   - read and execute: what the install folder holds (and the prepared game's folder, `out\` in a checkout), entry by
     entry: not its `reports\` (the bug reports carry the launcher's settings, `beta.env`, `lbppc.ini`) nor its
     `logs\`, and no link in it. An explicit deny for the container on those two does not keep it out (tested: the
     container still lists them), so they are simply never granted. Then every other non-system module this process
     has loaded, file by file, never its folder: MSYS2's `clang64\bin` holds `python3.exe` and much more, and a DLL
     injected by another program (Steam's overlay, a security product) would open that program's folder;
   - a grant counts as there already only when it is the place's own entry, not one inherited from a folder: that
     folder's grant may be taken back later in the same run (a DLL folder given whole by an earlier version);
   - read: the game folder (`--app0`), the update folder (`--update`), the DLC folders;
   - modify: the folders and files `runtime_sandbox.c` labels low, from one list both modules walk
     (`runtime_sandbox_prepare`, declared in `runtime.h`).
   The grants stay between runs (they are permissions, not file changes; the files themselves are untouched). Every
   place given is listed in `<user>\container-grants.txt`: a place a later run no longer gives (another game folder,
   a DLL folder that came and went) is taken back from it. Turning the setting off in the launcher takes them all
   back (`take_back`, the same walk plus that list) and deletes the profile (`DeleteAppContainerProfile`).
4. **Shared memory**: an unnamed, inheritable section (`CreateFileMappingW(INVALID_HANDLE_VALUE, ...)`, fixed size,
   layout below), mapped by both.
5. **Start the game**: the same command line, `CreateProcessW` with `EXTENDED_STARTUPINFO_PRESENT` and three
   attributes: `PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES`, `PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY` (the ASLR
   flags above) and `PROC_THREAD_ATTRIBUTE_HANDLE_LIST` (stdin/stdout/stderr and the section only). Environment: the
   allowed part of the current one (see above) plus `LBPPC_CONTAINER=1`, `LBPPC_BROKER=<section handle>`, and
   SDL's hints turning off every real joystick backend inside (`SDL_JOYSTICK_HIDAPI=0`, `SDL_JOYSTICK_RAWINPUT=0`,
   `SDL_JOYSTICK_XINPUT=0`, `SDL_JOYSTICK_DIRECTINPUT=0`, `SDL_JOYSTICK_WGI=0`, `SDL_JOYSTICK_GAMEINPUT=0`), so that
   an Xbox pad seen through XInput is not counted twice. The game goes into a job
   with `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`, so it ends with the broker (the launcher's Stop kills the tree).

## Shared memory

One page-aligned struct, version-checked by the inner side, written with a sequence lock (the writer makes `seq`
odd, writes, makes it even; the reader retries while it is odd or changed).

```c
typedef struct {
    uint32_t magic;            /* 'LBRK' */
    uint32_t version, size;
    uint32_t game_pid;         /* game: its process (a restart inside for the memory range makes another) */

    struct BrokerPad {         /* broker -> game, one per physical pad (up to 8) */
        uint32_t seq;
        uint32_t generation;   /* changes when another pad takes the slot */
        uint8_t  connected, type;            /* SDL_GamepadType */
        uint16_t vendor, product;
        char     name[64];
        int16_t  axes[6];                    /* SDL_GamepadAxis order */
        uint32_t buttons;                    /* bit = SDL_GamepadButton */
        uint8_t  touchpads, fingers;         /* layout, from SDL */
        struct { uint8_t down; float x, y, pressure; } finger[2];
        uint8_t  has_accel, has_gyro;
        uint32_t sensor_seq;                 /* changes with each new sample */
        uint64_t sensor_timestamp_ns;
        float    accel[3], gyro[3];
    } pad[8];

    struct BrokerOut {         /* game -> broker, the only part the game writes */
        uint32_t seq;
        uint16_t low, high, left_trigger, right_trigger;
        uint32_t duration_ms;
        uint8_t  led_set, led[3];
        uint8_t  sensors_enabled;
        uint8_t  effect_size, effect[62];    /* SDL_SendGamepadEffect (DualSense trigger effects) */
    } out[8];

    int64_t  gpu_wanted_ms;    /* game: when the overlay last asked */
    uint32_t gpu_seq;
    float    gpu_usage;        /* percent, the busiest engine of the game's process */

    struct {                   /* game -> broker: the in-game Discord status */
        uint32_t seq;
        uint8_t  enabled;
        char     details[128], state[128];
    } discord;
} BrokerShared;
```

(The code's struct, `src/runtime_broker.c`, is the reference; this one is the sketch it came from.)

The game can write the whole section, not only `out[]`. The broker treats `out[]` as untrusted (effect size checked,
values passed to SDL as plain numbers) and reads nothing else back from the game except `gpu_wanted_ms`, a time, and
`discord` (two strings cut at their size, escaped for JSON by the Discord client, sent at most every 4 s) and
`game_pid` (used for GPU usage and Discord only, and only when that process is in the game's job): a
pad's layout (touchpad fingers, sensors) and last motion sample are kept in the broker's own memory and written over
the section whole each time.

## Outer process: broker loop

- `SDL_InitSubSystem(SDL_INIT_GAMEPAD)` without video, with `SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS=1` (it has
  no window, so it never has focus).
- Every 2 ms (a high-resolution waitable timer and the game's process in one `WaitForMultipleObjects`, then
  `SDL_PumpEvents`, `SDL_FlushEvents` and `SDL_UpdateGamepads`): open and close pads as SDL reports them (their
  sensors turned on once, when opened, and kept on), and publish each pad's state, touchpad fingers and latest
  accelerometer and gyro sample. 2 ms keeps the state at most one DualSense report old; the pad thread inside reads at 83 Hz.
- Each loop, apply new `out[]` entries: `SDL_RumbleGamepad`, `SDL_RumbleGamepadTriggers`, `SDL_SetGamepadLED`,
  `SDL_SendGamepadEffect`.
- Once a second: GPU usage for the game's PID, with the overlay's PDH code moved to a shared helper and given the
  child's PID instead of its own.
- The game's process ending (the same wait) ends the loop; the broker exits with its code.

## Inner process: virtual gamepads

`runtime_container.c` (inner side) starts a thread when `LBPPC_BROKER` is set. Every 100 ms it compares each slot's
`connected` and `generation` with what it has attached:

- New pad: `SDL_AttachVirtualJoystick` with the real pad's name, type, vendor and product (so `runtime_pad.c`'s
  "DualSense Wireless Controller: ps5" and its PlayStation button labels stay right), 6 axes, all buttons, its
  touchpads and an accelerometer and gyro sensor at the pad's rate.
- Gone: `SDL_DetachVirtualJoystick`.

The virtual joystick's `Update` callback, which SDL calls from `SDL_UpdateGamepads()` (the pad thread already calls
it before each read), copies the slot under its sequence lock into `SDL_SetJoystickVirtualAxis/Button/Touchpad` and,
when `sensor_seq` moved, `SDL_SendJoystickVirtualSensorData`. `Rumble`, `RumbleTriggers`, `SetLED` and `SendEffect`
write the slot's `out` entry; `SetSensorsEnabled` only answers yes (the broker keeps the real pad's sensors on).

`runtime_pad.c` is unchanged: it sees ordinary SDL gamepads. Keyboard and mouse stay as they are (the window is the
game's).

The overlay reads `gpu_usage` from the section when `LBPPC_BROKER` is set, instead of its PDH query.

`runtime_sandbox.c` inside the container: the job and mitigations as today; the folders are already labelled by the
outer process; lowering the integrity is skipped (an AppContainer token is already low).

## Security of the broker itself

- It runs with the user's rights, so it must stay small: SDL's gamepad subsystem, PDH, the Discord client
  (`runtime_discord.c`) and the struct above. It
  never parses anything else the game sends, and the section's size is fixed, mapped once.
- The game cannot reach the broker any other way: no pipes, no named objects, no window messages. Its handles to
  the broker are the section and its standard handles only (`PROC_THREAD_ATTRIBUTE_HANDLE_LIST`).
- The container's capabilities are network only; no `documentsLibrary`, no device capabilities.

## Limits that stay

- A server on this PC (loopback): the game does not start with isolation on; off, it plays with it.
- DLSS inside: NGX can't read its model updates in `ProgramData\NVIDIA\NGX` (not given to the container: only an
  administrator could) and uses the DLSS files shipped beside the game. NGX starts `nvngx_update.exe` while the GPU
  is set up, before the game's own limits (no other programs) are set: it runs in the same AppContainer and job.
- Overlays injected into the game (Steam, OBS hook capture) and online play are untested inside.
- Windows 10 1809 or later (the mitigation policy flags and `DeleteAppContainerProfile`).
- High-entropy and bottom-up ASLR are off for the game (an AppContainer forces them on, and they put the first
  thread's stack inside the PS4 range): an exploit finds the game's DLLs at more predictable addresses than in other
  AppContainer apps. The container is what limits it, not ASLR.
- The in-game Discord status: a game taken over could set what the status says (up to 128 characters, at most every
  4 s) while it runs. Accepted: the broker cannot tell the game's in-game menu setting from a forged one.
- A read of the section that never settles (the other side preempted mid-write) is skipped, and the last value
  kept: not taken as a pad unplugged or a request to stop.

## Test plan

1. DualSense over USB and Bluetooth, DualShock 4, Switch Pro, an Xbox pad: buttons, sticks, triggers, the touchpad,
   motion (head tilt), rumble; unplug and plug back in a level; two pads. *Partly: a DualSense over USB only.*
2. The log's `Input: ... input X ms old when read` before and after: the broker must not add more than ~2 ms.
   *Done: 0.4-0.5 ms, as without the container.*
3. The overlay's GPU usage against Task Manager. *Measured through the broker (4-5% at the title); not compared.*
4. Saves, trophies, the in-game menu's settings, frame generation (DLSS and FSR), "Apply and restart". *Partly:
   saves mount, a save file other than Main reaches the Pod; a save written, a trophy, the restarts and frame
   generation not yet seen inside. DLSS (Quality) and its frame generation (2x) start inside on an RTX 4080 Laptop
   with the bridge's ProgramData answer (2026-12-04); FSR frame generation not yet seen.*
5. Online with an account, co-op with a second player. *Not yet.*
6. A file outside the granted folders (a text file in Documents): the game must not be able to open it. *Done with a
   test program run in LBPPC.Game with the game's capabilities (the same token; not kept in the tree): denied
   (error 5) a test file in Documents, listing and writing Documents, Desktop, the user profile, `AppData\Roaming`,
   Discord's data, Chrome's profile, `.ssh`, `user/launcher.json`, `user/online_keys`, new files in `user/` and
   `out/`, `launcher/` and another drive's root; allowed `lbppc.ini`, `user/savedata`, writing in `user/temp` and
   the game's folder. Inside, the shell's known folders are empty or the container's own: the real paths are passed
   in from outside.*
7. The setting off: grants and the profile removed. *Done: 32 places taken back, the record removed, the profile
   deleted; given again in 2.3 s on the next run.*

## Work, in order

1. Done: `runtime_container.c`, outer side: profile, grants, launch, exit code; no broker yet (keyboard only). Tested
   offline: the game runs inside at 30 FPS, saves mount, caches are written, the exit code reaches `run.py`, nothing
   is left running; granting takes about 3.5 s the first time and 30 ms after. The shared section comes with step 2.
2. Done: broker loop and inner virtual gamepads: input, rumble, trigger rumble, LED, effects, motion sensors, touchpad.
   The section has no GPU field yet (step 3). Tested: a DualSense is opened by the broker, attached inside and seen
   by `runtime_pad.c` as "DualSense Wireless Controller: ps5" with motion sensors; input is 0.4-0.5 ms old when the
   game reads it, as without the container. Rumble, the touchpad and tilt checked by hand.
3. Done: GPU usage through the broker. The overlay's PDH query takes a process ID
   (`bbgpu_gpu_load_for_process`); the broker runs it for the game on a thread of its own, once a second and only
   while the overlay has asked in the last 3 seconds (`gpu_wanted_ms`), and inside the overlay reads the section
   (`bbgpu_set_gpu_load_source`).
4. Done, differently: no opt-in setting. Isolation is on by default with an opt-out switch on the launcher's Debug
   page; switching it off takes the grants back and deletes the profile.
5. The test plan: in progress (see above).
6. Done: the container no longer gets the whole user folder (it holds the launcher's settings): only the folder's
   own attributes and names, and its game folders one by one (read: `sys_modules`, `cheats`, `patches`, `custom_*`,
   `fonts`, `addcont`, `toggles.txt`; write: the sandbox's list). Grants from earlier versions on `user/` are taken
   back once.
7. Done: the in-game Discord status (`LBPPC_DISCORD_IN_GAME=1`). The container can't open Discord's pipe
   (`\\.\pipe\discord-ipc-N`), so the game works out and logs the place as before and writes it to the section
   (`runtime_broker_discord_publish`); the broker runs the same client (`runtime_discord_serve`) with the game's
   process ID. Tested: "Discord: connected" from the broker, the status following the game to "In the Pod".
8. Done: `input.ini`. The game writes the default controls when there is none, which it can't once inside; the outer
   process makes it first (`runtime_sandbox_prepare`, same text as `input_config_default_text`) and grants it with
   `lbppc.ini`. Tested with `BB_INPUT_CONFIG` on an empty folder.
