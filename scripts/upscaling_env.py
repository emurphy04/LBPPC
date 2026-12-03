# SPDX-License-Identifier: GPL-3.0-or-later
"""The Upscaler choice (0.2.0, M-R13): lbppc.ini `upscaling` and `upscaling_quality` (the launcher's Game page and the
in-game menu) -> the game's environment for one session. Mirrors gpu/shim/lbppc_upscaling.h (tests/test_upscaling_env.py
checks the two agree).

- off, fsr1: as 0.1.x: the game renders at the launcher's Resolution (LBPPC_RENDER_RES), FSR 1 (BB_FSR1) or a plain
  stretch to the window.
- fsr3, fsr4, dlss: the Resolution is the output (window, display buffers, the game's UI: LBPPC_OUTPUT_RES); the scene
  renders at output / scale (LBPPC_RENDER_RES; Native AA renders at the output and only anti-aliases), and the GPU layer
  runs the upscaler through the LBP3 scene profile (LBPPC_UPSCALE_PROFILE, LBPPC_UPSCALING). Purely GPU-side: the game's
  steps are the same (online too).
- No `upscaling` line (the player never chose; 0.2.0-beta2, Ethan): the default for this PC (default_choice): DLSS on
  an NVIDIA RTX GPU with the DLSS files, FSR 4 on an AMD GPU where the game found FSR 4 runs (Radeon RX 9000), else
  Off as before; at Quality (DEFAULT_QUALITY). The line stays absent, so the default follows the PC; a choice in the
  launcher or the in-game menu writes it.

A LBPPC_UPSCALING a tester set (beta.env, the shell) wins over the file, as the other test switches do. The game writes
upscalers.ini beside lbppc.ini at each start (what this PC can run, and its GPU); the launcher greys the rest with its
reason.
"""

import math
import os
import re
from pathlib import Path

KEY = 'upscaling'
QUALITY_KEY = 'upscaling_quality'
CHOICES = ('off', 'fsr1', 'fsr3', 'fsr4', 'dlss')  # lbppc_upscaling.h ChoiceKeys
NAMES = {'off': 'Off', 'fsr1': 'FSR 1', 'fsr3': 'FSR 3.1', 'fsr4': 'FSR 4', 'dlss': 'DLSS'}
TEMPORAL = ('fsr3', 'fsr4', 'dlss')
QUALITIES = ('native', 'quality', 'balanced', 'performance')  # lbppc_upscaling.h QualityKeys
QUALITY_NAMES = {'native': 'Native AA', 'quality': 'Quality', 'balanced': 'Balanced', 'performance': 'Performance'}
# lbppc_upscaling.h QualityScales (floats there: 1.7f is 1.7000000476837158, kept so both round alike)
SCALES = {'native': 1.0, 'quality': 1.5, 'balanced': 1.7000000476837158, 'performance': 2.0}
# Quality (Ethan, 0.2.0-beta2 final; the first beta2 build had Native AA): at the 1080p default the scene draws at
# 1280x720 and the upscaler brings it to 1920x1080 (lbppc_upscaling.h DefaultQuality). No line = this default, so
# no migration: no released launcher wrote upscaling_quality=native unasked (0.2.0-beta1's default was Quality too).
DEFAULT_QUALITY = 'quality'
SET = ('LBPPC_UPSCALING', 'LBPPC_UPSCALE_PROFILE', 'LBPPC_OUTPUT_RES', 'BB_UPSCALE_PRESET')
AVAILABILITY_FILE = 'upscalers.ini'
# The DLSS files beside the game (packaging/windows/import_dlss.py); the bridge's name before 0.1.1 still loads.
DLSS_BRIDGES = ('lbppc_dlss.dll', 'bbport_dlss.dll')
DLSS_RUNTIME = 'nvngx_dlss.dll'
NVIDIA, AMD = 0x10de, 0x1002


def read_ini(ini: Path) -> dict:
    """lbppc.ini as key -> value (the last line wins, as the game reads it); {} when missing."""
    values = {}
    try:
        for line in ini.read_text(encoding='utf-8', errors='replace').splitlines():
            key, sep, value = line.partition('=')
            if sep:
                values[key.strip()] = value.strip()
    except OSError:
        pass
    return values


