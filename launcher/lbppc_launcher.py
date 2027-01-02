#!/usr/bin/env python3
"""LBPPC launcher: pick the game folder (the player's own dump), choose the resolution, display mode and
frame generation, and play. Settings are kept in user/launcher.json; frame generation also goes to
lbppc.ini, which the renderer reads. The game runs through run.py with the same Python.

Its look follows LittleBigPlanet 3's menus (lbppc_theme.py draws it); the banner is the dump's own artwork
(sce_sys/pic1.png). Nothing of the game ships with the launcher.

usage: python launcher/lbppc_launcher.py
"""
import base64
import gc
import json
import math
import os
from pathlib import Path
import queue
import re
import shutil
import struct
import subprocess
import sys
import threading
import time
import tkinter as tk
import webbrowser
from tkinter import filedialog, font as tkfont, messagebox, ttk

from PIL import Image, ImageTk

VERSION = '0.2.1'
DISCORD = 'https://discord.gg/YqfBQCU4vc'  # the permanent invite: help, bug reports, finding co-op partners
# Discord Rich Presence (scripts/discord_presence.py): LBPPC's application on the Discord Developer Portal, whose name
# Discord shows ("Playing LBPPC") and whose art asset "lbppc" is the picture. Empty: no presence.
DISCORD_APP_ID = '1569417825045712926'
BLURPLE = (88, 101, 242)  # Discord's own colour, for its button
# Packaged (frozen with PyInstaller): LBPPC.exe sits in the package folder and runs run.py itself (--script).
FROZEN = getattr(sys, 'frozen', False)
ROOT = Path(sys.executable).resolve().parent if FROZEN else Path(__file__).resolve().parent.parent
BIN = ROOT / 'bin' if (ROOT / 'bin' / ('LBPPC-Game.exe' if os.name == 'nt' else 'LBPPC-Game')).is_file() else ROOT / 'out'
if not FROZEN:
    sys.path.insert(0, str(ROOT / 'scripts'))  # frozen, PyInstaller bundles the module
import online_accounts  # noqa: E402
import lbppc_signin  # noqa: E402
import game_setup  # noqa: E402
import game_files  # noqa: E402
import save_import  # noqa: E402
import save_files  # noqa: E402
import save_backup  # noqa: E402
import lbp3_import  # noqa: E402
import log_privacy  # noqa: E402
import trophies  # noqa: E402
import discord_presence  # noqa: E402
import upscaling_choice as UC  # noqa: E402  (0.2.0: the Upscaler cell; scripts/upscaling_env.py)
import updater  # noqa: E402
import crash_reasons  # noqa: E402
import ui_scale  # noqa: E402
sys.path.insert(0, str(Path(__file__).resolve().parent))
import lbppc_theme as theme  # noqa: E402
import shader_sharing  # noqa: E402  (0.2.1: shader lists from and for other players)
from i18n import N_, t  # noqa: E402
import i18n  # noqa: E402
import input_settings  # noqa: E402
import launcher_options as LO  # noqa: E402
import whats_new  # noqa: E402  (the "What's new" card after an update)
# The player's files (user/, out/, lbppc.ini, input.ini): next to the program, or in LBPPC_DATA_DIR, which the Linux
# AppImage's AppRun sets to ~/.local/share/LBPPC (its program files are read-only). run.py reads the same variable.
DATA = Path(os.environ['LBPPC_DATA_DIR']).expanduser() if os.environ.get('LBPPC_DATA_DIR') else ROOT
LINUX = sys.platform.startswith('linux')
# Running from the AppImage (Linux): the AppImage file itself, which is what starts the launcher again (its program
# files are a mount that goes away when this launcher closes).
APPIMAGE = Path(os.environ['APPIMAGE']) if LINUX and os.environ.get('APPIMAGE') else None
USER = DATA / 'user'
SETTINGS = USER / 'launcher.json'
INI = DATA / 'lbppc.ini'
if not INI.exists() and (ROOT / 'bbport.ini').is_file():  # its name before 0.1.1 (the Bloodborne port's): kept
    try:
        (ROOT / 'bbport.ini').rename(INI)
    except OSError:
        pass
INPUT_INI = DATA / 'input.ini'  # the game's controls (runtime_input_config.c), the Controls page's
# The player's own PS4 trophy key, in shadPS4's keys.json (run.py passes it to scripts/trophies.py). Never in a report.
KEYS_FILE = DATA / 'keys.json'
LOG = DATA / 'out' / 'last_run.log'

# The game renders at these sizes natively (LBPPC_RENDER_RES: its render targets are made that large).
# Other aspects widen the view (ultrawide: more of the level at the sides, the menus laid out for it). Wider than
# 4480 the game does not survive yet (probe.c render_res_install); the window scales the picture up.
RESOLUTIONS = [(N_('1280 x 720 (lighter on the GPU)'), '1280x720'), (N_('1920 x 1080 (original)'), '1920x1080'), ('2560 x 1440', '2560x1440'), ('3840 x 2160 (4K)', '3840x2160'),
               ('2560 x 1080 (21:9)', '2560x1080'), ('3440 x 1440 (21:9)', '3440x1440'),
               ('3840 x 1600 (21:9)', '3840x1600'), ('3840 x 1080 (32:9)', '3840x1080'),
               ('4480 x 1260 (32:9)', '4480x1260')]
# BB_WINDOW_MODE: borderless covers the desktop; exclusive takes the display mode.
DISPLAY_MODES = [(N_('Windowed'), 'windowed'), (N_('Borderless fullscreen'), 'borderless'),
                 (N_('Exclusive fullscreen'), 'fullscreen')]
# lbppc.ini frame_gen: frames generated between the game's (the in-game menu's Frame rate page, its names).
FRAME_GENS = [(N_('Off'), 'off'), (N_('FSR 3.1 (any GPU)'), 'fsr3'), (N_('DLSS (NVIDIA RTX 40/50)'), 'dlss')]
# BB_FSR1: the finished picture scaled to the window with AMD FSR 1 instead of a plain stretch (the Upscaler's FSR 1;
# only does something when the resolution is below the window's). BB_RCAS / BB_RCAS_ATTENUATION: FSR 1's sharpening
# (RCAS), in thousandths of a stop: 0 is the sharpest; the list beside the Upscaler when FSR 1 is chosen (0.2.0).
SHARPENING = [(N_('No sharpening'), 'off'), (N_('Low sharpening'), 'low'), (N_('Medium sharpening'), 'medium'),
              (N_('High sharpening'), 'high'), (N_('Maximum sharpening'), 'max')]
SHARPENING_ATTENUATION = {'low': 800, 'medium': 250, 'high': 100, 'max': 0}
# BB_LOW_LATENCY: NVIDIA Reflex (AMD Anti-Lag 2 on AMD), with the 30 FPS limit kept before each game frame.
LATENCY = [(N_('On (NVIDIA Reflex / AMD Anti-Lag 2)'), 'on'), (N_('On + Boost (NVIDIA)'), 'boost'), (N_('Off'), 'off')]
# lbppc.ini frame_rate_limit (LittleBigPlanet 3 PC's 60 fps, merge step S3): the game draws the in-between frames
# itself (the menu's names). 60 by default since 0.2.0, online too (LBPPC_60FPS_ONLINE=0: online at 30;
# scripts/frame_rate_env.py). merge M-R11 (Ethan): a list of its own; frame generation adds its frames between the
# drawn ones (LBPPC_60FPS_WITH_FG=0: their never-both rule).
FRAME_RATE_LIST = [(N_('30 (original)'), '30'), (N_('60'), '60'), (N_('120'), '120'),
                   (N_('Match display'), '0')]
FRAME_RATES = {'rate60': '60', 'rate120': '120', 'rate0': '0'}  # launcher.json frame_gen values before M-R11
# A limit the in-game menu set that is not in the list (unlimited, a custom number): shown as itself, kept on save.
FRAME_RATE_CUSTOM = 'custom'
# frame_rate_limit when lbppc.ini has no line (scripts/frame_rate_env.py DEFAULT_LIMIT, BbSettings::FrameRateDefault).
FRAME_RATE_DEFAULT = '60'
OPTIONS = [('resolution', N_('Resolution'), RESOLUTIONS,
            N_('Lower runs faster; wider than 16:9 shows more.')),
           ('display', N_('Display mode'), DISPLAY_MODES,
            N_('Borderless suits most screens; a full-size window is shrunk.')),
           # merge M-R11: both hints follow the choices (Launcher.frame_rate_hint).
           ('frame_rate', N_('Frame rate'), FRAME_RATE_LIST, N_('Above 30 the game draws extra frames itself.')),
           ('frame_gen', N_('Frame generation'), FRAME_GENS, N_('Adds generated frames between the game\'s.')),
           ('latency', N_('Low latency'), LATENCY, N_('Less delay between your input and the screen.')),
           # 0.2.0 (M-R13): Off, FSR 1, FSR 3.1, FSR 4, DLSS, with Quality (or FSR 1's Sharpening) beside it when it
           # means something (launcher/upscaling_choice.py; lbppc.ini upscaling / upscaling_quality).
           ('upscaling', N_('Upscaler'), UC.CHOICES, N_('Sharper when the resolution is below your screen\'s.')),
           ('language', N_('Language'), None, N_('The game and this launcher. Automatic follows Windows.'))]
# The game's language: the PS4 system language LittleBigPlanet 3 reads (BB_LANGUAGE, runtime_services.c), numbered as
# the game's own E_LANG list and the PS4's. The US edition allows only English and French by itself; LBPPC lifts that
# (language_install, probe.c), so every language with text in the copy works. Arabic has none (only a subtitle stub).
LANGUAGES = [(N_('Automatic'), 'auto'), ('English (US)', '1'), ('English (UK)', '18'), ('Français', '2'),
             ('Español (España)', '3'), ('Español (Latinoamérica)', '20'), ('Deutsch', '4'), ('Italiano', '5'),
             ('Nederlands', '6'), ('Português (Portugal)', '7'), ('Português (Brasil)', '17'), ('Русский', '8'),
             ('Suomi', '12'), ('Svenska', '13'), ('Dansk', '14'), ('Norsk', '15'), ('Polski', '16')]
OPTIONS[-1] = OPTIONS[-1][:2] + (LANGUAGES,) + OPTIONS[-1][3:]
# Offered for the Asian edition (CUSA00693) only. Every edition has these languages' text, but the US copy's own file map
# (output/orbisguids.map) names Chinese fonts (gamedata/fonts/ch-*.fnt) that aren't in it.
ASIAN_LANGUAGES = [('한국어', '9'), ('繁體中文', '10'), ('简体中文', '11')]


def game_edition(game):
    """The chosen game's TITLE_ID, or '' (none chosen, or its drive isn't there)."""
    root = game_setup.Folder(game).root if game else None
    return game_files.edition(root) if root else ''


def languages_for(edition, setting='auto'):
    """The Language list for an edition. While the edition can't be read (an unplugged drive), an Asian language chosen
    before stays in the list, so it isn't lost."""
    keep = not edition and setting in {code for _name, code in ASIAN_LANGUAGES}
    return LANGUAGES + (ASIAN_LANGUAGES if edition == game_files.ASIA or keep else [])


def asian_windows_language():
    """Korean or Chinese when Windows is in it (Automatic, the Asian edition), else None."""
    if LINUX:
        name = next((os.environ[v] for v in ('LC_ALL', 'LC_MESSAGES', 'LANG') if os.environ.get(v)), '')
        name = name.split('.')[0].split('@')[0]
        return '9' if name.startswith('ko') else None if not name.startswith('zh') else \
            '10' if name in ('zh_TW', 'zh_HK', 'zh_MO') else '11'
    try:
        import ctypes
        lang = ctypes.windll.kernel32.GetUserDefaultUILanguage()
    except (AttributeError, OSError):
        return None
    if lang & 0x3ff == 0x12:
        return '9'
    if lang & 0x3ff == 0x04:  # Chinese: Taiwan, Hong Kong and Macau write Traditional
        return '10' if lang in (0x0404, 0x0c04, 0x1404, 0x7c04) else '11'
    return None


def linux_language():
    """The game language for the desktop's language (LC_ALL, LC_MESSAGES, LANG: "fr_FR.UTF-8"), English (US) when
    the game doesn't have it."""
    name = next((os.environ[v] for v in ('LC_ALL', 'LC_MESSAGES', 'LANG') if os.environ.get(v)), '')
    language, _, country = name.split('.')[0].split('@')[0].partition('_')
    language, country = language.lower(), country.upper()
    if language == 'en':
        return '1' if country in ('', 'US', 'CA') else '18'
    if language == 'es':
        return '3' if country in ('', 'ES') else '20'
    if language == 'pt':
        return '17' if country == 'BR' else '7'
    return {'fr': '2', 'de': '4', 'it': '5', 'nl': '6', 'ru': '8', 'fi': '12', 'sv': '13', 'da': '14', 'nb': '15',
            'no': '15', 'nn': '15', 'pl': '16'}.get(language, '1')


def windows_language():
    """The game language for Windows' display language (Automatic), English (US) when the game doesn't have it."""
    if LINUX:
        return linux_language()
    try:
        import ctypes
        lang = ctypes.windll.kernel32.GetUserDefaultUILanguage()
    except (AttributeError, OSError):
        return '1'
    primary, full = lang & 0x3ff, lang
    if primary == 0x09:  # English: the UK, Ireland, Australia and the like get UK English
        return '1' if full in (0x0409, 0x1009, 0x2409) else '18'
    if primary == 0x0a:  # Spanish: Spain's, or Latin American
        return '3' if full in (0x0c0a, 0x040a) else '20'
    if primary == 0x16:  # Portuguese: Brazil's, or Portugal's
        return '17' if full == 0x0416 else '7'
    return {0x0c: '2', 0x07: '4', 0x10: '5', 0x13: '6', 0x19: '8', 0x0b: '12', 0x1d: '13', 0x06: '14',
            0x14: '15', 0x15: '16'}.get(primary, '1')
# The game's progress through the shader list at its start: 'Shaders: preparing 120 of 464'.
SHADER_PROGRESS = re.compile(r'^Shaders: (preparing|building) (\d+) of (\d+)$')
# The Debug page's Diagnostics: (key, environment variable, title, hint, default). Each is passed to the game on
# Play as 1 or 0.
DIAGNOSTICS = [('frame_stats', 'BB_FRAME_STATS', N_('Frame log'), N_('Frame rate, pacing and every slow frame in the log.'),
                True),
               ('profile', 'LBPPC_PROFILE', N_('Slow-frame profiler'),
                N_('What the game waited for in each slow frame, and the CPU each thread used.'), False),
               ('positions', 'LBPPC_POS_LOG', N_('Player positions'),
                N_('Each player\'s position and buttons at every step. Large logs: for chasing a bug.'), False),
               ('no_readback', 'LBPPC_WRITE_FAULT_NO_READBACK', N_('Skip slow GPU reads'),
                N_('Faster in busy levels. Turn it off if something flickers or looks wrong.'), True),
               ('toggles', 'LBPPC_TOGGLES', N_('Optimization switches'),
                N_('Turns optimizations off while the game runs, from user/toggles.txt. For chasing a bug.'), False),
               ('friends_log', 'LBPPC_FRIENDS_LOG', N_('Friends menu log'),
                N_('What the game\'s Friends menu holds, every 5 seconds while online.'), False),
               ('async_shaders', 'BB_ASYNC_PIPELINES', N_('Background shader builds'),
                N_('Builds new shaders without pausing. Off: no pop-in, but short freezes.'), True),
               # 0.2.1 (launcher/shader_sharing.py): after a session, the shaders this PC used go to the list server.
               ('share_shaders', 'LBPPC_SHARE_SHADERS', N_('Share my shader list to help other players'),
                N_('Sends which game shaders this PC used and with which settings. No personal data, file paths or '
                   'account name.'), False)]
# 0.2.0 (Ethan): the two 60 fps test rules (LBPPC_60FPS_SLOW_START, LBPPC_60FPS_SLOW_PC) are no longer on the Debug
# page; they stay hidden developer switches, off unless set in the environment.
# merge M-R11 (design review): the Debug page's panels, in this order; the lbppc.ini switches (LO.DEBUG) go with the
# logs.
DEBUG_PANELS = [(N_('Logs'), ('frame_stats', 'profile', 'positions', 'friends_log')),
                (N_('Fixes'), ('async_shaders', 'no_readback', 'toggles', 'share_shaders'))]
# The counter, recording, reports, the Create mouse and the other lbppc.ini switches the in-game menu also changes:
# launcher_options.py (Extras, Controls and Debug pages; merge M-R11).
# frame_gen when nothing chose it: Off since 0.2.0-beta2 (Ethan: the game's own extra frames already give 60, and
# DLSS frame generation softened Sackboy's idle; G1-NOTES "Smear in motion"). DLSS from 0.0.1 to 0.2.0-beta1.
FRAME_GEN_DEFAULT = 'off'
# The Create mode mouse (lbppc.ini mouse_create; no line = on since 0.2.0-beta2): turned on once for existing players
# (forget_written_mouse_off; marker mouse_create_default).
MOUSE_CREATE_DEFAULT = 'on'
DEFAULTS = {'game': '', 'update': '', 'language': 'auto', 'logs_scrubbed': False, 'resolution': '1920x1080', 'display': 'borderless', 'frame_gen': FRAME_GEN_DEFAULT, 'latency': 'on',
            'upscaling': 'off', 'upscaling_quality': UC.DEFAULT_QUALITY, 'sharpening': 'medium', 'beta_notice_seen': False, 'frame_rate': FRAME_RATE_DEFAULT,
            # The default frame rate this launcher.json has seen (forget_written_frame_rate): '' before 0.2.0.
            'frame_rate_default': '',
            # The default frame generation this launcher.json has seen (forget_written_frame_gen): '' before
            # 0.2.0-beta2.
            'frame_gen_default': '',
            # The Create mouse default this launcher.json has seen (forget_written_mouse_off): '' before 0.2.0-beta2.
            'mouse_create_default': '',
            # The setup's Trophies step was shown (TrophyStep): once per launcher.json, after a setup.
            'trophy_step_seen': False,
            # The last version whose "What's new" card was shown or skipped (whats_new.py); '' before 0.2.1.
            'whats_new_seen': '',
            'online': False, 'online_name': '', 'password': '', 'lbppc_signin': None, 'discord_presence': True, 'save_file': save_files.MAIN, 'discord_app_id': '',
            'diagnostics': {key: on for key, _env, _title, _hint, on in DIAGNOSTICS},
            # Not shown: the LBPPC server unless launcher.json names another (a test server on this PC).
            'server': online_accounts.OFFICIAL_SERVER}
DLSS_FILES = ('lbppc_dlss.dll', 'nvngx_dlss.dll', 'nvngx_dlssg.dll')

TEXT, MUTED, GOOD, ERROR, WARN = theme.TEXT, theme.MUTED, theme.GOOD, theme.ERROR, theme.WARN
BG = theme.hex_colour(theme.NIGHT)
# Windows: the launcher draws its own title bar (CUSTOM_FRAME); elsewhere the window manager's stays.
CUSTOM_FRAME = os.name == 'nt'
# The window: the settings in a column on the left, the friends list on the right.
WIDTH, MAIN_WIDTH, TITLE_HEIGHT, BANNER_HEIGHT = 1180, 860, 52 if os.name == 'nt' else 0, 176
UI_FONT = ('Segoe UI', 10)
HINT_FONT = ('Segoe UI', 9)


def read_sfo(path):
    """The strings and numbers of a param.sfo, by key; empty when it cannot be read."""
    try:
        data = Path(path).read_bytes()
        magic, _version, key_table, data_table, count = struct.unpack_from('<4sIIII', data, 0)
        if magic != b'\0PSF':
            return {}
        values = {}
        for i in range(count):
            key_offset, fmt, length, _max, data_offset = struct.unpack_from('<HHIII', data, 20 + i * 16)
            key = data[key_table + key_offset:data.index(b'\0', key_table + key_offset)].decode('ascii', 'replace')
            raw = data[data_table + data_offset:data_table + data_offset + length]
            values[key] = struct.unpack('<I', raw)[0] if fmt == 0x0404 and length == 4 else \
                raw.rstrip(b'\0').decode('utf-8', 'replace')
        return values
    except (OSError, ValueError, struct.error):
        return {}


_FILES_CHECKED = {}  # game folder: the quick file check's result (checked once a session, or after Set up)
# The game's language number as the launcher starts the game (Launcher.game_language; '' until it is known): the file
# check then says when a language whose voices are missing is the one the game is set to (game_files FC-18).
_GAME_LANGUAGE = {'number': ''}


def with_language(result):
    """A file check result (or None) with the game's language for its words; the check itself doesn't change."""
    if result is not None:
        result.language = game_files.game_language_name(_GAME_LANGUAGE['number'])
    return result


def quick_files(root, update=None):
    key = f'{root}|{update or ""}'
    if key not in _FILES_CHECKED:
        # None: not checked (no file list in a development checkout, or a fault in the checker: never a reason to
        # stop the player).
        _FILES_CHECKED[key] = game_files.check_safely(root, update=update)[0]
    return with_language(_FILES_CHECKED[key])


def check_game(folder, update=None):
    """(state, description) of a game folder: 'ready', 'warn' (playable, but the file check found a problem: its
    headline and FC- code, the rest in Set up), 'setup' (Set up... fixes it) or 'missing' (scripts/game_setup.py,
    scripts/game_files.py). `update`: the update's own folder (shadPS4's layout), read over the game; else the one
    beside the game is looked for."""
    if not folder:
        return 'missing', t("Choose your game's folder, or click Set up... to be walked through it.")
    state, text = game_setup.status(folder, update or None)
    if state == 'ready':
        game = game_setup.Folder(folder)
        extra = game_setup.separate_update(game, update or None) if game.version != game_setup.VERSION else None
        files = quick_files(game.root or folder, extra)
        if files and files.severity in ('block', 'warn'):
            return 'warn', files.short()
    dlc = len(game_setup.installed_dlc(USER)) if state == 'ready' else 0
    return state, text + (t(', with {count} DLC', count=dlc) if dlc else '')


def ini_frame_gen():
    """lbppc.ini's frame_gen when the launcher offers it: the in-game menu (Insert) changes it there too."""
    try:
        lines = INI.read_text(encoding='utf-8').splitlines()
    except OSError:
        return None
    value = next((line.split('=', 1)[1].strip() for line in lines if line.startswith('frame_gen=')), None)
    return value if value in {v for _name, v in FRAME_GENS} else None


def custom_limit(limit):
    """lbppc.ini frame_rate_limit the launcher's list lacks (the in-game menu's unlimited or own number), else ''."""
    listed = {value for _name, value in FRAME_RATE_LIST}
    return limit if limit and limit not in listed and re.fullmatch(r'-?\d+', limit) else ''


def frame_rate_name(limit):
    """The list's name for such a limit."""
    return t('Unlimited (set in the game)') if limit.startswith('-') else t('{limit} (set in the game)', limit=limit)


def ini_values():
    """lbppc.ini as key -> value (empty when it does not exist yet)."""
    try:
        lines = INI.read_text(encoding='utf-8').splitlines()
    except OSError:
        return {}
    return {line.split('=', 1)[0].strip(): line.split('=', 1)[1].strip() for line in lines
            if '=' in line and not line.lstrip().startswith('#')}


def beta_env():
    """beta.env's NAME=value lines (run.py takes them into the game's environment; # lines are off)."""
    try:
        lines = (DATA / 'beta.env').read_text(encoding='utf-8-sig').splitlines()
    except OSError:
        return {}
    values = {}
    for line in lines:
        name, equals, value = line.strip().partition('=')
        if equals and name.strip() and not name.lstrip().startswith(('#', ';')):
            values[name.strip()] = value.strip().strip('"\'')
    return values


def ini_set(key, value):
    """One lbppc.ini line set, the others kept."""
    lines = INI.read_text(encoding='utf-8').splitlines() if INI.is_file() else []
    lines = [line for line in lines if not line.startswith(f'{key}=')] + [f'{key}={value}']
    INI.write_text('\n'.join(lines) + '\n', encoding='utf-8')


def _dpapi(data, protect):
    """Windows DPAPI (also in Wine and Proton): data locked to, or unlocked by, this Windows account.
    None when it is not available or the data was locked by another account."""
    import ctypes
    from ctypes import wintypes
    if not hasattr(ctypes, 'windll'):
        return None

    class Blob(ctypes.Structure):
        _fields_ = [('size', wintypes.DWORD), ('data', ctypes.POINTER(ctypes.c_char))]

    buffer = ctypes.create_string_buffer(data, len(data))
    source, result = Blob(len(data), ctypes.cast(buffer, ctypes.POINTER(ctypes.c_char))), Blob()
    call = ctypes.windll.crypt32.CryptProtectData if protect else ctypes.windll.crypt32.CryptUnprotectData
    if not call(ctypes.byref(source), None, None, None, None, 0x1, ctypes.byref(result)):  # no prompts
        return None
    try:
        return ctypes.string_at(result.data, result.size)
    finally:
        ctypes.windll.kernel32.LocalFree(result.data)


def load_settings(sync=True):
    """launcher.json with lbppc.ini's frame_gen and frame_rate_limit. sync=False (Make a report): the launcher's record
    of the file (_INI_SYNCED) is left as it is."""
    try:
        values = json.loads(SETTINGS.read_text(encoding='utf-8'))
        values.setdefault('password', values.get('shadnet_password', ''))  # 0.0.1 betas' name for it
        if values.get('password_protected'):  # save_settings's DPAPI copy
            plain = _dpapi(base64.b64decode(values['password_protected']), protect=False)
            values['password'] = plain.decode('utf-8') if plain is not None else ''
        if values.get('lbppc_signin_protected'):  # the lbppc.com sign-in (lbppc_signin.py), locked the same way
            plain = _dpapi(base64.b64decode(values['lbppc_signin_protected']), protect=False)
            try:
                values['lbppc_signin'] = json.loads(plain) if plain is not None else None
            except ValueError:
                values['lbppc_signin'] = None
        settings = {**DEFAULTS, **{k: v for k, v in values.items() if k in DEFAULTS}}
        settings['diagnostics'] = {**DEFAULTS['diagnostics'], **(values.get('diagnostics') or {})}
    except (OSError, ValueError, AttributeError, TypeError):
        settings = dict(DEFAULTS)
        settings['diagnostics'] = dict(DEFAULTS['diagnostics'])
    # merge M-R11: frame generation and the frame rate are two lists, both from lbppc.ini (the in-game menu changes
    # them there too). Before, the frame rates were frame_gen values ('rate60'...): those mean frame generation off.
    if settings['frame_gen'] in FRAME_RATES or settings['frame_gen'] == 'rate_custom':
        settings['frame_gen'] = 'off'
    if settings.get('frame_rate_default') != FRAME_RATE_DEFAULT:
        forget_written_frame_rate()
        settings['frame_rate_default'] = FRAME_RATE_DEFAULT
    if settings.get('frame_gen_default') != FRAME_GEN_DEFAULT:
        forget_written_frame_gen(settings)
        settings['frame_gen_default'] = FRAME_GEN_DEFAULT
    if settings.get('mouse_create_default') != MOUSE_CREATE_DEFAULT:
        forget_written_mouse_off()
        settings['mouse_create_default'] = MOUSE_CREATE_DEFAULT
        # Stored at once: the Controls page writes a later "off" straight into lbppc.ini without saving launcher.json,
        # and a second run of this would drop that choice.
        store_marker('mouse_create_default', MOUSE_CREATE_DEFAULT)
    # An FSR 1 choice from before 0.2.0 was kept only in launcher.json: into lbppc.ini (once), so the default for this PC
    # (0.2.0-beta2, upscaling_env.default_choice: no line) never replaces it.
    if settings.get('upscaling') == 'fsr1' and UC.UE.KEY not in ini_values():
        try:
            ini_set(UC.UE.KEY, 'fsr1')
        except OSError:
            pass
    read_ini_choices(settings, sync)
    return settings


# lbppc.ini's frame_gen and frame_rate_limit as the launcher last read or wrote them (design C1: the in-game menu changes
# the same two lines; the launcher writes one only when its own list changed since, so closing the game never puts the
# launcher's older value back). None: the file had no such line.
_INI_SYNCED = {}


def read_ini_choices(settings, sync=True):
    """frame_gen and frame_rate from lbppc.ini into `settings` (the file wins over launcher.json), and remembered as
    what the file says (_INI_SYNCED). At start and after the game closes (Launcher.reload_ini_choices)."""
    ini = ini_values()
    settings['frame_gen'] = ini_frame_gen() or settings['frame_gen']
    limit = ini.get('frame_rate_limit') or FRAME_RATE_DEFAULT
    settings['frame_rate'] = FRAME_RATE_CUSTOM if custom_limit(limit) else \
        limit if limit in {value for _name, value in FRAME_RATE_LIST} else FRAME_RATE_DEFAULT
    # 0.2.0: the Upscaler and its quality (the in-game menu changes them too); no line: the default for this PC, as
    # run.py starts the game with it (0.2.0-beta2).
    UC.from_ini(ini, settings, default=None if UC.UE.KEY in ini else UC.UE.default_choice(DATA, BIN))
    if sync:
        _INI_SYNCED.clear()
        _INI_SYNCED.update(frame_gen=ini.get('frame_gen'), frame_rate_limit=ini.get('frame_rate_limit'))
    return settings


def forget_written_frame_rate():
    """Once per launcher.json (0.2.0, 60 by default): 0.1.7-beta1 and 0.2.0-beta1's launcher wrote frame_rate_limit=30
    into lbppc.ini on every save, chosen or not, so a 30 there is the old default and is dropped (no line = 60). The
    in-game menu writes the line only when the player changes it; after this, an explicit 30 stays 30."""
    try:
        lines = INI.read_text(encoding='utf-8').splitlines()
    except OSError:
        return False
    if ini_values().get('frame_rate_limit') != '30':
        return False
    INI.write_text('\n'.join(line for line in lines if line.split('=', 1)[0].strip() != 'frame_rate_limit') + '\n',
                   encoding='utf-8')
    return True


def forget_written_frame_gen(settings):
    """Once per launcher.json (0.2.0-beta2, frame generation Off by default; marker frame_gen_default): every launcher
    from 0.0.1 to 0.2.0-beta1 had DLSS frame generation as its default, kept it in launcher.json and wrote
    frame_gen=dlss into lbppc.ini at its first save, chosen or not (the game's Save then writes the line back every
    time), so a DLSS in either is the old default and becomes Off: dropped from lbppc.ini (no line = Off). FSR 3.1 or
    Off was chosen and stays. A player who chose DLSS gets Off once and picks it again; after this, DLSS stays."""
    changed = settings.get('frame_gen') == 'dlss'
    if changed:
        settings['frame_gen'] = FRAME_GEN_DEFAULT
    try:
        lines = INI.read_text(encoding='utf-8').splitlines()
    except OSError:
        return changed
    if ini_values().get('frame_gen') != 'dlss':
        return changed
    INI.write_text('\n'.join(line for line in lines if line.split('=', 1)[0].strip() != 'frame_gen') + '\n',
                   encoding='utf-8')
    return True


