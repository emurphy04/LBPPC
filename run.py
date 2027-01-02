#!/usr/bin/env python3
"""Start the game: read its eboot, link it with its bundled modules, run the game (LBPPC-Game).

usage: python run.py <game folder> [--timeout seconds] [more LBPPC-Game options]
The game folder is the player's own dump (eboot.bin, sce_module, sce_sys). Generated files go to out/,
saves to user/. The log goes to the console and out/last_run.log.
"""
import json
import os
from pathlib import Path
import platform
import struct
import subprocess
import sys
import time

HERE = Path(__file__).resolve().parent
# The player's files (out/: the prepared game and logs; user/: saves; lbppc.ini and input.ini) live next to the
# program, unless LBPPC_DATA_DIR says otherwise: the Linux AppImage's program files are read-only, so its AppRun
# points it at ~/.local/share/LBPPC.
DATA = Path(os.environ['LBPPC_DATA_DIR']).expanduser() if os.environ.get('LBPPC_DATA_DIR') else HERE
OUT = DATA / 'out'
LINUX = sys.platform.startswith('linux')
sys.path.insert(0, str(HERE / 'scripts'))
import prepare as dump  # noqa: E402  (param.sfo)
import log_privacy  # noqa: E402
import game_files  # noqa: E402
import game_setup  # noqa: E402
import game_view  # noqa: E402
import lbp3_compat  # noqa: E402  (LittleBigPlanet 3 PC's LBP3_* names)

# title ID: the version LBPPC's patches are made for. The EU 1.28 (CUSA00063) has the US 1.28's very eboot.bin; the Latin
# American and Asian ones (game_files.UNCONFIRMED) start only when theirs is the same too (checked below).
SUPPORTED = {'CUSA00473': '01.28', 'CUSA00063': '01.28', 'CUSA00810': '01.28', 'CUSA00693': '01.28'}
MSYS2_BIN = Path(r'C:\msys64\clang64\bin')  # development builds: SDL3 and the other CLANG64 DLLs
RESTART_EXIT_CODE = 75  # the in-game menu's Apply and restart (probe.c runtime_restart)
# Test switches for beta testers, who have no terminal: beta.env beside lbppc.ini, one NAME=value a line (# starts a
# comment, an empty value means the default). Only LBPPC_ and BB_ names are taken; they win over the launcher's.
# The log's header names every one of these that is set, from beta.env or elsewhere.
TEST_SWITCHES = ('LBPPC_GPU_CLOCK_MHZ', 'LBPPC_MOTION_SENSORS', 'LBPPC_PIPELINE_WAIT_MS', 'LBPPC_SCREEN_CONSTANTS',
                 'LBPPC_VOICE_HASH_FIX', 'LBPPC_VOICE_FALLBACK', 'LBPPC_SORT_KEYS_FIX', 'LBPPC_FLUID_A',
                 'LBPPC_PRESENT_PACE', 'LBPPC_FLIP_NOW', 'LBPPC_SIGNIN_FAIL_OFFLINE', 'LBPPC_60FPS_ONLINE',
                 'LBPPC_MOUSE_FREECAM_OFFLINE_ONLY', 'LBPPC_MOUSE_ONLINE', 'LBPPC_TELEPORT_ONLINE', 'LBPPC_GAME_SETTINGS',
                 'LBPPC_SHADER_LIST', 'LBPPC_TEST_RELAY_ONLY', 'LBPPC_TEST_P2P_LOSS', 'LBPPC_FLUID_CPU',
                 'LBPPC_60FPS_FLUID')


def secret_switch(name):
    """A beta.env name whose value the log never shows (LBPPC_TROPHY_KEY, a password or token)."""
    upper = name.upper()
    return upper.endswith('_KEY') or any(word in upper for word in ('PASSWORD', 'TOKEN', 'SECRET'))


def load_test_switches():
    """beta.env's switches into this process's environment (the setup scripts and the game inherit it); the log line."""
    import re
    taken, ignored = [], []
    try:
        lines = (DATA / 'beta.env').read_text(encoding='utf-8-sig').splitlines()
    except OSError:
        lines = []
    for line in lines:
        line = line.strip()
        if not line or line.startswith(('#', ';', '[')):
            continue
        name, equals, value = line.partition('=')
        name, value = name.strip(), value.strip().strip('"\'')
        if name.lower().startswith(('set ', 'export ')):
            name = name.split(None, 1)[1].strip()
        if not equals or not re.fullmatch(r'(LBPPC|BB)_[A-Z0-9_]+', name):
            if equals and secret_switch(name):
                ignored.append(f'{name}=(hidden)')
            elif re.search(r'[0-9A-Fa-f]{16}', re.sub(r'[\s,:]|0[xX]', '', line)):
                ignored.append('(a line like a key, hidden)')
            else:
                ignored.append(line[:40])
            continue
        if value:
            os.environ[name] = value
        else:
            os.environ.pop(name, None)
        taken.append(name)
    shown = [f'{name}={"(hidden)" if secret_switch(name) else os.environ[name]}'
             for name in dict.fromkeys(TEST_SWITCHES + tuple(taken)) if name in os.environ]
    text = 'Test switches: ' + (', '.join(shown) if shown else 'none (defaults)')
    if taken:
        text += f' (beta.env: {len(taken)} line{"s" if len(taken) != 1 else ""})'
    if ignored:
        text += '\nTest switches: beta.env lines not used (names must start LBPPC_ or BB_): ' + ' | '.join(ignored[:5])
    return text


