# Running the game in a sandbox on Linux (design)

The Linux counterpart of `docs/appcontainer-broker.md`. Steps 1 to 4 of the work below are built. On Linux the
launcher's Game isolation switch is off by default until the real game has been played in the sandbox there (test plan
1 to 5); the game runs in it only with `LBPPC_APPCONTAINER=1`, which the switch passes.

## Why

The same reason as on Windows: the game's code, and every level, object and file it gets from the server or from
other players, runs natively on the player's PC. A bug in the engine's scripting or file parsing that an attacker
can reach turns into code running as the player. Today on Linux that code can read and change everything the player
can: their documents, SSH keys, browser and Discord data, the launcher's settings and trophy key, and it can start
programs. The goal is what the Windows isolation gives: the game reads only its own files, writes only its own
folders, starts no program, and the launcher's Game isolation switch turns it off.

## What Linux offers

| Tool | What it limits | Root needed | Kernel | Gap on its own |
|---|---|---|---|---|
| Landlock | opening files and folders (by path, set by the process on itself); from ABI 6 also connecting to abstract Unix sockets and signalling outside | no | 5.13+ (ABI 6: 6.12+) | does not limit connecting to Unix sockets by path: the D-Bus session bus, `systemd --user` and X11 stay reachable |
| seccomp | system calls (`execve`, `ptrace`, `mount`, ...) | no | 3.5+ | no paths |
| Namespaces through bubblewrap (`bwrap`) | what the process sees: its own `/`, `/home`, `/run/user`, `/tmp`, `/dev`, processes | no (user namespaces) | 3.8+, distribution rules apply | needs `bwrap` installed |

Landlock alone is not enough. A game taken over could talk to the D-Bus session bus and ask `systemd --user` to run a
command outside any sandbox (`StartTransientUnit`), which ends the isolation; under X11 it could also read other
windows' key presses and send its own to a terminal. Only a separate view of the file system can leave those sockets
out, as Flatpak does.

**Choice: bubblewrap for what the game sees, then seccomp and Landlock set by the game on itself.** The namespace is
the wall; seccomp stops it starting programs (as the child-process mitigation on Windows); Landlock is a second wall
for files and, on 6.12+, closes abstract sockets (X11's `@/tmp/.X11-unix/X0`) that the shared network namespace
leaves open.

Not chosen:
- **A copy of `bwrap` inside the AppImage.** It can't be setuid there, and Ubuntu 24.04+ (AppArmor's user namespace
  restriction) allows user namespaces only to programs with a profile, which the system's `/usr/bin/bwrap` has and a
  bundled copy doesn't. The system's `bwrap` is used: Ubuntu, Fedora, SteamOS and any system with Flatpak have it.
- **Flatpak packaging.** A different way to ship, not a sandbox for the AppImage players have.
- **Landlock and seccomp only when `bwrap` is missing.** It would look like isolation while leaving D-Bus open. The
  game does not start instead (below), as on Windows.

## Shape

Like Windows, the game's own outer process starts the sandboxed one, so the list of the game's folders stays in one
place (`runtime_sandbox_prepare`) and the exit code path is the same:

1. `run.py` starts `LBPPC-Game` as today.
2. `runtime_container_start` (Linux part, `runtime_container.c`): with `LBPPC_APPCONTAINER=1` (the launcher's Game
   isolation switch; the name stays for both systems; on Windows the sandbox is on unless it is `0`), it makes the folders the game writes, builds the `bwrap`
   command from the same list, starts `bwrap ... -- <the same command line>` with `LBPPC_CONTAINER=1`, waits, and exits
   with the game's code. No broker: nothing has to be done from outside (see Devices).
3. Inside (`LBPPC_CONTAINER=1`): the process checks it really is in the namespace (process 1 is `bwrap`), and
   `runtime_container_start`, first thing in `main` (`runtime_sandbox_install`, Linux part), sets
   `PR_SET_NO_NEW_PRIVS`, the Landlock rules and the seccomp filter, before any thread or game code runs.