def forget_written_mouse_off():
    """Once per launcher.json (0.2.0-beta2, the Create mode mouse on for everyone; marker mouse_create_default): up to
    0.2.0-beta1 the mouse was off by default and the game's Save wrote mouse_create=0 into lbppc.ini every time it
    saved, chosen or not (BbSettings Switches), so a 0 there is the old default and is dropped (no line = on).
    launcher.json never held the mouse (the Controls page reads and writes lbppc.ini only). A player who turned it off
    gets it on once and turns it off again; after this, off stays off."""
    try:
        lines = INI.read_text(encoding='utf-8').splitlines()
    except OSError:
        return False
    if not any(line.split('=', 1)[0].strip() == 'mouse_create' for line in lines if '=' in line) or \
            ini_values().get('mouse_create') == '1':
        return False
    INI.write_text('\n'.join(line for line in lines if line.split('=', 1)[0].strip() != 'mouse_create') + '\n',
                   encoding='utf-8')
    return True


def store_marker(key, value):
    """One key set in launcher.json as it is on disk, the rest untouched (a migration's marker, kept even when the
    launcher closes without saving)."""
    with _SETTINGS_LOCK:
        try:
            stored = json.loads(SETTINGS.read_text(encoding='utf-8'))
            if not isinstance(stored, dict):
                return
        except OSError:
            stored = {}
        except ValueError:
            return  # an unreadable file is left for save_settings to replace
        stored[key] = value
        try:
            USER.mkdir(parents=True, exist_ok=True)
            SETTINGS.write_text(json.dumps(stored, indent=2), encoding='utf-8')
        except OSError:
            pass


_SETTINGS_LOCK = threading.Lock()  # the sign-in is saved from the friends list's thread too


def save_settings(values):
    with _SETTINGS_LOCK:
        _save_settings(values)


def _save_settings(values):
    USER.mkdir(parents=True, exist_ok=True)
    # The password is kept locked with DPAPI, not as text; plain text only where DPAPI is missing.
    stored = dict(values)
    stored.pop('shadnet_password', None)
    locked = _dpapi(values.get('password', '').encode('utf-8'), protect=True) if values.get('password') else None
    if locked is not None:
        stored['password'] = ''
        stored['password_protected'] = base64.b64encode(locked).decode('ascii')
    # The lbppc.com sign-in (its refresh token) too.
    signin = values.get('lbppc_signin')
    locked = _dpapi(json.dumps(signin).encode('utf-8'), protect=True) if signin else None
    if locked is not None:
        stored['lbppc_signin'] = None
        stored['lbppc_signin_protected'] = base64.b64encode(locked).decode('ascii')
    SETTINGS.write_text(json.dumps(stored, indent=2), encoding='utf-8')
    if os.name != 'nt':
        # No DPAPI here: the password and sign-in are in the file as text, so only this user may read it.
        try:
            os.chmod(SETTINGS, 0o600)
        except OSError:
            pass
    # lbppc.ini: frame_gen and frame_rate_limit, each only when the launcher's list changed since the launcher last read
    # or wrote the file (_INI_SYNCED): the in-game menu changes the same lines, and its later change must stay (design
    # C1). frame_rate_limit (merge M-R11: its own list): a limit the list lacks ('custom') is the file's and kept; the
    # default (60) is not written into a file without the line (no line means the default).
    lines = INI.read_text(encoding='utf-8').splitlines() if INI.is_file() else []
    current = {line.split('=', 1)[0].strip(): line.split('=', 1)[1].strip() for line in lines if '=' in line}
    wanted = {'frame_gen': values['frame_gen']}
    rate = values.get('frame_rate', FRAME_RATE_DEFAULT)
    if rate != FRAME_RATE_CUSTOM and not (rate == FRAME_RATE_DEFAULT and current.get('frame_rate_limit') is None):
        wanted['frame_rate_limit'] = rate
    changed = False
    for key, value in wanted.items():
        if current.get(key) is not None and (value == _INI_SYNCED.get(key, value) or current.get(key) == value):
            continue  # the launcher's list is as the file was: the file's line (maybe the game's newer one) stays
        lines = [line for line in lines if line.split('=', 1)[0].strip() != key] + [f'{key}={value}']
        _INI_SYNCED[key] = value
        changed = True
    if changed:
        INI.write_text('\n'.join(lines) + '\n', encoding='utf-8')


def host_environment():
    """The environment for programs of the system (the file manager, a new launcher from the AppImage): on Linux
    without what PyInstaller changed for the bundled Python (it keeps earlier values in <NAME>_ORIG)."""
    env = dict(os.environ)
    if LINUX and FROZEN:
        for name in ('LD_LIBRARY_PATH', 'TCL_LIBRARY', 'TK_LIBRARY', 'SSL_CERT_FILE', 'SSL_CERT_DIR'):
            original = env.pop(f'{name}_ORIG', None)
            if original:
                env[name] = original
            else:
                env.pop(name, None)
    return env


def launcher_command():
    """What starts this launcher again: the AppImage, LBPPC.exe, or the script with this Python."""
    if APPIMAGE:
        return [str(APPIMAGE)]
    return [sys.executable] if FROZEN else [sys.executable, str(Path(__file__).resolve())]


def shutil_which(name):
    import shutil
    return shutil.which(name)


def open_path(path):
    if not path.suffix:
        path.mkdir(parents=True, exist_ok=True)
    if os.name == 'nt':
        os.startfile(str(path))  # noqa: S606 - opens the folder or log in Explorer / the text editor
    else:
        subprocess.Popen(['xdg-open', str(path)], env=host_environment())


def known_players(friends):
    """Every other player's name the launcher knows: friends, requests both ways, blocked players."""
    if not friends:
        return []
    names = [entry[0] if isinstance(entry, tuple) else entry for entry in friends.friends]
    return [n for n in names + friends.sent + friends.received + friends.blocked if n]


def report_scrubber(settings, friends=None):
    me = [settings.get('online_name', '')]
    return log_privacy.Scrubber(me=[m for m in me if m], names=known_players(friends),
                                secrets=[settings.get('password', ''),
                                         (settings.get('lbppc_signin') or {}).get('refresh_token', '')],
                                keys=log_privacy.trophy_keys({**os.environ, **beta_env()}, KEYS_FILE))


def scrub_old_logs(settings, friends=None):
    """Once: the logs kept from before 0.1.1, written with the player's details in them, rewritten without."""
    scrub = report_scrubber(settings, friends)
    for log in [*sorted((DATA / 'out' / 'logs').glob('run-*.log')), LOG]:
        try:
            if log.is_file():
                log_privacy.scrub_file(log, scrub)
        except OSError:
            pass


def make_report(friends=None):
    """A zip for a bug report: the last game logs, the settings and input files, without the player's details
    (scripts/log_privacy.py: names, IP addresses, the Windows user; the password left out), and the game files'
    check (file_check.json: names, sizes and FC- codes, never their contents). Returns
    its path."""
    import time
    import zipfile
    reports = DATA / 'out' / 'reports'
    reports.mkdir(parents=True, exist_ok=True)
    path = reports / time.strftime('LBPPC-report-%Y%m%d-%H%M%S.zip')
    # The same replacements as the logs get while the game runs (scripts/log_privacy.py), one scrubber for the
    # whole report so a label means the same thing in every file. Logs from before 0.1.1 were written unscrubbed.
    settings = load_settings(sync=False)
    scrub = report_scrubber(settings, friends)

    logs = sorted((DATA / 'out' / 'logs').glob('run-*.log'))[-3:]
    files = [(log, f'logs/{log.name}') for log in logs] + [(LOG, 'last_run.log'), (INI, 'lbppc.ini'),
                                                           (INPUT_INI, 'input.ini'), (DATA / 'beta.env', 'beta.env')]
    # Never keys.json (the player's trophy key); a key named in beta.env or a log is replaced by the scrubber.
    files = [(source, name) for source, name in files if source.name.lower() != KEYS_FILE.name]
    settings = {k: v for k, v in settings.items() if k not in ('password', 'lbppc_signin')}
    with zipfile.ZipFile(path, 'w', zipfile.ZIP_DEFLATED) as archive:
        for source, name in files:
            if source.is_file():
                archive.writestr(name, scrub.text(source.read_text(encoding='utf-8', errors='replace')))
        archive.writestr('launcher.json', scrub.text(json.dumps(settings, indent=2)))
        archive.writestr('file_check.json', scrub.text(json.dumps(file_check_report(settings), indent=1, default=str)))
    return path


def file_check_report(settings):
    """The game files' check for a report (scripts/game_files.py Result.to_dict: every outcome code and problem
    file, machine-readable): the last full check of the chosen game when there was one, else a quick check now."""
    folder = (settings.get('game') or '').strip()
    if not folder:
        return {'checked': False, 'why': 'no game folder chosen'}
    try:
        game = game_setup.Folder(folder)
        if not game.root:
            return {'checked': False, 'why': 'no game found in the chosen folder'}
        update = settings.get('update') or None
        extra = game_setup.separate_update(game, update) if game.version != game_setup.VERSION else None
        result = _FILES_CHECKED.get(f'{game.root}|{extra or ""}')
        if result is None:
            result, error = game_files.check_safely(game.root, update=extra)
            if result is None:
                return {'checked': False, 'why': error}
        return with_language(result).to_dict()
    except Exception as error:  # noqa: BLE001 - a report is made whatever the check does
        return {'checked': False, 'why': f'{type(error).__name__}: {error}'}


def activate(window):
    """`window` (a Tk toplevel) made the active window, with the keyboard: Tk's focus_force alone moves the focus
    inside the program but doesn't activate a borderless window on Windows."""
    try:
        if os.name == 'nt':
            import ctypes
            hwnd = int(window.wm_frame(), 16)
            ctypes.windll.user32.SetForegroundWindow(hwnd)
        window.focus_force()
    except (OSError, ValueError, tk.TclError):
        pass


class Scene(tk.Canvas):
    """A canvas the launcher's look is drawn on: images placed at fixed spots (Tk keeps a reference to each),
    tabs that act as buttons, text, and real widgets (fields, dropdowns) on top."""

    def __init__(self, parent, width, height):
        super().__init__(parent, width=width, height=height, bg=BG, highlightthickness=0, bd=0)
        self.images = {}

    def image(self, key, pil, x, y, anchor='nw', tags=()):
        """Places (or replaces) the image named `key`."""
        photo = ImageTk.PhotoImage(ui_scale.image(pil))
        old = self.images.get(key)
        if old:
            self.itemconfigure(old[0], image=photo)
            self.coords(old[0], x, y)
            self.images[key] = (old[0], photo)
        else:
            self.images[key] = (self.create_image(x, y, image=photo, anchor=anchor, tags=tags), photo)
        return self.images[key][0]

    def widget(self, widget, x, y, width, height):
        return self.create_window(x, y, window=widget, anchor='nw', width=width, height=height)


class Tab:
    """A hand-cut LBP3 tab on a Scene used as a button. Blue; under the pointer it turns green and pops (grows past
    its hover size, then settles); grey while disabled. Placed by one edge ('w' left, 'e' right) and its vertical
    centre, and grows from its centre."""

    count = 0
    # The pop: (scale, colour) frames, 35 ms apart, into and out of the hover state.
    POP_IN = ((1.06, 'green'), (1.14, 'green'), (1.10, 'green'))
    POP_OUT = ((1.04, 'blue'), (1.0, 'blue'))
    FRAME_MS = 35

    def __init__(self, scene, text, command, x, y, anchor='w', size=15, pad=(12, 9), tilt=0.0, weight='Bold',
                 fill=theme.BLUE):
        self.scene, self.command, self.enabled, self.hovered = scene, command, True, False
        Tab.count += 1
        self.key = f'tab{Tab.count}'
        colours = {'blue': fill, 'green': theme.GREEN, 'grey': theme.GREY}  # 'blue' is the resting colour

        def frame(scale, colour):
            return theme.tab(text, colours[colour], size, pad, tilt, weight, scale=scale)[0]

        self.frames = {frame_key: frame(*frame_key) for frame_key in
                       {(1.0, 'blue'), (1.0, 'grey'), *self.POP_IN, *self.POP_OUT}}
        normal, margin = theme.tab(text, fill, size, pad, tilt, weight)
        self.width, self.height = normal.width - 2 * margin, normal.height - 2 * margin
        self.pending = []
        self.item = scene.image(self.key, normal, 0, 0, anchor='center')
        self.move(x, y, anchor)
        scene.tag_bind(self.item, '<Enter>', lambda _e: self.hover(True))
        scene.tag_bind(self.item, '<Leave>', lambda _e: self.hover(False))
        scene.tag_bind(self.item, '<Button-1>', lambda _e: self.enabled and self.command())

    @property
    def right(self):
        return self.cx + self.width / 2

    def move(self, x, y, anchor='w'):
        self.cx = x + self.width / 2 if anchor == 'w' else x - self.width / 2
        self.cy = y
        self.show((1.0, 'blue' if self.enabled else 'grey'))

    def show(self, frame_key):
        self.scene.image(self.key, self.frames[frame_key], self.cx, self.cy, anchor='center')

    def play_frames(self, frames):
        for after_id in self.pending:
            self.scene.after_cancel(after_id)
        self.pending = [self.scene.after(i * self.FRAME_MS, self.show, frame_key)
                        for i, frame_key in enumerate(frames)]

    def hover(self, inside):
        self.hovered = inside
        if getattr(self, 'selected', False):
            return
        self.scene.configure(cursor='hand2' if inside and self.enabled else '')
        if self.enabled:
            self.play_frames(self.POP_IN if inside else self.POP_OUT)

    def set_enabled(self, enabled):
        self.enabled = enabled
        self.play_frames(((1.0, 'blue' if enabled else 'grey'),))

    def select(self, selected):
        """A page tab: the current page's stays green and popped (LBP3's highlighted item), the others behave as
        buttons."""
        self.selected = selected
        self.play_frames(((1.10, 'green'),) if selected else ((1.0, 'blue'),))

    def forget(self):
        """Before its canvas is cleared: no animation frame may draw it again."""
        for after_id in self.pending:
            self.scene.after_cancel(after_id)
        self.pending = []