def choice_of(values: dict):
    """(choice, quality) from lbppc.ini's values; choice None when the line is absent or unknown."""
    choice = values.get(KEY, '').lower()
    quality = values.get(QUALITY_KEY, '').lower()
    return (choice if choice in CHOICES else None), (quality if quality in QUALITIES else DEFAULT_QUALITY)


def parse_size(text: str):
    try:
        w, h = (int(v) for v in text.lower().split('x'))
        return (w, h) if w > 0 and h > 0 else None
    except (ValueError, AttributeError):
        return None


def render_size(output, quality: str):
    """lbppc_upscaling.h RenderSize: even sizes at output / scale, the output's aspect, at least 640x360."""
    scale = SCALES.get(quality, 1.0)

    def lround(x):
        return int(math.floor(x + 0.5))  # std::lround for positive values (Python's round() rounds halves to even)

    w, h = lround(output[0] / scale / 2.0) * 2, lround(output[1] / scale / 2.0) * 2
    if w < 640 or h < 360:
        grow = max(640.0 / max(1, w), 360.0 / max(1, h))
        w, h = lround(w * grow / 2.0) * 2, lround(h * grow / 2.0) * 2
    return min(w, output[0]), min(h, output[1])


def jitter_phases(render_width: int, output_width: int) -> int:
    """lbppc_upscaling.h JitterPhases: 8 x (output / render)^2, 8..256."""
    if not render_width or not output_width:
        return 8
    ratio = output_width / render_width
    return int(min(max(math.ceil(8.0 * ratio * ratio), 8.0), 256.0))


def availability(data_dir: Path) -> dict:
    """upscalers.ini (written by the game): choice -> None when it runs here, else the one-line reason. Missing file
    (the game never started here): {} (unknown, nothing greyed but DLSS without its files, the launcher's own check)."""
    found = {}
    for key, value in read_ini(Path(data_dir) / AVAILABILITY_FILE).items():
        if key in TEMPORAL:
            found[key] = None if value == 'ok' else value
    return found


def game_gpu(data_dir: Path):
    """(vendor id, name) of the GPU the game used at its last start (upscalers.ini gpu_vendor / gpu, since
    0.2.0-beta2), else None."""
    values = read_ini(Path(data_dir) / AVAILABILITY_FILE)
    try:
        return int(values.get('gpu_vendor', ''), 16), values.get('gpu', '')
    except ValueError:
        return None


def gpu_adapters() -> list:
    """The display adapters' names Windows lists (its display class in the registry: no program started, no driver
    call), for a first start before the game has written upscalers.ini. [] elsewhere or when unreadable."""
    if os.name != 'nt':
        return []
    try:
        import winreg
    except ImportError:
        return []
    names = []
    path = r'SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}'
    try:
        with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, path) as display:
            for index in range(64):
                try:
                    sub = winreg.EnumKey(display, index)
                except OSError:
                    break
                if not re.fullmatch(r'\d{4}', sub):
                    continue
                try:
                    with winreg.OpenKey(display, sub) as adapter:
                        names.append(str(winreg.QueryValueEx(adapter, 'DriverDesc')[0]))
                except OSError:
                    continue
    except OSError:
        return []
    return names


def nvidia_rtx(name: str) -> bool:
    """An NVIDIA RTX GPU by its name ("NVIDIA GeForce RTX 4070", "NVIDIA RTX A4000", "Quadro RTX 5000")."""
    return bool(re.search(r'\bRTX\b', name, re.IGNORECASE)) and ('nvidia' in name.lower() or 'quadro' in name.lower())


def dlss_installed(game_dir) -> bool:
    """The DLSS files beside the game; True when not known (no folder given)."""
    if game_dir is None:
        return True
    game_dir = Path(game_dir)
    return (game_dir / DLSS_RUNTIME).is_file() and any((game_dir / name).is_file() for name in DLSS_BRIDGES)