def use_shader_list(env, here=HERE, out=OUT, data=DATA):
    """The shader lists (tools/shader_list.py; launcher/shader_sharing.py downloads newer ones): pipelines recorded in
    play, built from the player's own game files at the first start (and after an update clears the cache). The game
    gets every list there is, newest first: the one the launcher downloaded (user/shader-lists/current.bin), the one
    shipped in the package (bin/), a developer's (out/); it uses the first that is for its shader build and passes its
    checks (video_core/shader_list.cpp). On by default since 0.2.1 (the in-play part no longer translates a program's
    every permutation in one frame); LBPPC_SHADER_LIST=0 turns it off. A BB_SHADER_LIST someone set wins."""
    if env.get('LBPPC_SHADER_LIST') == '0' or env.get('BB_SHADER_LIST'):
        return
    found = [str(path) for path in (data / 'user' / 'shader-lists' / 'current.bin', here / 'bin' / 'lbp3-shaders.bin',
                                    out / 'lbp3-shaders.bin') if path.is_file()]
    if found:
        env['BB_SHADER_LIST'] = os.pathsep.join(dict.fromkeys(found))


def script(name, *args):
    # Packaged, sys.executable is LBPPC.exe (its Python frozen in), which runs scripts with --script.
    python = [sys.executable, '--script'] if getattr(sys, 'frozen', False) else [sys.executable]
    result = subprocess.run([*python, str(HERE / 'scripts' / name), *map(str, args)], stdin=subprocess.DEVNULL)
    if result.returncode:
        sys.exit(f'{name} failed ({result.returncode})')


def driver_check(env):
    """(stop, message) about the graphics driver (scripts/vulkan_check.py, in a process of its own: a broken driver
    ends that one, not this). (False, None) when it's fine, off (LBPPC_VULKAN_CHECK=0), not Windows, or unsure."""
    if os.name != 'nt' or env.get('LBPPC_VULKAN_CHECK') == '0':
        return False, None
    python = [sys.executable, '--script'] if getattr(sys, 'frozen', False) else [sys.executable]
    try:
        done = subprocess.run([*python, str(HERE / 'scripts' / 'vulkan_check.py')], cwd=HERE, env=env,
                              stdin=subprocess.DEVNULL, capture_output=True, timeout=30,
                              creationflags=subprocess.CREATE_NO_WINDOW)
        lines = done.stdout.decode('utf-8', 'replace').strip().splitlines()
        import vulkan_check
        # Frame generation as the game reads it (a tester's BB_FRAME_GEN, else lbppc.ini frame_gen): a warning on an
        # integrated or small card, nothing changed.
        import frame_rate_env
        frame_gen = env.get('BB_FRAME_GEN') or frame_rate_env.read_key(DATA / 'lbppc.ini', 'frame_gen', 'off')
        return vulkan_check.explain(json.loads(lines[-1]) if lines else None, frame_gen)
    except (OSError, ValueError, KeyError, AttributeError, subprocess.SubprocessError):
        return False, None


def keep_previous_log(keep=10):
    # The last run's log moves to out/logs/run-<when it ended>.log, so a play session's log survives later starts.
    last = OUT / 'last_run.log'
    if not last.is_file():
        return
    logs = OUT / 'logs'
    logs.mkdir(exist_ok=True)
    when = time.strftime('%Y%m%d-%H%M%S', time.localtime(last.stat().st_mtime))
    try:
        last.replace(logs / f'run-{when}.log')
    except OSError:
        return
    for old in sorted(logs.glob('run-*.log'))[:-keep]:
        old.unlink(missing_ok=True)


def system_summary():
    """One line for the top of the log: the port's version and the PC it runs on (the GPU and its driver follow
    from the renderer), so a player's log says what it came from."""
    import platform
    cpu, ram = platform.processor() or '?', '?'
    if os.name == 'nt':
        import ctypes
        import winreg
        try:
            key = winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r'HARDWARE\DESCRIPTION\System\CentralProcessor\0')
            cpu = winreg.QueryValueEx(key, 'ProcessorNameString')[0].strip()
        except OSError:
            pass

        class MemoryStatus(ctypes.Structure):
            _fields_ = [('length', ctypes.c_ulong), ('load', ctypes.c_ulong)] + \
                       [(name, ctypes.c_ulonglong) for name in ('total', 'avail', 'page_total', 'page_avail',
                                                                'virtual_total', 'virtual_avail', 'extended')]
        status = MemoryStatus(length=ctypes.sizeof(MemoryStatus))
        if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(status)):
            ram = f'{status.total / 2**30:.0f} GB'
    elif LINUX:
        cpu = cpu_info().get('model name', cpu)
        try:
            ram = f"{os.sysconf('SC_PAGE_SIZE') * os.sysconf('SC_PHYS_PAGES') / 2**30:.0f} GB"
        except (OSError, ValueError, AttributeError):
            pass
        try:  # the distribution ("SteamOS 3.7.13") says more than the kernel's version
            with open('/etc/os-release', encoding='utf-8', errors='replace') as release:
                fields = dict(line.rstrip().split('=', 1) for line in release if '=' in line)
            distro = fields.get('PRETTY_NAME', '').strip('"')
        except (OSError, ValueError):
            distro = ''
        session = os.environ.get('XDG_SESSION_TYPE') or '?'
        if os.environ.get('GAMESCOPE_WAYLAND_DISPLAY') or os.environ.get('SteamDeck') == '1':
            session += ', gamescope'
        version = os.environ.get('LBPPC_VERSION', 'development build')
        return (f'System: LBPPC {version} (Linux); {distro or "Linux"}, kernel {platform.release()}, {session}; '
                f'{cpu}, {os.cpu_count()} threads; {ram} RAM\n')
    version = os.environ.get('LBPPC_VERSION', 'development build')
    return (f'System: LBPPC {version}; {platform.system()} {platform.release()} ({platform.version()}); {cpu}, '
            f'{os.cpu_count()} threads; {ram} RAM\n')