class BetaNotice:
    """Shown at every start until "Don't show this again" is ticked: the build is a beta, and how to report a
    problem. A card like the launcher's
    panels over the launcher, which dims behind it; it fades in rising a little, and fades out."""

    W = 600
    KEY = '#010203'  # the card's window is see-through where it has this colour: its rounded corners
    DIM = 0.6
    INTRO = N_('LBPPC {version} is a beta. Most of LittleBigPlanet 3 plays well, but you may run into effects that draw '
             'wrongly in some levels, the odd crash, or rough edges online.')
    STEPS = (N_('Close the game.'),
             N_('Click Make a report at the bottom of the launcher. It saves a zip of the game\'s logs and opens its '
                'folder. Your password and Windows user name are left out.'),
             N_('Post the zip in the bug reports forum on our Discord, with the level and what you were doing.'))
    THANKS = N_('Every report helps us fix what\'s broken. Thanks for testing!')

    def __init__(self, launcher, on_closed=None):
        self.launcher, self.closing, self.dont_show, self.on_closed = launcher, False, False, on_closed
        card, buttons_y = self.draw()
        self.buttons_y = buttons_y
        scene = self.open_window(card)
        self.add_logo(scene)
        self.ok = Tab(scene, t('Got it'), self.close, self.W - 30, buttons_y, 'e', size=15)
        self.discord = Tab(scene, t('Join the Discord'), lambda: webbrowser.open(DISCORD),
                           self.ok.cx - self.ok.width / 2 - 16, buttons_y, 'e', size=15, fill=BLURPLE)
        box = scene.image('dont:box', theme.checkbox(False), 30, buttons_y - 11)
        label = scene.image('dont:label', theme.text_image(t("Don't show this again"), 13, TEXT, 'Medium'), 60,
                            buttons_y - 10)
        for item in (box, label):
            scene.tag_bind(item, '<Button-1>', lambda _e: self.toggle_dont_show())
            scene.tag_bind(item, '<Enter>', lambda _e: scene.configure(cursor='hand2'))
            scene.tag_bind(item, '<Leave>', lambda _e: scene.configure(cursor=''))
        self.window.bind('<Return>', lambda _e: self.close())
        self.present()

    def open_window(self, card):
        """The dimmed launcher and the card's window over it (not shown yet: present()). Returns the card's Scene."""
        launcher = self.launcher
        launcher.update_idletasks()
        lx, ly = launcher.winfo_rootx(), launcher.winfo_rooty()
        lw, lh = launcher.winfo_width(), launcher.winfo_height()
        self.H = card.height
        # The launcher dimmed: a black window over it, faded in.
        self.shade = shade = tk.Toplevel(launcher)
        shade.withdraw()
        shade.overrideredirect(True)
        shade.configure(bg='#000000')
        shade.attributes('-alpha', 0.0)
        shade.geometry(f'{lw}x{lh}+{lx}+{ly}')
        shade.transient(launcher)
        self.window = window = tk.Toplevel(launcher)
        window.withdraw()
        window.overrideredirect(True)
        window.configure(bg=self.KEY)
        window.attributes('-transparentcolor', self.KEY)
        window.attributes('-alpha', 0.0)
        window.transient(launcher)
        self.scene = scene = Scene(window, self.W, self.H)
        scene.configure(bg=self.KEY)
        scene.pack(fill='both', expand=True)
        scene.image('card', card, 0, 0)
        self.x = lx + (lw - ui_scale.s(self.W)) // 2
        self.y = ly + max(0, (lh - ui_scale.s(self.H)) // 2 - 20)
        window.geometry(f'{ui_scale.s(self.W)}x{ui_scale.s(self.H)}+{self.x}+{self.y + 18}')
        window.protocol('WM_DELETE_WINDOW', self.close)
        window.bind('<Escape>', lambda _e: self.close())
        shade.bind('<Button-1>', lambda _e: self.nudge())
        launcher.card = self  # one card at a time (Launcher.show_update waits for it)
        return scene

    LOGO = 112  # its shadow's room included: the globe is 84

    def add_logo(self, scene):
        """The logo in the card's top right corner, beside its title: the welcome and the setup, a player's first
        two screens. Its own item, made at the shown pixel size."""
        logo = theme.exact_logo(self.LOGO, theme.shadowed_logo)
        if logo is not None:
            scene.image('card:logo', logo, self.W - 30 + round(self.LOGO * theme.LOGO_MARGIN) - self.LOGO, 10)

    def present(self):
        shade, window, launcher = self.shade, self.window, self.launcher
        shade.deiconify()
        self.round(shade)
        # Over the launcher explicitly: its title bar shows it again at start (TitleBar.show_in_taskbar), which
        # can leave a window it owns underneath it.
        shade.tk.call('raise', shade._w, launcher._w)
        window.deiconify()
        window.tk.call('raise', window._w, shade._w)
        activate(window)  # the active window, with the keyboard: its fields can be typed in at once
        window.grab_set()
        self.animate(0, opening=True)
        self.window.after(400, self.keep_on_top)

    def keep_on_top(self):
        """While the card is open: if the launcher has come over it (Windows sends the launcher no event for that
        every time), the card is raised again."""
        if self.closing or not CUSTOM_FRAME:
            return
        try:
            import ctypes
            user32 = ctypes.windll.user32
            launcher, card = int(self.launcher.wm_frame(), 16), int(self.window.wm_frame(), 16)
            h = user32.GetTopWindow(None)
            while h and h not in (launcher, card):
                h = user32.GetWindow(h, 2)  # GW_HWNDNEXT: down the z-order
            if h == launcher:
                self.bring_to_front()
            self.window.after(300, self.keep_on_top)
        except (OSError, ValueError, tk.TclError):
            pass

    def bring_to_front(self):
        """The backdrop and the card over the launcher again. Windows brings the launcher to the front when a folder
        or message dialog closes, or when it is clicked in the taskbar: the card, which keeps the input, was left
        underneath it and the launcher looked frozen."""
        if self.closing:
            return
        try:
            self.shade.tk.call('raise', self.shade._w, self.launcher._w)
            self.window.tk.call('raise', self.window._w, self.shade._w)
            self.window.focus_force()
            self.window.grab_set()
        except tk.TclError:
            pass

    def draw(self):
        """The card, and where its buttons go."""
        w, pad = self.W, 30
        width = w - 2 * pad
        title = theme.text_image(t('Welcome to the beta!'), 26, theme.hex_colour(theme.ORANGE), 'Bold',
                                 outline=theme.CREAM)
        title = theme.shadowed(title.rotate(1.5, resample=Image.BICUBIC, expand=True), 4, (0, 2))[0]
        intro = theme.paragraph(t(self.INTRO, version=VERSION), 14, width, TEXT, 'Regular')
        heading = theme.text_image(t('Found a problem?'), 15, theme.hex_colour(theme.LIME), 'SemiBold')
        steps = [theme.paragraph(t(text), 14, width - 42, TEXT, 'Regular') for text in self.STEPS]
        thanks = theme.paragraph(t(self.THANKS), 13, width, MUTED, 'Regular')
        y = 44
        parts = [(title, pad - 10, y - 14)]
        y += title.height - 14
        parts.append((intro, pad, y))
        y += intro.height + 14
        parts.append((heading, pad, y))
        y += heading.height + 10
        for number, step in enumerate(steps, 1):
            parts.append((theme.badge(number), pad, y - 2))
            parts.append((step, pad + 42, y))
            y += max(step.height, 26) + 8
        y += 4
        parts.append((thanks, pad, y))
        y += thanks.height + 18
        buttons_y = y + 18
        height = buttons_y + 40
        card = theme.notice_card(w, height, 'Beta')
        for image, x, top in parts:
            card.alpha_composite(image, (int(x), int(top)))
        return card, buttons_y

    def round(self, window):
        """Rounded corners like the launcher's (Windows 11 draws them; elsewhere the window is cut)."""
        if not CUSTOM_FRAME:
            return
        import ctypes
        try:
            hwnd = int(window.wm_frame(), 16)
            preference = ctypes.c_int(2)  # DWMWCP_ROUND
            if ctypes.windll.dwmapi.DwmSetWindowAttribute(hwnd, 33, ctypes.byref(preference),
                                                          ctypes.sizeof(preference)) != 0:
                w, h = window.winfo_width(), window.winfo_height()
                ctypes.windll.user32.SetWindowRgn(hwnd, ctypes.windll.gdi32.CreateRoundRectRgn(0, 0, w + 1, h + 1,
                                                                                              16, 16), True)
        except (OSError, ValueError, tk.TclError):
            pass

    FRAMES = 12
    FRAME_MS = 16

    def animate(self, frame, opening):
        """Opening: the shade darkens and the card fades in rising 18 px, eased out. Closing: both fade out."""
        t = frame / self.FRAMES
        ease = 1 - (1 - t) ** 3
        amount = ease if opening else 1 - ease
        try:
            self.shade.attributes('-alpha', self.DIM * amount)
            self.window.attributes('-alpha', amount)
            if opening:
                self.window.geometry(f'+{self.x}+{self.y + round(18 * (1 - ease))}')
        except tk.TclError:
            return
        if frame < self.FRAMES:
            self.window.after(self.FRAME_MS, self.animate, frame + 1, opening)
        elif not opening:
            # The launcher made the active window before the card goes, while LBPPC still holds the focus: left to
            # Windows, the activation went to no window or another program's (the borderless launcher is passed
            # over), so typing in the launcher did nothing and the next click sent it behind other windows.
            activate(self.launcher)
            self.shade.destroy()
            self.window.destroy()
            self.launcher.after(50, lambda: activate(self.launcher))
            if getattr(self.launcher, 'card', None) is self:
                self.launcher.card = None
            if getattr(self, 'on_closed', None):
                self.on_closed()

    def nudge(self, step=0):
        """A click on the dimmed launcher: the card shakes a little (it wants an answer first)."""
        offsets = (-8, 8, -6, 6, -3, 3, 0)
        if step < len(offsets) and not self.closing:
            self.window.geometry(f'+{self.x + offsets[step]}+{self.y}')
            self.window.after(30, self.nudge, step + 1)

    def toggle_dont_show(self):
        self.dont_show = not self.dont_show
        self.scene.image('dont:box', theme.checkbox(self.dont_show), 30, self.buttons_y - 11)

    def close(self):
        if self.closing:
            return
        self.closing = True
        if self.dont_show:
            self.launcher.settings['beta_notice_seen'] = True
            self.launcher.store()
        for tab in (self.ok, self.discord):
            tab.forget()
        self.window.grab_release()
        self.animate(0, opening=False)


class SetupWizard(BetaNotice):
    """Set up...: the player's game folder and its 1.28 update made into the one folder LBPPC runs
    (scripts/game_setup.py). Both folders are checked as they're chosen, in plain words; Set up stays grey until the
    plan is sound. The work runs on a thread with a progress bar; Cancel stops between files (running setup again
    finishes the job). A card over the dimmed launcher, as the beta notice."""

    W = 660
    INTRO = N_('LBPPC runs LittleBigPlanet 3 version 1.28 (US CUSA00473, European CUSA00063, Latin American CUSA00810 or '
             'Asian CUSA00693). Choose your game and '
             'its 1.28 update: as in shadPS4, the update is read from its own folder and neither folder is changed. '
             'Choose folders you extracted yourself (a .pkg must be extracted first).')
    FIELD_W = 440

    def __init__(self, launcher, on_closed=None):
        self.launcher, self.closing, self.on_closed = launcher, False, on_closed
        self.running, self.stop_requested, self.plan = False, False, None
        self.events = queue.Queue()
        card, self.rows, self.buttons_y = self.draw()
        scene = self.open_window(card)
        self.add_logo(scene)
        window = self.window

        # The folders: a field, Browse..., and a line saying what was found. DLC is optional.
        game = launcher.game.get().strip()
        root = game_setup.find_root(game) if game else None
        update = game_setup.find_update(root)
        self.folders, self.notes, self.tabs = {}, {}, []
        for key, y, value, title in (('game', self.rows[0], game, t('Game folder (holding eboot.bin)')),
                                     ('update', self.rows[1], str(update or ''), t('Update folder (the 1.28 update)')),
                                     ('dlc', self.rows[2], '', t('DLC folder (one extracted DLC, or a folder of them)'))):
            var = tk.StringVar(value=value)
            var.trace_add('write', lambda *_a: self.schedule_check())
            entry = field(window, var)
            scene.widget(entry, 30, y, self.FIELD_W, 30)
            self.tabs.append(Tab(scene, t('Browse...'), lambda k=key, title=title: self.browse(k, title), self.W - 30, y + 15,
                                 'e', size=14, tilt={'game': 3, 'update': -3, 'dlc': 2}[key]))
            self.folders[key] = var
            self.notes[key] = scene.create_text(32, y + 38, text='', font=HINT_FONT, fill=MUTED, anchor='nw',
                                                width=self.W - 60)
        self.entries = [w for w in window.winfo_children() if isinstance(w, tk.Entry)]

        # Said plainly: nothing is written to the player's folders (the update is read from its own, as in shadPS4).
        y = self.rows[3]
        scene.image('untouched:label', theme.text_image(t('Your game and update folders are never changed'), 13,
                                                        theme.hex_colour(theme.LIME), 'Medium'), 30, y + 1)
        scene.create_text(32, y + 26, text=t('The update is read from its own folder when you play, as in shadPS4: '
                                             'the same folders keep working there.'),
                          font=HINT_FONT, fill=MUTED, anchor='nw', width=self.W - 60)

        # What will happen (or what's wrong), and the progress bar while it runs.
        y = self.rows[4]
        self.summary = scene.create_text(30, y, text='', font=('Segoe UI Semibold', 10), fill=TEXT, anchor='nw',
                                         width=self.W - 60)
        self.trough = scene.create_rectangle(30, y + 44, self.W - 30, y + 58, fill=theme.FIELD,
                                             outline=theme.FIELD_EDGE, state='hidden')
        self.bar = scene.create_rectangle(30, y + 44, 30, y + 58, fill=theme.hex_colour(theme.LIME), outline='',
                                          state='hidden')

        self.go = Tab(scene, t('Set up'), self.start, self.W - 30, self.buttons_y, 'e', size=16)
        self.files_button = Tab(scene, t('Check files'), self.check_files, 30, self.buttons_y, 'w', size=14, tilt=-2,
                                fill=BLURPLE)
        # The file check's whole result in English (every outcome code and file), for a help post.
        self.copy_button = Tab(scene, t('Copy details'), self.copy_details, self.files_button.right + 10,
                               self.buttons_y, 'w', size=12, tilt=1, fill=theme.GREY)
        self.cancel = Tab(scene, t('Cancel'), self.close, self.go.cx - self.go.width / 2 - 16, self.buttons_y, 'e',
                          size=15, fill=theme.GREY)
        self.tabs += [self.go, self.cancel, self.files_button, self.copy_button]
        self.check_after = None
        self.last_files = None  # the last full file check (Copy details)
        self.check()
        self.present()

    def draw(self):
        """The card, and the y of each part: the three folders, the checkbox, the summary; then the buttons'."""
        w, pad = self.W, 30
        title = theme.text_image(t('Set up your game'), 26, theme.hex_colour(theme.ORANGE), 'Bold', outline=theme.CREAM)
        title = theme.shadowed(title.rotate(1.5, resample=Image.BICUBIC, expand=True), 4, (0, 2))[0]
        intro = theme.paragraph(t(self.INTRO), 14, w - 2 * pad, TEXT, 'Regular')
        y = 44
        parts = [(title, pad - 10, y - 14)]
        y += title.height - 14
        parts.append((intro, pad, y))
        y += intro.height + 18
        rows = []
        for number, heading in ((1, t('Your game folder')), (2, t('The 1.28 update folder')),
                                (3, t('Your DLC (optional)'))):
            parts.append((theme.badge(number), pad, y - 3))
            parts.append((theme.text_image(heading, 15, theme.hex_colour(theme.LIME), 'SemiBold'), pad + 36, y))
            y += 30
            rows.append(y)
            y += 30 + 52  # the field, then the line under it
        rows.append(y)  # the checkbox
        y += 58
        rows.append(y)  # the summary and progress bar
        y += 76
        buttons_y = y
        card = theme.notice_card(w, buttons_y + 40, 'Setup')
        for image, x, top in parts:
            card.alpha_composite(image, (int(x), int(top)))
        return card, rows, buttons_y

    def browse(self, key, title):
        if self.running:
            return
        start = self.folders[key].get().strip() or self.folders['game'].get().strip() or None
        # The window's grab is let go while the folder dialog is open (it belongs to the launcher).
        self.window.grab_release()
        folder = filedialog.askdirectory(title=title, initialdir=start, parent=self.window)
        self.bring_to_front()
        if folder:
            self.folders[key].set(folder)
            if key == 'game' and not self.folders['update'].get().strip():
                update = game_setup.find_update(game_setup.find_root(folder))
                if update:
                    self.folders['update'].set(str(update))

    def schedule_check(self):
        if self.check_after:
            self.window.after_cancel(self.check_after)
        self.check_after = self.window.after(300, self.check)

    def note(self, key, text, colour):
        self.scene.itemconfigure(self.notes[key], text=text, fill=colour)

    def check(self):
        """Each folder's line, then the plan (or why there can't be one), and Set up on only when it's sound."""
        self.check_after = None
        if self.running:
            return
        game_text, update_text, dlc_text = (self.folders[k].get().strip() for k in ('game', 'update', 'dlc'))
        game = game_setup.Folder(game_text) if game_text else None
        update = game_setup.Folder(update_text) if update_text else None
        for key, folder in (('game', game), ('update', update)):
            if not folder:
                self.note(key, t('Not chosen yet.') if key == 'game' else
                          t('Not needed if your game is already version 1.28.'), MUTED)
                continue
            problem = folder.problem(key)
            if problem and not (key == 'update' and folder.root):
                self.note(key, problem, ERROR)
            else:
                inner = folder.root.relative_to(folder.chosen).as_posix() if folder.root != folder.chosen else ''
                note, colour = t('Found: {what}', what=folder.describe()) + (
                    t(' (in {folder})', folder=inner) if inner else ''), GOOD
                if key == 'game' and folder.version == game_setup.VERSION:  # set up already: its files checked
                    files = quick_files(folder.root)
                    if files and files.severity in ('block', 'warn'):
                        # The headline and code here; what to do is in the summary below (the plan's SetupError).
                        note, colour = files.outcome().line(), WARN
                self.note(key, note, colour)
        # DLC: each one found by its label (LBPDLCSONYCO0001), or why the folder isn't DLC.
        if not dlc_text:
            self.note('dlc', t('Optional. Choose an extracted DLC, or a folder holding several.'), MUTED)
        else:
            try:
                found = game_setup.find_dlc(dlc_text)
                names = ', '.join(dlc.label for dlc in found[:4]) + (
                    t(' and {count} more', count=len(found) - 4) if len(found) > 4 else '')
                self.note('dlc', t('Found {count} DLC: {names}', count=len(found), names=names), GOOD)
            except game_setup.SetupError as error:
                self.note('dlc', str(error), ERROR)
            except OSError as error:
                self.note('dlc', t('Can\'t read that folder: {error}', error=error), ERROR)
        for entry in self.entries:  # the end of a long path: the folder's own name
            if entry is not self.window.focus_get():
                entry.xview_moveto(1)
        folder_problem = any(self.scene.itemcget(self.notes[k], 'fill') == ERROR for k in self.notes)
        self.plan = None
        try:
            plan = game_setup.Plan(game_text, update_text or None, dlc_folder=dlc_text or None,
                                   user_dir=USER) if game_text else None
            if plan:
                plan.check_space()
                self.plan = plan
                warning = with_language(plan.files) if plan.files and plan.files.severity == 'warn' else None
                self.scene.itemconfigure(self.summary, text=(warning.text() + '\n' if warning else '') +
                                         plan.summary() + ('.' if plan.steps else ''),
                                         fill=WARN if warning else TEXT if plan.steps else GOOD)
            else:
                self.scene.itemconfigure(self.summary, text=t('Choose your game folder to begin.'), fill=MUTED)
        except game_setup.SetupError as error:
            # A folder's own problem is already on its line; the summary doesn't say it again.
            self.scene.itemconfigure(self.summary, text=t('Fix the folder marked in red above.') if folder_problem
                                     else str(error), fill=WARN)
        except OSError as error:
            self.scene.itemconfigure(self.summary, text=t('Can\'t read the folders: {error}', error=error), fill=ERROR)
        ready = bool(self.plan)
        self.go.set_enabled(ready)
        if self.plan and not self.plan.steps:
            self.go_text(t('Use these folders') if self.plan.update else t('Use this folder'))
        else:
            self.go_text(t('Set up'))

    def check_files(self):
        """The full file check (every byte, about a minute) of the game folder, on a thread with the progress bar."""
        if self.running:
            return
        game = game_setup.Folder(self.folders['game'].get().strip())
        update_text = self.folders['update'].get().strip()
        # The update in its own folder: its files checked in place of the game's it replaces.
        update = (game_setup.separate_update(game, update_text or None)
                  if game.root and game.version != game_setup.VERSION else None)
        if not game.root:
            self.scene.itemconfigure(self.summary, text=t('Choose your game folder to begin.'), fill=WARN)
            return
        self.running, self.stop_requested = True, False
        for tab in self.tabs:
            if tab is not self.cancel:
                tab.set_enabled(False)
        self.scene.itemconfigure(self.trough, state='normal')
        self.scene.itemconfigure(self.bar, state='normal')
        events = queue.Queue()

        def work():
            # Never left hanging: anything the check raises ends it with its FC-99 words.
            result, error = game_files.check_safely(game.root, full=True, update=update,
                                                    progress=lambda d, total: events.put((d, total)),
                                                    cancelled=lambda: self.stop_requested)
            events.put(('done', RuntimeError(error) if error else result))
        threading.Thread(target=work, daemon=True).start()

        def pump():
            last = None
            while True:
                try:
                    event = events.get_nowait()
                except queue.Empty:
                    break
                if event[0] == 'done':
                    self.running = False
                    for tab in self.tabs:
                        tab.set_enabled(True)
                    self.scene.itemconfigure(self.trough, state='hidden')
                    self.scene.itemconfigure(self.bar, state='hidden')
                    self.check()
                    result = event[1]
                    if result is None:
                        text, colour = t('File check stopped.'), WARN
                    elif isinstance(result, Exception):
                        text, colour = game_files.failed_text(str(result)), ERROR
                    else:
                        _FILES_CHECKED[f'{game.root}|{update or ""}'] = with_language(result)
                        self.last_files = result
                        text, colour = result.text(), {'block': ERROR, 'warn': WARN,
                                                       'unchecked': WARN}.get(result.severity, GOOD)
                    self.scene.itemconfigure(self.summary, text=text, fill=colour)
                    return
                last = event
            if last:
                done, total = last
                self.scene.coords(self.bar, 30, self.rows[4] + 44, 30 + (self.W - 60) * done / max(total, 1),
                                  self.rows[4] + 58)
                self.scene.itemconfigure(self.summary, fill=TEXT, text=t('Checking the game files... {percent}%',
                                                                         percent=done * 100 // max(total, 1)))
            self.window.after(100, pump)
        self.window.after(100, pump)

    def copy_details(self):
        """The file check's result for support (game_files.Result.copy_text: every outcome code, file and diagnosis,
        in English) onto the clipboard: the last full check of this folder, else a quick check now."""
        if self.running:
            return
        game = game_setup.Folder(self.folders['game'].get().strip())
        if not game.root:
            self.scene.itemconfigure(self.summary, text=t('Choose your game folder to begin.'), fill=WARN)
            return
        update_text = self.folders['update'].get().strip()
        update = (game_setup.separate_update(game, update_text or None)
                  if game.version != game_setup.VERSION else None)
        result = getattr(self, 'last_files', None)
        if not result or result.game != str(game.root) or result.update != str(update or ''):
            result, error = game_files.check_safely(game.root, update=update)
            result = with_language(result)
            if not result:
                text = game_files.failed_text(error, game_files.english)
            else:
                text = result.copy_text()
        else:
            text = result.copy_text()
        try:  # without the player's details (a Windows user name in a path in an error), as in a report
            text = report_scrubber(self.launcher.settings).text(text)
        except Exception:  # noqa: BLE001 - copying must still work
            pass
        try:
            self.window.clipboard_clear()
            self.window.clipboard_append(text)
        except tk.TclError:
            return
        self.scene.itemconfigure(self.summary, text=t('Details copied: paste them into your help post.'), fill=GOOD)

    def go_text(self, text):
        """The main button's label: Set up, Use this folder (nothing to do), or Done."""
        if getattr(self, 'go_label', t('Set up')) == text:
            return
        self.go_label = text
        self.go.forget()
        self.scene.delete(self.go.item)
        self.scene.images.pop(self.go.key, None)
        self.tabs.remove(self.go)
        enabled = self.go.enabled
        self.go = Tab(self.scene, text, self.start, self.W - 30, self.buttons_y, 'e', size=16)
        self.go.set_enabled(enabled)
        self.tabs.append(self.go)
        # Cancel beside the new label, which can be longer ("Use this folder", and in other languages)
        self.cancel.move(self.go.cx - self.go.width / 2 - 16, self.buttons_y, 'e')

    def start(self):
        if self.running or not self.plan:
            return
        if not self.plan.steps:
            self.finish(True, '')
            return
        self.running, self.stop_requested = True, False
        for entry in self.entries:
            entry.configure(state='disabled')
        for tab in self.tabs:
            if tab is not self.cancel:
                tab.set_enabled(False)
        self.scene.itemconfigure(self.trough, state='normal')
        self.scene.itemconfigure(self.bar, state='normal')
        plan = self.plan

        def work():
            try:
                done = game_setup.run(plan, lambda d, t, name: self.events.put(('progress', d, t, name)),
                                      lambda: self.stop_requested)
                self.events.put(('done', done, ''))
            except game_setup.SetupError as error:
                self.events.put(('done', False, str(error)))
            except OSError as error:
                self.events.put(('done', False, t('Setup stopped: {error} ({file}). Close any program using the game '
                                                  'files and try again.', error=error.strerror or error,
                                                  file=error.filename or '')))
        threading.Thread(target=work, daemon=True).start()
        self.window.after(50, self.pump)

    def pump(self):
        last = None
        while True:
            try:
                event = self.events.get_nowait()
            except queue.Empty:
                break
            if event[0] == 'done':
                self.finish(event[1], event[2])
                return
            last = event
        if last:
            _kind, done, total, name = last
            self.scene.coords(self.bar, 30, self.rows[4] + 44, 30 + (self.W - 60) * done / max(total, 1),
                              self.rows[4] + 58)
            self.scene.itemconfigure(self.summary, text=f'{done * 100 // max(total, 1)}%  {name}', fill=TEXT)
        self.window.after(50, self.pump)

    def finish(self, ok, message):
        self.running = False
        if ok:
            # The launcher takes the game's folder (the one holding eboot.bin) and the update's, read over it.
            for key in [k for k in _FILES_CHECKED if k.startswith(f'{self.plan.root}|')]:
                _FILES_CHECKED.pop(key, None)  # checked again, with the update chosen now
            self.launcher.settings['update'] = str(self.plan.update.root) if self.plan.update else ''
            self.launcher.game.set(str(self.plan.root))
            self.launcher.refresh_game()
            # 0.2.0-beta2: the optional Trophies step once this card has gone (TrophyStep.offer: once, no key yet).
            previous = self.on_closed

            def then():
                if previous:
                    previous()
                TrophyStep.offer(self.launcher)
            self.on_closed = then
            self.close(force=True)
            return
        for entry in self.entries:
            entry.configure(state='normal')
        for tab in self.tabs:
            tab.set_enabled(True)
        self.scene.itemconfigure(self.trough, state='hidden')
        self.scene.itemconfigure(self.bar, state='hidden')
        self.check()
        self.scene.itemconfigure(self.summary, fill=ERROR if message else WARN, text=message or
                                 t('Stopped before all the DLC was copied: click Set up to finish.'))

    def close(self, force=False):
        if self.running and not force:
            self.stop_requested = True  # stops between files; finish() then shows where it got to
            return
        if self.closing:
            return
        self.closing = True
        for tab in self.tabs:
            tab.forget()
        self.window.grab_release()
        self.animate(0, opening=False)


class UpdateNotice(BetaNotice):
    """A newer LBPPC on GitHub (scripts/updater.py): what's new, and Update, which downloads it (its SHA-256 checked),
    unpacks it, and has the new version install itself once the launcher has closed. Later asks again next start.
    Saves, settings, controls and the prepared game stay."""

    W = 600

    def __init__(self, launcher, release):
        self.launcher, self.closing, self.on_closed, self.release = launcher, False, None, release
        self.busy, self.stop_requested = False, False
        self.events = queue.Queue()
        card, self.status_y, self.buttons_y = self.draw()
        scene = self.open_window(card)
        self.status = scene.create_text(30, self.status_y, text=t('Your saves, settings and controls are kept.'),
                                        font=HINT_FONT, fill=MUTED, anchor='nw', width=self.W - 60)
        self.trough = scene.create_rectangle(30, self.status_y + 24, self.W - 30, self.status_y + 36,
                                             fill=theme.FIELD, outline=theme.FIELD_EDGE, state='hidden')
        self.bar = scene.create_rectangle(30, self.status_y + 24, 30, self.status_y + 36,
                                          fill=theme.hex_colour(theme.LIME), outline='', state='hidden')
        self.go = Tab(scene, t('Update'), self.start, self.W - 30, self.buttons_y, 'e', size=16)
        self.later = Tab(scene, t('Later'), self.close, self.go.cx - self.go.width / 2 - 16, self.buttons_y, 'e',
                         size=15, fill=theme.GREY)
        self.news = Tab(scene, t("What's new"), lambda: webbrowser.open(release.page), 30, self.buttons_y, 'w', size=14,
                        tilt=-2, fill=BLURPLE)
        self.tabs = [self.go, self.later, self.news]
        self.window.bind('<Return>', lambda _e: self.start())
        self.present()

    @staticmethod
    def plain(notes, limit=520):
        """Release notes (Markdown) as a few plain lines for the card."""
        lines = []
        for line in notes.splitlines():
            if line.lstrip().startswith('#'):
                continue  # a heading ("What's new" is the card's own)
            line = re.sub(r'[*_`>]+', '', re.sub(r'\[([^\]]*)\]\([^)]*\)', r'\1', line)).strip()
            line = re.sub(r'^[-+]\s*', '', line)
            if line:
                lines.append(line.rstrip('.'))
        text = '  •  '.join(lines)
        return text if len(text) <= limit else text[:limit].rsplit(' ', 1)[0] + '...'

    def draw(self):
        w, pad = self.W, 30
        title = theme.text_image(t('LBPPC {version} is out!', version=self.release.version), 26, theme.hex_colour(theme.ORANGE), 'Bold',
                                 outline=theme.CREAM)
        title = theme.shadowed(title.rotate(1.5, resample=Image.BICUBIC, expand=True), 4, (0, 2))[0]
        intro = theme.paragraph(t('You have {version}. Updating takes a minute or two: LBPPC downloads it, closes, '
                                  'and opens again on the new version.', version=VERSION), 14, w - 2 * pad, TEXT,
                                'Regular')
        y = 44
        parts = [(title, pad - 10, y - 14)]
        y += title.height - 14
        parts.append((intro, pad, y))
        y += intro.height + 14
        notes = self.plain(self.release.notes)
        if notes:
            heading = theme.text_image(t("What's new"), 15, theme.hex_colour(theme.LIME), 'SemiBold')
            parts.append((heading, pad, y))
            y += heading.height + 8
            body = theme.paragraph(notes, 13, w - 2 * pad, MUTED, 'Regular')
            parts.append((body, pad, y))
            y += body.height + 16
        status_y = y
        buttons_y = status_y + 70
        card = theme.notice_card(w, buttons_y + 40, 'Update')
        for image, x, top in parts:
            card.alpha_composite(image, (int(x), int(top)))
        return card, status_y, buttons_y

    def say(self, text, colour=MUTED):
        self.scene.itemconfigure(self.status, text=text, fill=colour)

    def start(self):
        if self.busy:
            return
        if self.launcher.process:
            self.say(t('Close the game first: the update replaces its files.'), WARN)
            return
        self.busy, self.stop_requested = True, False
        self.go.set_enabled(False)
        self.news.set_enabled(False)
        self.scene.itemconfigure(self.trough, state='normal')
        self.scene.itemconfigure(self.bar, state='normal')
        self.say(t('Downloading LBPPC {version}...', version=self.release.version), TEXT)
        folder = DATA / 'out' / 'update'

        def work():
            try:
                path = updater.download(self.release, folder,
                                        lambda done, total: self.events.put(('progress', done, total)),
                                        lambda: self.stop_requested)
                if not path:
                    self.events.put(('stopped',))
                    return
                self.events.put(('unpacking',))
                staging = updater.stage(path, folder / 'staging')
                self.events.put(('ready', staging))
            except (updater.UpdateError, OSError, zipfile_errors()) as error:
                self.events.put(('failed', str(error)))
        threading.Thread(target=work, daemon=True).start()
        self.window.after(100, self.pump)

    def pump(self):
        while True:
            try:
                event = self.events.get_nowait()
            except queue.Empty:
                break
            kind = event[0]
            if kind == 'progress':
                done, total = event[1], max(event[2], 1)
                self.scene.coords(self.bar, 30, self.status_y + 24, 30 + (self.W - 60) * min(done / total, 1),
                                  self.status_y + 36)
                self.say(t('Downloading LBPPC {version}... {done} of {total} MB', version=self.release.version,
                           done=done >> 20, total=total >> 20), TEXT)
            elif kind == 'unpacking':
                self.say(t('Checked. Unpacking...'), TEXT)
            elif kind == 'ready':
                self.say(t('Installing: LBPPC closes and opens again in a moment.'), GOOD)
                try:
                    updater.start_apply(event[1], ROOT)
                except OSError as error:
                    self.fail(t('The new version could not be started: {error}', error=error))
                    return
                self.window.after(300, self.launcher.close)
                return
            elif kind in ('failed', 'stopped'):
                self.fail(event[1] if kind == 'failed' else t('Update cancelled.'))
                return
        self.window.after(100, self.pump)

    def fail(self, message):
        self.busy = False
        self.go.set_enabled(True)
        self.news.set_enabled(True)
        self.scene.itemconfigure(self.trough, state='hidden')
        self.scene.itemconfigure(self.bar, state='hidden')
        self.say(message, ERROR)

    def close(self, force=False):
        if self.busy and not force:
            self.stop_requested = True  # the download stops; fail() then says so
            return
        if self.closing:
            return
        self.closing = True
        for tab in self.tabs:
            tab.forget()
        self.window.grab_release()
        self.animate(0, opening=False)


class CrashNotice(BetaNotice):
    """The game closed unexpectedly (scripts/crash_reasons.py read its log): the likely reason and one step, its GC-
    code, and Create report, Copy details, Close. When the extra frames or frame generation are on, also "Start once
    with safe settings": the game starts once without them (run.py LBPPC_SAFE_START), the saved settings unchanged.
    An offer only: nothing is changed unless the player clicks it."""

    W = 640
    # What "Start once with safe settings" turns off, by what is on now (extra frames, frame generation).
    SAFE_TEXTS = {
        (True, True): N_('Start once with safe settings starts the game one time with the extra frames (60 FPS) and '
                         'frame generation turned off. Your saved settings stay as they are.'),
        (True, False): N_('Start once with safe settings starts the game one time with the extra frames (60 FPS) '
                          'turned off. Your saved settings stay as they are.'),
        (False, True): N_('Start once with safe settings starts the game one time with frame generation turned off. '
                          'Your saved settings stay as they are.'),
    }

    def __init__(self, launcher, diagnosis):
        self.launcher, self.closing, self.on_closed, self.diagnosis = launcher, False, None, diagnosis
        settings = launcher.settings
        self.safe_key = (settings.get('frame_rate', FRAME_RATE_DEFAULT) != '30', settings.get('frame_gen', 'off') != 'off')
        card, self.status_y, self.buttons_y, safe_y = self.draw()
        scene = self.open_window(card)
        self.status = scene.create_text(30, self.status_y, text='', font=HINT_FONT, fill=MUTED, anchor='nw',
                                        width=self.W - 60)
        self.close_tab = Tab(scene, t('Close'), self.close, self.W - 30, self.buttons_y, 'e', size=15,
                             fill=theme.GREY)
        self.report_tab = Tab(scene, t('Create report'), self.report, 30, self.buttons_y, 'w', size=14, tilt=-2,
                              fill=BLURPLE)
        self.copy_tab = Tab(scene, t('Copy details'), self.copy_details, self.report_tab.right + 10,
                            self.buttons_y, 'w', size=12, tilt=1, fill=theme.GREY)
        self.tabs = [self.close_tab, self.report_tab, self.copy_tab]
        if safe_y is not None:
            self.safe_tab = Tab(scene, t('Start once with safe settings'), self.safe_start, self.W - 30, safe_y, 'e',
                                size=14, tilt=1)
            self.tabs.append(self.safe_tab)
        self.window.bind('<Return>', lambda _e: self.close())
        self.present()

    def draw(self):
        w, pad = self.W, 30
        width = w - 2 * pad
        title = theme.text_image(t('The game closed unexpectedly'), 24, theme.hex_colour(theme.ORANGE), 'Bold',
                                 outline=theme.CREAM)
        title = theme.shadowed(title.rotate(1.5, resample=Image.BICUBIC, expand=True), 4, (0, 2))[0]
        reason = theme.paragraph(self.diagnosis.reason_text(), 15, width, TEXT, 'Medium')
        step = theme.paragraph(self.diagnosis.step_text(), 14, width, TEXT, 'Regular')
        code = theme.text_image(t('Code {code} (game exit {exit})', code=self.diagnosis.code,
                                  exit=self.diagnosis.exit_text or '?'), 12, MUTED, 'Regular')
        y = 44
        parts = [(title, pad - 10, y - 14)]
        y += title.height - 14
        for image, gap in ((reason, 10), (step, 10), (code, 16)):
            parts.append((image, pad, y))
            y += image.height + gap
        safe_y = None
        if any(self.safe_key):
            safe = theme.paragraph(t(self.SAFE_TEXTS[self.safe_key]), 13, width, MUTED, 'Regular')
            parts.append((safe, pad, y))
            y += safe.height + 30
            safe_y = y
            y += 26
        status_y = y
        buttons_y = status_y + 46
        card = theme.notice_card(w, buttons_y + 40, t('Game closed'))
        for image, x, top in parts:
            card.alpha_composite(image, (int(x), int(top)))
        return card, status_y, buttons_y, safe_y

    def say(self, text, colour=MUTED):
        self.scene.itemconfigure(self.status, text=text, fill=colour)

    def report(self):
        """The same zip as Make a report (make_report), its folder opened."""
        try:
            path = make_report(self.launcher.friends.friends)
        except OSError as error:
            self.say(t('The report could not be made: {error}', error=error), ERROR)
            return
        self.say(t('Report saved: {file}', file=path.name), GOOD)
        open_path(path.parent)

    def details(self):
        """Copy details' text: the diagnosis in English with the LBPPC and game versions, without the player's
        details (no folders: the game's edition and version only)."""
        settings = self.launcher.settings
        game = ''
        try:
            folder = game_setup.Folder(settings.get('game') or None)
            update = game_setup.Folder(settings.get('update')) if settings.get('update') else None
            if folder.title_id:
                version = update.version if update and update.version else folder.version
                game = f'; LittleBigPlanet 3 {folder.title_id} {version or "?"}'
        except (OSError, ValueError, TypeError):
            pass
        text = self.diagnosis.copy_text(f'LBPPC {VERSION}{game}')
        try:  # as reports are (a Windows user name in a quoted log line)
            text = report_scrubber(settings).text(text)
        except Exception:  # noqa: BLE001 - copying must still work
            pass
        return text

    def copy_details(self):
        try:
            self.window.clipboard_clear()
            self.window.clipboard_append(self.details())
        except tk.TclError:
            return
        self.say(t('Details copied: paste them into your help post.'), GOOD)

    def safe_start(self):
        """The game started once without the extra frames and frame generation (Launcher.play(safe=True))."""
        if self.launcher.process:
            return
        self.on_closed = lambda: self.launcher.play(safe=True)
        self.close()

    def close(self):
        if self.closing:
            return
        self.closing = True
        for tab in self.tabs:
            tab.forget()
        self.window.grab_release()
        self.animate(0, opening=False)


class WhatsNewNotice(BetaNotice):
    """Once after an update (whats_new.py decides when): this version, a few short lines of what changed
    (launcher/assets/whats_new.json, in English), and where an update kept files the player had put in LBPPC's
    program folders (scripts/updater.py, ticket #128)."""

    W = 560

    def __init__(self, launcher, lines, kept=''):
        self.launcher, self.closing, self.on_closed = launcher, False, None
        self.lines, self.kept = lines, kept
        card, self.buttons_y = self.draw()
        scene = self.open_window(card)
        self.ok = Tab(scene, t('Got it'), self.close, self.W - 30, self.buttons_y, 'e', size=15)
        self.window.bind('<Return>', lambda _e: self.close())
        self.present()

    def draw(self):
        w, pad = self.W, 30
        width = w - 2 * pad
        title = theme.text_image(t("What's new in LBPPC {version}", version=VERSION), 24,
                                 theme.hex_colour(theme.ORANGE), 'Bold', outline=theme.CREAM)
        title = theme.shadowed(title.rotate(1.5, resample=Image.BICUBIC, expand=True), 4, (0, 2))[0]
        y = 44
        parts = [(title, pad - 10, y - 14)]
        y += title.height - 14
        for line in self.lines:
            bullet = theme.paragraph('•', 14, 20, theme.hex_colour(theme.LIME), 'Bold')
            text = theme.paragraph(line, 14, width - 22, TEXT, 'Regular')
            parts += [(bullet, pad, y), (text, pad + 22, y)]
            y += text.height + 6
        if self.kept:
            y += 8
            kept = theme.paragraph(t('Files you had put in LBPPC\'s program folders were kept in {folder}.',
                                     folder=self.kept), 13, width, MUTED, 'Regular')
            parts.append((kept, pad, y))
            y += kept.height
        buttons_y = y + 36
        card = theme.notice_card(w, buttons_y + 40, t('Updated'))
        for image, x, top in parts:
            card.alpha_composite(image, (int(x), int(top)))
        return card, buttons_y

    def close(self):
        if self.closing:
            return
        self.closing = True
        self.ok.forget()
        self.window.grab_release()
        self.animate(0, opening=False)


def zipfile_errors():
    import zipfile
    return zipfile.BadZipFile


class SaveBackupCard(BetaNotice):
    """Restore a backup of a save file (scripts/save_backup.py: one is made before every start, the newest ten are
    kept). The saves it replaces are backed up first. `name`: the save file; on_done(text) after a restore."""

    W = 520

    def __init__(self, launcher, name, on_done=None):
        self.launcher, self.closing, self.on_closed, self.on_done = launcher, False, None, on_done
        self.save_name = name
        self.save_dir = save_files.folder(USER, name)
        self.backups = save_backup.list_backups(self.save_dir)
        card, self.field_y, self.status_y, self.buttons_y = self.draw()
        scene = self.open_window(card)
        shown = [self.label(b) for b in self.backups]
        self.names = dict(zip(shown, self.backups))
        self.choice = tk.StringVar(value=shown[0] if shown else '')
        box = ttk.Combobox(self.window, textvariable=self.choice, values=shown, state='readonly', font=UI_FONT,
                           style='Night.TCombobox')
        box.bind('<<ComboboxSelected>>', lambda _e: self.disarm())
        scene.widget(box, 30, self.field_y, self.W - 60, 30)
        hint = (t('Restoring replaces the saves of this save file; they are backed up first, so it can be undone.')
                if shown else t('No backups yet: one is made each time the game starts.'))
        self.status = scene.create_text(30, self.status_y, text=hint, font=HINT_FONT, fill=MUTED, anchor='nw',
                                        width=self.W - 60)
        self.armed = False
        self.go = Tab(scene, t('Restore'), self.confirm, self.W - 30, self.buttons_y, 'e', size=16)
        self.go.set_enabled(bool(shown))
        self.cancel = Tab(scene, t('Close'), self.close, self.go.cx - self.go.width / 2 - 16, self.buttons_y, 'e',
                          size=15, fill=theme.GREY)
        self.tabs = [self.go, self.cancel]
        self.present()

    @staticmethod
    def label(name):
        """20261009-180100 as 2026-10-09 18:01:00 (a -2 suffix kept)."""
        m = re.fullmatch(r'(\d{4})(\d\d)(\d\d)-(\d\d)(\d\d)(\d\d)(-\d+)?', name)
        return f'{m[1]}-{m[2]}-{m[3]} {m[4]}:{m[5]}:{m[6]}{m[7] or ""}' if m else name

    def draw(self):
        w, pad = self.W, 30
        shown = t('Main') if self.save_name == save_files.MAIN else self.save_name
        title = theme.text_image(t('Restore {name}', name=shown), 26, theme.hex_colour(theme.ORANGE), 'Bold',
                                 outline=theme.CREAM)
        title = theme.shadowed(title.rotate(1.5, resample=Image.BICUBIC, expand=True), 4, (0, 2))[0]
        intro = theme.paragraph(t('Your saves are copied before every start. Choose the copy to go back to.'), 14,
                                w - 2 * pad, TEXT, 'Regular')
        label = theme.text_image(t('Backup'), 15, theme.hex_colour(theme.LIME), 'SemiBold')
        y = 44
        parts = [(title, pad - 10, y - 14)]
        y += title.height - 14
        parts.append((intro, pad, y))
        y += intro.height + 16
        parts.append((label, pad, y))
        y += label.height + 8
        field_y = y
        status_y = field_y + 38
        buttons_y = status_y + 52
        card = theme.notice_card(w, buttons_y + 40, t('Save backups'))
        for image, x, top in parts:
            card.alpha_composite(image, (int(x), int(top)))
        return card, field_y, status_y, buttons_y

    def say(self, text, colour=MUTED):
        self.scene.itemconfigure(self.status, text=text, fill=colour)

    def disarm(self):
        self.armed = False
        self.say(t('Restoring replaces the saves of this save file; they are backed up first, so it can be undone.'))

    def confirm(self):
        """Restore asks once more: the first press arms it, the second restores."""
        name = self.names.get(self.choice.get())
        if not name:
            return
        if not self.armed:
            self.armed = True
            self.say(t('Press Restore again to go back to {when}.', when=self.label(name)), WARN)
            return
        try:
            save_backup.restore(self.save_dir, name)
        except (ValueError, OSError) as error:
            self.say(t('The backup could not be restored: {error}', error=error), ERROR)
            return
        if self.on_done:
            self.on_done(t('Saves restored from {when}', when=self.label(name)))
        self.close()

    def close(self, force=False):
        if self.closing:
            return
        self.closing = True
        for tab in self.tabs:
            tab.forget()
        self.window.grab_release()
        self.animate(0, opening=False)


class SaveFileCard(BetaNotice):
    """New save file, or Rename or delete one (scripts/save_files.py): a card over the dimmed launcher, as Setup.
    `current`: the save file to rename or delete; None makes a new one. on_done(name) after a change (Main when
    deleted)."""

    W = 520

    def __init__(self, launcher, current=None, on_done=None):
        self.launcher, self.closing, self.on_closed, self.current, self.on_done = launcher, False, None, current, on_done
        card, self.field_y, self.status_y, self.buttons_y = self.draw()
        scene = self.open_window(card)
        self.name = tk.StringVar(value=current or '')
        entry = field(self.window, self.name)
        scene.widget(entry, 30, self.field_y, self.W - 60, 30)
        entry.bind('<Return>', lambda _e: self.confirm())
        self.status = scene.create_text(30, self.status_y, text=t('1 to 24 letters, digits, spaces, - or _.'),
                                        font=HINT_FONT, fill=MUTED, anchor='nw', width=self.W - 60)
        self.go = Tab(scene, t('Rename') if current else t('Create'), self.confirm, self.W - 30, self.buttons_y, 'e',
                      size=16)
        self.cancel = Tab(scene, t('Cancel'), self.close, self.go.cx - self.go.width / 2 - 16, self.buttons_y, 'e',
                          size=15, fill=theme.GREY)
        self.tabs = [self.go, self.cancel]
        if current:
            self.armed = False
            self.delete = Tab(scene, t('Delete'), self.remove, 30, self.buttons_y, 'w', size=14, tilt=-2,
                              fill=(200, 70, 60))
            self.tabs.append(self.delete)
        self.present()
        self.entry = entry

        def focus():
            activate(self.window)
            entry.focus_set()
            entry.icursor('end')
            entry.select_range(0, 'end')
        self.window.after(60, focus)

    def draw(self):
        w, pad = self.W, 30
        heading = t('Rename or delete {name}', name=self.current) if self.current else t('New save file')
        title = theme.text_image(heading, 26, theme.hex_colour(theme.ORANGE), 'Bold', outline=theme.CREAM)
        title = theme.shadowed(title.rotate(1.5, resample=Image.BICUBIC, expand=True), 4, (0, 2))[0]
        text = (t('Its progress stays in its own folder. Deleting keeps a copy in user\\save_backups, so it can be '
                  'brought back.') if self.current else
                t('A new save file starts LittleBigPlanet 3 from the beginning. Your other save files are kept as '
                  'they are. Settings, DLC and your online account are shared.'))
        intro = theme.paragraph(text, 14, w - 2 * pad, TEXT, 'Regular')
        label = theme.text_image(t('Name'), 15, theme.hex_colour(theme.LIME), 'SemiBold')
        y = 44
        parts = [(title, pad - 10, y - 14)]
        y += title.height - 14
        parts.append((intro, pad, y))
        y += intro.height + 16
        parts.append((label, pad, y))
        y += label.height + 8
        field_y = y
        status_y = field_y + 38
        buttons_y = status_y + 52
        card = theme.notice_card(w, buttons_y + 40, t('Save file'))
        for image, x, top in parts:
            card.alpha_composite(image, (int(x), int(top)))
        return card, field_y, status_y, buttons_y

    def say(self, text, colour=MUTED):
        self.scene.itemconfigure(self.status, text=text, fill=colour)

    def confirm(self):
        try:
            if self.current:
                name = save_files.rename(USER, self.current, self.name.get())
            else:
                name = save_files.create(USER, self.name.get())
        except save_files.SaveFileError as error:
            self.say(str(error), ERROR)
            return
        except OSError as error:
            self.say(t('The save file could not be changed: {error}', error=error), ERROR)
            return
        self.finish(name)

    def remove(self):
        """Delete asks once more: the first press arms it, the second deletes."""
        if not self.armed:
            self.armed = True
            self.say(t('Press Delete again to delete {name}. A copy is kept in user\\save_backups.',
                       name=self.current), WARN)
            return
        try:
            save_files.delete(USER, self.current)
        except (save_files.SaveFileError, OSError) as error:
            self.say(str(error), ERROR)
            return
        self.finish(save_files.MAIN)

    def finish(self, name):
        if self.on_done:
            self.on_done(name)
        self.close()

    def close(self, force=False):
        if self.closing:
            return
        self.closing = True
        for tab in self.tabs:
            tab.forget()
        self.window.grab_release()
        self.animate(0, opening=False)


class PasswordCard(BetaNotice):
    """Change password (scripts/lbppc_signin.py change_password): a card over the dimmed launcher, as Save file. The
    launcher's saved password proves the account is yours, so this works for accounts without an email too; the new
    password is then the one for the launcher, the game and lbppc.com. Forgot it? The card links to lbppc.com's
    reset by email. on_done(new_password) after a change."""

    W = 620  # three buttons in a row, with room for longer languages

    def __init__(self, launcher, name, current, on_done=None):
        self.launcher, self.closing, self.on_closed, self.on_done = launcher, False, None, on_done
        self.account, self.current, self.busy = name, current, False
        card, self.field_ys, self.status_y, self.buttons_y = self.draw()
        scene = self.open_window(card)
        self.new = tk.StringVar()
        self.again = tk.StringVar()
        self.entries = []
        for var, y in zip((self.new, self.again), self.field_ys):
            entry = field(self.window, var, hidden=True)
            scene.widget(entry, 30, y, self.W - 60, 30)
            entry.bind('<Return>', lambda _e: self.confirm())
            self.entries.append(entry)
        hint = (t('8 or more characters. Other devices signed in to this account will have to sign in again.')
                if current else t('Type your current password in the Password box first, or reset it by email.'))
        self.status = scene.create_text(30, self.status_y, text=hint, font=HINT_FONT, fill=MUTED if current else WARN,
                                        anchor='nw', width=self.W - 60)
        self.go = Tab(scene, t('Change password'), self.confirm, self.W - 30, self.buttons_y, 'e', size=16)
        self.cancel = Tab(scene, t('Cancel'), self.close, self.go.cx - self.go.width / 2 - 16, self.buttons_y, 'e',
                          size=15, fill=theme.GREY)
        self.forgot = Tab(scene, t('Forgot it? Reset by email'), lambda: webbrowser.open(lbppc_signin.RECOVER_URL),
                          30, self.buttons_y, 'w', size=13, tilt=-2, fill=theme.GREY)
        self.tabs = [self.go, self.cancel, self.forgot]
        self.go.set_enabled(bool(current))
        self.present()

        def focus():
            activate(self.window)
            self.entries[0].focus_set()
        self.window.after(60, focus)

    def draw(self):
        w, pad = self.W, 30
        title = theme.text_image(t('Change password'), 26, theme.hex_colour(theme.ORANGE), 'Bold', outline=theme.CREAM)
        title = theme.shadowed(title.rotate(1.5, resample=Image.BICUBIC, expand=True), 4, (0, 2))[0]
        intro = theme.paragraph(t('A new password for {name}. It is the one you will use everywhere: here, in the '
                                  'game and on lbppc.com.', name=self.account), 14, w - 2 * pad, TEXT, 'Regular')
        y = 44
        parts = [(title, pad - 10, y - 14)]
        y += title.height - 14
        parts.append((intro, pad, y))
        y += intro.height + 16
        field_ys = []
        for text in (t('New password'), t('New password again')):
            label = theme.text_image(text, 15, theme.hex_colour(theme.LIME), 'SemiBold')
            parts.append((label, pad, y))
            y += label.height + 8
            field_ys.append(y)
            y += 30 + 14
        status_y = y
        buttons_y = status_y + 56
        card = theme.notice_card(w, buttons_y + 40, t('Online account'))
        for image, x, top in parts:
            card.alpha_composite(image, (int(x), int(top)))
        return card, field_ys, status_y, buttons_y

    def say(self, text, colour=MUTED):
        self.scene.itemconfigure(self.status, text=text, fill=colour)

    def confirm(self):
        if self.busy or not self.current:
            return
        new = self.new.get()
        if new != self.again.get():
            self.say(t('The two new passwords are not the same.'), ERROR)
            return
        self.busy = True
        self.go.set_enabled(False)
        self.say(t('Changing the password...'), MUTED)
        result = {}

        def work():
            try:
                lbppc_signin.change_password(self.account, self.current, new)
                result['ok'] = True
            except lbppc_signin.SignInError as error:
                result['error'] = str(error)
            except Exception as error:  # noqa: BLE001 - the card must come back whatever happens
                result['error'] = t('The password could not be changed: {error}', error=error or type(error).__name__)

        def finished():
            if thread.is_alive():
                self.window.after(200, finished)
                return
            self.busy = False
            if self.closing:
                return
            if 'ok' in result:
                if self.on_done:
                    self.on_done(new)
                self.close()
                return
            self.go.set_enabled(True)
            self.say(result.get('error') or t('The password could not be changed.'), ERROR)

        thread = threading.Thread(target=work, daemon=True)
        thread.start()
        self.window.after(200, finished)

    def close(self, force=False):
        if self.closing:
            return
        self.closing = True
        for tab in self.tabs:
            tab.forget()
        self.window.grab_release()
        self.animate(0, opening=False)


_WINDOW_ICONS = {}


def set_window_icons(hwnd):
    """Windows: the window's small and big icons straight from lbppc.ico, each the frame made for the size Windows
    asks for at this screen's scaling (SM_CXSMICON / SM_CXICON: 16 and 32 at 100 %, 24 and 48 at 150 %), so neither
    the taskbar nor Alt+Tab shrinks or stretches another size. Tk's own icon handling gave the window no icons of its
    own (only the class's 16 and 32 px ones), which blurred at the taskbar's 24 px and on scaled screens."""
    if os.name != 'nt' or not (theme.ASSETS / 'lbppc.ico').is_file():
        return
    import ctypes
    from ctypes import wintypes
    user32 = ctypes.windll.user32
    user32.LoadImageW.restype = wintypes.HANDLE
    user32.LoadImageW.argtypes = [wintypes.HINSTANCE, wintypes.LPCWSTR, wintypes.UINT, ctypes.c_int, ctypes.c_int,
                                  wintypes.UINT]
    user32.SendMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
    user32.SendMessageW.restype = ctypes.c_ssize_t
    for kind, metric in ((0, 49), (1, 11)):  # ICON_SMALL: SM_CXSMICON; ICON_BIG: SM_CXICON
        size = user32.GetSystemMetrics(metric) or (16, 32)[kind]
        icon = _WINDOW_ICONS.get(size)
        if not icon:  # kept for the launcher's life: the window uses the handle, it holds no copy
            icon = _WINDOW_ICONS[size] = user32.LoadImageW(None, str(theme.ASSETS / 'lbppc.ico'), 1, size, size,
                                                           0x10)  # IMAGE_ICON, LR_LOADFROMFILE
        if icon:
            user32.SendMessageW(hwnd, 0x80, kind, icon)  # WM_SETICON


class TitleBar:
    """Windows: the window's own title bar (drag to move, minimise, close), the system's taken away. The window keeps
    its taskbar button (WS_EX_APPWINDOW)."""

    def __init__(self, window, scene, subtitle, on_close, minimise=True):
        self.window = window
        width = int(scene['width'])
        scene.image('titlebar', theme.title_bar(width, TITLE_HEIGHT, subtitle), 0, 0, tags=('titlebar',))
        globe = theme.title_globe(TITLE_HEIGHT)
        if globe is not None:
            scene.image('title:globe', globe, *theme.TITLE_GLOBE, tags=('titlebar',))
        felt = TITLE_HEIGHT - theme.TITLE_RULE  # the buttons centred above the lime rule, as the globe is
        close, margin = theme.window_button('close', theme.RED)
        x = width - 14 - (close.width - 2 * margin)
        item = scene.image('title:close', close, x - margin, (felt - close.height) // 2)
        self.button(scene, item, on_close)
        if minimise:
            low, margin = theme.window_button('min', theme.BLUE)
            x -= 8 + (low.width - 2 * margin)
            item = scene.image('title:min', low, x - margin, (felt - low.height) // 2)
            self.button(scene, item, self.minimise)
        scene.tag_bind('titlebar', '<ButtonPress-1>', self.grab)
        scene.tag_bind('titlebar', '<B1-Motion>', self.drag)
        window.overrideredirect(True)
        window.after(50, self.show_in_taskbar)

    @staticmethod
    def button(scene, item, command):
        scene.tag_bind(item, '<Button-1>', lambda _e: command())
        scene.tag_bind(item, '<Enter>', lambda _e: scene.configure(cursor='hand2'))
        scene.tag_bind(item, '<Leave>', lambda _e: scene.configure(cursor=''))

    def hwnd(self):
        """The outer window Windows manages (Tk's frame around the toplevel)."""
        return int(self.window.wm_frame(), 16)

    def show_in_taskbar(self):
        import ctypes
        if not self.window.winfo_ismapped():  # Tk sets its own styles when it first shows the window
            self.window.after(50, self.show_in_taskbar)
            return
        user32 = ctypes.windll.user32
        style = user32.GetWindowLongW(self.hwnd(), -20)  # GWL_EXSTYLE
        user32.SetWindowLongW(self.hwnd(), -20, (style & ~0x80) | 0x40000)  # not WS_EX_TOOLWINDOW, WS_EX_APPWINDOW
        self.animate_minimise()
        set_window_icons(self.hwnd())
        # Shown again, so the taskbar picks the changed style up.
        self.window.withdraw()
        self.window.after(10, self.window.deiconify)
        self.window.after(20, self.round_corners)

    def animate_minimise(self):
        """Windows animates minimising and restoring only for a window with a caption (WS_CAPTION, WS_SYSMENU,
        WS_MINIMIZEBOX), not a borderless popup. The window gets those styles, and its own window procedure
        answers WM_NCCALCSIZE with \"no frame\", so the caption takes no room and nothing of it is drawn."""
        import ctypes
        from ctypes import wintypes
        user32 = ctypes.windll.user32
        result = ctypes.c_ssize_t
        procedure = ctypes.WINFUNCTYPE(result, wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM)
        user32.CallWindowProcW.argtypes = [ctypes.c_void_p, wintypes.HWND, wintypes.UINT, wintypes.WPARAM,
                                           wintypes.LPARAM]
        user32.CallWindowProcW.restype = result
        user32.SetWindowLongPtrW.argtypes = [wintypes.HWND, ctypes.c_int, ctypes.c_void_p]
        user32.SetWindowLongPtrW.restype = ctypes.c_void_p
        hwnd = self.hwnd()

        def window_procedure(window, message, wparam, lparam):
            if message == 0x83 and wparam:  # WM_NCCALCSIZE: all of the window is its client area
                return 0
            return user32.CallWindowProcW(self.tk_procedure, window, message, wparam, lparam)

        self.procedure = procedure(window_procedure)  # kept: Windows calls it as long as the window lives
        self.tk_procedure = user32.SetWindowLongPtrW(hwnd, -4, ctypes.cast(self.procedure, ctypes.c_void_p))
        style = user32.GetWindowLongW(hwnd, -16) & 0xffffffff  # GWL_STYLE
        style = (style & ~0x80000000) | 0xC00000 | 0x80000 | 0x20000  # not WS_POPUP; caption, menu, minimise box
        user32.SetWindowLongW(hwnd, -16, ctypes.c_long(style - (1 << 32) if style >= 1 << 31 else style))
        user32.SetWindowPos(hwnd, 0, 0, 0, 0, 0, 0x27)  # SWP_FRAMECHANGED, nothing moved

    def round_corners(self):
        """Rounded corners: Windows 11 draws them itself (smooth, with its border and shadow); on Windows 10 the
        window is cut to a rounded shape, again each time its size changes (the log shown or hidden)."""
        import ctypes
        preference = ctypes.c_int(2)  # DWMWCP_ROUND
        if ctypes.windll.dwmapi.DwmSetWindowAttribute(self.hwnd(), 33, ctypes.byref(preference),  # CORNER_PREFERENCE
                                                      ctypes.sizeof(preference)) == 0:
            return
        cut_size = None
        def cut(_event=None):
            # Only for a new size: setting the region sends the window a <Configure> of its own, and cutting
            # again for that one never ends (the launcher froze on Windows 10).
            nonlocal cut_size
            w, h = self.window.winfo_width(), self.window.winfo_height()
            if (w, h) == cut_size:
                return
            cut_size = (w, h)
            region = ctypes.windll.gdi32.CreateRoundRectRgn(0, 0, w + 1, h + 1, 16, 16)
            ctypes.windll.user32.SetWindowRgn(self.hwnd(), region, True)
        cut()
        self.window.bind('<Configure>', lambda e: e.widget is self.window and cut(), add='+')

    def minimise(self):
        import ctypes
        ctypes.windll.user32.ShowWindow(self.hwnd(), 6)  # SW_MINIMIZE

    def grab(self, event):
        self.offset = (event.x_root - self.window.winfo_x(), event.y_root - self.window.winfo_y())

    def drag(self, event):
        self.window.geometry(f'+{event.x_root - self.offset[0]}+{event.y_root - self.offset[1]}')


class LogWindow:
    """Show log: the game's output in a window of its own, in the launcher's look (its title bar, felt, a lime-edged
    panel, dark scroll bars). A log under the launcher's bar made it taller than a 1080p screen. Hidden, it keeps
    filling; its close button hides it."""

    W, H = 1180, 482 + (TITLE_HEIGHT or 38)  # as much log under the title bar at any bar height

    def __init__(self, launcher, on_close):
        top = self.top = tk.Toplevel(launcher, bg=BG)
        top.withdraw()
        top.title(t('LBPPC - Log'))
        top.protocol('WM_DELETE_WINDOW', on_close)
        top.resizable(False, False)
        scene = self.scene = Scene(top, self.W, self.H)
        scene.pack(fill='both', expand=True)
        scene.image('felt', theme.felt(self.W, self.H), 0, 0)
        y0 = TITLE_HEIGHT if CUSTOM_FRAME else 0
        panel_x, panel_y, panel_w, panel_h = 16, y0 + 12, self.W - 32, self.H - y0 - 28
        scene.image('panel', theme.panel(panel_w, panel_h, t('Game log')), panel_x, panel_y)
        self.text = tk.Text(top, bg='#0e111c', fg=MUTED, insertbackground=TEXT, relief='flat',
                            font=('Consolas', -12), wrap='none', state='disabled', padx=8, pady=6,
                            highlightthickness=1, highlightbackground=theme.FIELD_EDGE,
                            highlightcolor=theme.FIELD_EDGE)
        down = ttk.Scrollbar(top, orient='vertical', command=self.text.yview, style='Log.Vertical.TScrollbar')
        across = ttk.Scrollbar(top, orient='horizontal', command=self.text.xview, style='Log.Horizontal.TScrollbar')
        self.text.configure(yscrollcommand=down.set, xscrollcommand=across.set)
        bar = 14
        x, y = panel_x + 20, panel_y + 46
        w, h = panel_w - 40 - bar - 2, panel_h - 46 - 20 - bar - 2
        scene.widget(self.text, x, y, w, h)
        scene.widget(down, x + w + 2, y, bar, h)
        scene.widget(across, x, y + h + 2, w, bar)
        # merge M-R11 (design review): the log file itself, once a link in the launcher's bottom bar.
        link = scene.create_text(panel_x + panel_w - 22, panel_y + 21, text=t('Open log file'), anchor='e',
                                 font=('Segoe UI Semibold', 10), fill=theme.hex_colour((200, 225, 150)))
        scene.tag_bind(link, '<Button-1>', lambda _e: LOG.is_file() and open_path(LOG))
        scene.tag_bind(link, '<Enter>', lambda _e: scene.configure(cursor='hand2'))
        scene.tag_bind(link, '<Leave>', lambda _e: scene.configure(cursor=''))
        if CUSTOM_FRAME:
            TitleBar(top, scene, t('Game log'), on_close, minimise=False)


def style_widgets(root):
    """The fields and dropdowns: dark, light text, a lime edge on the focused one."""
    style = ttk.Style(root)
    style.theme_use('clam')
    style.configure('Night.TCombobox', padding=(ui_scale.s(4), max(1, ui_scale.s(4) - 2)), arrowcolor=theme.hex_colour(theme.LIME), foreground=TEXT,
                    background=theme.FIELD, fieldbackground=theme.FIELD, bordercolor=theme.FIELD_EDGE,
                    lightcolor=theme.FIELD, darkcolor=theme.FIELD, selectbackground=theme.FIELD,
                    selectforeground=TEXT, arrowsize=ui_scale.s(14))
    style.map('Night.TCombobox', fieldbackground=[('readonly', theme.FIELD)], foreground=[('readonly', TEXT)],
              background=[('active', theme.FIELD_EDGE)], bordercolor=[('focus', theme.hex_colour(theme.LIME))])
    style.configure('Night.Vertical.TScrollbar', background=theme.FIELD, troughcolor=BG,
                    arrowcolor=MUTED, borderwidth=0)
    # The log window's (LogWindow): dark through and through, as the fields (clam's bevels are light otherwise).
    for name in ('Log.Vertical.TScrollbar', 'Log.Horizontal.TScrollbar'):
        style.configure(name, background=theme.FIELD, troughcolor='#0e111c', bordercolor=theme.FIELD_EDGE,
                        lightcolor=theme.FIELD, darkcolor=theme.FIELD, arrowcolor=MUTED, gripcount=0)
        style.map(name, background=[('active', theme.FIELD_EDGE)], arrowcolor=[('active', TEXT)])
    root.option_add('*TCombobox*Listbox.background', theme.FIELD)
    root.option_add('*TCombobox*Listbox.foreground', TEXT)
    root.option_add('*TCombobox*Listbox.selectBackground', theme.hex_colour(theme.BLUE))
    root.option_add('*TCombobox*Listbox.selectForeground', '#ffffff')
    root.option_add('*TCombobox*Listbox.font', UI_FONT)


def field(parent, variable, hidden=False):
    return tk.Entry(parent, textvariable=variable, show='*' if hidden else '', font=UI_FONT, bg=theme.FIELD,
                    fg=TEXT, insertbackground=TEXT, relief='flat', highlightthickness=1,
                    highlightbackground=theme.FIELD_EDGE, highlightcolor=theme.hex_colour(theme.LIME),
                    disabledbackground=theme.FIELD)


class Launcher(tk.Tk):
    # Layout: the title bar, the banner, three panels and the friends list beside them, the bar with Play.
    PANEL_X, PANEL_W = 28, MAIN_WIDTH - 56
    SIDE_X = PANEL_X + PANEL_W + 20
    SIDE_W = WIDTH - 28 - SIDE_X
    GAME_Y = TITLE_HEIGHT + BANNER_HEIGHT + 12
    GRAPHICS_Y = GAME_Y + 118
    ONLINE_Y = GRAPHICS_Y + 380  # the settings panel: four rows
    BAR_Y = ONLINE_Y + 216
    HEIGHT = BAR_Y + 92
    BANNER_LOGO = 176  # its shadow's room included: the globe is 132 (theme.LOGO_MARGIN)

    def __init__(self, direct=False):
        super().__init__()
        # LBPPC.exe --play (the desktop shortcut from Shortcut): the game starts with no launcher on screen; the
        # launcher shows itself only when something needs the player (see direct_play).
        self.direct = direct
        if direct:
            self.withdraw()
        ui_scale.fonts(self)
        self.title('LBPPC')
        self.set_icon()
        self.configure(bg=BG)
        self.resizable(False, False)
        self.had_settings = SETTINGS.is_file()  # before load_settings, which may write it: a first install or not
        self.settings = load_settings()
        # The lbppc.com sign-in (lbppc_signin.py): its refresh token lives in settings, DPAPI-locked on disk.
        self.auth = lbppc_signin.Account(load=lambda: self.settings.get('lbppc_signin'), save=self.save_signin)
        # The launcher in the game's language (i18n.py): set before anything is drawn.
        i18n.set_language(self.game_language())
        self.process = None
        self.card = None  # the notice, wizard or update card on screen
        # The launcher brought to the front (a dialog closing, its taskbar button) while a card is open: the card
        # over it again, or the launcher would sit on top of the card that has the input and look frozen.
        for event in ('<Activate>', '<FocusIn>'):
            self.bind(event, lambda e: self.card and e.widget is self and self.after_idle(self.card.bring_to_front),
                      add='+')
        self.lines = queue.Queue()
        self.log_shown = False
        self.stopping = False  # Stop pressed, the game not gone yet
        style_widgets(self)
        self.scene = Scene(self, WIDTH, self.HEIGHT)
        self.scene.pack(fill='both', expand=True)
        self.scene.image('felt', theme.felt(WIDTH, self.HEIGHT), 0, 0)
        self.build()
        if CUSTOM_FRAME:
            # LBPPC as a whole is a beta ('0.1.6 beta'); a test build's version says so already ('0.1.6-beta1').
            TitleBar(self, self.scene, VERSION if 'beta' in VERSION else t('{version} beta', version=VERSION),
                     self.close)
        self.friends = FriendsPanel(self, self.SIDE_X, self.GAME_Y, self.SIDE_W, self.ONLINE_Y + 202 - self.GAME_Y)
        self.controls = ControlsPage(self, self.PANEL_X, self.GAME_Y, self.PANEL_W, self.ONLINE_Y + 202 - self.GAME_Y)
        self.debug = DebugPage(self, self.PANEL_X, self.GAME_Y, self.PANEL_W, self.ONLINE_Y + 202 - self.GAME_Y)
        self.extras = ExtrasPage(self, self.PANEL_X, self.GAME_Y, self.PANEL_W, self.ONLINE_Y + 202 - self.GAME_Y)
        # The pages: Game (the panels built above), Controls, Extras and Debug, switched by the tabs on the banner.
        tab_y = TITLE_HEIGHT + BANNER_HEIGHT - 16
        self.page_tabs = {'debug': Tab(self.scene, t('Debug'), lambda: self.show_page('debug'),
                                       self.PANEL_X + self.PANEL_W - 4, tab_y, 'e', size=14, tilt=-3)}
        self.page_tabs['extras'] = Tab(self.scene, t('Extras'), lambda: self.show_page('extras'),
                                       self.page_tabs['debug'].cx - self.page_tabs['debug'].width / 2 - 14,
                                       tab_y, 'e', size=14, tilt=2)
        self.page_tabs['controls'] = Tab(self.scene, t('Controls'), lambda: self.show_page('controls'),
                                         self.page_tabs['extras'].cx - self.page_tabs['extras'].width / 2 - 14,
                                         tab_y, 'e', size=14, tilt=3)
        self.page_tabs['game'] = Tab(self.scene, t('Game'), lambda: self.show_page('game'),
                                     self.page_tabs['controls'].cx - self.page_tabs['controls'].width / 2 - 14,
                                     tab_y, 'e', size=14, tilt=-3)
        self.show_page('game')
        self.refresh_game()
        self.protocol('WM_DELETE_WINDOW', self.close)
        self.after(100, self.pump)
        # Python's garbage collection runs on whichever thread happens to allocate. On a background thread (the
        # game's log reader, the friends list) it could free Tk images there, and Tcl's memory then gets
        # corrupted ("alloc: invalid block", the launcher closing). Collected here, on Tk's thread, instead.
        gc.disable()
        self.after(5000, self.collect_garbage)
        self.after(600, self.first_start)
        if direct:
            self.direct_started = None
            self.after(900, self.direct_play)
        self.after_update()
        self.after(800, self.offer_whats_new)
        # A newer LBPPC on GitHub (scripts/updater.py): asked in the background, offered once nothing else is open.
        self.update_found = None
        if FROZEN or os.environ.get('LBPPC_UPDATE_CHECK') == '1':
            threading.Thread(target=self.check_for_update, daemon=True).start()
            self.after(1500, self.offer_update)
            self.ask_password_reset()
        self.scrub = log_privacy.Scrubber(keys=log_privacy.trophy_keys(keys_file=KEYS_FILE))
        # 0.2.1: a newer shader list from the list server, in the background (packaged, or a test server named).
        self.sharing = shader_sharing.Background()
        if FROZEN or os.environ.get('LBPPC_SHADER_SERVER'):
            self.sharing.start(self.fetch_shader_list)
        self.log_cleaner = None
        if not self.settings.get('logs_scrubbed') and not log_privacy.raw_logs():
            # Logs from before 0.1.1 were written with names and IP addresses in them: cleaned once, in the background.
            self.log_cleaner = threading.Thread(target=scrub_old_logs, args=(dict(self.settings),), daemon=True)
            self.log_cleaner.start()

            def cleaned():  # on Tk's thread
                if self.log_cleaner.is_alive():
                    self.after(500, cleaned)
                else:
                    self.settings['logs_scrubbed'] = True
                    self.store()
            self.after(500, cleaned)

    def ask_password_reset(self):
        """Whether lbppc.com offers password changes, asked in the background: then the link by the password shows."""
        thread = threading.Thread(target=lbppc_signin.check_password_reset, daemon=True)
        thread.start()

        def answered():  # on Tk's thread
            if thread.is_alive():
                self.after(500, answered)
            else:
                self.scene.itemconfigure(self.change_password_link,
                                         text='' if self.auth.signed_in else self.change_password_label())
        self.after(500, answered)

    def fetch_shader_list(self, cancelled):
        """On a thread: the published shader list when newer (launcher/shader_sharing.py); a line for the log when one
        was installed, nothing when offline or nothing is new."""
        try:
            done = shader_sharing.fetch(USER, shader_sharing.game_build(ROOT, USER),
                                        shader_sharing.base_url(self.settings), cancelled=cancelled)
        except shader_sharing.Error:
            return None
        return f'Launcher: shader list {done}' if done.startswith('installed') else None

    def share_shader_list(self, cancelled):
        """On a thread, after a session with sharing on: the shaders this PC used, uploaded when new."""
        return shader_sharing.share(ROOT, USER, self.settings.get('game'), self.settings.get('update') or None,
                                    VERSION, shader_sharing.base_url(self.settings), cancelled)

    def check_for_update(self):
        """On a thread: the newest release, when newer (offline or GitHub refusing: nothing is said)."""
        try:
            self.update_found = updater.check(VERSION) or False
        except updater.UpdateError:
            self.update_found = False

    def offer_update(self):
        """The update card once the check has answered, no other card is open and the game isn't running."""
        cleaning = self.update_cleaner and self.update_cleaner.is_alive()  # it empties out/update/, the download's
        if self.direct:
            return  # started straight into the game: the update is offered the next time the launcher is opened
        if self.update_found is None or self.card or self.process or cleaning:
            self.after(1000, self.offer_update)
        elif self.update_found:
            UpdateNotice(self, self.update_found)

    def after_update(self):
        """An update just installed (or failed and put the old version back): said in the bar; its leftovers go."""
        self.update_cleaner = None
        if FROZEN:
            self.update_cleaner = threading.Thread(target=updater.clean_up, args=(DATA,), daemon=True)
            self.update_cleaner.start()
        if os.environ.pop('LBPPC_UPDATED', None):
            self.set_state(t('Updated to LBPPC {version}', version=VERSION), GOOD)
        kept = self.update_kept = os.environ.pop('LBPPC_UPDATE_KEPT', None)
        if kept:  # ticket #128: files of the player's found in a program folder the update replaced
            self.append([f'Launcher: files found in LBPPC\'s program folders that were not part of LBPPC were kept '
                         f'in {kept}'])
        failed = os.environ.pop('LBPPC_UPDATE_FAILED', None)
        if failed:
            self.set_state(t('The update failed; still on {version}', version=VERSION), ERROR)
            self.append([f'Launcher: the update failed: {failed}'])

    def offer_whats_new(self):
        """The "What's new" card once per version after an update (whats_new.py), when no other card is open and the
        game isn't running; never on a first install or for --play (shown the next time the launcher is opened)."""
        if self.direct:
            return
        if self.card or self.process:
            self.after(1000, self.offer_whats_new)
            return
        action = whats_new.decide(self.settings.get('whats_new_seen', ''), VERSION, self.had_settings)
        if action == 'nothing':
            return
        lines = whats_new.lines(whats_new.load(), VERSION)
        kept = whats_new.kept_folder(getattr(self, 'update_kept', None), DATA)
        # Remembered before it is shown: never twice, even if the launcher closes with the card open.
        self.settings['whats_new_seen'] = VERSION
        store_marker('whats_new_seen', VERSION)
        if action == 'show' and (lines or kept):
            WhatsNewNotice(self, lines, kept)

    def collect_garbage(self):
        gc.collect()
        self.after(5000, self.collect_garbage)

    def fit(self, text, width, font=HINT_FONT):
        """`text` cut with an ellipsis to `width` pixels (a hint that must stay on one line, in any language)."""
        measure = tkfont.Font(root=self, font=font).measure
        limit = ui_scale.s(width)
        if measure(text) <= limit:
            return text
        while text and measure(text + '\u2026') > limit:
            text = text[:-1]
        return text.rstrip() + '\u2026'

    def text(self, x, y, text='', font=HINT_FONT, fill=MUTED, anchor='nw', width=0):
        options = {'width': width} if width else {}
        return self.scene.create_text(x, y, text=text, font=font, fill=fill, anchor=anchor, **options)

    def label(self, key, x, y, text):
        self.scene.image(key, theme.text_image(text, 13, TEXT, 'Medium'), x, y)

    def build(self):
        scene, x, w = self.scene, self.PANEL_X, self.PANEL_W
        half = (w - 40) // 2 - 10
        right = x + 20 + half + 20

        before = set(scene.find_all())
        # Game folder
        y = self.GAME_Y
        scene.image('panel:game', theme.panel(w, 104, t('Game folder')), x, y)
        self.game = tk.StringVar(value=self.settings['game'])
        entry = field(self, self.game)
        entry.bind('<FocusOut>', lambda _e: self.refresh_game())
        entry.bind('<Return>', lambda _e: self.refresh_game())
        scene.widget(entry, x + 20, y + 46, w - 300, 30)
        browse = Tab(scene, t('Browse...'), self.browse, x + w - 20, y + 61, 'e', size=14, tilt=3)
        # The wizard: the game and its 1.28 update made into one folder (SetupWizard, scripts/game_setup.py).
        Tab(scene, t('Set up...'), self.open_setup, browse.cx - browse.width / 2 - 12, y + 61, 'e', size=14, tilt=-2,
            fill=theme.GREEN)
        self.status_tag_y = y + 84

        # Graphics: the choices in two columns
        y = self.GRAPHICS_Y
        scene.image('panel:graphics', theme.panel(w, 366, t('Settings')), x, y)
        self.choices = {}
        for index, (key, title, values, hint) in enumerate(OPTIONS):
            cx, cy = (x + 20, right)[index % 2], y + 44 + (index // 2) * 76
            self.label(f'label:{key}', cx, cy, t(title))
            if key == 'upscaling':  # 0.2.0: what this PC can run, named so (upscaling_choice.py)
                values = UC.choice_names(self.upscaler_availability())
            if key == 'language':
                values = languages_for(game_edition(self.settings.get('game')), self.settings[key])
            values = [(t(name), value) for name, value in values]  # shown in the launcher's language
            if key == 'frame_rate' and (limit := custom_limit(ini_values().get('frame_rate_limit'))):
                values.append((frame_rate_name(limit), FRAME_RATE_CUSTOM))
            names = [name for name, _value in values]
            setting = self.settings[key]
            current = next((name for name, value in values if value == setting), names[0])
            var = tk.StringVar(value=current)
            box = ttk.Combobox(self, textvariable=var, values=names, state='readonly', font=UI_FONT,
                               style='Night.TCombobox')
            box.bind('<<ComboboxSelected>>', lambda _e, k=key: (self.store(), self.selection_clear(),
                                                                k == 'language' and self.language_changed(),
                                                                self.setting_changed(k)))
            box_item = scene.widget(box, cx, cy + 22, half, 28)
            hint_item = self.text(cx + 2, cy + 54, self.fit(t(hint), half))
            self.choices[key] = (var, values)
            self.choice_boxes = getattr(self, 'choice_boxes', {})
            self.choice_boxes[key] = box  # reload_ini_choices changes the Frame rate list
            self.hint_items = getattr(self, 'hint_items', {})
            self.hint_items[key] = hint_item
            if key == 'upscaling':
                self.build_upscale_detail(cx, cy, half, box_item)
            self.frame_rate_half = half
        # Save file: the eighth cell (save_files.py). Its list ends with New save file... and Manage...
        index = len(OPTIONS)
        self.save_x, self.save_y = (x + 20, right)[index % 2], y + 44 + (index // 2) * 76
        self.label('label:save_file', self.save_x, self.save_y, t('Save file'))
        self.save_var = tk.StringVar()
        self.save_box = ttk.Combobox(self, textvariable=self.save_var, state='readonly', font=UI_FONT,
                                     style='Night.TCombobox')
        self.save_box.bind('<<ComboboxSelected>>', lambda _e: (self.save_file_chosen(), self.selection_clear()))
        # Rename or delete: a button beside the list (greyed while Main, which can't be changed, is chosen).
        self.save_edit = Tab(scene, t('Rename / delete'), self.edit_save_file, self.save_x + half, self.save_y + 36,
                             'e', size=13, tilt=2)
        box_w = int(half - self.save_edit.width - 12)
        scene.widget(self.save_box, self.save_x, self.save_y + 22, box_w, 28)
        self.text(self.save_x + 2, self.save_y + 54, self.fit(t('Separate progress. Settings and your account are '
                                                                  'shared.'), half))
        self.save_half = half
        self.fill_save_files()

        # Online: one account (name and password) on the LBPPC server's shadNet (sign-in, friends, multiplayer)
        # and Refresh (levels, profiles).
        y = self.ONLINE_Y
        scene.image('panel:online', theme.panel(w, 202, t('Online')), x, y)
        self.online = tk.BooleanVar(value=bool(self.settings['online']))
        box = scene.image('online:box', theme.checkbox(self.online.get()), x + 20, y + 44)
        scene.tag_bind(box, '<Button-1>', lambda _e: self.toggle_online())
        self.label('label:online', x + 50, y + 45, t('Play online on the LBPPC server'))
        # merge M-R11: Discord status, one choice: off, the launcher's ("Playing LittleBigPlanet 3"), or the game's own
        # with the place (lbppc.ini discord_in_game, the in-game menu's "Discord status from the game"). Never both.
        self.label('label:presence', right, y + 45, t('Discord status'))
        discord_names = [t(name) for name, _value in LO.DISCORD]
        self.discord_var = tk.StringVar(value=t(dict((v, n) for n, v in LO.DISCORD)[self.discord_choice()]))
        box = ttk.Combobox(self, textvariable=self.discord_var, values=discord_names, state='readonly', font=UI_FONT,
                           style='Night.TCombobox')
        box.bind('<<ComboboxSelected>>', lambda _e: (self.discord_changed(), self.selection_clear()))
        scene.widget(box, right + 130, y + 40, half - 130, 28)
        self.frame_rate_hint()
        self.label('label:name', x + 20, y + 76, t('Online name'))
        self.label('label:password', right, y + 76, t('Password'))
        self.online_name = tk.StringVar(value=self.settings['online_name'])
        self.password = tk.StringVar(value=self.settings['password'])
        self.account_entries = []
        for cx, var, hidden in ((x + 20, self.online_name, False), (right, self.password, True)):
            entry = field(self, var, hidden)
            entry.bind('<FocusOut>', lambda _e: (self.store(), self.friends.account_changed()))
            scene.widget(entry, cx, y + 98, half, 30)
            self.account_entries.append(entry)
        # Show the password (no confirm field: a typo at Create account is otherwise invisible, and the same
        # password signs in at lbppc.com).
        self.password_shown = False
        self.show_password_link = self.text(right + half, y + 78, t('Show'), ('Segoe UI Semibold', 10),
                                            theme.hex_colour((200, 225, 150)), 'ne')
        scene.tag_bind(self.show_password_link, '<Button-1>', lambda _e: self.toggle_password_shown())
        scene.tag_bind(self.show_password_link, '<Enter>', lambda _e: scene.configure(cursor='hand2'))
        scene.tag_bind(self.show_password_link, '<Leave>', lambda _e: scene.configure(cursor=''))
        # Change it (or, from the card, reset it by email on lbppc.com): PasswordCard. Hidden while lbppc.com's
        # server side is off (lbppc_signin.check_password_reset, asked once at the start).
        self.change_password_link = self.text(right + half - 56, y + 78, self.change_password_label(),
                                              ('Segoe UI Semibold', 10), theme.hex_colour((200, 225, 150)), 'ne')
        scene.tag_bind(self.change_password_link, '<Button-1>', lambda _e: self.change_password())
        scene.tag_bind(self.change_password_link, '<Enter>', lambda _e: scene.configure(cursor='hand2'))
        scene.tag_bind(self.change_password_link, '<Leave>', lambda _e: scene.configure(cursor=''))
        self.text(x + 22, y + 134, t('3 to 16 letters, digits, - or _, and a password of 8 or more characters. '
                                     'Only your friends can join your game.'))
        self.account_button = Tab(scene, t('Create account'), self.create_account, x + 20, y + 174, size=15, tilt=-3)
        # Or sign in through lbppc.com in the browser (password, Discord, two-factor): lbppc_signin.py.
        self.signin_button = Tab(scene, t('Sign in with lbppc.com'), self.sign_in_browser,
                                 self.account_button.right + 16, y + 174, size=15, tilt=2)
        self.account_status = self.text(self.signin_button.right + 18, y + 174, t('New here? Choose a name and '
                                        'password, then Create account.'), anchor='w', width=430)
        self.signout_link = self.text(x + w - 24, y + 134, '', ('Segoe UI Semibold', 10),
                                      theme.hex_colour((200, 225, 150)), 'e')
        scene.tag_bind(self.signout_link, '<Button-1>', lambda _e: self.sign_out_browser())
        scene.tag_bind(self.signout_link, '<Enter>', lambda _e: scene.configure(cursor='hand2'))
        scene.tag_bind(self.signout_link, '<Leave>', lambda _e: scene.configure(cursor=''))
        self.show_signin()

        self.game_items = [item for item in scene.find_all() if item not in before]

        # The bar: Play (the lime tab, as LBP3's selected item), Stop, the state, the links
        y = self.BAR_Y
        self.play_button = Tab(scene, t('Play'), self.play, x + 6, y + 30, size=30, pad=(30, 16), tilt=-4,
                               weight='Bold')
        self.stop_button = Tab(scene, t('Stop'), self.stop, self.play_button.right + 24, y + 30, size=17, pad=(15, 10),
                               tilt=3)
        self.stop_button.set_enabled(False)
        dot = self.stop_button.right + 26
        self.state_dot = scene.create_oval(dot, y + 24, dot + 12, y + 36, fill=MUTED, outline='')
        self.state_label = self.text(dot + 20, y + 30, t('Ready'), ('Segoe UI Semibold', 11), TEXT, 'w', width=200)
        lx = WIDTH - 28
        # merge M-R11 (design review): four links; the log file opens from the log window, Import a PS4 save and the
        # saves folder from the Save file list.
        for text, action in reversed(((N_('Shortcut'), self.make_shortcut), (N_('Show log'), self.toggle_log),
                                      (N_('Make a report'), self.report),
                                      ('Discord', lambda: webbrowser.open(DISCORD)))):
            colour = '#8c9eff' if text == 'Discord' else theme.hex_colour((200, 225, 150))  # Discord's blurple, lighter
            item = self.text(lx, y + 28, t(text), ('Segoe UI Semibold', 10), colour, 'e')
            scene.tag_bind(item, '<Button-1>', lambda _e, act=action: act())
            scene.tag_bind(item, '<Enter>', lambda _e: scene.configure(cursor='hand2'))
            scene.tag_bind(item, '<Leave>', lambda _e: scene.configure(cursor=''))
            if text == 'Show log':
                self.log_link = item
            box = scene.bbox(item)
            lx = box[0] - 18
        self.text(WIDTH // 2, self.HEIGHT - 16, t('Play your own copy. LBPPC includes no game files. '
                                                  'Help, news and co-op partners on the Discord.'),
                  ('Segoe UI', 8), '#6c7690', 'center')

        # The game's output, in a window of its own (Show log, LogWindow).
        self.log_window = LogWindow(self, self.toggle_log)
        self.log_top, self.log = self.log_window.top, self.log_window.text
        self.log.tag_configure('warn', foreground=WARN)
        self.log.tag_configure('bad', foreground=ERROR)
        self.log_placed = False

    def show_page(self, page):
        self.page = page
        tag = self.scene.images.get('game:tag')  # drawn later than the panels (refresh_game)
        for item in self.game_items + ([tag[0]] if tag else []):
            self.scene.itemconfigure(item, state='normal' if page == 'game' else 'hidden')
        for item in self.controls.items:
            self.scene.itemconfigure(item, state='normal' if page == 'controls' else 'hidden')
        for item in self.debug.items:
            self.scene.itemconfigure(item, state='normal' if page == 'debug' else 'hidden')
        self.extras.show(page == 'extras')
        for name, tab in self.page_tabs.items():
            tab.select(name == page)
            self.scene.tag_raise(tab.item)

    def draw_banner(self):
        game = self.settings['game']
        art = Path(game) / 'sce_sys' / 'pic1.png' if game else None
        self.scene.image('banner', theme.banner(WIDTH, BANNER_HEIGHT, art), 0, TITLE_HEIGHT)
        # The game's own name (its param.sfo) as the banner's title; LBPPC is the title bar's.
        sfo = read_sfo(Path(game) / 'sce_sys' / 'param.sfo') if game else {}
        # The trademark sign is left out (it joins "LittleBigPlanet" and "3" in the game's own title).
        name = ' '.join(re.sub('[\u2122\u00ae]', ' ', sfo.get('TITLE', '')).split()) or t('Choose your game')
        title = theme.text_image(name, 32, theme.hex_colour(theme.ORANGE), 'Bold', outline=theme.CREAM)
        title = title.rotate(2, resample=Image.BICUBIC, expand=True)
        self.scene.image('banner:title', theme.shadowed(title, 5, (0, 3))[0], 14, TITLE_HEIGHT + BANNER_HEIGHT - 90)
        self.scene.tag_raise('banner:title')
        # The logo: whole, on the banner's right end over the friends list, away from the title bar's small one and
        # from Play. On Linux (no title bar of ours) it is the window's only logo.
        logo = theme.exact_logo(self.BANNER_LOGO, theme.shadowed_logo)
        if logo is not None:
            item = self.scene.image('banner:logo', logo, self.SIDE_X + (self.SIDE_W - logo.width) // 2,
                                    TITLE_HEIGHT + (BANNER_HEIGHT - logo.height) // 2)
            self.scene.tag_raise(item)
        for tab in getattr(self, 'page_tabs', {}).values():  # the page tabs sit on the banner
            self.scene.tag_raise(tab.item)

    NEW_SAVE = N_('New save file...')
    RESTORE_SAVE = N_('Restore a backup...')
    IMPORT_LBP3 = N_('Import from LittleBigPlanet 3 PC...')
    # merge M-R11 (design review): once links in the bottom bar.
    IMPORT_PS4 = N_('Import a PS4 save...')
    OPEN_SAVES = N_('Open saves folder...')

    def save_actions(self):
        return [t(self.NEW_SAVE), t(self.RESTORE_SAVE), t(self.IMPORT_PS4), t(self.IMPORT_LBP3), t(self.OPEN_SAVES)]

    def fill_save_files(self):
        current = self.settings.get('save_file') or save_files.MAIN
        names = save_files.names(USER)
        if current not in names:
            current = self.settings['save_file'] = save_files.MAIN
        shown = [t('Main') if n == save_files.MAIN else n for n in names]
        self.save_box.configure(values=shown + self.save_actions())
        self.save_names = dict(zip(shown, names))
        self.save_var.set(t('Main') if current == save_files.MAIN else current)
        if hasattr(self, 'save_edit'):
            self.save_edit.set_enabled(current != save_files.MAIN)

    def save_file_chosen(self):
        """A save file chosen, or New save file... from the same list (SaveFileCard)."""
        choice = self.save_var.get()
        if choice == t(self.OPEN_SAVES):
            self.fill_save_files()
            open_path(USER)
            return
        if self.process and (choice in self.save_actions() or
                             self.save_names.get(choice) != self.settings.get('save_file')):
            self.set_state(t('Close the game before changing save files'), WARN)
            self.fill_save_files()
            return
        if choice == t(self.IMPORT_PS4):
            self.fill_save_files()
            self.import_save()
            return
        if choice == t(self.IMPORT_LBP3):
            # LittleBigPlanet 3 PC's saves, lbp3.ini and trophy unlocks (scripts/lbp3_import.py), after a backup of ours.
            self.fill_save_files()
            folder = filedialog.askdirectory(parent=self, title=t('Choose the LittleBigPlanet 3 PC folder'))
            if not folder:
                return
            name = self.settings.get('save_file') or save_files.MAIN
            try:
                done = lbp3_import.import_install(folder, DATA, USER, save_dir=save_files.folder(USER, name))
            except OSError as error:
                self.set_state(t('Import failed: {error}', error=error), ERROR)
                return
            if done:
                self.set_state(t('Imported from LittleBigPlanet 3 PC: {what}', what='; '.join(done)), GOOD)
            else:
                self.set_state(t('No LittleBigPlanet 3 PC saves or settings in that folder'), WARN)
            return
        if choice == t(self.RESTORE_SAVE):
            # Backups of the chosen save file (scripts/save_backup.py), made before every start.
            self.fill_save_files()
            if not getattr(self, 'card', None):
                SaveBackupCard(self, self.settings.get('save_file') or save_files.MAIN,
                               lambda text: self.set_state(text, GOOD))
            return
        if choice == t(self.NEW_SAVE):
            self.fill_save_files()  # the list shows the current one until the card makes another
            if not getattr(self, 'card', None):
                SaveFileCard(self, None, self.save_file_done)
            return
        self.settings['save_file'] = self.save_names.get(choice, save_files.MAIN)
        save_settings(self.settings)
        self.fill_save_files()

    def save_file_done(self, name):
        self.settings['save_file'] = name
        save_settings(self.settings)
        self.fill_save_files()
        self.set_state(t('Save file: {name}', name=t('Main') if name == save_files.MAIN else name), GOOD)

    def edit_save_file(self):
        """Rename / delete, beside the list: the chosen save file (not Main)."""
        current = self.settings.get('save_file') or save_files.MAIN
        if self.process:
            self.set_state(t('Close the game before changing save files'), WARN)
        elif current != save_files.MAIN and not getattr(self, 'card', None):
            SaveFileCard(self, current, self.save_file_done)

    def import_save(self):
        """A decrypted PS4 save into LBPPC (scripts/save_import.py); LBPPC's own save of that kind backed up first."""
        if self.process:
            self.set_state(t('Close the game before importing a save'), WARN)
            return
        folder = filedialog.askdirectory(title=t('Your decrypted LittleBigPlanet 3 save (or a folder of them)'),
                                         parent=self)
        if not folder:
            return
        try:
            saves = save_import.find_saves(folder)
        except save_import.ImportError_ as error:
            messagebox.showerror(t('Import save'), str(error), parent=self)
            return
        what = save_import.describe(saves)
        if not messagebox.askyesno(t('Import save'), t('Import {what} from this folder?\n\nYour current LBPPC save of '
                                                       'the same kind is kept first, in user\\save_backups.',
                                                       what=what), parent=self):
            return
        try:
            game_root = game_setup.Folder(self.settings['game']).root if self.settings.get('game') else None
            chosen = self.settings.get('save_file') or save_files.MAIN
            backup = save_import.import_saves(saves, USER, save_import.game_title(game_root, self.settings.get('update') or None),
                                              None if chosen == save_files.MAIN else save_files.folder(USER, chosen))
        except OSError as error:
            self.set_state(t('The save could not be imported: {error}', error=error), ERROR)
            return
        self.set_state(t('Save imported: {what}', what=what) + (t(' (the old one is in {folder})', folder=backup.name)
                                                                 if backup else ''), GOOD)

    def game_language(self):
        """The PS4 language number the game gets (and the launcher's language follows): the setting, or Windows'."""
        language = self.settings.get('language', 'auto')
        edition = game_edition(self.settings.get('game'))
        # Not offered: Arabic (21), in 0.1.1 only; Korean or Chinese after the game folder became another edition's.
        if language not in {code for _name, code in languages_for(edition, language)}:
            language = self.settings['language'] = 'auto'
        number = language if language != 'auto' else \
            (asian_windows_language() if edition == game_files.ASIA else None) or windows_language()
        _GAME_LANGUAGE['number'] = number  # the file check's words about missing voices (with_language)
        return number

    def language_changed(self):
        """The launcher draws its text once: a new language takes a restart, done here unless the game is running."""
        if i18n.LOCALES.get(self.game_language(), 'en') == i18n.locale:
            return  # the same launcher language (English US to UK)
        if self.process:
            self.set_state(t('The launcher changes language the next time it starts.'), MUTED)
            return
        try:
            subprocess.Popen(launcher_command(), cwd=ROOT, close_fds=True, env=host_environment())
        except OSError:
            self.set_state(t('The launcher changes language the next time it starts.'), MUTED)
            return
        self.after(200, self.close)

    def discord_choice(self):
        """'game' (lbppc.ini discord_in_game=1), 'launcher' (launcher.json discord_presence) or 'off'."""
        if ini_values().get('discord_in_game') == '1':
            return 'game'
        return 'launcher' if self.settings.get('discord_presence', True) else 'off'

    def discord_changed(self):
        choice = next(value for name, value in LO.DISCORD if t(name) == self.discord_var.get())
        self.settings['discord_presence'] = choice == 'launcher'
        try:
            ini_set('discord_in_game', '1' if choice == 'game' else '0')
        except OSError as error:
            self.set_state(t('lbppc.ini could not be saved: {error}', error=error), ERROR)
        self.store()
        if self.process and choice != 'launcher':
            self.stop_presence()
        if choice == 'game':
            self.set_state(t('Discord will show where you are in the game on your profile.'), MUTED)
        elif self.process:
            self.set_state(t('Used the next time the game starts.'), MUTED)

    def reload_ini_choices(self):
        """Frame rate and Frame generation as lbppc.ini has them now (design C1): the in-game menu changes the same
        lines while the game runs; the launcher's lists follow it, so its next save keeps the game's choice."""
        read_ini_choices(self.settings)
        if not hasattr(self, 'choices'):
            return
        for key in ('frame_gen', 'frame_rate'):
            if key not in self.choices:
                continue
            var, values = self.choices[key]
            if key == 'frame_rate':
                values[:] = [(name, value) for name, value in values if value != FRAME_RATE_CUSTOM]
                limit = custom_limit(ini_values().get('frame_rate_limit'))
                if limit:
                    values.append((frame_rate_name(limit), FRAME_RATE_CUSTOM))
                if key in getattr(self, 'choice_boxes', {}):
                    self.choice_boxes[key].configure(values=[name for name, _value in values])
            var.set(next((name for name, value in values if value == self.settings[key]), values[0][0]))
        if hasattr(self, 'upscale_detail'):  # 0.2.0: the menu's choice, and what the game found this PC runs
            var, values = self.choices['upscaling']
            values[:] = [(t(name), value) for name, value in UC.choice_names(self.upscaler_availability())]
            self.choice_boxes['upscaling'].configure(values=[name for name, _value in values])
            var.set(next((name for name, value in values if value == self.settings['upscaling']), values[0][0]))
            self.refresh_upscale_cell()
        self.frame_rate_hint()
        for page in (getattr(self, 'extras', None), getattr(self, 'controls', None)):
            if page is not None:
                page.ini.reload()
        if hasattr(self, 'controls'):
            self.controls.coop_hint()  # the game's menu may have turned Local co-op on or off
        if hasattr(self, 'extras'):
            self.extras.refresh()

    def chosen(self, key):
        var, values = self.choices[key]
        return next((value for name, value in values if name == var.get()), values[0][1])

    # 0.2.0 (M-R13): the Upscaler cell. The Upscaler list takes the whole cell when Off; beside it Quality (FSR 3.1,
    # FSR 4, DLSS) or FSR 1's Sharpening. Entries this PC can't run are named so, with the reason in the hint.
    def upscaler_availability(self):
        """choice -> the reason it can't run here (upscalers.ini from the game's last start; the DLSS files)."""
        return UC.availability(DATA, all((BIN / name).is_file() for name in self.dlss_files()))

    def build_upscale_detail(self, cx, cy, half, box_item):
        self.upscale_box_item, self.upscale_cell = box_item, (cx, cy, half)
        self.upscale_detail_var = tk.StringVar()
        self.upscale_detail = ttk.Combobox(self, textvariable=self.upscale_detail_var, state='readonly', font=UI_FONT,
                                           style='Night.TCombobox')
        self.upscale_detail.bind('<<ComboboxSelected>>', lambda _e: (self.store(), self.selection_clear(),
                                                                     self.setting_changed('upscale_detail')))
        split = half * 11 // 20
        self.upscale_detail_item = self.scene.widget(self.upscale_detail, cx + split + 8, cy + 22, half - split - 8, 28)
        self.upscale_detail_kind = None
        self.upscale_detail_choices = (self.upscale_detail_var, [])
        self.refresh_upscale_cell()

    def refresh_upscale_cell(self):
        """The second list, the Upscaler's width and the hint for the current choice."""
        _cx, _cy, half = self.upscale_cell
        choice = self.settings['upscaling']
        kind = UC.detail(choice)
        values = [(t(name), value) for name, value in
                  (UC.QUALITIES if kind == 'quality' else SHARPENING if kind == 'sharpening' else [])]
        current = self.settings['upscaling_quality'] if kind == 'quality' else self.settings['sharpening']
        self.upscale_detail.configure(values=[name for name, _value in values])
        self.upscale_detail_var.set(next((name for name, value in values if value == current),
                                         values[0][0] if values else ''))
        self.upscale_detail_choices = (self.upscale_detail_var, values)
        self.upscale_detail_kind = kind
        self.scene.itemconfigure(self.upscale_box_item, width=half * 11 // 20 if kind else half)
        self.scene.itemconfigure(self.upscale_detail_item, state='normal' if kind else 'hidden')
        resolution = self.chosen('resolution') if 'resolution' in self.choices else self.settings['resolution']
        text, fields, warn = UC.hint(choice, self.settings['upscaling_quality'], resolution,
                                     self.upscaler_availability())
        self.scene.itemconfigure(self.hint_items['upscaling'], text=self.fit(t(text, **fields), half),
                                 fill=WARN if warn else MUTED)

    def upscaling_changed(self, key):
        """The Upscaler or its Quality chosen here: into lbppc.ini (the game and the in-game menu read it there)."""
        try:
            if key == 'upscaling' or UC.detail(self.settings['upscaling']) == 'quality':
                ini_set('upscaling', self.settings['upscaling'])
                if UC.detail(self.settings['upscaling']) == 'quality':
                    ini_set('upscaling_quality', self.settings['upscaling_quality'])
        except OSError as error:
            self.set_state(t('lbppc.ini could not be saved: {error}', error=error), ERROR)
        self.refresh_upscale_cell()

    def setting_changed(self, key):
        """A Settings list changed (merge M-R11): its hints, and the state line while the game runs."""
        self.frame_rate_hint()
        if key in ('upscaling', 'upscale_detail'):
            self.upscaling_changed(key)
        elif key == 'resolution' and hasattr(self, 'upscale_detail'):
            self.refresh_upscale_cell()
        if key == 'frame_gen' and hasattr(self, 'extras'):
            self.extras.refresh()
        if self.process and key != 'language':
            self.set_state(t('Used the next time the game starts.'), MUTED)

    def frame_rate_hint(self):
        """The Frame rate and Frame generation cells' hints, which follow both choices and Online (merge M-R11)."""
        if not getattr(self, 'hint_items', None) or 'frame_gen' not in self.choices:
            return
        half = self.frame_rate_half
        rate, gen = self.chosen('frame_rate'), self.chosen('frame_gen')
        # Online games run at the chosen rate too since 0.2.0; LBPPC_60FPS_ONLINE=0 (beta.env) keeps them at 30.
        online = hasattr(self, 'online') and self.online.get() and \
            (os.environ.get('LBPPC_60FPS_ONLINE') or beta_env().get('LBPPC_60FPS_ONLINE')) == '0'
        if rate == '30':
            text, colour = t('Above 30 the game draws extra frames itself.'), MUTED
        elif online:
            text, colour = t('Online is ticked: this game runs at 30.'), WARN
        else:
            text, colour = t('The game draws the extra frames itself, online too.'), MUTED
        self.scene.itemconfigure(self.hint_items['frame_rate'], text=self.fit(text, half), fill=colour)
        dlss_missing = gen == 'dlss' and not all((BIN / name).is_file() for name in self.dlss_files())
        if dlss_missing:
            text, colour = t('DLSS is not installed here: FSR 3.1 is used.'), WARN
        elif gen == 'off':
            text, colour = t('Adds generated frames between the game\'s.'), MUTED
        elif rate == '0' and not online:
            text, colour = t('Adds frames between the game\'s own.'), MUTED
        else:
            base = 30 if online or rate == FRAME_RATE_CUSTOM else int(rate)
            if rate == FRAME_RATE_CUSTOM and not online:
                limit = custom_limit(ini_values().get('frame_rate_limit', '')) or '30'
                base = int(limit) if not limit.startswith('-') else 0
            text = t('Adds frames between the game\'s {rate}: {double} fps or more.', rate=base, double=2 * base) \
                if base > 0 else t('Adds frames between the game\'s own.')
            colour = MUTED
        self.scene.itemconfigure(self.hint_items['frame_gen'], text=self.fit(text, half), fill=colour)

    @staticmethod
    def dlss_files():
        # The bridge's name before 0.1.1 (bbport_dlss.dll) is still loaded.
        return [name if name != 'lbppc_dlss.dll' or (BIN / name).is_file() else 'bbport_dlss.dll'
                for name in DLSS_FILES]

    def start_presence(self):
        """On a thread: the game shown on the player's Discord profile (nothing when Discord isn't running)."""
        app_id = self.settings.get('discord_app_id') or DISCORD_APP_ID
        if not (app_id and self.settings.get('discord_presence', True)):
            return
        # The game's own status (src/runtime_discord.c, from LittleBigPlanet 3 PC: where the player is) replaces this
        # one when it is switched on for a test; two would fight over the profile.
        # The in-game menu's Discord row (lbppc.ini discord_in_game, merge M-R8) does the same.
        # beta.env's switches reach run.py, not this process (merge M-R11): read here too.
        if os.environ.get('LBPPC_DISCORD_IN_GAME') == '1' or ini_values().get('discord_in_game') == '1' or \
                beta_env().get('LBPPC_DISCORD_IN_GAME') == '1':
            return
        presence = discord_presence.Presence(app_id)

        def work():
            if presence.connect():
                online = bool(self.settings.get('online'))
                presence.set('LittleBigPlanet 3', t('Online on LBPPC') if online else t('Playing offline'),
                             button=(t('Get LBPPC'), 'https://lbppc.com'))
                self.presence = presence
        threading.Thread(target=work, daemon=True).start()

    def stop_presence(self):
        presence, self.presence = getattr(self, 'presence', None), None
        if presence:
            threading.Thread(target=lambda: (presence.clear(), presence.close()), daemon=True).start()

    def toggle_online(self):
        self.online.set(not self.online.get())
        self.scene.image('online:box', theme.checkbox(self.online.get()), self.PANEL_X + 20, self.ONLINE_Y + 44)
        self.store()
        self.frame_rate_hint()
        if hasattr(self, 'controls'):
            self.controls.refresh()

    def set_account_status(self, text, colour):
        self.scene.itemconfigure(self.account_status, text=text, fill=colour)

    def browse(self):
        folder = filedialog.askdirectory(title=t('Game folder (holding eboot.bin)'), initialdir=self.game.get() or None)
        if folder:
            # The folder holding eboot.bin, when a folder above it was chosen (an extraction's Image0 and the like).
            root = game_setup.find_root(folder)
            self.settings['update'] = ''  # another game: its update is looked for beside it
            self.game.set(str(root) if root and root.parent != root else folder)
            if self.refresh_game() == 'setup':
                self.open_setup()

    def open_setup(self):
        if self.process:
            self.set_state(t('Stop the game before setting up its files'), WARN)
            return
        self.store()
        SetupWizard(self)

    def direct_play(self):
        """--play: Play pressed for the player once the launcher has started. Anything that needs them (the first-run
        notice or setup, a game folder that isn't ready, online sign-in refused) shows the launcher instead."""
        if not self.direct or not self.winfo_exists():
            return
        if self.card:
            self.reveal()  # the beta notice or the setup wizard
            return
        if self.process:
            return
        if self.direct_started is None:
            state = self.refresh_game()
            if state not in ('ready', 'warn'):
                self.reveal()
                return
            self.direct_started = time.monotonic()
            self.play()
        elif self.friends.busy and time.monotonic() - self.direct_started < 20:
            pass  # play() waits for the friends list to sign out, then starts the game itself
        else:
            self.reveal()  # play() said why in the status bar (online sign-in, for example)
            return
        if not self.process:
            self.after(300, self.direct_play)

    def reveal(self):
        """The launcher on screen after all (--play)."""
        if self.direct:
            self.direct = False
            self.deiconify()
            self.lift()
            activate(self)
            self.after(1500, self.offer_update)

    def make_shortcut(self):
        """A desktop shortcut that starts the game straight away (LBPPC.exe --play), skipping the launcher."""
        if os.name != 'nt':
            self.make_linux_shortcut()
            return
        if FROZEN:
            target, arguments = Path(sys.executable), '--play'
        else:
            exe = Path(sys.executable)
            target = exe.with_name('pythonw.exe') if exe.with_name('pythonw.exe').is_file() else exe
            arguments = f'"{Path(__file__).resolve()}" --play'
        icon = theme.ASSETS / 'lbppc.ico'
        script = ('$s=(New-Object -ComObject WScript.Shell).CreateShortcut($env:LBPPC_LNK);'
                  '$s.TargetPath=$env:LBPPC_TARGET;$s.Arguments=$env:LBPPC_ARGS;$s.WorkingDirectory=$env:LBPPC_DIR;'
                  'if($env:LBPPC_ICON){$s.IconLocation=$env:LBPPC_ICON};$s.Description=\"LBPPC\";$s.Save()')
        try:
            desktop = subprocess.run(['powershell', '-NoProfile', '-Command', '[Environment]::GetFolderPath("Desktop")'],
                                     capture_output=True, text=True, timeout=20,
                                     creationflags=subprocess.CREATE_NO_WINDOW).stdout.strip()
            link = Path(desktop) / 'LBPPC (direct).lnk'
            env = dict(os.environ, LBPPC_LNK=str(link), LBPPC_TARGET=str(target), LBPPC_ARGS=arguments,
                       LBPPC_DIR=str(ROOT), LBPPC_ICON=str(icon) if icon.is_file() else '')
            done = subprocess.run(['powershell', '-NoProfile', '-Command', script], env=env, capture_output=True,
                                  text=True, timeout=20, creationflags=subprocess.CREATE_NO_WINDOW)
            if done.returncode != 0 or not link.is_file():
                raise OSError(done.stderr.strip() or 'PowerShell could not save it')
        except (OSError, subprocess.SubprocessError) as error:
            self.set_state(t('The shortcut could not be made: {error}', error=error), ERROR)
            return
        self.set_state(t('Desktop shortcut made: it starts the game without the launcher'), GOOD)

    def make_linux_shortcut(self):
        """Linux: an "LBPPC (direct)" entry in the applications menu, and on the desktop when there is one, that runs
        the AppImage with --play. (Steam: add the AppImage as a non-Steam game with --play as its launch option.)"""
        if APPIMAGE:
            command = [str(APPIMAGE), '--play']
        else:
            command = [sys.executable, '--play'] if FROZEN else [sys.executable, str(Path(__file__).resolve()), '--play']

        def quoted(word):  # the desktop entry spec's quoting
            return '"' + re.sub(r'(["`$\\])', r'\\\1', word) + '"'
        icon = theme.ASSETS / 'logo-256.png'
        entry =('[Desktop Entry]\nType=Application\nName=LBPPC (direct)\n'
                 'Comment=LittleBigPlanet 3 on PC, straight into the game\n'
                 f'Exec={" ".join(quoted(word) for word in command)}\n'
                 'Icon=lbppc\nTerminal=false\nCategories=Game;\n')
        try:
            data_home = Path(os.environ.get('XDG_DATA_HOME') or Path.home() / '.local' / 'share')
            if icon.is_file():  # the menu's icon (the AppImage's own is inside its mount, gone when it closes)
                icons = data_home / 'icons' / 'hicolor' / '256x256' / 'apps'
                icons.mkdir(parents=True, exist_ok=True)
                icons.joinpath('lbppc.png').write_bytes(icon.read_bytes())
            places = [data_home / 'applications']
            desktop = subprocess.run(['xdg-user-dir', 'DESKTOP'], capture_output=True, text=True, timeout=10,
                                     env=host_environment()).stdout.strip() if shutil_which('xdg-user-dir') else ''
            desktop = Path(desktop) if desktop else Path.home() / 'Desktop'
            if desktop.is_dir() and desktop != Path.home():
                places.append(desktop)
            for place in places:
                place.mkdir(parents=True, exist_ok=True)
                link = place / 'lbppc-direct.desktop'
                link.write_text(entry, encoding='utf-8')
                link.chmod(0o755)  # desktops only start entries marked executable
        except (OSError, subprocess.SubprocessError) as error:
            self.set_state(t('The shortcut could not be made: {error}', error=error), ERROR)
            return
        self.set_state(t('Desktop shortcut made: it starts the game without the launcher'), GOOD)

    def first_start(self):
        """The beta notice until it's turned off, then the setup wizard while there's no game ready to play."""
        def offer_setup():
            if self.winfo_exists() and check_game(self.game.get().strip(),
                                                  self.settings.get('update'))[0] in ('setup', 'missing'):
                SetupWizard(self)
        if not self.settings.get('beta_notice_seen') and not self.direct:  # --play: straight to the game
            BetaNotice(self, on_closed=offer_setup)
        else:
            offer_setup()

    def refresh_game(self):
        state, text = check_game(self.game.get().strip(), self.settings.get('update'))
        ok = state in ('ready', 'warn')
        image, margin = theme.tag(text, (70, 140, 40) if state == 'ready' else (190, 110, 20) if state in ('setup', 'warn') else (190, 60, 50))
        item = self.scene.image('game:tag', image, self.PANEL_X + 16 - margin, self.status_tag_y - margin)
        self.scene.itemconfigure(item, state='normal' if getattr(self, 'page', 'game') == 'game' else 'hidden')
        self.play_button.set_enabled(ok and not self.process)
        changed = self.settings['game'] != self.game.get().strip()
        if changed:
            self.refresh_languages()
        self.store()
        if changed or 'banner' not in self.scene.images:
            self.draw_banner()
        return state

    def refresh_languages(self):
        """The Language list for the game just chosen: the Asian edition has more."""
        if 'language' not in getattr(self, 'choices', {}):
            return
        var, values = self.choices['language']
        values[:] = [(t(name), value) for name, value in
                     languages_for(game_edition(self.game.get().strip()), self.settings['language'])]
        self.choice_boxes['language'].configure(values=[name for name, _value in values])
        if var.get() not in [name for name, _value in values]:
            var.set(values[0][0])

    def store(self):
        self.settings['game'] = self.game.get().strip()
        for key, (var, values) in self.choices.items() if hasattr(self, 'choices') else ():
            value = next(value for name, value in values if name == var.get())
            self.settings[key] = value
        if hasattr(self, 'upscale_detail'):  # 0.2.0: Quality or FSR 1's Sharpening, beside the Upscaler
            var, values = self.upscale_detail_choices
            value = next((value for name, value in values if name == var.get()), None)
            kind = self.upscale_detail_kind  # the list it holds now (the Upscaler may have just changed)
            if value is not None and kind == 'quality':
                self.settings['upscaling_quality'] = value
            elif value is not None and kind == 'sharpening':
                self.settings['sharpening'] = value
        if hasattr(self, 'password'):
            self.settings['online'] = bool(self.online.get())
            self.settings['online_name'] = self.online_name.get().strip()
            self.settings['password'] = self.password.get()
        save_settings(self.settings)

    def set_state(self, text, colour):
        self.scene.itemconfigure(self.state_label, text=text)
        self.scene.itemconfigure(self.state_dot, fill=colour)

    def report(self):
        try:
            path = make_report(self.friends.friends)
        except OSError as error:
            self.set_state(t('The report could not be made: {error}', error=error), ERROR)
            return
        self.set_state(t('Report saved: {file}', file=path.name), GOOD)
        open_path(path.parent)

    def toggle_password_shown(self):
        self.password_shown = not self.password_shown
        self.account_entries[1].configure(show='' if self.password_shown else '*')
        self.scene.itemconfigure(self.show_password_link, text=t('Hide') if self.password_shown else t('Show'))

    def create_account(self):
        """Both accounts with the name and password above, off the window's thread (the servers may be slow)."""
        self.store()
        values = self.settings
        try:
            online_accounts.check_name_and_password(values['online_name'], values['password'])
            servers = online_accounts.server_endpoints(values['server'])
        except online_accounts.AccountError as error:
            self.set_account_status(str(error), ERROR)
            return
        self.account_button.set_enabled(False)
        self.set_account_status(t('Creating the account...'), MUTED)
        result = {}

        def work():
            try:
                online_accounts.create_account(servers['shadnet'], servers['refresh'], values['online_name'],
                                               values['password'])
                result['ok'] = t('Account {name} created: press Play.', name=values['online_name'])
            except online_accounts.AccountError as error:
                result['error'] = str(error)

        def finished():
            if thread.is_alive():
                self.after(200, finished)
                return
            self.account_button.set_enabled(True)
            ok = 'ok' in result
            self.set_account_status(result.get('ok') or result.get('error'), GOOD if ok else ERROR)
            if ok and not self.online.get():
                self.toggle_online()
            if ok:
                self.friends.account_changed(force=True)

        thread = threading.Thread(target=work, daemon=True)
        thread.start()
        self.after(200, finished)

    def change_password(self):
        """The Change password card for the name and password above (they prove the account is yours)."""
        if not lbppc_signin.password_reset_enabled() or self.auth.signed_in or getattr(self, 'card', None):
            return
        self.store()
        name = self.settings['online_name']
        if not name:
            self.set_account_status(t('Type your online name first.'), ERROR)
            return

        def done(new_password):
            self.password.set(new_password)
            self.store()
            self.set_account_status(t('Password changed. Use the new one in the launcher, the game and on lbppc.com.'),
                                    GOOD)
            self.friends.account_changed(force=True)

        PasswordCard(self, name, self.settings['password'], done)

    @staticmethod
    def change_password_label():
        """'Change password', or nothing while the feature is off (see lbppc_signin.password_reset_enabled)."""
        return t('Change password') if lbppc_signin.password_reset_enabled() else ''

    def save_signin(self, value):
        self.settings['lbppc_signin'] = value
        save_settings(self.settings)

    def show_signin(self):
        """The Online panel as the sign-in stands: signed in through lbppc.com, the name is that account's and the
        name and password fields aren't used."""
        signed_in = self.auth.signed_in
        for entry in self.account_entries:
            entry.configure(state='disabled' if signed_in else 'normal')
        self.account_button.set_enabled(not signed_in)
        self.signin_button.set_enabled(not signed_in)
        self.scene.itemconfigure(self.signout_link, text=t('Sign out') if signed_in else '')
        # Signed in through lbppc.com there is no password here: it's changed on lbppc.com.
        self.scene.itemconfigure(self.change_password_link, text='' if signed_in else self.change_password_label())
        if signed_in:
            self.online_name.set(self.auth.username or '')
            self.password.set('')
            self.set_account_status(t('Signed in through lbppc.com as {name}.', name=self.auth.username or '?'), GOOD)

    def sign_in_browser(self):
        """Sign in through lbppc.com in the browser, off the window's thread (it waits for the browser)."""
        self.signin_button.set_enabled(False)
        self.account_button.set_enabled(False)
        self.set_account_status(t('Finish signing in in your browser...'), MUTED)
        result = {}

        def work():
            try:
                result['tokens'] = lbppc_signin.browser_sign_in(webbrowser.open)
            except lbppc_signin.SignInError as error:
                result['error'] = str(error)
            except Exception as error:  # noqa: BLE001 - the buttons must come back whatever happens
                result['error'] = t('Signing in failed: {error}', error=error or type(error).__name__)

        def finished():
            if thread.is_alive():
                self.after(250, finished)
                return
            if 'tokens' in result:
                self.auth.signed_in_with(result['tokens'])
                self.settings['online_name'] = self.auth.username or ''
                self.settings['password'] = ''
                if not self.online.get():
                    self.toggle_online()
                self.show_signin()
                self.store()
                self.friends.account_changed(force=True)
            else:
                self.show_signin()
                self.set_account_status(result.get('error') or t('Signing in failed.'), ERROR)

        thread = threading.Thread(target=work, daemon=True)
        thread.start()
        self.after(250, finished)

    def sign_out_browser(self):
        if not self.auth.signed_in:
            return
        threading.Thread(target=self.auth.sign_out, daemon=True).start()
        self.settings['lbppc_signin'] = None
        self.online_name.set('')
        self.show_signin()
        self.store()
        self.set_account_status(t('Signed out.'), MUTED)
        self.friends.account_changed(force=True)

    def toggle_log(self):
        """Show log / Hide log (and the log window's own close button): the log window shown or hidden."""
        self.log_shown = not self.log_shown
        if self.log_shown:
            if not self.log_placed:
                # First time: beside the launcher when the screen has room, else over its lower part.
                self.update_idletasks()
                screen_w, screen_h = self.winfo_screenwidth(), self.winfo_screenheight()
                width, height = ui_scale.s(LogWindow.W), ui_scale.s(LogWindow.H)
                x, y = self.winfo_rootx() + self.winfo_width() + 8, self.winfo_rooty()
                if x + width > screen_w:
                    x = max(0, min(self.winfo_rootx() + ui_scale.s(28), screen_w - width))
                    y = max(0, min(self.winfo_rooty() + self.winfo_height() - height - ui_scale.s(110),
                                   screen_h - height - 60))
                self.log_top.geometry(f'+{x}+{y}')
                self.log_placed = True
            self.log_top.deiconify()
            self.log_top.lift()
            self.log.see('end')
        else:
            self.log_top.withdraw()
        self.scene.itemconfigure(self.log_link, text=t('Hide log') if self.log_shown else t('Show log'))

    def play(self, safe=False):
        """Starts the game (run.py). safe: "Start once with safe settings" from the crash card: this start only, without
        the extra frames and frame generation (run.py LBPPC_SAFE_START); the saved settings are not changed."""
        if self.process or self.refresh_game() not in ('ready', 'warn'):
            return
        self.sharing.cancel()  # the shader list's background work leaves the disk to the game
        if self.log_cleaner and self.log_cleaner.is_alive():
            self.log_cleaner.join()  # run.py moves last_run.log as it starts: the clean-up finishes first
        if self.friends.busy:
            # shadNet takes one sign-in per account: the game's would fail while the friends list is signed in.
            self.set_state(t('Starting...'), WARN)
            self.after(150, self.play, safe)
            return
        self.store()
        env = dict(os.environ)
        env['LBPPC_RENDER_RES'] = self.settings['resolution']
        env.pop('LBPPC_SAVE_DIR', None); env.pop('LBPPC_SAVE_NAME', None)
        env.update(save_files.environment(USER, self.settings.get('save_file')))
        if self.settings['display'] != 'windowed':
            env['BB_WINDOW_MODE'] = self.settings['display']
        else:
            env.pop('BB_WINDOW_MODE', None)
        env['BB_FSR1'] = '1' if self.settings['upscaling'] == 'fsr1' else '0'
        env['BB_LANGUAGE'] = self.game_language()
        env['BB_RCAS'] = '0' if self.settings['sharpening'] == 'off' else '1'
        env['BB_RCAS_ATTENUATION'] = str(SHARPENING_ATTENUATION.get(self.settings['sharpening'], 250))
        if self.settings['latency'] == 'off':
            env.update(BB_LOW_LATENCY='off', BB_VBLANK_HZ='60', BB_FPS_LIMIT='-1')
        else:
            env.update(BB_LOW_LATENCY=self.settings['latency'], BB_VBLANK_HZ='0', BB_FPS_LIMIT='30')
        for name in ('LBPPC_NP_USER', 'LBPPC_SERVER', 'BB_SHADNET_NPID', 'BB_SHADNET_PASSWORD', 'BB_SHADNET_SERVER',
                     'LBPPC_JOIN_ALLOW', 'BB_SHADNET_WEBAPI', 'BB_SHADNET_TLS', 'BB_USER_NAME'):
            env.pop(name, None)
        # The mouse isn't offered yet (input_settings.MOUSE_SUPPORTED): input.ini from an earlier build that turned it
        # on is saved again with it off.
        try:
            mouse_on = re.search(r'(?m)^\s*mouse_to_joystick\s*=', INPUT_INI.read_text(encoding='utf-8'))
        except OSError:
            mouse_on = None
        if mouse_on and not input_settings.MOUSE_SUPPORTED:
            try:
                input_settings.InputSettings.load(INPUT_INI).save(INPUT_INI)
            except OSError as error:
                self.append([f'Launcher: input.ini could not be saved with the mouse off: {error}'])
        # The player's name in the game (pressing the right stick shows it), offline too.
        if re.fullmatch(online_accounts.NAME_PATTERN, self.settings['online_name']):
            env['BB_USER_NAME'] = self.settings['online_name']
        if self.settings['online']:
            name, password = self.settings['online_name'], self.settings['password']
            try:
                if self.auth.signed_in:
                    # Signed in through lbppc.com: the game gives shadNet a fresh access token, not a password.
                    name, password = self.auth.username or '', self.auth.game_password()
                else:
                    online_accounts.check_name_and_password(name, password)
                servers = online_accounts.server_endpoints(self.settings['server'])
            except (online_accounts.AccountError, lbppc_signin.SignInError) as error:
                if not self.auth.signed_in:
                    self.show_signin()
                self.set_state(t('Online: {error}', error=error), ERROR)
                return
            host, port, tls = online_accounts.shadnet_address(servers['shadnet'])
            env.update(LBPPC_SERVER=servers['refresh'], BB_SHADNET_NPID=name, BB_SHADNET_PASSWORD=password,
                       BB_SHADNET_SERVER=f'{host}:{port}', BB_SHADNET_WEBAPI=servers['webapi'])
            if tls:
                env['BB_SHADNET_TLS'] = '1'
        for key, variable, _title, _hint, _on in DIAGNOSTICS:
            env[variable] = '1' if self.settings['diagnostics'].get(key) else '0'
        env['PYTHONUNBUFFERED'] = '1'
        env['LBPPC_VERSION'] = VERSION
        env.pop('LBPPC_SAFE_START', None)
        if safe:
            env['LBPPC_SAFE_START'] = '1'
        # Other players' names the launcher knows, left out of the log (scripts/log_privacy.py, run.py).
        env['LBPPC_LOG_NAMES'] = ','.join(known_players(self.friends.friends))
        self.scrub = log_privacy.from_environment({**env, **beta_env()}, keys_file=KEYS_FILE)
        flags = subprocess.CREATE_NO_WINDOW if os.name == 'nt' else 0
        self.clear_log()
        if safe:
            self.append(['Launcher: starting once with safe settings (extra frames and frame generation off; the '
                         'saved settings are unchanged)'])
        # The bridge's name before 0.1.1 (bbport_dlss.dll) is still loaded.
        dlss_files = [name if name != 'lbppc_dlss.dll' or (BIN / name).is_file() else 'bbport_dlss.dll'
                      for name in DLSS_FILES]
        if self.settings['frame_gen'] == 'dlss' and not all((BIN / name).is_file() for name in dlss_files):
            # The game would quietly use FSR 3.1 instead (packaging/windows/import_dlss.py installs them).
            self.append(['Launcher: the DLSS files are missing next to the game; frame generation uses FSR 3.1.'])
        command = [sys.executable, '--script'] if FROZEN else [sys.executable]
        update = self.settings.get('update')
        self.started_at = time.time()  # a log older than this start is an earlier run's (game_crash)
        self.process = subprocess.Popen(command + [str(ROOT / 'run.py'), self.settings['game'],
                                                   *(['--update', update] if update else [])], cwd=ROOT,
                                        env=env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                        stderr=subprocess.STDOUT, creationflags=flags,
                                        start_new_session=os.name != 'nt')  # Stop ends its group (end_process)
        threading.Thread(target=self.read_output, args=(self.process,), daemon=True).start()
        self.play_button.set_enabled(False)
        self.stop_button.set_enabled(True)
        self.set_state(t('Starting...'), WARN)
        self.friends.game_running(True)
        self.start_presence()

    def read_output(self, process):
        for raw in process.stdout:
            # run.py scrubs the game's lines; its own and the preparation scripts' are scrubbed here.
            self.lines.put(self.scrub(raw.decode('utf-8', 'replace').rstrip('\r\n')))
        self.lines.put((process.wait(),))

    def pump(self):
        shown = []
        try:
            while len(shown) < 400:
                item = self.lines.get_nowait()
                if isinstance(item, tuple):
                    self.finished(item[0])
                    break
                shown.append(item)
                progress = SHADER_PROGRESS.match(item)
                if progress:
                    # The shader list prepared before play (vk_pipeline_serialization.cpp): two passes, the
                    # shaders and then the pipelines, shown as one.
                    done, total = int(progress.group(2)), max(int(progress.group(3)), 1)
                    percent = done * 50 // total + (50 if progress.group(1) == 'building' else 0)
                    self.set_state(t('Preparing shaders ({percent}%)', percent=min(percent, 100)), WARN)
                # run.py's and the menu's "Frame rate: ..." lines come before the game runs, or are no news of it.
                elif ('Frame rate' in item and not item.startswith('Frame rate:')) or \
                        'Pipeline cache: preload took' in item:
                    self.set_state(t('Running'), GOOD)
                elif item.startswith('Discord: connected'):
                    self.stop_presence()  # the game's own status (the menu turned it on): one status, not two
        except queue.Empty:
            pass
        if self.sharing.result:
            shown.append(self.sharing.result)
            self.sharing.result = None
        if shown:
            self.append(shown)
        self.after(100, self.pump)

    def append(self, lines):
        self.log.configure(state='normal')
        for line in lines:
            tag = 'bad' if line.startswith(('Fault', 'STOP', 'Game exited', "Can't start")) else \
                'warn' if line.startswith(('Launcher:', 'LBPPC_', 'Graphics:')) else ()
            self.log.insert('end', line + '\n', tag)
        excess = int(self.log.index('end-1c').split('.')[0]) - 2000
        if excess > 0:
            self.log.delete('1.0', f'{excess}.0')
        self.log.see('end')
        self.log.configure(state='disabled')

    def clear_log(self):
        self.log.configure(state='normal')
        self.log.delete('1.0', 'end')
        self.log.configure(state='disabled')

    def finished(self, code):
        self.process = None
        stopped, self.stopping = self.stopping, False
        self.stop_button.set_enabled(False)
        self.friends.game_running(False)
        self.stop_presence()
        if stopped:
            self.set_state(t('Stopped'), MUTED)  # ended by Stop: its exit code is taskkill's, not an error
        elif code == 0:
            self.set_state(t('Closed'), MUTED)
        else:
            self.set_state(t('Ended with an error: see the log'), ERROR)
            if self.direct:
                self.reveal()
            if not self.log_shown:
                self.toggle_log()
            crash = self.game_crash()
            if crash:
                self.append([f'Launcher: the game closed unexpectedly ({crash.code}): {crash.reason_text(crash_reasons.english)}'])
                self.after(300, self.show_crash, crash)
        self.reload_ini_choices()  # before refresh_game's store(): the game's menu may have changed them
        self.refresh_game()
        if self.settings['diagnostics'].get('share_shaders'):
            self.sharing.start(self.share_shader_list)  # after the session: never before or during one
        if self.direct and (stopped or code == 0):
            self.close()  # the game closed normally: nothing to show

    def game_crash(self):
        """Why the game just closed, when it closed unexpectedly (scripts/crash_reasons.py on out/last_run.log), else
        None: a normal quit, Stop, an exit from outside, or run.py stopping before the game ran (then the log may still
        be an earlier run's: one written before this start is not read)."""
        try:
            if LOG.stat().st_mtime < getattr(self, 'started_at', time.time()) - 2:
                return None
            return crash_reasons.diagnose(crash_reasons.read_log(LOG))
        except Exception as error:  # noqa: BLE001 - the card is a help, never a reason for the launcher to fail
            self.append([f'Launcher: the game\'s log could not be read for the cause: {error}'])
            return None

    def show_crash(self, crash):
        """The crash card once no other card is open and the game isn't running again."""
        if self.process or not self.winfo_exists():
            return
        if self.card:
            self.after(500, self.show_crash, crash)
            return
        CrashNotice(self, crash)

    @staticmethod
    def end_process(process):
        """run.py's game process is its child: the whole tree ends (on Windows before run.py itself, whose
        children taskkill finds through it). taskkill returns once the game is gone: in a level, Windows and the
        driver take about 6 s to free its memory and GPU resources. Elsewhere run.py starts a process group of its
        own (play), which ends together: asked first, then made to after 10 s."""
        if os.name == 'nt':
            subprocess.run(['taskkill', '/T', '/F', '/PID', str(process.pid)], capture_output=True,
                           creationflags=subprocess.CREATE_NO_WINDOW)
            process.terminate()
            return
        import signal
        try:
            os.killpg(process.pid, signal.SIGTERM)
            process.wait(10)
        except subprocess.TimeoutExpired:
            try:
                os.killpg(process.pid, signal.SIGKILL)
            except OSError:
                pass
        except OSError:
            process.terminate()

    def stop(self):
        """Stop: the game ended on a thread, so the launcher answers while Windows frees it. finished() runs when
        run.py's output ends, as for any exit."""
        if self.process and not self.stopping:
            self.stopping = True
            self.stop_button.set_enabled(False)
            self.set_state(t('Stopping...'), WARN)
            threading.Thread(target=self.end_process, args=(self.process,), daemon=True).start()

    def set_icon(self):
        """The logo as the window's and taskbar button's icon. Its own app ID keeps the button from grouping under
        Python's when run from source."""
        if os.name == 'nt':
            import ctypes
            try:
                ctypes.windll.shell32.SetCurrentProcessExplicitAppUserModelID('LBPPC.Launcher')
            except (AttributeError, OSError):
                pass
            if (theme.ASSETS / 'lbppc.ico').is_file():
                self.iconbitmap(default=str(theme.ASSETS / 'lbppc.ico'))  # every window's class icon (dialogs)
            if not CUSTOM_FRAME:
                self.after(50, lambda: set_window_icons(int(self.wm_frame(), 16)))
            return  # the main window's own icons: set_window_icons (TitleBar.show_in_taskbar)
        # Elsewhere the window manager takes Tk's photos: each size made for itself (theme.logo_icon).
        globes = [theme.logo_icon(size) for size in (256, 128, 64, 48, 32, 24, 16)]
        if all(globes):
            self._icon = [ImageTk.PhotoImage(globe) for globe in globes]  # kept: Tk does not hold its own reference
            self.iconphoto(True, *self._icon)

    def close(self):
        if self.process:
            self.end_process(self.process)  # here and now: the launcher leaves right after (no thread would run)
        try:
            self.store()  # a field still being typed in has not lost focus, which is when it saves
        except Exception:  # noqa: BLE001 - closing must not fail
            pass
        try:
            self.destroy()
        except Exception:  # noqa: BLE001 - os._exit below must run whatever happens
            pass
        # Leave without Python's shutdown: it freed the remaining Tk images after Tcl had gone, and with the log
        # reader and friends threads still running, which ended in "alloc: invalid block" on every close.
        # 0.2.0-beta2: LBPPC.exe (PyInstaller --windowed, like pythonw) has no console, so sys.stdout and sys.stderr
        # are None: their flush() raised, os._exit never ran, and closing with the window's X (a click inside a Tk
        # event) ended in Python's shutdown with Tk half gone: a Tcl panic (APPCRASH in tcl86t.dll, 0x80000003) on
        # every close since the first packages. --play's close (from an after callback) happened to survive it.
        for stream in (sys.stdout, sys.stderr):
            try:
                if stream is not None:
                    stream.flush()
            except (OSError, ValueError, AttributeError):
                pass
        os._exit(0)


class Slider:
    """A value dragged along a lime track on a Scene (log scale: equal steps double and halve), its value beside it.
    `on_change(value)` runs when the knob is let go."""

    def __init__(self, scene, x, y, w, lo, hi, value, on_change, tags=(), off=False):
        self.scene, self.x, self.y, self.w, self.lo, self.hi = scene, x, y, w - 60, lo, hi
        self.on_change, self.value = on_change, value
        self.off = off  # merge M-R11: the far left end is 0, shown as "Off" (motion sensitivity)
        self.track = scene.create_line(x, y, x + self.w, y, width=8, capstyle='round', fill=theme.FIELD_EDGE, tags=tags)
        self.fill = scene.create_line(x, y, x, y, width=8, capstyle='round', fill=theme.hex_colour(theme.LIME),
                                      tags=tags)
        self.knob = scene.create_oval(0, 0, 0, 0, fill='#ffffff', outline=theme.hex_colour(theme.LIME), width=3,
                                      tags=tags)
        self.label = scene.create_text(x + self.w + 18, y, anchor='w', font=('Segoe UI Semibold', 10), fill=TEXT,
                                       tags=tags)
        for item in (self.track, self.fill, self.knob):
            scene.tag_bind(item, '<Button-1>', self.drag)
            scene.tag_bind(item, '<B1-Motion>', self.drag)
            scene.tag_bind(item, '<ButtonRelease-1>', lambda _e: self.on_change(self.value))
            scene.tag_bind(item, '<Enter>', lambda _e: scene.configure(cursor='hand2'))
            scene.tag_bind(item, '<Leave>', lambda _e: scene.configure(cursor=''))
        self.draw()

    def items(self):
        return [self.track, self.fill, self.knob, self.label]

    def draw(self):
        position = math.log(self.value / self.lo) / math.log(self.hi / self.lo) if self.value > 0 else 0.0
        kx = self.x + max(0.0, min(1.0, position)) * self.w
        self.scene.coords(self.fill, self.x, self.y, kx, self.y)
        self.scene.coords(self.knob, kx - 9, self.y - 9, kx + 9, self.y + 9)
        self.scene.itemconfigure(self.label, text=t('Off') if self.off and self.value <= 0 else f'{self.value:.2f}x')

    def drag(self, event):
        position = max(0.0, min(1.0, (event.x - self.x) / self.w))
        self.value = 0.0 if self.off and position <= 0.0 else round(self.lo * (self.hi / self.lo) ** position, 2)
        self.draw()


# Tk key names (event.keysym) to input.ini's; keypad digits come by Windows virtual key code instead (Tk gives
# them the same keysym as the top row).
TK_KEYS = {
    'space': 'space', 'Tab': 'tab', 'Return': 'enter', 'BackSpace': 'backspace', 'Delete': 'delete',
    'Insert': 'insert', 'Home': 'home', 'End': 'end', 'Prior': 'pgup', 'Next': 'pgdown', 'Caps_Lock': 'capslock',
    'Shift_L': 'lshift', 'Shift_R': 'rshift', 'Control_L': 'lctrl', 'Control_R': 'rctrl', 'Alt_L': 'lalt',
    'Alt_R': 'ralt', 'Win_L': 'lwin', 'Win_R': 'rwin', 'Up': 'up', 'Down': 'down', 'Left': 'left', 'Right': 'right',
    'grave': 'grave', 'quoteleft': 'grave', 'minus': 'minus', 'equal': 'equals', 'bracketleft': 'lbracket',
    'bracketright': 'rbracket', 'backslash': 'backslash', 'semicolon': 'semicolon', 'apostrophe': 'apostrophe',
    'quoteright': 'apostrophe', 'comma': 'comma', 'period': 'period', 'slash': 'slash', 'Print': 'printscreen',
    'Scroll_Lock': 'scrolllock', 'Pause': 'pausebreak', 'KP_Enter': 'kpenter', 'KP_Add': 'kpplus',
    'KP_Subtract': 'kpminus', 'KP_Multiply': 'kpasterisk', 'KP_Divide': 'kpslash', 'KP_Decimal': 'kpperiod',
}
WINDOWS_KEYPAD = {**{96 + d: f'kp{d}' for d in range(10)}, 106: 'kpasterisk', 107: 'kpplus', 109: 'kpminus',
                  110: 'kpperiod', 111: 'kpslash'}
TK_MOUSE = {1: 'leftbutton', 2: 'middlebutton', 3: 'rightbutton', 4: 'sidebuttonback', 5: 'sidebuttonforward',
            8: 'sidebuttonback', 9: 'sidebuttonforward'}


class DebugPage:
    """The Debug page (in place of the Game page's panels): the in-game performance overlay's switches, written to
    lbppc.ini at once (the game reads it at start; Insert in the game changes them live), and the diagnostics the
    game logs, passed to it on Play."""

    ROW = 34

    def __init__(self, launcher, x, y, w, h):
        self.launcher, self.scene = launcher, launcher.scene
        self.items = []
        scene = self.scene
        before = set(scene.find_all())
        # merge M-R11: diagnostics only (the counter is on the Extras page), in panels (DEBUG_PANELS): Logs (with the
        # lbppc.ini switches LO.DEBUG), Fixes (Clear shader cache on its title row).
        values = ini_values()
        self.overlay = {key: values.get(key, '1' if on else '0') == '1' for key, _title, on, _hint in LO.DEBUG}
        diagnostics = {key: (title, hint) for key, _variable, title, hint, _on in DIAGNOSTICS}
        dy, row = y, 44
        for panel, (title, keys) in enumerate(DEBUG_PANELS):
            rows = len(keys) + (len(LO.DEBUG) if panel == 0 else 0)
            ph = 44 + rows * row + 6
            scene.image(f'panel:debug{panel}', theme.panel(w, ph, t(title)), x, dy)
            if panel == 1:
                self.cache_y = dy
            for index, key in enumerate(keys):
                cy = dy + 44 + index * row
                name, hint = diagnostics[key]
                self.switch(f'diag:{key}', x + 20, cy, t(name), launcher.settings['diagnostics'].get(key),
                            lambda k=key: self.toggle_diagnostic(k))
                launcher.text(x + 52, cy + 22, launcher.fit(t(hint), w - 74), HINT_FONT, MUTED, 'nw')
            if panel == 0:
                for index, (key, name, _on, hint) in enumerate(LO.DEBUG):
                    cy = dy + 44 + (len(keys) + index) * row
                    self.switch(f'overlay:{key}', x + 20, cy, t(name), self.overlay[key],
                                lambda k=key: self.toggle_overlay(k))
                    launcher.text(x + 52, cy + 22, launcher.fit(t(hint), w - 74), HINT_FONT, MUTED, 'nw')
            dy += ph + 12
        self.diag_status = launcher.text(x + 22, dy, t('Used the next time you press Play. '
                                         'Logs go in the report from Make a report.'), HINT_FONT, MUTED, 'nw',
                                         width=w - 44)
        self.overlay_status = self.diag_status
        # Clear shader cache: the game's pipelines and shaders (user\cache\CUSA…), rebuilt at the next start.
        link = launcher.text(x + w - 22, self.cache_y + 18, t('Clear shader cache'), ('Segoe UI Semibold', 10),
                             theme.hex_colour((200, 225, 150)), 'e')
        scene.tag_bind(link, '<Button-1>', lambda _e: self.clear_shader_cache())
        scene.tag_bind(link, '<Enter>', lambda _e: scene.configure(cursor='hand2'))
        scene.tag_bind(link, '<Leave>', lambda _e: scene.configure(cursor=''))
        self.items = [item for item in scene.find_all() if item not in before]

    def switch(self, key, x, y, title, on, command):
        box = self.scene.image(f'{key}:box', theme.checkbox(on), x, y)
        label = self.scene.image(f'{key}:label', theme.text_image(title, 13, TEXT, 'Medium'), x + 30, y + 1)
        for item in (box, label):
            self.scene.tag_bind(item, '<Button-1>', lambda _e: command())
            self.scene.tag_bind(item, '<Enter>', lambda _e: self.scene.configure(cursor='hand2'))
            self.scene.tag_bind(item, '<Leave>', lambda _e: self.scene.configure(cursor=''))

    def redraw(self, key, x_y_on):
        x, y, on = x_y_on
        self.scene.image(f'{key}:box', theme.checkbox(on), x, y)

    def box_position(self, key):
        return self.scene.coords(self.scene.images[f'{key}:box'][0])

    def toggle_overlay(self, key):
        self.overlay[key] = not self.overlay[key]
        x, y = self.box_position(f'overlay:{key}')
        self.redraw(f'overlay:{key}', (x, y, self.overlay[key]))
        try:
            ini_set(key, '1' if self.overlay[key] else '0')
        except OSError as error:
            self.scene.itemconfigure(self.overlay_status, text=t('lbppc.ini could not be saved: {error}', error=error), fill=ERROR)
            return
        text = t('Saved. Used the next time the game starts, or press Insert in the game.') if self.launcher.process \
            else t('Saved.')
        self.scene.itemconfigure(self.overlay_status, text=text, fill=GOOD)

    def clear_shader_cache(self):
        """Deletes the game's shader and pipeline cache (user\\cache\\CUSA…), after asking; the next start rebuilds
        it (a few minutes of stutter). For pictures that stay wrong after a restart."""
        if self.launcher.process:
            self.scene.itemconfigure(self.diag_status, text=t('Close the game before clearing the shader cache.'),
                                     fill=WARN)
            return
        folders = [path for path in (USER / 'cache').glob('CUSA*') if path.is_dir()]
        if not folders:
            self.scene.itemconfigure(self.diag_status, text=t('The shader cache is already empty.'), fill=GOOD)
            return
        if not messagebox.askyesno(t('Clear shader cache'), t('Delete the shader cache?\n\nThe game builds it again '
                                                              'the next time it starts: expect some stutter for the '
                                                              'first few minutes. Your saves are not touched.'),
                                   parent=self.launcher):
            return
        try:
            for folder in folders:
                shutil.rmtree(folder)
        except OSError as error:
            self.scene.itemconfigure(self.diag_status, text=t('The shader cache could not be cleared: {error}',
                                                              error=error), fill=ERROR)
            return
        self.scene.itemconfigure(self.diag_status, text=t('Shader cache cleared. It is rebuilt the next time you '
                                                          'press Play.'), fill=GOOD)

    def toggle_diagnostic(self, key):
        diagnostics = self.launcher.settings['diagnostics']
        diagnostics[key] = not diagnostics.get(key)
        x, y = self.box_position(f'diag:{key}')
        self.redraw(f'diag:{key}', (x, y, diagnostics[key]))
        save_settings(self.launcher.settings)
        text = t('Saved. Used the next time you press Play.') if self.launcher.process else t('Saved.')
        self.scene.itemconfigure(self.diag_status, text=text, fill=GOOD)


class IniSwitches:
    """lbppc.ini switches on a launcher page (merge M-R11): a checkbox per key, written at once (the game reads the
    file at start; Insert in the game changes the same lines while it runs)."""

    def __init__(self, launcher, status, changed=None):
        self.launcher, self.scene, self.status, self.changed = launcher, launcher.scene, status, changed
        self.values = ini_values()
        self.on, self.titles, self.disabled, self.defaults = {}, {}, {}, {}

    def reload(self):
        """The boxes as lbppc.ini has them now (after the game closed: Insert in the game changes the same lines)."""
        self.values = ini_values()
        for key, default in self.defaults.items():
            on = self.values.get(key, '1' if default else '0') == '1'
            if on != self.on[key]:
                self.on[key] = on
                x, y = self.scene.coords(self.scene.images[f'ini:{key}:box'][0])
                self.scene.image(f'ini:{key}:box', theme.checkbox(on), x, y)

    def switch(self, key, x, y, title, default, tags=()):
        self.defaults[key] = default
        self.on[key] = self.values.get(key, '1' if default else '0') == '1'
        self.titles[key] = title
        box = self.scene.image(f'ini:{key}:box', theme.checkbox(self.on[key]), x, y, tags=tags)
        label = self.scene.image(f'ini:{key}:label', theme.text_image(title, 13, TEXT, 'Medium'), x + 30, y + 1,
                                 tags=tags)
        for item in (box, label):
            self.scene.tag_bind(item, '<Button-1>', lambda _e: self.toggle(key))
            self.scene.tag_bind(item, '<Enter>', lambda _e: self.scene.configure(cursor='hand2'))
            self.scene.tag_bind(item, '<Leave>', lambda _e: self.scene.configure(cursor=''))
        return box, label

    def set_enabled(self, key, reason):
        """Greys a switch with the reason it does nothing now (None: usable)."""
        if self.disabled.get(key) == reason:
            return
        self.disabled[key] = reason
        x, y = self.scene.coords(self.scene.images[f'ini:{key}:label'][0])
        self.scene.image(f'ini:{key}:label', theme.text_image(self.titles[key], 13, MUTED if reason else TEXT,
                                                              'Medium'), x, y)

    def toggle(self, key):
        if self.disabled.get(key):
            self.scene.itemconfigure(self.status, text=self.disabled[key], fill=WARN)
            return
        self.on[key] = not self.on[key]
        x, y = self.scene.coords(self.scene.images[f'ini:{key}:box'][0])
        self.scene.image(f'ini:{key}:box', theme.checkbox(self.on[key]), x, y)
        self.save(key, '1' if self.on[key] else '0')
        if self.changed:
            self.changed(key)

    def save(self, key, value):
        try:
            ini_set(key, value)
        except OSError as error:
            self.scene.itemconfigure(self.status, text=t('lbppc.ini could not be saved: {error}', error=error),
                                     fill=ERROR)
            return
        text = t('Saved. Used the next time the game starts, or press Insert in the game.') if self.launcher.process \
            else t('Saved.')
        self.scene.itemconfigure(self.status, text=text, fill=GOOD)


def trophy_key_state(game, keys_file=None, console_dir=None):
    """What keys.json's trophy key does for `game`: 'none' (no key: trophies unlock without names), 'fits' (it opens
    the game's trophy file: names, grades), 'wrong' (it doesn't) or 'unknown' (no game or trophy file to check yet).
    The trophy file is the one run.py unpacks (the console's copy in trophy/ first)."""
    key, _problem = trophies.normalize_key(trophies.read_keys_file(keys_file or KEYS_FILE))
    if not key:
        return 'none'
    if not game:
        return 'unknown'
    return trophies.check_key(bytes.fromhex(key), game, console_dir or DATA / 'trophy')


def store_trophy_key(text, keys_file=None):
    """Extras > Trophy key and the setup's Trophies step (one check, one file): `text` read as trophies.normalize_key
    reads a pasted key and saved to keys.json beside lbppc.ini (an empty field removes the key). Returns (True, the
    key as saved or '') or (False, the reason to show)."""
    key, problem = trophies.normalize_key(text)
    if problem == 'not-hex':
        return False, t('Only 0-9 and A-F (spaces and 0x are fine).')
    if problem == 'length':
        digits = len(re.sub(r'[^0-9A-Fa-f]', '', re.sub(r'0[xX]', '', text)))
        return False, t('A trophy key is 32 hex digits; this has {count}.', count=digits)
    try:
        trophies.write_keys_file(keys_file or KEYS_FILE, key or '')
    except OSError as error:
        return False, t('keys.json could not be saved: {error}', error=error)
    return True, key or ''


class TrophyStep(BetaNotice):
    """0.2.0-beta2 (Ethan): the setup's last, optional step: trophies unlock without a key; the player's own trophy key
    (as Extras > Trophy key: keys.json beside lbppc.ini, never in a log or report) gives them their names. Save or
    Skip; shown once per launcher.json (trophy_step_seen), after a setup, while no key is saved."""

    W = 600
    FIELD_W = 430

    @classmethod
    def offer(cls, launcher):
        """After a setup: the step, unless it was shown before, a key is saved already, or another card is up."""
        if launcher.settings.get('trophy_step_seen') or getattr(launcher, 'card', None) or not launcher.winfo_exists():
            return None
        if trophy_key_state(launcher.settings.get('game')) != 'none':
            return None
        return cls(launcher)

    def __init__(self, launcher, on_closed=None):
        self.launcher, self.closing, self.on_closed = launcher, False, on_closed
        card, self.field_y, self.buttons_y = self.draw()
        scene = self.open_window(card)
        self.key = tk.StringVar(value='')
        self.entry = field(self.window, self.key, hidden=True)
        self.entry.bind('<Return>', lambda _e: self.save())
        scene.widget(self.entry, 30, self.field_y, self.FIELD_W, 30)
        self.shown = False
        self.show_link = scene.create_text(30 + self.FIELD_W + 14, self.field_y + 15, text=t('Show'),
                                           font=('Segoe UI Semibold', 10), fill=theme.hex_colour((200, 225, 150)),
                                           anchor='w')
        scene.tag_bind(self.show_link, '<Button-1>', lambda _e: self.toggle_shown())
        scene.tag_bind(self.show_link, '<Enter>', lambda _e: scene.configure(cursor='hand2'))
        scene.tag_bind(self.show_link, '<Leave>', lambda _e: scene.configure(cursor=''))
        self.status = scene.create_text(32, self.field_y + 40, text=t('No key: trophies still unlock, without names'),
                                        font=HINT_FONT, fill=MUTED, anchor='nw', width=self.W - 60)
        self.go = Tab(scene, t('Save'), self.save, self.W - 30, self.buttons_y, 'e', size=16)
        self.skip = Tab(scene, t('Skip'), self.close, self.go.cx - self.go.width / 2 - 16, self.buttons_y, 'e',
                        size=15, fill=theme.GREY)
        self.tabs = [self.go, self.skip]
        self.present()
        self.window.after(450, self.entry.focus_set)

    def draw(self):
        w, pad = self.W, 30
        title = theme.text_image(t('Trophies'), 26, theme.hex_colour(theme.ORANGE), 'Bold', outline=theme.CREAM)
        title = theme.shadowed(title.rotate(1.5, resample=Image.BICUBIC, expand=True), 4, (0, 2))[0]
        intro = theme.paragraph(t('Trophies unlock as you play, with or without a key. Your own PS4\'s trophy key (32 '
                                  'hex digits, as shadPS4 uses) gives them their names. It is optional: add it now, '
                                  'or later in Extras > Menus and trophies.'), 14, w - 2 * pad, TEXT, 'Regular')
        heading = theme.text_image(t('Trophy key (optional)'), 15, theme.hex_colour(theme.LIME), 'SemiBold')
        privacy = theme.paragraph(t('Kept only on this PC, in keys.json beside lbppc.ini. LBPPC never ships a key or '
                                    'asks for it online, and leaves it out of logs and reports.'), 13, w - 2 * pad,
                                  MUTED, 'Regular')
        y = 44
        parts = [(title, pad - 10, y - 14)]
        y += title.height - 14
        parts.append((intro, pad, y))
        y += intro.height + 18
        parts.append((heading, pad, y))
        y += heading.height + 10
        field_y = y
        y += 30 + 44  # the field, then its status line
        parts.append((privacy, pad, y))
        y += privacy.height + 18
        buttons_y = y + 18
        card = theme.notice_card(w, buttons_y + 40, 'Setup')
        for image, x, top in parts:
            card.alpha_composite(image, (int(x), int(top)))
        return card, field_y, buttons_y

    def toggle_shown(self):
        self.shown = not self.shown
        self.entry.configure(show='' if self.shown else '*')
        self.scene.itemconfigure(self.show_link, text=t('Hide') if self.shown else t('Show'))

    def say(self, text, colour):
        self.scene.itemconfigure(self.status, text=text, fill=colour)

    def save(self):
        """The key checked and saved as on the Extras page; a key that doesn't open this game's trophy file is saved
        too (as there) but the card stays, saying so, until Skip."""
        if self.closing:
            return
        if not self.key.get().strip():
            self.close()
            return
        ok, result = store_trophy_key(self.key.get())
        if not ok:
            self.say(result, ERROR)
            return
        self.key.set(result)
        launcher = self.launcher
        extras = getattr(launcher, 'extras', None)
        if extras is not None:  # the Extras page's field shows the saved key too
            extras.trophy_key.set(result)
            extras.show_trophy_key_state(saved=True)
        state = trophy_key_state(launcher.settings.get('game'))
        if state == 'wrong':
            self.say(t("This key doesn't open your game's trophy file"), ERROR)
            return
        self.close()
        launcher.set_state(t('Trophy names: on') if state == 'fits' else
                           t('Key saved. It is checked once your game is set up.'), GOOD if state == 'fits' else MUTED)

    def close(self):
        """Save, Skip, Escape: the step is not offered again (Extras > Trophy key stays)."""
        if self.closing:
            return
        self.closing = True
        self.launcher.settings['trophy_step_seen'] = True
        self.launcher.store()
        for tab in self.tabs:
            tab.forget()
        self.window.grab_release()
        self.animate(0, opening=False)


class ExtrasPage:
    """The Extras page (merge M-R11): the counter, recording and reports, and the game's extras (trophies, the save
    list with pictures, the menu's look). Names as the in-game menu's (launcher_options.py)."""

    ROW = 34
    COLUMNS = 3  # the counter's items: three columns
    KEY_H = 62   # the trophy key row and its hint, under the switches

    def __init__(self, launcher, x, y, w, h):
        self.launcher, self.scene = launcher, launcher.scene
        scene = self.scene
        before = set(scene.find_all())
        self.x, self.y, self.w = x, y, w
        half = (w - 40) // 2 - 10
        right = x + 20 + half + 20
        column_w = (w - 40) // self.COLUMNS
        self.status = None  # made last, under the last panel (IniSwitches reads it when used)
        self.ini = IniSwitches(launcher, None, changed=lambda _key: self.refresh())

        # Performance counter: the six main items (3 x 2); "More items (8)" opens the other eight beneath and pushes
        # the panels below down.
        main_rows = -(-len(LO.COUNTER_MAIN) // self.COLUMNS)
        self.more_rows = -(-len(LO.COUNTER_MORE) // self.COLUMNS)
        self.counter_h = 44 + main_rows * self.ROW + 26
        scene.image('panel:counter', theme.panel(w, self.counter_h, t('Stats')), x, y)  # M-R17: was Performance counter
        for group, items, top in (('counter:main', LO.COUNTER_MAIN, y + 44),
                                  ('counter:more', LO.COUNTER_MORE, y + 44 + main_rows * self.ROW)):
            for index, (key, title, on) in enumerate(items):
                cx = x + 20 + (index % self.COLUMNS) * column_w
                cy = top + (index // self.COLUMNS) * self.ROW
                self.ini.switch(key, cx, cy, t(title), on, tags=(group,))
        self.more_shown = False
        self.more_link = launcher.text(x + w - 22, y + 18, t('More items ({count})', count=len(LO.COUNTER_MORE)),
                                       ('Segoe UI Semibold', 10), theme.hex_colour((200, 225, 150)), 'e')
        scene.tag_bind(self.more_link, '<Button-1>', lambda _e: self.toggle_more())
        scene.tag_bind(self.more_link, '<Enter>', lambda _e: scene.configure(cursor='hand2'))
        scene.tag_bind(self.more_link, '<Leave>', lambda _e: scene.configure(cursor=''))
        self.counter_hint = launcher.text(x + 22, y + self.counter_h - 22, launcher.fit(
            t('Their corner, size and layout: in the game, Insert > Stats.'), w - 44), HINT_FONT, MUTED, 'w')
        below_from = set(scene.find_all())

        # Recording and reports: two columns, a hint each
        ry = y + self.counter_h + 12
        record_h = 44 + 2 * self.ROW + 46  # each column's hint may take two lines
        scene.image('panel:recording', theme.panel(w, record_h, t('Recording and reports')), x, ry)
        recording, generated = LO.RECORDING
        self.ini.switch(recording[0], x + 20, ry + 44, t(recording[1]), recording[2])
        self.ini.switch(generated[0], x + 50, ry + 44 + self.ROW, t(generated[1]), generated[2])  # indented under it
        for index, (key, title, on) in enumerate(LO.REPORTS):
            self.ini.switch(key, right, ry + 44 + index * self.ROW, t(title), on)
        for cx, hint in ((x + 22, LO.RECORDING_HINT), (right + 2, LO.REPORTS_HINT)):
            launcher.text(cx, ry + 44 + 2 * self.ROW + 4, t(hint), HINT_FONT, MUTED, 'nw', width=half - 8)

        # Menus and trophies: switches on the left (the save list with its hint), the menu look on the right
        gy = ry + record_h + 12
        game_h = 44 + len(LO.GAME_EXTRAS) * self.ROW + 18 * len(LO.GAME_EXTRAS_HINTS) + 10 + self.KEY_H
        scene.image('panel:extras', theme.panel(w, game_h, t('Menus and trophies')), x, gy)
        cy = gy + 44
        for key, title, on in LO.GAME_EXTRAS:
            self.ini.switch(key, x + 20, cy, t(title), on)
            cy += self.ROW
            if key in LO.GAME_EXTRAS_HINTS:
                launcher.text(x + 52, cy - 12, launcher.fit(t(LO.GAME_EXTRAS_HINTS[key]), half - 32), HINT_FONT,
                              MUTED, 'nw')
                cy += 18
        self.trophy_key_row(x, cy + 4, w)
        launcher.label('label:menu_style', right, gy + 42, t('In-game menu look'))
        names, styles, look = LO.menu_looks(self.ini.values)  # M-R13: the menu's three looks, by menu_style value
        looks = [t(name) for name in names]
        self.look = tk.StringVar(value=looks[look])
        box = ttk.Combobox(launcher, textvariable=self.look, values=looks, state='readonly', font=UI_FONT,
                           style='Night.TCombobox')
        box.bind('<<ComboboxSelected>>', lambda _e: (self.ini.save('menu_style_seen', str(LO.MENU_LOOK_DEFAULT)),
                                                    self.ini.save('menu_style',
                                                                  str(styles[looks.index(self.look.get())])),
                                                    launcher.selection_clear()))
        scene.widget(box, right, gy + 64, half, 28)
        launcher.text(right + 2, gy + 98, launcher.fit(t('The look of the Insert menu and the stats.'), half),
                      HINT_FONT, MUTED, 'nw')
        # The status line just under the last panel
        self.status = launcher.text(x + 22, gy + game_h + 10, t('Insert in the game changes these while you play.'),
                                    HINT_FONT, MUTED, 'nw', width=w - 44)
        self.ini.status = self.status
        self.items = [item for item in scene.find_all() if item not in before]
        for item in scene.find_all():
            if item in below_from or item in before:
                continue
            scene.addtag_withtag('extras:below', item)
        self.show_more(False)
        self.refresh()

    def trophy_key_row(self, x, y, w):
        """The player's own PS4 trophy key (shadPS4's keys.json beside lbppc.ini, which run.py reads): one masked field
        with Show, Save and what the key does for this game (names on, none, or not this game's key)."""
        launcher, scene = self.launcher, self.scene
        title = theme.text_image(t('Trophy key'), 13, TEXT, 'Medium')
        scene.image('label:trophy_key', title, x + 20, y + 5)
        field_x, field_w = x + 20 + title.width + 14, 270
        self.trophy_key = tk.StringVar(value=trophies.read_keys_file(KEYS_FILE))
        self.trophy_key_entry = field(launcher, self.trophy_key, hidden=True)
        self.trophy_key_entry.bind('<Return>', lambda _e: self.save_trophy_key())
        scene.widget(self.trophy_key_entry, field_x, y, field_w, 28)
        self.trophy_key_shown = False
        self.trophy_key_link = launcher.text(field_x + field_w + 12, y + 14, t('Show'), ('Segoe UI Semibold', 10),
                                             theme.hex_colour((200, 225, 150)), 'w')
        scene.tag_bind(self.trophy_key_link, '<Button-1>', lambda _e: self.toggle_trophy_key_shown())
        scene.tag_bind(self.trophy_key_link, '<Enter>', lambda _e: scene.configure(cursor='hand2'))
        scene.tag_bind(self.trophy_key_link, '<Leave>', lambda _e: scene.configure(cursor=''))
        self.trophy_key_save = Tab(scene, t('Save'), self.save_trophy_key, field_x + field_w + 62, y + 14, size=12,
                                   pad=(10, 6), tilt=-2)
        status_x = self.trophy_key_save.right + 16
        self.trophy_key_status = launcher.text(status_x, y + 14, '', HINT_FONT, MUTED, 'w',
                                               width=x + w - 22 - status_x)
        launcher.text(x + 22, y + 38, launcher.fit(t("Your own PS4's trophy key, as shadPS4 uses (32 hex digits): it "
                                                     "gives trophies their names. LBPPC never ships it or asks for it "
                                                     "online."), w - 44), HINT_FONT, MUTED, 'nw')
        self.show_trophy_key_state()

    def toggle_trophy_key_shown(self):
        self.trophy_key_shown = not self.trophy_key_shown
        self.trophy_key_entry.configure(show='' if self.trophy_key_shown else '*')
        self.scene.itemconfigure(self.trophy_key_link, text=t('Hide') if self.trophy_key_shown else t('Show'))

    def show_trophy_key_state(self, saved=False):
        """The status for the key in keys.json, checked against the game's trophy file (trophies.check_key)."""
        state = trophy_key_state(self.launcher.settings.get('game'))
        text, colour = {
            'fits': (t('Trophy names: on'), GOOD),
            'none': (t('No key: trophies still unlock, without names'), MUTED),
            'wrong': (t("This key doesn't open your game's trophy file"), ERROR),
            'unknown': (t('Key saved. It is checked once your game is set up.'), MUTED),
        }[state]
        if saved and state == 'fits' and self.launcher.process:
            text = t('Trophy names: on from the next time you press Play.')
        self.scene.itemconfigure(self.trophy_key_status, text=text, fill=colour)

    def save_trophy_key(self):
        ok, result = store_trophy_key(self.trophy_key.get())  # the setup's Trophies step saves the same way
        if not ok:
            self.scene.itemconfigure(self.trophy_key_status, fill=ERROR, text=result)
            return
        self.trophy_key.set(result)
        self.launcher.focus_set()
        self.show_trophy_key_state(saved=True)

    def refresh(self):
        """'Frame generation's frames too' only does something with recording on and frame generation on."""
        reason = None
        if not self.ini.on.get('recording'):
            reason = t('Needs video recording')
        elif self.launcher.settings.get('frame_gen', 'off') == 'off':
            reason = t('Frame generation is off')
        self.ini.set_enabled('record_generated', reason)

    def show_more(self, more):
        moved = more != self.more_shown
        self.more_shown = more
        for item in self.scene.find_withtag('counter:more'):
            self.scene.itemconfigure(item, state='normal' if more and self.page_shown() else 'hidden')
        extra = self.more_rows * self.ROW
        if moved:
            delta = extra if more else -extra
            self.scene.move('extras:below', 0, delta)
            self.scene.move(self.counter_hint, 0, delta)
            self.trophy_key_save.cy += delta  # a Tab redraws itself at its own centre
        height = self.counter_h + (extra if more else 0)
        self.scene.image('panel:counter', theme.panel(self.w, height, t('Stats')), self.x, self.y)
        self.scene.itemconfigure(self.more_link, text=t('Fewer items') if more else
                                 t('More items ({count})', count=len(LO.COUNTER_MORE)))

    def page_shown(self):
        return getattr(self.launcher, 'page', None) == 'extras'

    def toggle_more(self):
        self.show_more(not self.more_shown)

    def show(self, shown):
        for item in self.items:
            self.scene.itemconfigure(item, state='normal' if shown else 'hidden')
        if shown:
            self.show_more(self.more_shown)
            self.refresh()
            self.show_trophy_key_state()  # the game folder may have changed since


def tk_key_name(event):
    """input.ini's name for a Tk key press, or None."""
    if os.name == 'nt' and event.keycode in WINDOWS_KEYPAD:
        return WINDOWS_KEYPAD[event.keycode]
    keysym = event.keysym
    if keysym in TK_KEYS:
        return TK_KEYS[keysym]
    if keysym.startswith('KP_') and keysym[3:].isdigit():
        return f'kp{keysym[3:]}'
    if re.fullmatch(r'F([1-9]|1[0-2])', keysym):
        return keysym.lower()
    if len(keysym) == 1 and keysym.isascii() and keysym.isalnum():
        return keysym.lower()
    return None


class ControlsPage:
    """The Controls page (in place of the Game page's panels): how the game uses the mouse, and the keys, mouse
    buttons and controller buttons of each game button. Every change is written to input.ini at once
    (input_settings.py); F8 in the game reloads it."""

    ROW = 36
    COLUMNS = (250, 410, 580)  # second key, controller: x of each column in the list
    CELL_W = 150

    def __init__(self, launcher, x, y, w, h):
        self.launcher, self.scene = launcher, launcher.scene
        self.model = input_settings.InputSettings.load(INPUT_INI)
        self.capturing = None   # (output, slot) while waiting for a key
        self.confirm_reset = False
        self.items = []         # the page's canvas items, hidden with the page
        scene = self.scene
        before = set(scene.find_all())
        mouse_h = 176 if input_settings.MOUSE_SUPPORTED else -12
        half = (w - 40) // 2 - 10
        right = x + 20 + half + 20
        if input_settings.MOUSE_SUPPORTED:
            self.mouse_panel(x, y, w, mouse_h, half, right)

        # merge M-R11: Controllers (lbppc.ini, the in-game menu's Controls and Players pages' names): background input,
        # the Create mouse, motion sensitivity. Each player's controller needs the connected ones: in the game.
        cy0 = y + mouse_h + 12
        pads_h = 44 + 4 * 38 + 40  # four switches, a two-line hint
        scene.image('panel:pads', theme.panel(w, pads_h, t('Controllers')), x, cy0)
        self.pads_status = launcher.text(x + 22, cy0 + pads_h - 42, t(LO.CONTROLLERS_HINT), HINT_FONT, MUTED, 'nw',
                                         width=w - 44)
        self.ini = IniSwitches(launcher, self.pads_status, changed=lambda _key: self.coop_hint())
        for index, (key, title, on) in enumerate(LO.CONTROLS):
            self.ini.switch(key, x + 20, cy0 + 44 + index * 38, t(title), on)
        # The Create mouse online (0.2.0-beta1, Ethan): a short note beside it while Online is ticked (refresh).
        mouse_row = cy0 + 44 + [key for key, _title, _on in LO.CONTROLS].index('mouse_create') * 38
        self.mouse_online_hint = launcher.text(x + 215, mouse_row - 5, '', HINT_FONT, WARN, 'nw',
                                               width=right - x - 230)
        # Local co-op: on / off (lbppc.ini local_coop), no count to choose; a further controller joins in the game with
        # Options / Start (src/runtime_pad.c). What the switch does now is beside it (coop_hint).
        coop_row = cy0 + 44 + [key for key, _title, _on in LO.CONTROLS].index('local_coop') * 38
        self.coop_text = launcher.text(x + 215, coop_row - 5, '', HINT_FONT, MUTED, 'nw', width=w - 235)
        launcher.label('label:gyro', right, cy0 + 83, t('Motion sensitivity'))
        try:
            gyro = float(self.ini.values.get('gyro_sensitivity', '1'))
        except ValueError:
            gyro = 1.0
        lo, hi = LO.GYRO_RANGE
        self.gyro = Slider(scene, right + 160, cy0 + 93, half - 160, lo, hi, 0.0 if gyro <= 0 else min(max(gyro, lo), hi),
                           lambda value: self.ini.save('gyro_sensitivity', f'{value:.2f}'), off=True)
        self.refresh()

        # Buttons
        by = cy0 + pads_h + 12
        bh = h - (by - y)
        scene.image('panel:buttons', theme.panel(w, bh, t('Buttons')), x, by)
        self.reset_link = launcher.text(x + w - 20, by + 21, t('Reset to defaults'), ('Segoe UI Semibold', 10),
                                        theme.hex_colour((200, 225, 150)), 'e')
        scene.tag_bind(self.reset_link, '<Button-1>', lambda _e: self.reset())
        scene.tag_bind(self.reset_link, '<Enter>', lambda _e: scene.configure(cursor='hand2'))
        scene.tag_bind(self.reset_link, '<Leave>', lambda _e: scene.configure(cursor=''))
        mouse = input_settings.MOUSE_SUPPORTED
        for column, title in zip((x + 14 + 12,) + tuple(x + 14 + c for c in self.COLUMNS),
                                 (t('Game button'), t('Key or mouse') if mouse else t('Key'), t('Second key'),
                                  t('Controller'))):
            launcher.text(column, by + 46, title, ('Segoe UI Semibold', 9), MUTED)
        self.status = launcher.text(x + 20, by + bh - 22,
                                    t('Click a key, then press the new key or mouse button. Right-click a key to clear '
                                      'it.') if mouse else
                                    t('Click a key, then press the new key. Right-click a key to clear it.'),
                                    HINT_FONT, MUTED, 'w', width=w - 40)
        self.list = Scene(launcher, w - 28, bh - 104)
        self.list.configure(bg=FriendsPanel.LIST_BG)
        scene.widget(self.list, x + 14, by + 66, w - 28, bh - 104)
        self.list.bind('<Enter>', lambda _e: self.list.bind_all('<MouseWheel>', self.wheel))
        self.list.bind('<Leave>', lambda _e: self.list.unbind_all('<MouseWheel>'))
        self.pad_boxes = {}
        self.draw_list()
        self.update_mouse_hint()
        self.items = [item for item in scene.find_all() if item not in before]

    # Local co-op

    def coop_hint(self):
        """What Local co-op does now, beside its switch; greyed while a tester's LBPPC_LOCAL_PLAYERS (beta.env) decides."""
        fixed = os.environ.get('LBPPC_LOCAL_PLAYERS') or beta_env().get('LBPPC_LOCAL_PLAYERS')
        reason = t('Set by LBPPC_LOCAL_PLAYERS={value} (beta.env)', value=fixed) if fixed else None
        self.ini.set_enabled('local_coop', reason)
        self.scene.itemconfigure(self.coop_text, text=reason or t(LO.LOCAL_COOP_HINT[self.ini.on['local_coop']]),
                                 fill=WARN if reason else MUTED)

    # Mouse

    def refresh(self):
        """The Create mode mouse works online too (0.2.0-beta1, Ethan; it writes the cursor into this PC's game, so
        co-op could go out of step: a note says so while Online is ticked). LBPPC_MOUSE_FREECAM_OFFLINE_ONLY=1 or
        LBPPC_MOUSE_ONLINE=0 (beta.env) keep it offline only."""
        def switch(name):
            return os.environ.get(name) or beta_env().get(name)
        allowed = switch('LBPPC_MOUSE_ONLINE') != '0' and switch('LBPPC_MOUSE_FREECAM_OFFLINE_ONLY') != '1'
        online = hasattr(self.launcher, 'online') and self.launcher.online.get()
        self.ini.set_enabled('mouse_create', t('Offline only (beta.env)') if online and not allowed else None)
        self.scene.itemconfigure(self.mouse_online_hint,
                                 text=t('Online: new, tell us if co-op goes out of step') if online and allowed else '')
        self.coop_hint()

    def mouse_panel(self, x, y, w, mouse_h, half, right):
        launcher, scene = self.launcher, self.scene
        scene.image('panel:mouse', theme.panel(w, mouse_h, t('Mouse')), x, y)
        launcher.label('label:mouse_mode', x + 20, y + 44, t('Mouse in the game'))
        names = [t(name) for _value, name in input_settings.MOUSE_MODES]
        self.mouse_mode = tk.StringVar(value=t(dict(input_settings.MOUSE_MODES)[self.model.mouse_mode]))
        box = ttk.Combobox(launcher, textvariable=self.mouse_mode, values=names, state='readonly', font=UI_FONT,
                           style='Night.TCombobox')
        box.bind('<<ComboboxSelected>>', lambda _e: (self.mouse_changed(), launcher.selection_clear()))
        scene.widget(box, x + 20, y + 66, half, 28)
        launcher.label('label:speed', right, y + 44, t('Sensitivity'))
        self.speed = Slider(scene, right + 8, y + 80, half - 8, *input_settings.SPEED_RANGE, self.model.speed,
                            self.speed_changed)
        launcher.label('label:vertical', x + 20, y + 106, t('Up and down, compared with sideways'))
        self.vertical = Slider(scene, x + 28, y + 142, half - 8, *input_settings.VERTICAL_RANGE, self.model.vertical,
                               self.vertical_changed)
        self.invert_at = (right, y + 130)
        self.invert_box = scene.image('invert:box', theme.checkbox(self.model.invert_y), *self.invert_at)
        scene.tag_bind(self.invert_box, '<Button-1>', lambda _e: self.toggle_invert())
        launcher.label('label:invert', right + 30, y + 131, t('Invert up and down'))
        self.mouse_hint = launcher.text(right + 2, y + 156, '', HINT_FONT, MUTED, 'nw', width=half)

    def update_mouse_hint(self):
        if not input_settings.MOUSE_SUPPORTED:
            return
        mode = self.model.mouse_mode
        text = {'off': t('The game does not use the mouse.'),
                'touchpad': t('F7 captures it. Wheel resizes, Ctrl + wheel rotates.')}.get(
                    mode, t('F7 in the game captures the mouse and frees it.'))
        self.scene.itemconfigure(self.mouse_hint, text=text)

    def mouse_changed(self):
        self.model.mouse_mode = next(value for value, name in input_settings.MOUSE_MODES
                                     if t(name) == self.mouse_mode.get())
        self.update_mouse_hint()
        self.save(t('Mouse: {mode}.', mode=self.mouse_mode.get()))

    def speed_changed(self, value):
        self.model.speed = value
        self.save(t('Sensitivity {value}x.', value=f'{self.model.speed:.2f}'))

    def vertical_changed(self, value):
        self.model.vertical = value
        self.save(t('Up and down sensitivity {value}x of sideways.', value=f'{value:.2f}'))

    def toggle_invert(self):
        self.model.invert_y = not self.model.invert_y
        self.scene.image('invert:box', theme.checkbox(self.model.invert_y), *self.invert_at)
        self.save(t('Up and down inverted.') if self.model.invert_y else t('Up and down not inverted.'))

    # Saving

    def set_status(self, text, colour=MUTED):
        self.scene.itemconfigure(self.status, text=text, fill=colour)

    def save(self, done):
        try:
            self.model.save(INPUT_INI)
        except OSError as error:
            self.set_status(t('input.ini could not be saved: {error}', error=error), ERROR)
            return
        if self.launcher.process:
            done += ' ' + t('Press F8 in the game to use it now.')
        self.set_status(done, GOOD)

    def reset(self):
        if not self.confirm_reset:
            self.confirm_reset = True
            self.scene.itemconfigure(self.reset_link, text=t('Reset everything? Click again'), fill=ERROR)
            self.launcher.after(4000, self.cancel_reset)
            return
        self.cancel_reset()
        self.model = input_settings.InputSettings()
        if input_settings.MOUSE_SUPPORTED:
            self.mouse_mode.set(dict(input_settings.MOUSE_MODES)[self.model.mouse_mode])
            self.speed.value, self.vertical.value = self.model.speed, self.model.vertical
            self.speed.draw()
            self.vertical.draw()
            self.scene.image('invert:box', theme.checkbox(self.model.invert_y), *self.invert_at)
            self.update_mouse_hint()
        self.draw_list()
        self.save(t('Controls reset to the defaults.'))

    def cancel_reset(self):
        self.confirm_reset = False
        self.scene.itemconfigure(self.reset_link, text=t('Reset to defaults'), fill=theme.hex_colour((200, 225, 150)))

    # The list of buttons

    def wheel(self, event):
        if not self.capturing:
            self.list.yview_scroll(-event.delta // 120, 'units')

    def draw_list(self):
        view = self.list
        view.delete('all')
        for box in self.pad_boxes.values():
            box.destroy()
        self.pad_boxes = {}
        pad_labels = [t('None')] + [t(input_settings.PAD_LABELS[name]) for name in input_settings.PAD_BUTTONS +
                                    input_settings.PAD_HALF_AXES]
        pad_names = [None] + input_settings.PAD_BUTTONS + input_settings.PAD_HALF_AXES
        for row, (output, label, hint) in enumerate(input_settings.ACTIONS):
            y = 6 + row * self.ROW
            cy = y + self.ROW // 2 - 3
            if row % 2:
                view.create_rectangle(0, y - 2, int(view['width']), y + self.ROW - 4, fill='#141a2b', outline='')
            item = view.create_text(12, cy, text=t(label), anchor='w', font=('Segoe UI Semibold', 10), fill=TEXT)
            if hint:
                view.create_text(view.bbox(item)[2] + 8, cy, text=t(hint), anchor='w', font=HINT_FONT, fill=MUTED)
            for slot in (0, 1):
                self.draw_cell(output, slot, y)
            if output in input_settings.STICK_OUTPUTS:
                view.create_text(self.COLUMNS[2] + 6, cy, text=t('The stick itself'), anchor='w', font=HINT_FONT,
                                 fill=MUTED)
                continue
            current = self.model.pad[output][0] if self.model.pad[output] else None
            var = tk.StringVar(value=pad_labels[pad_names.index(current)] if current in pad_names else current)
            box = ttk.Combobox(self.list, textvariable=var, values=pad_labels, state='readonly', font=UI_FONT,
                               style='Night.TCombobox', height=16)
            box.bind('<<ComboboxSelected>>', lambda _e, o=output, v=var: self.pad_changed(o, pad_names[
                pad_labels.index(v.get())], v.get()))
            view.create_window(self.COLUMNS[2], y + 2, window=box, anchor='nw', width=self.CELL_W + 20, height=26)
            self.pad_boxes[output] = box
        view.configure(scrollregion=(0, 0, int(view['width']), 12 + len(input_settings.ACTIONS) * self.ROW))

    def draw_cell(self, output, slot, y):
        view = self.list
        tag = f'cell:{output}:{slot}'
        view.delete(tag)
        names = self.model.keys[output]
        capturing = self.capturing == (output, slot)
        name = names[slot] if slot < len(names) else None
        if slot == 1 and len(names) == 0 and not capturing:
            return  # a second key only once there is a first
        x = self.COLUMNS[slot]
        view.create_rectangle(x, y + 2, x + self.CELL_W, y + 28, fill=theme.FIELD, width=2 if capturing else 1,
                              outline=theme.hex_colour(theme.ORANGE) if capturing else theme.FIELD_EDGE, tags=(tag,))
        text = t('Press a key...') if capturing else input_settings.key_label(name) if name else t('Add')
        view.create_text(x + self.CELL_W // 2, y + 15, text=text, font=UI_FONT, tags=(tag,),
                         fill=theme.hex_colour(theme.ORANGE) if capturing else TEXT if name else MUTED)
        view.tag_bind(tag, '<ButtonRelease-1>', lambda _e: self.start_capture(output, slot))
        view.tag_bind(tag, '<Button-3>', lambda _e: self.clear(output, slot))
        view.tag_bind(tag, '<Enter>', lambda _e: view.configure(cursor='hand2'))
        view.tag_bind(tag, '<Leave>', lambda _e: view.configure(cursor=''))

    def row_y(self, output):
        return 6 + [o for o, _l, _h in input_settings.ACTIONS].index(output) * self.ROW

    def label_of(self, output):
        return t(next(label for o, label, _h in input_settings.ACTIONS if o == output))

    def pad_changed(self, output, name, shown):
        self.model.set_pad(output, name)
        self.launcher.selection_clear()
        self.save(t('{action}: {button} on the controller.', action=self.label_of(output), button=shown))

    def clear(self, output, slot):
        if self.capturing:
            return
        self.model.clear_key(output, slot)
        self.draw_list_row(output)
        self.save(f'{self.label_of(output)}: key cleared.')

    def draw_list_row(self, output):
        for slot in (0, 1):
            self.draw_cell(output, slot, self.row_y(output))

    # Waiting for the new key

    def start_capture(self, output, slot):
        if self.capturing:
            return
        self.capturing = (output, slot)
        self.draw_list_row(output)
        self.set_status(t('Press the new key or mouse button for {action} (Esc cancels).', action=self.label_of(output)),
                        theme.hex_colour(theme.ORANGE))
        root = self.launcher
        root.after(80, lambda: (root.bind_all('<KeyPress>', self.key_pressed), root.bind_all(
            '<ButtonPress>', self.mouse_pressed), root.bind_all('<MouseWheel>', self.wheel_pressed)))

    def stop_capture(self):
        output = self.capturing[0]
        self.capturing = None
        for sequence in ('<KeyPress>', '<ButtonPress>', '<MouseWheel>'):
            self.launcher.unbind_all(sequence)
        self.draw_list_row(output)

    def key_pressed(self, event):
        if event.keysym == 'Escape':
            self.stop_capture()
            self.set_status(t('Not changed.'))
            return 'break'
        name = tk_key_name(event)
        if not name:
            self.set_status(t('That key ({key}) cannot be used. Press another, or Esc.', key=event.keysym), ERROR)
            return 'break'
        self.assign(name)
        return 'break'

    def mouse_pressed(self, event):
        name = TK_MOUSE.get(event.num) if input_settings.MOUSE_SUPPORTED else None
        if name:
            self.assign(name)
        return 'break'

    def wheel_pressed(self, event):
        if input_settings.MOUSE_SUPPORTED:
            self.assign('mousewheelup' if event.delta > 0 else 'mousewheeldown')
        return 'break'

    def assign(self, name):
        output, slot = self.capturing
        if name in input_settings.RESERVED_KEYS:
            self.set_status(t('{key} {what} in the game. Press another key, or Esc.', key=input_settings.key_label(name),
                              what=t(input_settings.RESERVED_KEYS[name])), ERROR)
            return
        self.stop_capture()
        moved = self.model.bind_key(output, slot, name)
        self.draw_list_row(output)
        if moved:
            self.draw_list_row(moved)
        label = input_settings.key_label(name)
        self.save(t('{key} moved from {old} to {new}.', key=label, old=self.label_of(moved), new=self.label_of(output))
                  if moved else t('{action}: {key}.', action=self.label_of(output), key=label))


class FriendsPanel:
    """The player's shadNet friends, beside the settings: a name to send a request to, then the requests to answer,
    the friends (online first), and the requests sent, each in its own card. Friends are the players who may join
    this player's game (signaling_handler.cpp's join protection).

    shadNet takes one sign-in per account, so the list signs in only for a moment (to read or change it) and never
    while the game runs; Play waits for a sign-in in progress."""

    REFRESH_MS = 60000
    RETRY_MS = 20000  # after a failed sign-in, before any succeeded
    # shadNet's "signed in already" (error 6): the server still holds the game's session that just closed (it drops a
    # stale one after about 75 s). Tried again quietly every ALREADY_IN_RETRY_MS for ALREADY_IN_QUIET_S first.
    ALREADY_IN_RETRY_MS = 5000
    ALREADY_IN_QUIET_S = 90
    # shadNet's answers that trying again cannot change: too many wrong passwords (4), no such account (7), wrong
    # password (8). The list does not sign in again by itself after one (#80: every quiet retry with the saved wrong
    # password counted as another wrong one, so the 15-minute lock never ended), only when the account changes, the
    # game closes or the player adds or removes a friend. Not even after the lock: a saved wrong password would lock
    # it again.
    REFUSED_CODES = (4, 7, 8)
    LIST_BG = '#0f1320'  # the panel's colour over the felt
    SECTIONS = (('received', N_('Friend requests'), theme.ORANGE), ('friends', N_('Friends'), theme.GREEN),
                ('sent', N_('Sent requests'), theme.GREY))

    def __init__(self, launcher, x, y, w, h):
        self.launcher, self.scene = launcher, launcher.scene
        self.busy = self.paused = False
        self.friends = None
        self.signed_in_as = None
        self.already_in_since = None  # time.monotonic() of the first "signed in already" in a row
        self.refused = None  # the account shadNet refused (REFUSED_CODES): no quiet sign-ins for it
        self.tabs, self.confirm = [], None
        self.scene.image('panel:friends', theme.panel(w, h, t('Friends')), x, y)
        self.add_name = tk.StringVar()
        self.add_button = Tab(self.scene, t('Add'), self.send_request, x + w - 18, y + 61, 'e', size=14, tilt=3)
        entry = field(launcher, self.add_name)
        entry.bind('<Return>', lambda _e: self.send_request())
        self.scene.widget(entry, x + 20, y + 46, w - 40 - self.add_button.width - 14, 30)
        self.status = self.scene.create_text(x + 21, y + 84, anchor='nw', font=HINT_FONT, fill=MUTED, width=w - 42,
                                             text=t('Add a friend by their online name.'))
        self.list = Scene(launcher, w - 28, h - 206)
        self.list.configure(bg=self.LIST_BG)
        self.list_w = w - 28
        self.scene.widget(self.list, x + 14, y + 112, w - 28, h - 206)
        # Under the list, for players with nobody to add yet
        self.scene.create_text(x + 21, y + h - 72, anchor='w', font=HINT_FONT, fill=MUTED, width=w - 42,
                               text=t('Find people to play with, get help and hear about updates:'))
        self.discord = Tab(self.scene, t('Join the Discord'), lambda: webbrowser.open(DISCORD), x + w / 2, y + h - 34,
                           size=17, pad=(18, 10), tilt=-3, fill=BLURPLE)
        self.discord.move(x + w / 2 - self.discord.width / 2, y + h - 34)
        self.list.bind('<Enter>', lambda _e: self.list.bind_all('<MouseWheel>', self.wheel))
        self.list.bind('<Leave>', lambda _e: self.list.unbind_all('<MouseWheel>'))
        self.draw()
        launcher.after(300, self.account_changed)
        launcher.after(self.REFRESH_MS, self.tick)

    # The account and when to sign in

    TOKEN_MARKER = object()  # in account() when signed in through lbppc.com: run() swaps in a fresh token

    def account(self):
        """(shadNet server, name, password), or None with the reason shown."""
        settings = self.launcher.settings
        auth = self.launcher.auth
        try:
            server = online_accounts.server_endpoints(settings['server'])['shadnet']
            if auth.signed_in:
                # A marker, not the token: tokens change, the account doesn't (run() fetches the token).
                return server, auth.username or '', self.TOKEN_MARKER
            online_accounts.check_name_and_password(settings['online_name'], settings['password'])
        except online_accounts.AccountError:
            return None
        return server, settings['online_name'], settings['password']

    def account_changed(self, force=False):
        account = self.account()
        if not account:
            self.friends, self.signed_in_as = None, None
            self.draw()
            self.set_status(t('Add a friend by their online name.'), MUTED)
            return
        if force or account != self.signed_in_as:
            self.reload()

    def tick(self):
        if self.account() and not self.paused:  # signed in or not yet: a failed first sign-in is tried again too
            self.run(None, quiet=True)
        self.launcher.after(self.REFRESH_MS, self.tick)

    def game_running(self, running):
        self.paused = running
        if running:
            self.set_status(t('The list updates again when the game closes.'), MUTED)
        self.draw()
        if not running:
            self.reload()

    def set_status(self, text, colour):
        self.scene.itemconfigure(self.status, text=text, fill=colour)

    def run(self, action, done_text=None, quiet=False):
        """`action(session)` on a fresh signed-in session, off the window's thread; the list is redrawn after."""
        account = self.account()
        if self.busy or self.paused or not account or (quiet and account == self.refused):
            if not account and action:
                self.set_status(t('Create an account (Online, on the left) to add friends.'), ERROR)
            return
        self.busy = True
        if not quiet:
            self.set_status(t('Working...') if action else t('Signing in...'), MUTED)
        result = {}

        def work():
            client = f'LBPPC {VERSION} launcher'
            try:
                login = account
                if login[2] is self.TOKEN_MARKER:
                    login = (login[0], login[1], self.launcher.auth.game_password())
                if action:
                    with online_accounts.ShadnetSession(*login, client) as session:
                        action(session)
                with online_accounts.ShadnetSession(*login, client) as session:
                    result['friends'] = session.friends
            except (online_accounts.AccountError, lbppc_signin.SignInError) as error:
                result['error'] = str(error)
                result['code'] = getattr(error, 'code', None)
            except Exception as error:  # noqa: BLE001 - anything else must not leave the list stuck "Signing in..."
                result['error'] = t('Signing in failed: {error}', error=error or type(error).__name__)

        def finished():
            if thread.is_alive():
                self.launcher.after(150, finished)
                return
            self.busy = False
            if result.get('code') == online_accounts.ALREADY_SIGNED_IN and not action:
                now = time.monotonic()
                if self.already_in_since is None:
                    self.already_in_since = now
                if now - self.already_in_since < self.ALREADY_IN_QUIET_S:
                    # The game's session is still on the server for a minute after it closes: no error yet.
                    self.launcher.after(self.ALREADY_IN_RETRY_MS, lambda: self.paused or self.run(None, quiet=True))
                    return
            else:
                self.already_in_since = None
            if result.get('code') in self.REFUSED_CODES:
                self.refused = account
                self.set_status(result.get('error', t('Signing in failed.')), ERROR)
                return
            if 'error' in result or 'friends' not in result:
                self.set_status(result.get('error', t('Signing in failed.')), ERROR)
                if not self.signed_in_as:  # never signed in yet: tried again shortly, not only at the next refresh
                    self.launcher.after(self.RETRY_MS, lambda: self.signed_in_as or self.run(None, quiet=True))
                return
            self.friends, self.signed_in_as, self.refused = result['friends'], account, None
            self.draw()
            if done_text:
                self.set_status(done_text, GOOD)
            elif not quiet or self.scene.itemcget(self.status, 'fill') == ERROR:
                self.set_status(t('Signed in as {name}.', name=account[1]), MUTED)

        thread = threading.Thread(target=work, daemon=True)
        thread.start()
        self.launcher.after(150, finished)

    def reload(self):
        self.run(None)

    def send_request(self):
        other = self.add_name.get().strip()
        account = self.account()
        if not re.fullmatch(online_accounts.NAME_PATTERN, other) or (account and other.lower() == account[1].lower()):
            self.set_status(t('Type another player\'s online name.'), ERROR)
            return
        self.add_name.set('')
        self.run(lambda session: session.add(other), t('Request sent to {name}. They show as a friend once they '
                                                       'accept.', name=other))

    # The list

    def wheel(self, event):
        if self.list.bbox('all') and self.list.bbox('all')[3] > self.list.winfo_height():
            self.list.yview_scroll(-event.delta // 120, 'units')

    def link(self, x, y, text, command, colour=MUTED):
        """A quiet text button (Decline, Cancel, Remove), right-aligned at x."""
        item = self.list.create_text(x, y, text=text, anchor='e', font=('Segoe UI Semibold', 9), fill=colour)
        self.list.tag_bind(item, '<Enter>', lambda _e: (self.list.itemconfigure(item, fill=TEXT),
                                                        self.list.configure(cursor='hand2')))
        self.list.tag_bind(item, '<Leave>', lambda _e: (self.list.itemconfigure(item, fill=colour),
                                                        self.list.configure(cursor='')))
        self.list.tag_bind(item, '<Button-1>', lambda _e: command())
        return self.list.bbox(item)[0]

    def remove_friend(self, other):
        """Removing a friend asks once more: the first click turns the link into "Remove?"."""
        if self.confirm == other:
            self.confirm = None
            self.run(lambda session: session.remove(other), t('Removed {name}.', name=other))
        else:
            self.confirm = other
            self.draw()
            self.launcher.after(4000, lambda: self.confirm == other and (setattr(self, 'confirm', None), self.draw()))

    def draw(self):
        view = self.list
        for tab in self.tabs:
            tab.forget()
        self.tabs = []
        view.delete('all')
        view.images.clear()
        view.configure(cursor='')
        w, y = self.list_w, 0
        if self.friends is None:
            message = t('Create an account (Online, on the left) and your friends show here: requests to answer, '
                        'friends, and requests you sent.') if not self.account() else t('Signing in...')
            view.create_text(w // 2, 40, text=message, width=w - 40, justify='center', font=HINT_FONT, fill=MUTED)
            return
        friends = self.friends
        rows = {'received': [(name, None) for name in friends.received],
                'friends': sorted(friends.friends, key=lambda f: (not f[1], f[0].lower())),
                'sent': [(name, None) for name in friends.sent]}
        for key, title, accent in self.SECTIONS:
            items = rows[key]
            if not items and key != 'friends':
                continue  # requests show only when there are some
            empty = not items
            height = 38 + (62 if empty else 36 * len(items)) + 6
            view.image(f'card:{key}', theme.card(w, height, accent), 0, y)
            heading = f'{t(title).upper()}  ({len(items)})'
            if key == 'friends' and items:
                heading += '   ' + t('{count} online', count=sum(1 for _n, online in items if online))
            view.create_text(18, y + 20, text=heading, anchor='w', font=('Segoe UI Semibold', 10),
                             fill=theme.hex_colour(accent) if key != 'sent' else MUTED)
            row_y = y + 38
            if empty:
                view.create_text(18, row_y + 26, anchor='w', width=w - 34, font=HINT_FONT, fill=MUTED,
                                 text=t('No friends yet. Type a friend\'s online name above and press Add; once '
                                        'they accept, they show here and can join your game.'))
            for name, online in items:
                cy = row_y + 16
                right = w - 14
                if key == 'received':
                    accept = Tab(view, t('Accept'), lambda o=name: self.run(lambda s: s.add(o),
                                                                            t('You and {name} are friends.', name=o)),
                                 right, cy, 'e', size=12, pad=(9, 7))
                    self.tabs.append(accept)
                    self.link(accept.cx - accept.width / 2 - 12, cy, t('Decline'),
                              lambda o=name: self.run(lambda s: s.remove(o), t('Declined {name}.', name=o)))
                    view.create_text(18, cy, text=name, anchor='w', font=('Segoe UI Semibold', 10), fill=TEXT)
                elif key == 'friends':
                    dot = GOOD if online else '#5a6278'
                    view.create_oval(18, cy - 5, 28, cy + 5, fill=dot, outline='')
                    label = view.create_text(36, cy - 1, text=name, anchor='w', font=('Segoe UI Semibold', 10),
                                             fill=TEXT)
                    view.create_text(view.bbox(label)[2] + 8, cy, text=t('online') if online else t('offline'), anchor='w',
                                     font=('Segoe UI', 8), fill=GOOD if online else MUTED)
                    if self.confirm == name:
                        self.link(right, cy, t('Remove?'), lambda o=name: self.remove_friend(o), ERROR)
                    else:
                        self.link(right, cy, t('Remove'), lambda o=name: self.remove_friend(o))
                else:
                    view.create_text(18, cy, text=name, anchor='w', font=UI_FONT, fill=MUTED)
                    self.link(right, cy, t('Cancel'), lambda o=name: self.run(
                        lambda s: s.remove(o), t('Cancelled the request to {name}.', name=o)))
                row_y += 36
            y += height + 12
        view.configure(scrollregion=(0, 0, w, max(y, 1)))
        if self.paused:
            for tab in self.tabs:
                tab.set_enabled(False)


def run_script(argv):
    """LBPPC.exe --script <file.py> [args]: runs a Python script of the package (run.py, scripts/, tools/) with the
    Python frozen into LBPPC.exe, so players need no Python of their own."""
    import runpy
    path = Path(argv[0]).resolve()
    sys.argv = [str(path), *argv[1:]]
    sys.path.insert(0, str(path.parent))
    runpy.run_path(str(path), run_name='__main__')


if __name__ == '__main__':
    if len(sys.argv) > 2 and sys.argv[1] == '--script':
        run_script(sys.argv[2:])
    elif len(sys.argv) > 3 and sys.argv[1] == '--apply-update':
        updater.run_apply(sys.argv[2:])  # the new version, from out/update/staging, installing itself
    else:
        # The launcher at the screen's size (ui_scale.py).
        ui_scale.install(ui_scale.choose(WIDTH, Launcher.HEIGHT))
        Launcher(direct='--play' in sys.argv[1:]).mainloop()