def default_choice(data_dir: Path, game_dir=None, adapters=None) -> str:
    """The Upscaler when lbppc.ini has no `upscaling` line (0.2.0-beta2, Ethan): DLSS on an NVIDIA RTX GPU, FSR 4 on an
    AMD Radeon RX 9000 only where it runs, otherwise Off (as before).

    After the game's first start, upscalers.ini says what runs on the GPU it uses: DLSS when dlss=ok (an RTX GPU with
    the DLSS files), else FSR 4 when fsr4=ok on an AMD GPU (the game offers FSR 4 only where a route works: the AMD
    driver's FSR 4.1.2 or the INT8 model's files; the package ships neither file set, so it is the driver's on a
    Radeon RX 9000), else Off. Before it (a new install): DLSS when Windows lists an NVIDIA RTX adapter and the DLSS
    files are there, else Off (FSR 4 waits for the game's own check, so a first start never asks for one that
    falls back to FSR 3.1). `adapters`: the adapters' names (tests); default gpu_adapters()."""
    found = availability(data_dir)
    if found:
        gpu = game_gpu(data_dir)
        if 'dlss' in found and found['dlss'] is None and dlss_installed(game_dir):
            return 'dlss'
        vendor_amd = gpu[0] == AMD if gpu else any(re.search(r'\b(AMD|Radeon)\b', name, re.IGNORECASE)
                                                   for name in (gpu_adapters() if adapters is None else adapters))
        if 'fsr4' in found and found['fsr4'] is None and vendor_amd:
            return 'fsr4'
        return 'off'
    names = gpu_adapters() if adapters is None else adapters
    if any(nvidia_rtx(name) for name in names) and dlss_installed(game_dir):
        return 'dlss'
    return 'off'


def session(env: dict, ini: Path, base: dict = None, game_dir=None, adapters=None) -> str:
    """Sets the session's upscaler environment from lbppc.ini (see the module text); `base` is the environment before
    any session (default env itself: a restart from the menu starts from it again). `game_dir`: the game's folder (its
    DLSS files), `adapters`: for default_choice. Returns the log line."""
    base = env if base is None else base
    for name in SET:
        if name in base:
            env[name] = base[name]
        else:
            env.pop(name, None)
    if 'LBPPC_RENDER_RES' in base:
        env['LBPPC_RENDER_RES'] = base['LBPPC_RENDER_RES']
    values = read_ini(ini)
    choice, quality = choice_of(values)
    default = ''
    tester = base.get('LBPPC_UPSCALING', '').lower()
    if tester in CHOICES:
        choice = tester
        quality = base.get('LBPPC_UPSCALE_QUALITY', quality).lower()
        quality = quality if quality in QUALITIES else DEFAULT_QUALITY
    elif choice is None:
        choice = default_choice(Path(ini).parent, game_dir, adapters)
        default = ' (default for this PC)'
        if choice == 'off':
            return ''  # as before 0.2.0: the launcher's own FSR 1 setting (BB_FSR1) is left as it is
    if choice not in TEMPORAL:
        env.pop('LBPPC_UPSCALING', None)
        env['BB_FSR1'] = '1' if choice == 'fsr1' else '0'
        return f'Upscaler: {NAMES[choice]}'
    output = parse_size(base.get('LBPPC_RENDER_RES', '')) or (1920, 1080)
    render = render_size(output, quality)
    env['LBPPC_UPSCALING'] = choice
    env['LBPPC_UPSCALE_PROFILE'] = 'lbp3'
    env['BB_UPSCALE_PRESET'] = str(QUALITIES.index(quality))
    env['BB_FSR1'] = '0'
    env['LBPPC_RENDER_RES'] = f'{render[0]}x{render[1]}'
    if render != output:
        env['LBPPC_OUTPUT_RES'] = f'{output[0]}x{output[1]}'
    else:
        env.pop('LBPPC_OUTPUT_RES', None)
    return (f'Upscaler: {NAMES[choice]} {QUALITY_NAMES[quality]}{default}: scene {render[0]}x{render[1]}, '
            f'output {output[0]}x{output[1]}')