def cpu_info():
    """Linux: the first processor's fields in /proc/cpuinfo (vendor_id, model name); empty elsewhere."""
    fields = {}
    try:
        with open('/proc/cpuinfo', encoding='utf-8', errors='replace') as info:
            for line in info:
                if not line.strip():
                    break
                name, sep, value = line.partition(':')
                if sep:
                    fields[name.strip()] = value.strip()
    except OSError:
        pass
    return fields


def host_environment(env):
    """Linux: the game's environment without what the launcher's bundled Python changed for itself. PyInstaller
    keeps a variable's earlier value in <NAME>_ORIG, and the AppRun keeps the system's in LBPPC_HOST_<NAME>. The
    game gets the system's libraries and those packaged with it (lib/). LD_PRELOAD (Steam's overlay library,
    which Steam preloads into everything it starts) is never passed on: its Vulkan layer still reaches the game."""
    env = dict(env)
    for name in ('LD_LIBRARY_PATH', 'LD_PRELOAD', 'PYTHONHOME', 'PYTHONPATH', 'TCL_LIBRARY', 'TK_LIBRARY',
                 'SSL_CERT_FILE', 'SSL_CERT_DIR'):
        original = env.pop(f'{name}_ORIG', None)
        host = env.pop(f'LBPPC_HOST_{name}', None)
        original = original if original is not None else host
        if original and name != 'LD_PRELOAD':
            env[name] = original
        else:
            env.pop(name, None)
    folders = [HERE / 'lib'] if (HERE / 'lib').is_dir() else []
    # lib/compat: the C++ library the game was built with, used only when the system's is older (a newer one on the
    # system is kept: the graphics driver may need it).
    if (HERE / 'lib' / 'compat' / 'NEEDS').is_file() and not system_has(
            (HERE / 'lib' / 'compat' / 'NEEDS').read_text(encoding='ascii').strip()):
        folders.insert(0, HERE / 'lib' / 'compat')
    if folders:
        env['LD_LIBRARY_PATH'] = os.pathsep.join([*map(str, folders), *filter(None, [env.get('LD_LIBRARY_PATH')])])
    return env


def system_has(version):
    """Whether the system's libstdc++ provides `version` ("GLIBCXX_3.4.33"); True when that can't be told."""
    if not version:
        return True
    try:
        listing = subprocess.run(['/sbin/ldconfig', '-p'], capture_output=True, text=True, timeout=10).stdout
    except (OSError, subprocess.SubprocessError):
        listing = ''
    paths = [line.split('=>', 1)[1].strip() for line in listing.splitlines()
             if 'libstdc++.so.6 ' in line and 'x86-64' in line and '=>' in line]
    paths += ['/usr/lib/libstdc++.so.6', '/usr/lib64/libstdc++.so.6', '/usr/lib/x86_64-linux-gnu/libstdc++.so.6']
    for path in paths:
        try:
            with open(path, 'rb') as library:
                return version.encode() + b'\0' in library.read()  # the names end in a NUL
        except OSError:
            continue
    return True


KEY_NAMES = {'space': 'SPACE', 'lshift': 'SHIFT', 'rshift': 'SHIFT', 'lctrl': 'CTRL', 'rctrl': 'CTRL',
             'lalt': 'ALT', 'ralt': 'ALT', 'enter': 'ENTER', 'backspace': 'BKSP', 'tab': 'TAB', 'escape': 'ESC',
             'up': 'UP', 'down': 'DOWN', 'left': 'LEFT', 'right': 'RIGHT', 'leftbutton': 'LMB',
             'rightbutton': 'RMB', 'middlebutton': 'MMB', 'sidebuttonback': 'M4', 'sidebuttonforward': 'M5'}
MOUSE_KEYS = {'leftbutton', 'rightbutton', 'middlebutton', 'sidebuttonback', 'sidebuttonforward'}


def key_labels(input_ini):
    """LBPPC_KEY_LABELS for the keyboard button prompts (key_prompts.cpp): each face button's first keyboard key
    in input.ini, or its first mouse button, as a short label: "cross=SPACE;square=E;..."."""
    keys = {}
    try:
        lines = input_ini.read_text(encoding='utf-8').splitlines()
    except OSError:
        return ''
    for line in lines:
        button, sep, key = (part.strip().lower() for part in line.partition('='))
        if not sep or button not in ('cross', 'circle', 'square', 'triangle') or key == button:
            continue
        keys.setdefault(button, []).append(key)
    labels = []
    for button, bound in keys.items():
        key = next((k for k in bound if k not in MOUSE_KEYS), bound[0])
        label = KEY_NAMES.get(key, key.upper().removeprefix('KP'))
        if label.isascii() and len(label) <= 5:
            labels.append(f'{button}={label}')
    return ';'.join(labels)


# The game keeps what it downloads (levels, their pictures and sounds) in its temporary data, and reads it from
# there again without downloading it. When the check on downloads changes (http.cpp, RefusedAsset), what an earlier
# build let in must not stay: the cache is cleared once per value of CACHE_EPOCH. The game rebuilds it, as it does
# on a PS4, where the system may clear temporary data at any time.
CACHE_EPOCH = '1'  # 1: 0.1.0, downloads checked for their hash and type