4. `bwrap --json-status-fd` tells the outer process when the sandbox is up (`child-pid`). `bwrap` ending before that
   means it could not set it up: the game does not start, exit code 22, with `bwrap`'s own message on the `STOP:`
   line; the launcher shows it as on Windows. The same when `bwrap` is missing ("install bubblewrap, or turn Game
   isolation off").

## What the game sees

Everything not listed does not exist inside. `DATA` is `LBPPC_DATA_DIR` (`~/.local/share/LBPPC` in the AppImage).

| Inside | From | How |
|---|---|---|
| `/usr`, `/etc`, `/lib*`, `/bin`, `/sbin` (as links where the system merges them into `/usr`) | the system | read only |
| `/run/systemd/resolve` (`/etc/resolv.conf`'s target), `/var/cache/fontconfig`, `/usr/lib/wsl` (WSL's graphics libraries), when present | the system | read only |
| the AppImage's mount (`$APPDIR`, `/tmp/.mount_*`) or the checkout's `out/` and `gpu/`; `out/` (the program's folder and the prepared game's) entry by entry, without `reports/` (the launcher's bug reports, with its settings), `logs/` and links | the program | read only |
| `/proc` | new, for this PID namespace | |
| `/sys` | the system | read only (Mesa, NVIDIA and SDL enumerate devices there) |
| `/run/udev` | the system | read only (SDL's controller list) |
| `/dev` | new: `null`, `zero`, `random`, `urandom`, `tty`, a private `/dev/shm` | |
| `/dev/dri`, `/dev/dxg` (WSL), `/dev/nvidia*`, `/dev/snd`; controllers' `/dev/input/js*`, `event*` and `/dev/hidraw*` present at start | the system | devices |
| `/tmp` | new, empty | |
| `$HOME` | new, empty | then only the places below |
| `DATA/out` (the prepared game), the game folder (`--app0`), the update (`--update`), DLC folders | the player | read only |
| `DATA/user/<each folder runtime_sandbox_prepare lists to write>` (`savedata`, `saves`, `cache`, `shader`, `log`, `temp0`, ...), `DATA/user/trophies.log`, `DATA/lbppc.ini`, `DATA/input.ini`, `upscalers.ini` (working folder) | the player | read and write |
| `DATA/user/<each folder it lists to read>` (`sys_modules`, `patches`, `cheats`, `custom_*`, `fonts`, `addcont`), `toggles.txt` | the player | read only |
| `DATA/user/cache/host`, as `XDG_CACHE_HOME` (`~/.cache` itself is not there) | the player | read and write (the GPU drivers' own shader caches) |
| the folders of libraries the program has loaded (`/proc/self/maps`) and of `LD_LIBRARY_PATH` outside `/usr` | the system, the player | read only |
| `~/.local/share/vulkan` (or `$XDG_DATA_HOME/vulkan`), `/usr/share/vulkan`, `/etc/vulkan`, and the folder of each layer library they name outside `/usr` | the player, the system | read only (Vulkan layers: MangoHud, OBS's capture, Steam's overlay in Steam's folder) |

Not there: `DATA/user/launcher.json`, `DATA/keys.json` (the trophy key), `DATA/user/online_keys`, `DATA/beta.env`,
the rest of `$HOME` (documents, `.ssh`, browsers, Discord's and Steam's data), other drives under `/media` and
`/mnt`.

## Sockets

`$XDG_RUNTIME_DIR` inside is a new, empty folder with only:

- the Wayland socket (`$WAYLAND_DISPLAY`); with it the game uses Wayland (`SDL_VIDEO_DRIVER=wayland`) and gets no
  X11 at all: `DISPLAY` unset, `/tmp/.X11-unix` not there;
- PipeWire (`pipewire-0`) and PulseAudio (`pulse/native`), for sound, and the socket `PULSE_SERVER` names
  (`unix:...`, WSLg's) where it is;
- Discord's `discord-ipc-N`, from wherever Discord made it (the plain, Flatpak or Snap Discord), under the name
  `runtime_discord.c` looks for.

Not there: the D-Bus session bus (`bus`), `systemd/`, `gnupg/`, the keyring, `ssh-agent`, Docker's or Podman's
socket, any other program's.

X11 only when there is no Wayland (an X11 session) or when X11 is asked for (`SDL_VIDEO_DRIVER` or `SDL_VIDEODRIVER`
starting with `x11`: gamescope, the Steam Deck's Game Mode, sets it): that X server's socket and the `XAUTHORITY` file
(`~/.Xauthority` when the variable is not set). The log and the launcher say isolation is weaker there: an X11 client can read and
send key presses to the other windows of that server.

## Devices

No broker on Linux. Controllers are `/dev/input/event*` and `/dev/hidraw*`, which the player's session can already open
(systemd-logind gives the active seat's user access); the game opens them itself, as today.

- Controllers only, node by node (`bind_controllers`), never the whole `/dev/input`: the keyboard's event device
  would let the game read every key typed in any program, passwords included, and the mouse, security keys
  (FIDO `hidraw`) and headset buttons are not its business either. Bound: every `js*`; an `event*` whose keys
  (`/sys/class/input/eventN/device/capabilities/key`) include `BTN_GAMEPAD` or `BTN_JOYSTICK`; a `hidraw*` whose
  HID report descriptor opens an application collection for a joystick, gamepad or multi-axis controller (Generic
  Desktop 4, 5, 8). The descriptor, not the kernel driver: it holds without `hid-playstation` (WSL's usbip).
- Only what is there at the start: a controller plugged in later is seen from the next start. The cost of not
  giving `/dev/input` whole.
- GPU: `/dev/dri` (Mesa, and NVIDIA's DRM node), `/dev/nvidia0`, `nvidiactl`, `nvidia-modeset`, `nvidia-uvm` when
  present.
- `/dev/snd` (ALSA), whenever it is there.

GPU usage in the overlay and Discord need nothing from outside either: `/proc` and `/sys` of the game's own processes,
and the Discord socket above.

## Limits the game sets on itself

At `runtime_sandbox_install`, which `runtime_container_start` calls inside first thing in `main` (before any thread:
Landlock applies to the calling thread and what it starts; a thread already running is reported), and again, doing
nothing, when the main thread is attached:

- `PR_SET_NO_NEW_PRIVS` (`bwrap` sets it too).
- **seccomp** (x86-64 only; a system call with any other architecture number kills the process, x32 ones get
  `EPERM`): `EPERM` for `execve`, `execveat`, `ptrace`, `process_vm_readv`, `process_vm_writev`, `mount`, `umount2`,
  the new mount API (`open_tree`, `move_mount`, `fsopen`, `fsconfig`, `fsmount`, `fspick`, `mount_setattr`),
  `pivot_root`, `chroot`, `unshare`, `setns`, `clone` and `clone3` with namespace flags (`clone3` answered `ENOSYS` so the C library falls back to `clone`, whose flags a filter can
  read), `keyctl`, `add_key`, `request_key`, `bpf`, `perf_event_open`, `userfaultfd`, `kexec_*`, module loading,
  `open_by_handle_at`, `name_to_handle_at`, `acct`, `swapon`, `swapoff`, `reboot`, `io_uring_setup`, `_enter` and
  `_register` (its operations would bypass this filter; the game doesn't use it), `ioctl` `TIOCSTI` and
  `TIOCLINUX`. The game starts no program today (no `system`, `popen` or `exec` in `src/` or the shim).
- **Landlock**, at the highest ABI the kernel has: everything inside may be read (what the game can see is limited by
  the mounts above); written only `runtime_sandbox_prepare`'s places, `/tmp` and `/dev/shm`, plus writing existing
  files in `/proc` and `/dev`; device use (`IOCTL_DEV`, ABI 5) for the device folders, and on ABI 6 the abstract
  Unix socket and signal scopes. Older kernels: what their ABI covers, said in the log; no Landlock at all (before 5.13, or turned
  off): the namespace alone, said in the log. Network rules are not used (the game needs the network).

## What stays possible for a game taken over

- **The network**, as on Windows. Unlike Windows, this PC's own services too: the network namespace is shared, so
  `127.0.0.1` reaches local servers (a local LBPPC server works, so no exit 22 for it here; also any local web
  service, Steam's localhost port). Closing it needs a network namespace with its own route out (`pasta` or
  `slirp4netns`): a later step.
- **The microphone**: PipeWire and PulseAudio let any client record. Flatpak answers this with portals and
  `xdg-dbus-proxy`; not in the first version.
- **Its own files**: the saves, `lbppc.ini`, the caches, as on Windows.
- **X11 sessions**: see Sockets.
- **Discord started after the game**: its socket was not there to bind; no in-game status that session (the launcher's
  own status still works). A later step could pass it through the outer process, as the Windows broker does.

## Where it won't start (exit code 22, with the reason)

- `bwrap` missing, or not allowed to make user namespaces (a hardened kernel with
  `kernel.unprivileged_userns_clone=0`, an AppArmor setup without the `bwrap` profile).
- `bwrap` older than 0.5 (Debian 11, Ubuntu 20.04): it does not know `--perms`; the message says a newer one is
  needed.
- Already inside a sandbox that forbids nested namespaces: LBPPC started from the Flatpak build of Steam, or inside
  another Flatpak or Snap. The message names it.
- The checks inside fail (`LBPPC_CONTAINER=1` but not in a namespace), or its own limits (seccomp) can't be set.

The game gets only part of the environment (`env_allowed`, `runtime_container.c`, as on Windows): not the rest of the
user's, nor the trophy key and the friends' names, which only run.py and the launcher use.

A 22 the game gives later is passed on as it is (as on Windows: a game taken over could print the same line; the
dialog only says how to turn isolation off). Any other error while isolation is on: the launcher's status and log say
to try it with isolation off, since a place missing from the sandbox shows up as the game failing.

## Test plan

1. Ubuntu 24.04 (GNOME, Wayland), Fedora (KDE, Wayland), an X11 session, Steam Deck desktop and Game Mode, an NVIDIA
   and an AMD GPU: the game starts, shader caches are reused (second start as fast as without the sandbox).
2. Controllers: DualSense over USB and Bluetooth, an Xbox pad; plugged in before and after the start; rumble, LEDs,
   motion, touchpad, trigger effects.
3. Sound, Discord status, the overlay's GPU usage, MangoHud and OBS's Vulkan capture, Steam's overlay when started
   from Steam.
4. Saves (Main and another save file), trophies, the in-game menu's settings, "Apply and restart", frame generation.
5. Online, co-op.
6. The negative test, as on Windows: a program run in the same `bwrap` arguments with the same limits tries a test file
   in `~/Documents`, `~/.ssh`, the browser and Discord folders, `launcher.json`, `keys.json`, writing in `user/` and
   `out/`, connecting to `$XDG_RUNTIME_DIR/bus` and to X11's abstract socket, `execve("/bin/sh")`: all refused; its
   own places allowed.
7. Isolation off: the game starts as today.
8. `bwrap` missing, user namespaces off, Flatpak Steam: exit 22, the launcher says why.

## Work, in order

1. Done: `runtime_container.c`, Linux part: the `bwrap` command from `runtime_sandbox_prepare`'s list (now the same
   code on both systems, with `upscalers.ini`, which the game writes in its working folder, made first and given:
   inside the AppContainer it had not been written since isolation came), start, status fd, exit code 22, the check
   inside (`LBPPC_CONTAINER=1` and process 1 is `bwrap`). Sockets, devices, X11 and the driver caches
   (`XDG_CACHE_HOME` in `user/cache/host`) are in it already. Then behind a development switch, since step 4
   `LBPPC_APPCONTAINER=1`.
   Tested in WSL (Debian, bubblewrap 0.12, WSLg's Wayland) with a test program in place of the game (same command line
   shape, its own data folder; not kept in the tree): refused, as missing or read only, a private file and
   `.bashrc`, `.ssh`, `.aws` in the home folder, `keys.json`, `beta.env`, `user/launcher.json`, `user/online_keys`,
   writing in `out/` and `/etc`, the Windows drive, the D-Bus session and system buses, X11's socket, `DISPLAY` and
   `DBUS_SESSION_BUS_ADDRESS`, other processes; allowed `lbppc.ini`, `input.ini`, `upscalers.ini`, `user/savedata`,
   `user/saves`, `trophies.log`, the prepared game, the game folder, the system, the Wayland socket, the driver cache.
   Exit 22 with the reason when `bwrap` is missing, when user namespaces are refused (bwrap's own message), and when
   started for the sandbox but outside it. The real game: see step 5.
   On Linux `runtime_memory_reserve` never ran (Windows only in `main`): the start is called from `main` itself.
2. Done: `runtime_sandbox_install`, Linux part (x86-64): seccomp as above, with `SECCOMP_FILTER_FLAG_TSYNC`; a filter
   that can't be set stops the game (exit 22). Landlock from the kernel's ABI (constants defined in the source, as a
   build machine's headers may be older than the player's kernel): everything shown may be read, written only
   `runtime_sandbox_prepare`'s places (`LBPPC_SANDBOX_USER` names the user folder inside), `/tmp` and `/dev/shm`;
   devices in `/dev`; abstract sockets and signals scoped on ABI 6. The log says which.
   Tested in WSL (kernel 6.18) with the stand-in program, on top of step 1's checks: refused `execve`,
   `unshare(CLONE_NEWUSER)`, `ptrace`, connecting to an abstract socket made outside (`EPERM` from Landlock; the
   same connect without Landlock's scope succeeds, checked apart), new files in `XDG_RUNTIME_DIR` and `/` (both
   writable tmpfs to bubblewrap, refused by Landlock); allowed new files in `user/temp` and `/tmp`, threads. Not yet
   run: older kernels' ABIs (the real game with the filter: step 5).
3. Done: sockets and devices as above (most were in step 1); Vulkan layers' libraries outside `/usr`; X11 when asked
   for. Tested in WSL (WSLg) with a stand-in program using SDL2 and Vulkan (WSL's Debian has no SDL3; not kept in the
   tree), through `runtime_container_start` with seccomp and Landlock on: with Wayland, the Wayland video driver, a
   window, a Vulkan instance, a Vulkan surface on the window and a device (llvmpipe: WSL's GPU is not offered to
   Vulkan there), PulseAudio sound played (WSLg's `PULSE_SERVER` socket); with `SDL_VIDEODRIVER=x11`, the same through
   X11 and the log's weaker-isolation line. PulseAudio's "no cookie file" note is harmless there (WSLg's server needs
   none; a desktop's server takes the same user's socket credentials). Not testable in WSL: controllers (none can be
   plugged in), Discord, a real GPU (NVIDIA, AMD), Steam's overlay, gamescope itself.
4. Done: the launcher's Game isolation switch on Linux, off by default there (on on Windows) until the game has been
   played in the sandbox on Linux: turning it on by default is the switch's default in `DIAGNOSTICS`
   (`not LINUX`). Its hint and the error box say bubblewrap on Linux; the box shows the game's reason (the `STOP:`
   line, `bwrap`'s own last message when it could not set up the sandbox). The game's development switch is gone:
   without `LBPPC_APPCONTAINER=1` (a run without the launcher) the game plays outside the sandbox on Linux.
   Tested in WSL with the stand-in programs: steps 1 to 3's checks again with `LBPPC_APPCONTAINER=1` (0 unexpected);
   `0` and no variable play outside. The launcher's Linux page itself not yet seen on a Linux desktop.
5. The rest of the test plan; the limits above decided one by one (network namespace, microphone, Discord started
   later, hot-plugged controllers).
   First run of the real game, in WSL (Debian 13, kernel 6.18, WSLg; built with `build.sh` there, with Vulkan headers
   newer than Debian's 1.4.309 and robin-map in `~/.local`), `LBPPC_APPCONTAINER=1`: it starts in the sandbox with
   seccomp and Landlock, opens its window through Wayland, renders with llvmpipe (WSL offers Vulkan on the GPU only
   through Mesa's dzn, which is Vulkan 1.2; the game needs 1.3), plays sound, and reaches the menus at up to 30 fps
   (their limit). A DualSense passed to WSL over USB (usbipd-win) works: SDL opens it as a PS5 controller with its
   motion sensors, through the `hidraw` and `/dev/input` given at the start. The build itself had failed before:
   `runtime_container.c` and `runtime_sandbox.c` need `_GNU_SOURCE` under the game's `-std=c11` (`realpath`,
   `syscall`, `O_CLOEXEC`...); the stand-in programs had been built without `-std=c11`. The first run stopped
   entering the Pod (`STOP: fibers are implemented on Windows only`, `sceFiberInitialize`): the Linux runtime had no
   fibers, unrelated to the sandbox. With fibers on Linux (`runtime_extra.c`, glibc's ucontext) the game reaches and
   plays in the Pod, still in the sandbox. Nothing was refused in the log.