def clear_download_cache(user):
    marker = user / 'temp0' / 'lbppc-cache-epoch'
    try:
        if marker.read_text(encoding='ascii').strip() == CACHE_EPOCH:
            return
    except OSError:
        pass
    for drive in ('hdd0', 'hdd1'):
        for title in (user / 'temp0' / drive).glob('*'):
            for name in ('dl_orbis', 'temp_orbis'):
                cache = title / 'output' / name
                try:
                    cache.unlink(missing_ok=True)
                except OSError as error:  # in use or read-only: the next start tries again
                    print(f'LBPPC: could not clear {cache}: {error}', file=sys.stderr)
                    return
    marker.parent.mkdir(parents=True, exist_ok=True)
    marker.write_text(CACHE_EPOCH, encoding='ascii')
    print('LBPPC: download cache cleared (downloads are checked again)')


def main(argv):
    if not argv or argv[0].startswith('-'):
        sys.exit(__doc__)
    game = Path(argv[0]).resolve()
    argv = argv[:1] + list(argv[1:])
    lbp3_compat.report_lbp3_environment()  # LBP3_X -> BB_X / LBPPC_X before anything reads them
    switches_line = load_test_switches()  # before the setup scripts: LBPPC_VOICE_* change what they write
    # The launcher's "Start once with safe settings" (LBPPC_SAFE_START=1, after the game closed unexpectedly): 30 FPS
    # and frame generation off for this start, over beta.env's; lbppc.ini isn't changed (scripts/frame_rate_env.py).
    import frame_rate_env
    if safe_line := frame_rate_env.safe_start(os.environ):
        switches_line += '\n' + safe_line
    # The update in a folder of its own, as shadPS4 keeps it: --update <folder>, or the CUSA…-UPDATE / -patch folder
    # beside the game. Its files are read over the game's (scripts/game_view.py, the runtime's --update); the game
    # folder itself is never changed.
    update = None
    if '--update' in argv:
        at = argv.index('--update')
        if at + 1 >= len(argv):
            sys.exit('LBPPC: --update needs a folder')
        update = Path(argv[at + 1]).resolve()
        del argv[at:at + 2]
    elif not os.environ.get('LBPPC_NO_UPDATE_FOLDER'):
        # Only a usable one, as the launcher decides (game_setup.separate_update: this game's edition, at 1.28), and
        # only for a game not at 1.28 already: a leftover or older update folder beside a ready game is left alone.
        base = game_setup.Folder(game)
        update = game_setup.separate_update(base) if base.version != game_setup.VERSION else None
    if update and not game_view.system_folder(update):
        sys.exit(f'LBPPC: {update} has no param.sfo (sce_sys or Sc0): it is not an extracted update')
    view = game_view.open_view(game, update)
    if not (view / 'eboot.bin').is_file():
        sys.exit(f'No eboot.bin in {game}')
    # The system files (param.sfo, npbind.dat...) where the extraction put them: an Sc0 folder is given to the runtime
    # as /app0/sce_sys (--system), read in place as everything else.
    system = game_view.system_folder(game, update)
    natural = {(root / 'sce_sys').resolve() for root in (game, update) if root}
    system_args = ('--system', str(system)) if system and system.resolve() not in natural else ()
    # Only the version the patches are made for runs: another one has different code at every patched spot.
    try:
        info = dump.sfo((system / 'param.sfo').read_bytes()) if system else {}
        base_system = game_view.system_folder(game) if update else None
        base_title = dump.sfo((base_system / 'param.sfo').read_bytes()).get('TITLE_ID') if base_system else None
    except (OSError, ValueError):
        info, base_title = {}, None
    if base_title and base_title != info.get('TITLE_ID'):
        sys.exit(f'LBPPC: the update ({info.get("TITLE_ID")}) is not for this game ({base_title}).')
    if update:
        print(f'LBPPC: update {update} read over the game')
    title, version = info.get('TITLE_ID', '?'), info.get('APP_VER', '?')
    if title.startswith('CUSA') and title not in SUPPORTED:
        sys.exit(f'LBPPC: this copy is {title}. LBPPC needs LittleBigPlanet 3 {" or ".join(SUPPORTED)}: '
                 'other versions won\'t run.')
    if title in SUPPORTED and version != SUPPORTED[title]:
        sys.exit(f'LBPPC: this copy of LittleBigPlanet 3 is version {version}; LBPPC needs version {SUPPORTED[title]}. '
                 'Choose the 1.28 update folder in the launcher (or pass --update <folder>).')
    # The game's files checked (scripts/game_files.py quick check): a broken or incomplete copy is said in the log, with
    # its FC- code (docs/troubleshooting.md), and on the console when the game can't run right.
    # BB_LANGUAGE (the launcher's Language): the voices of the game's own language named when they are missing (FC-18).
    files, files_error = game_files.check_safely(game, update=update, language=os.environ.get('BB_LANGUAGE'))
    if files:
        outcome = files.outcome()
        # The outcomes in English, then the problems, each with what was expected and found, for support.
        files_line = 'Game files: ' + ('all present (FC-00)' if outcome.code == 'FC-00' else
                                       files.text(game_files.english).replace('\n', ' '))
        files_line = '\n'.join([files_line] + files.details(10))
        if files.severity in ('block', 'warn'):
            print(f'LBPPC: {files.text(game_files.english)}')
    else:
        files_line = f'Game files: not checked ({files_error})'
    # An edition not compared with the US one yet: every patch is written at a fixed place in the US 1.28's program, so
    # another program is never started.
    if title in game_files.UNCONFIRMED and (not files or files.executables):
        print(files_line)
        sys.exit(f'LBPPC: this {title} copy\'s program is not the US 1.28\'s, the one LBPPC is made for' if files else
                 f'LBPPC: this {title} copy\'s program could not be checked ({files_error})')
    # Packaged releases keep the runtime in bin/; development builds in out/.
    # A release ships the game as bin/LBPPC-Game.exe; a checkout builds out/LBPPC-Game.exe (out/LBPPC-Game elsewhere).
    name = 'LBPPC-Game.exe' if os.name == 'nt' else 'LBPPC-Game'
    probe = HERE / 'bin' / name if (HERE / 'bin' / name).is_file() else HERE / 'out' / name
    # LBPPC_GAME_EXE (development only): run another build of the game, e.g. a worker's own build dir.
    if os.environ.get('LBPPC_GAME_EXE') and not (HERE / 'bin' / name).is_file():
        probe = Path(os.environ['LBPPC_GAME_EXE'])
    if not probe.is_file():
        shown = probe.relative_to(HERE).as_posix() if probe.is_relative_to(HERE) else str(probe)
        sys.exit(f'{shown} not found: build it with build.sh (MSYS2 CLANG64 on Windows)')
    # LBPPC_USER_DIR (tests): saves and settings somewhere other than user/.
    user = Path(os.environ['LBPPC_USER_DIR']) if os.environ.get('LBPPC_USER_DIR') else DATA / 'user'
    user.mkdir(parents=True, exist_ok=True)
    OUT.mkdir(parents=True, exist_ok=True)
    clear_download_cache(user)
    with_update = ('--update', update) if update else ()
    script('prepare.py', game, '--out', OUT, *with_update)
    # The game's own modules (LBP3's FMOD plugins) are linked too; sceKernelLoadStartModule hands them out.
    plugins = sorted(p.name for p in (view / 'gamedata_orbis/spu').glob('*.prx')) if (view / 'gamedata_orbis/spu').is_dir() else []
    plugins = [f'gamedata_orbis/spu/{name}' for name in plugins]
    script('link_modules.py', game, '--out', OUT, *with_update, '--modules', 'libc.prx', 'libSceFios2.prx', *plugins)
    script('content_profile.py', game, '--out', OUT, *with_update)
    # Quit Game in the pause menu: the game files it changes are shown changed by the runtime (out/file_edits.bin).
    script('quit_menu.py', game, '--out', OUT, *with_update)
    # Trophy pictures and list (scripts/trophies.py, from LittleBigPlanet 3 PC): names and grades need the player's own
    # trophy key (LBPPC_TROPHY_KEY, or a shadPS4 keys.json beside lbppc.ini); without it trophies still unlock and are
    # logged for the launcher's Trophies page, without names. LBPPC_TROPHIES=0: none unlock (src/runtime_trophies.c).
    if (game / 'sce_sys' / 'trophy' / 'trophy00.trp').is_file():
        script('trophies.py', game, '--out', OUT, '--keys', DATA / 'keys.json', '--console-dir', DATA / 'trophy',
               '--quiet')
        os.environ.setdefault('LBPPC_TROPHY_DIR', str(OUT / 'trophy'))
    # A LittleBigPlanet 3 PC lbp3.ini beside lbppc.ini (their install's settings, copied here): its keys lbppc.ini lacks
    # are added once (scripts/lbp3_ini_import.py; never overwriting ours).
    if (DATA / 'lbp3.ini').is_file():
        import lbp3_ini_import
        try:
            if added := lbp3_ini_import.import_ini(DATA / 'lbp3.ini', DATA / 'lbppc.ini'):
                print(f'Settings: {len(added)} imported from lbp3.ini', flush=True)
        except OSError as error:
            print(f'Settings: lbp3.ini not imported: {error}', flush=True)
    env = dict(os.environ)
    # Chinese without its fonts is a black screen for good: English instead, and said so.
    if env.get('BB_LANGUAGE') in ('10', '11'):
        import quit_menu
        try:
            fonts = quit_menu.missing_chinese_fonts(view)
        except (OSError, ValueError, struct.error) as error:
            fonts = []
            print(f'Language: the Chinese fonts could not be checked ({type(error).__name__}: {error})', flush=True)
        if fonts:
            env['BB_LANGUAGE'] = '1'
            print(f'Language: English, not Chinese: this copy has no Chinese fonts ({len(fonts)} missing, such as '
                  f'{fonts[0]}), and the game would stay on a black screen', flush=True)
    # The Asian game confirms with Circle and goes back with Cross, by its sku.txt: LBPPC's own windows over it too
    # (gpu/shim/bbport_confirm.h). LBPPC_CIRCLE_CONFIRMS=0 or 1 chooses it whatever the copy.
    if game_files.sku_title(game_files.Folders(game, update)) == game_files.ASIA:
        env.setdefault('LBPPC_CIRCLE_CONFIRMS', '1')
    # rcpps/rsqrtps/dpps computed exactly offline too (LBPPC_EXACT_MATH, probe.c), as online, on CPUs other than
    # AMD's: their approximations differ between CPU makers, and the game was made on the PS4's AMD one. On an Intel
    # CPU the story's intro cutscene (c01_intro) stopped for good after Newton's line cs01_100: a scripted step that
    # never came. LBPPC_EXACT_MATH=0 turns it off, =1 on whatever the CPU.
    cpu = f"{os.environ.get('PROCESSOR_IDENTIFIER', '')} {platform.processor()} {cpu_info().get('vendor_id', '')}"
    if 'AuthenticAMD' not in cpu and 'AMD' not in cpu.split():
        env.setdefault('LBPPC_EXACT_MATH', '1')
    # Where link_modules.py put spu.prx (out/link.json): the 60 fps code from LittleBigPlanet 3 PC names spu.prx addresses
    # of its own link order, made module-relative with this (runtime_lbp3_60fps.c SPUADDR, docs/merge/CLASH.md).
    try:
        for module in json.loads((OUT / 'link.json').read_text(encoding='utf-8')).get('modules', []):
            if str(module.get('file', '')).endswith('/spu.prx'):
                env.setdefault('LBPPC_SPU_PRX_BASE', str(module['base']))
    except (OSError, ValueError, KeyError):
        pass
    if (OUT / 'file_edits.bin').is_file():
        env.setdefault('LBPPC_FILE_EDITS', str(OUT / 'file_edits.bin'))
    # #35: the languages this copy has no voice recordings for (quit_menu.py) speak with the English voices, their
    # text staying in the language (probe.c, voice_fallback_install). LBPPC_VOICE_FALLBACK=0 keeps their own lists.
    if (OUT / 'voice_fallback.txt').is_file() and env.get('LBPPC_VOICE_FALLBACK', '1') != '0':
        env.setdefault('LBPPC_VOICE_FALLBACK_GUIDS', (OUT / 'voice_fallback.txt').read_text().strip())
    # Other programs' Vulkan overlays, which Windows loads into every Vulkan game and which do nothing for this one:
    # Overwolf's (overlay and its OBS hook, made for Vulkan 1.2), Epic Online Services' and Rockstar's. A Radeon PC
    # with them had every swapchain refused (the game then presents through DXGI, slower). Steam's overlay, OBS's
    # game capture and the GPU makers' own layers stay. A VK_LOADER_LAYERS_DISABLE of the player's own is kept.
    if sys.platform == 'win32':
        env.setdefault('VK_LOADER_LAYERS_DISABLE', 'VK_LAYER_OW_*,VK_LAYER_EOS_Overlay,VK_LAYER_ROCKSTAR_GAMES_*')
    # Started from Steam (a Steam shortcut, the Steam Deck), the game gets Steam's Vulkan layers. Its shader
    # pre-caching (Fossilize) cannot record the port's pipelines ("Cannot copy unknown pNext sType") and was followed
    # by a crash in AMD's driver; the game keeps its own pipeline cache. Steam's overlay stays. (The Bloodborne
    # launcher did this; it went with that launcher.)
    env.setdefault('DISABLE_VK_LAYER_VALVE_steam_fossilize_1', '1')
    # The logo on the game window (launcher/assets in a checkout, assets/ in a release).
    for icon in (HERE / 'launcher' / 'assets' / 'logo-128.rgba', HERE / 'assets' / 'logo-128.rgba'):
        if icon.is_file():
            env.setdefault('LBPPC_ICON', str(icon))
            break
    # The draw pipeline (a second recording thread) and the draw preparation workers are on by default again, as in
    # LittleBigPlanet 3 PC 0.1.1, whose GPU code 0.2.0 runs. They were turned off here in October 2026 for crashes in
    # Rasterizer::RetireSubmission with Bloodborne's older copy of that code. BB_DRAW_PIPE=0 / BB_PREP_WORKERS=0 turn
    # them off (the pass and particle logs need BB_DRAW_PIPE=0).
    # The executable is loaded below 4 GiB, as the PS4 does: LBP3's SPU job code keeps pointers to the
    # executable's globals in 32 bits (a job counter at 0x8012a4d00 was truncated, its jobs' output grew
    # without bound, and every increment corrupted host memory).
    env.setdefault('LBPPC_LOW_BASE', '0x400000')
    # A compute shader of LBP3's overwrites render targets' memory as a storage buffer (clears, scratch memory
    # reused for other pictures). By default such a write reaches the images there as on the PS4: what the GPU
    # drew into them is written back to the buffer first, and they reload from it after (BufferWriteImageSync
    # in gpu/shim/bbport_toggles.h; fixed the orange flares and the scene turning into a streaky mesh on
    # pickups). This variable is the old way, used only with that switch's bit set in user/toggles.txt: the
    # images are kept and the write counts as a clear only for targets drawn additively next.
    env.setdefault('LBPPC_NO_BUFFER_IMAGE_INVALIDATE', '1')
    # LBP3 steps its world once per frame (30 per second), so 60 FPS comes from frame generation; its
    # camera, which frame generation needs, is recovered from the draws' matrices (lbp_camera.h).
    env.setdefault('LBPPC_LBP_CAMERA', '1')
    # The frame rate limit (lbppc.ini frame_rate_limit, 60 by default): above 30, LittleBigPlanet 3 PC's extra frames
    # (60 fps and more; online too unless LBPPC_60FPS_ONLINE=0) with the game paced on 60 Hz vblanks
    # (scripts/frame_rate_env.py).
    # Lower input latency otherwise: NVIDIA Reflex (AMD Anti-Lag 2 on AMD) with the 30 FPS limit kept before each game
    # frame instead of the game waiting on 60 Hz vblanks: from 84 to 29 ms between a frame's start and its present.
    # The launcher always sends its own latency choice (BB_LOW_LATENCY, BB_VBLANK_HZ, BB_FPS_LIMIT); above 30 the
    # 60 Hz pacing is assigned over it. A restart from the menu sets these again from lbppc.ini (frame_rate_env.session).
    import frame_rate_env
    frame_rate_base = dict(env)
    frame_rate_line = frame_rate_env.session(env, DATA / 'lbppc.ini')  # in the log's header (below)
    # Local co-op: no count to choose, a further controller joins in the game with Options / Start (src/runtime_pad.c);
    # lbppc.ini's old local_players line is ignored, a tester's LBPPC_LOCAL_PLAYERS fixes the count. Again at a restart.
    import local_players_env
    players_line = local_players_env.session(env, DATA / 'lbppc.ini', base=frame_rate_base)
    if players_line:
        frame_rate_line = f'{frame_rate_line}\n{players_line}' if frame_rate_line else players_line
    # The Upscaler (lbppc.ini upscaling / upscaling_quality, the launcher's Game page and the in-game menu): FSR 1 as
    # before, or DLSS / FSR 3.1 / FSR 4 with the scene below the Resolution (scripts/upscaling_env.py). Read again at a
    # restart from the menu.
    import upscaling_env
    # No upscaling line: the default for this PC (DLSS on an RTX GPU with the DLSS files beside the game, FSR 4 where
    # the game found it on a Radeon, else Off; 0.2.0-beta2).
    upscaling_line = upscaling_env.session(env, DATA / 'lbppc.ini', base=frame_rate_base, game_dir=probe.parent)
    if upscaling_line:
        frame_rate_line = f'{frame_rate_line}\n{upscaling_line}' if frame_rate_line else upscaling_line
    # Beta: frame rate, pacing and where each frame's time went, every 5 s in the log (a few KB a minute), so a
    # player's slow level can be told apart (the game's own work, the GPU, shader compiles, stalls).
    env.setdefault('BB_FRAME_STATS', '1')
    use_shader_list(env)
    # LBPPC_PROFILE=1 (Debug page: "Slow-frame profiler", off by default): where the game's main thread was during
    # each slow frame, and CPU per thread ("Profile:" and "Threads:" lines). Measured to cost nothing visible.
    # Guest writes into GPU-written memory skip the copy back (buffer_cache.cpp): faster in busy levels, nothing
    # found wrong in testing. Debug page: "Skip GPU readbacks".
    env.setdefault('LBPPC_WRITE_FAULT_NO_READBACK', '1')
    # Linear images are not read back to guest memory each frame, as in LittleBigPlanet 3 PC, which turned them off
    # for LBP3 for speed: the game rewrites the few small linear images it reads back (64x32 and 64x512 targets) every
    # frame, so each write waited for the GPU's copy (about 200 ms a second of the game's main thread in Needlepoint
    # Peaks). Photos, Pod thumbnails and icons keep their own readback (LBP3_F111_CAPTURE), which is on only without
    # this one. BB_READBACK_LINEAR=1 brings linear readbacks back, for images of every size.
    env.setdefault('BB_READBACK_LINEAR', '0')
    # LBPPC_TOGGLES=1 (Debug page: "Optimization switches", off by default): optimizations switched off while the
    # game runs, by writing their mask (gpu/shim/bbport_toggles.h, src/runtime_memory.c) to user/toggles.txt; read 4
    # times a second. Found the climbing teleports.
    if env.get('LBPPC_TOGGLES') == '1':
        env.setdefault('BB_TOGGLE_FILE', str(user / 'toggles.txt'))
    # LBPPC_KEY_PROMPTS=1 (unfinished, off; key_prompts.h): the face button icons show the keys bound to them in
    # input.ini.
    if env.get('LBPPC_KEY_PROMPTS') == '1':
        env.setdefault('LBPPC_KEY_LABELS', key_labels(DATA / 'input.ini'))
    # Online: LBPPC_NP_USER=<name> signs in locally as that player (no PSN or shadNet account) and
    # LBPPC_SERVER=<url> sends the game's server requests (Sony's, now closed) to a custom server, such as a
    # Refresh instance.
    # Or BB_SHADNET_SERVER=<host[:port]>, BB_SHADNET_NPID and BB_SHADNET_PASSWORD: signed in to a shadNet server (friends,
    # and the signaling that connects players to each other for multiplayer); its WebAPI (port 31315) answers the
    # game's PSN Web API calls.
    if env.get('BB_SHADNET_NPID'):
        env.setdefault('BB_ONLINE', '1')
        # Beta: sign-in, sessions, invitations and joins in the log (the online classes from info).
        env.setdefault('BB_ONLINE_LOG', '1')
        # What the server's clientversions.cfg checks (it can turn old LBPPC builds away).
        env.setdefault('BB_CLIENT_VERSION', f"LBPPC {env.get('LBPPC_VERSION', 'development build')}")
        env.setdefault('BB_P2P_PORT', '0')
        # The router forwards the P2P port to this PC (UPnP), so a joining player can reach the host: without
        # it their packets stop at the host's router. BB_UPNP=0 turns it off.
        env.setdefault('BB_UPNP', '1')
        host = env.get('BB_SHADNET_SERVER', '127.0.0.1').rsplit(':', 1)[0]
        env.setdefault('BB_SHADNET_WEBAPI', f'http://{host}:31315')
    elif env.get('LBPPC_NP_USER'):
        env.setdefault('BB_ONLINE', '1')
        # LBP3 binds its own P2P socket to the PS4's port, 3658 (its transport, which every multiplayer message,
        # its own party's included, goes through): the PSN signaling library takes another free port.
        env.setdefault('BB_P2P_PORT', '0')
    if env.get('LBPPC_SERVER') and not env.get('SHADPS4_HTTP_HOST_OVERRIDES_JSON'):
        overrides = OUT / 'host_overrides.json'
        # Levels, icons and photos come from res0..resf.littlebigplanetps3.online.scee.com (picked by the file's
        # hash): those go to the same server.
        hosts = ['littlebigplanetps3.online.scee.com'] + [f'res{d}.littlebigplanetps3.online.scee.com'
                                                          for d in '0123456789abcdef']
        overrides.write_text(json.dumps({host: env['LBPPC_SERVER'] for host in hosts}), encoding='utf-8')
        env['SHADPS4_HTTP_HOST_OVERRIDES_JSON'] = str(overrides)
    if MSYS2_BIN.is_dir():
        env['PATH'] = f'{MSYS2_BIN}{os.pathsep}{env.get("PATH", "")}'
    if LINUX:
        env = host_environment(env)
        # The GPU layer's caches (shaders, pipelines) beside the saves.
        env.setdefault('BB_GPU_USER_DIR', str(user))
    command = [str(probe), str(OUT / 'boot-linked.bin'), '--content-profile', str(OUT / 'content.bin'),
               '--app0', str(game), *(('--update', str(update)) if update else ()), *system_args,
               '--user', str(user), '--timeout', '0', *argv[1:]]
    keep_previous_log()
    # The saves in use (the launcher's save file, LBPPC_SAVE_DIR, else Main) are copied beside them before every start
    # (scripts/save_backup.py, from LittleBigPlanet 3 PC; the launcher's Saves page restores one). A failed copy is
    # logged and the game starts anyway.
    try:
        import save_backup
        if made := save_backup.backup(Path(env.get('LBPPC_SAVE_DIR') or user / 'savedata')):
            print(f'Saves backed up to {made}', flush=True)
    except OSError as error:
        print(f'Save backup failed, starting anyway: {error}', flush=True)
    # Players post their logs: every line loses the player's own details (IP addresses, names, the Windows user)
    # before it is written or shown (scripts/log_privacy.py); the trophy key too.
    scrub = log_privacy.from_environment(env, keys_file=DATA / 'keys.json')
    with (OUT / 'last_run.log').open('wb') as log:
        summary = scrub(system_summary() + files_line + '\n' + switches_line + '\n' +
                        (frame_rate_line + '\n' if frame_rate_line else ''))
        log.write(summary.encode())
        sys.stdout.write(summary)
        # A driver too old for the game: Windows would refuse it with 0xC0000139, naming LBPPC-Game.exe.
        stop, driver = driver_check(env)
        if driver:
            log.write(scrub(driver + '\n').encode())
            sys.stdout.write(driver + '\n')
            sys.stdout.flush()
        if stop:
            return 1
        while True:
            process = subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                       stderr=subprocess.STDOUT, env=env, cwd=DATA)  # lbppc.ini, input.ini
            for raw in process.stdout:
                line = scrub(raw.decode('utf-8', 'replace')).encode('utf-8')
                log.write(line)
                # On disk at once: the file's buffer (128 KiB in newer Pythons) held the last minutes of play, lost
                # when the game or the PC ended hard, and kept the log behind for whatever reads it live.
                log.flush()
                sys.stdout.buffer.write(line)
                sys.stdout.flush()
            code = process.wait()
            if code != RESTART_EXIT_CODE:
                break
            # merge M-R11: the frame rate the menu saved (lbppc.ini), with its pacing; not the first start's.
            frame_rate_line = frame_rate_env.session(env, DATA / 'lbppc.ini', base=frame_rate_base)
            local_players_env.session(env, DATA / 'lbppc.ini', base=frame_rate_base)
            if upscaling_line := upscaling_env.session(env, DATA / 'lbppc.ini', base=frame_rate_base,
                                                       game_dir=probe.parent):
                frame_rate_line = f'{frame_rate_line}\n{upscaling_line}' if frame_rate_line else upscaling_line
            restart = 'Restarting the game (settings menu)\n' + (frame_rate_line + '\n' if frame_rate_line else '')
            log.write(scrub(restart).encode())
            sys.stdout.write(restart)
            sys.stdout.flush()
    if code:
        # Windows status codes say how it ended: 0xC00000FD stack overflow, 0xC0000374 heap corruption,
        # 0xC0000409 fast fail (abort, a security check), 0xC0000005 access violation.
        if os.name != 'nt' and code < 0:  # ended by a signal: SIGSEGV is Windows' access violation
            import signal
            try:
                name = signal.Signals(-code).name
            except ValueError:
                name = f'signal {-code}'
            ended = f'Game exited with {name}'
        else:
            ended = f'Game exited with 0x{code & 0xffffffff:08X}'
            if code & 0xffffffff == 0xC0000139:  # entry point not found: a DLL older than the game, most often Vulkan's
                ended += ('\nA file the game needs is too old or missing, most often the graphics driver. Install the '
                          'latest driver for your graphics card, restart the PC and start LBPPC again.')
        print(ended, file=sys.stderr)
        # In the log too: a report's last_run.log otherwise ends with no word of how the game ended, and a start
        # that dies before its first line (Windows refusing the program, a missing DLL) leaves only the header.
        try:
            with (OUT / 'last_run.log').open('a', encoding='utf-8') as log:
                log.write(ended + '\n')
        except OSError:
            pass
    return 0 if code == 0 else 1


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
