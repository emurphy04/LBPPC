# SPDX-License-Identifier: GPL-3.0-or-later
"""The frame rate limit at start (merge steps S2/S3; LittleBigPlanet 3 PC's 60 fps, src/runtime_lbp3_60fps.c).

lbppc.ini frame_rate_limit: 60 when the line is absent (LBPPC's default since 0.2.0; Ethan), 30 = the original game,
31..1000 a cap in presents per second, 0 = match the display, -1 = unlimited. Anything but 30 installs their
extra-frame hooks for this session (LBPPC_60FPS=<mode>), paces the game on 60 Hz vblanks (as their port does:
BB_VBLANK_HZ=60, no present-thread limit, the game's own flip rate) instead of LBPPC's 480 Hz vblank with a 30 FPS
limit, which would hold every second flip of a pass.

Online (BB_ONLINE=1) the limit is the same as offline since 0.2.0 (Ethan tested co-op at 60: "works like a charm").
LBPPC_60FPS_ONLINE=0 brings back the old rule (online sessions stay at 30).
LBPPC_FRAME_RATE_LIMIT set by a tester is a session override (the in-game menu's later choice is still saved).
"""

from pathlib import Path

DEFAULT_MODE = '23'  # their default (lbp3_settings.h lbp3_60fps_mode: X, the full interpolation)
DEFAULT_LIMIT = 60   # frame_rate_limit when lbppc.ini has no line (BbSettings::FrameRateDefault)
MOUSE_CREATE_DEFAULT = '1'  # mouse_create when lbppc.ini has no line (0.2.0-beta2; BbSettings::Values::mouse_create)


def online_at_30(env: dict) -> bool:
    """LBPPC_60FPS_ONLINE=0: online sessions stay at 30 (the rule before 0.2.0)."""
    return env.get('LBPPC_60FPS_ONLINE', '') == '0'


def offline_only(env: dict) -> bool:
    """LBPPC_MOUSE_FREECAM_OFFLINE_ONLY=1: the Create mouse, the free camera and teleport stay off online (the rule
    before 0.2.0; M-R17, Ethan: the free camera on online by default)."""
    return env.get('LBPPC_MOUSE_FREECAM_OFFLINE_ONLY', '') == '1'


def mouse_online(env: dict) -> bool:
    """The Create mouse online too (0.2.0-beta1, Ethan). It writes the cursor into this PC's game only, which could
    put lockstep co-op out of step: LBPPC_MOUSE_ONLINE=0, or LBPPC_MOUSE_FREECAM_OFFLINE_ONLY=1 (with the free
    camera), keeps it offline only (the runtime checks it too: src/runtime_lbp3_mouse.c). Teleport has its own rule
    (offline unless LBPPC_TELEPORT_ONLINE=1: runtime_lbp3_60fps.c tp_online_blocked)."""
    return env.get('LBPPC_MOUSE_ONLINE', '') != '0' and not offline_only(env)

# The slow-PC start-up rule (merge M-R7, LBPPC_60FPS_SLOW_START=1, off by default; E8): the game writes this file next
# to lbppc.ini during a 60 fps session (gpu/shim/lbp3_frame_rate.cpp). A session on the same GPU (BB_GPU_ID) that
# stepped the game under SLOW_STEPS times a second over at least SLOW_WINDOWS 5 s windows starts the next one at 30.
HISTORY = 'frame_rate_history.txt'
SLOW_STEPS = 25.0
SLOW_WINDOWS = 6


def slow_history(path: Path, gpu_id: str):
    """The last 60 fps session's steps a second when the start-up rule applies to it, else None."""
    values = {}
    try:
        for line in path.read_text(encoding='utf-8', errors='replace').splitlines():
            key, sep, value = line.partition('=')
            if sep and not key.startswith('#'):
                values[key.strip()] = value.strip()
        steps = float(values.get('steps_per_s', ''))
        windows = int(values.get('windows', '0'))
    except (OSError, ValueError):
        return None
    if values.get('gpu_id', '') != gpu_id or windows < SLOW_WINDOWS or steps >= SLOW_STEPS:
        return None
    return steps


def normalize(limit: int) -> int:
    """As BbSettings::NormalizeFrameRateLimit: 30, 31..1000, 0 or -1."""
    if limit == 0:
        return 0
    if limit < 0:
        return -1
    return min(max(limit, 30), 1000)


def read_key(ini: Path, name: str, fallback: str) -> str:
    """One lbppc.ini value (the last line wins, as the game reads it)."""
    found = fallback
    try:
        for line in ini.read_text(encoding='utf-8', errors='replace').splitlines():
            key, sep, value = line.partition('=')
            if sep and key.strip() == name:
                found = value.strip()
    except OSError:
        pass
    return found


def read_limit(ini: Path) -> int:
    """frame_rate_limit from lbppc.ini; DEFAULT_LIMIT (60) when absent, unreadable or not a number."""
    try:
        return normalize(int(read_key(ini, 'frame_rate_limit', str(DEFAULT_LIMIT))))
    except ValueError:
        return DEFAULT_LIMIT


def apply(env: dict, ini: Path) -> str:
    """Sets the session's frame rate variables in env (before the 30 FPS defaults are set); returns a log line."""
    if env.get('LBPPC_FRAME_RATE_LIMIT'):
        try:
            limit = normalize(int(env['LBPPC_FRAME_RATE_LIMIT']))
        except ValueError:
            limit = 30
    else:
        limit = read_limit(ini)
    # run.py turns these into BB_ONLINE=1 later; any of them means an online session.
    online = env.get('BB_ONLINE') == '1' or bool(env.get('BB_SHADNET_NPID')) or bool(env.get('LBPPC_NP_USER'))
    if limit != 30 and online and online_at_30(env):
        env['LBPPC_FRAME_RATE_LIMIT'] = '30'
        return f'Frame rate: limit {limit} kept at 30 online (LBPPC_60FPS_ONLINE=0)'
    if limit == 30 or env.get('LBPPC_60FPS') == '0':
        return ''
    # Frame generation adds its frames between the drawn ones (merge M-R11, Ethan: both together). Their rule (never
    # both; frame generation wins and the game keeps LBPPC's 30 FPS pacing) only with LBPPC_60FPS_WITH_FG=0.
    frame_gen = env.get('BB_FRAME_GEN') or read_key(ini, 'frame_gen', 'off')
    if frame_gen != 'off' and env.get('LBPPC_60FPS_WITH_FG') == '0':
        env['LBPPC_FRAME_RATE_LIMIT'] = '30'
        return f'Frame rate: limit {limit} off while frame generation ({frame_gen}) is on'
    if env.get('LBPPC_60FPS_SLOW_START') == '1' and not env.get('LBPPC_FRAME_RATE_LIMIT'):
        steps = slow_history(ini.parent / HISTORY, env.get('BB_GPU_ID', ''))
        if steps is not None:
            env['LBPPC_FRAME_RATE_LIMIT'] = '30'
            env['LBPPC_60FPS_SLOW_STARTED'] = f'{steps:.1f}'
            return (f'Frame rate: limit {limit} started at 30: the last 60 fps session on this PC ran {steps:.1f} game '
                    f'steps a second (under {SLOW_STEPS}; LBPPC_60FPS_SLOW_START)')
    env['LBPPC_FRAME_RATE_LIMIT'] = str(limit)
    env.setdefault('LBPPC_60FPS', DEFAULT_MODE)
    if online and offline_only(env):
        # The 60 fps hooks bring the free camera's (and teleport's, the Create mouse's) with them. Ethan: all three
        # online too; LBPPC_MOUSE_FREECAM_OFFLINE_ONLY=1 keeps them off online, as before (src/runtime_lbp3_60fps.c,
        # LBP3_FREECAM=0). A tester's LBPPC_FREECAM is kept.
        env.setdefault('LBPPC_FREECAM', '0')
    with_fg = f', frame generation {frame_gen} too' if frame_gen != 'off' else ''
    # Assigned, not defaulted: the launcher always sets LBPPC's 30 FPS pacing (BB_VBLANK_HZ=0, BB_FPS_LIMIT=30 from
    # its latency setting), which would hold every second flip of a pass. LBPPC_FRAME_RATE_PACING=keep leaves them.
    if env.get('LBPPC_FRAME_RATE_PACING') != 'keep':
        env['BB_VBLANK_HZ'] = '60'
        env['BB_FPS_LIMIT'] = '0'
    return f'Frame rate: limit {limit}, extra frames on (mode {env["LBPPC_60FPS"]}){with_fg}'


def online(env: dict) -> bool:
    """As apply(): run.py turns these into BB_ONLINE=1 later."""
    return env.get('BB_ONLINE') == '1' or bool(env.get('BB_SHADNET_NPID')) or bool(env.get('LBPPC_NP_USER'))


def create_mouse(env: dict, ini: Path) -> str:
    """merge M-R11: the Create mode mouse (lbppc.ini mouse_create=1: the launcher's Controls page, the menu's Controls
    page) runs on LittleBigPlanet 3 PC's camera hooks. A session with the extra frames has them; one at 30 installs
    them only with LBPPC_FREECAM=1 (src/runtime_lbp3_60fps.c fc_install_standalone), set here. Online too since
    0.2.0-beta1 (Ethan; mouse_online); LBPPC_MOUSE_ONLINE=0 or LBPPC_MOUSE_FREECAM_OFFLINE_ONLY=1 keep it offline only.
    A tester's LBPPC_FREECAM is kept. No mouse_create line: on (the default since 0.2.0-beta2, Ethan;
    BbSettings::Values::mouse_create)."""
    if read_key(ini, 'mouse_create', MOUSE_CREATE_DEFAULT) != '1':
        return ''
    if online(env) and not mouse_online(env):
        return 'Create mode mouse: offline only (LBPPC_MOUSE_ONLINE=0 or LBPPC_MOUSE_FREECAM_OFFLINE_ONLY=1)'
    if 'LBPPC_FREECAM' in env:
        return ''
    env['LBPPC_FREECAM'] = '1'
    return 'Create mode mouse: on (its hooks installed for this session)'


SAFE_START = 'LBPPC_SAFE_START'


def safe_start(env: dict) -> str:
    """LBPPC_SAFE_START=1: the launcher's "Start once with safe settings" (offered after the game closed unexpectedly):
    this start runs at 30 FPS without the extra frames (LBPPC_FRAME_RATE_LIMIT=30, a session limit the game never
    saves) and with frame generation off (BB_FRAME_GEN=off). lbppc.ini isn't written, so the next start has the saved
    settings again. One exception, in the game's code (bbport_settings.cpp Save): BB_FRAME_GEN is an override the menu
    shows as the current value, so a player who changes some other setting in the in-game menu during this start saves
    frame_gen=off with it. Set after beta.env's switches, so it wins over theirs for this start. Returns the log line,
    or ''."""
    if env.get(SAFE_START) != '1':
        return ''
    env['LBPPC_FRAME_RATE_LIMIT'] = '30'
    env['BB_FRAME_GEN'] = 'off'
    return 'Safe start: extra frames and frame generation off for this start (the saved settings are unchanged)'


# Every variable session() sets or reads that a start can change (merge M-R11: the menu's Apply and restart).
SESSION_KEYS = ('LBPPC_FRAME_RATE_LIMIT', 'LBPPC_60FPS', 'LBPPC_60FPS_SLOW_STARTED', 'BB_VBLANK_HZ', 'BB_FPS_LIMIT',
                'BB_LOW_LATENCY', 'LBPPC_FREECAM')


def session(env: dict, ini: Path, base: dict = None) -> str:
    """apply(), then LBPPC's 30 FPS pacing for what it left unset (low latency, a 480 Hz vblank, the 30 FPS limit).
    With `base` (the environment before the first start's session()), the frame rate keys are taken from it first, so a
    restart from the in-game menu (run.py) uses the frame rate the menu saved in lbppc.ini, not the first start's."""
    if base is not None:
        for name in SESSION_KEYS:
            if name in base:
                env[name] = base[name]
            else:
                env.pop(name, None)
    line = apply(env, ini)
    env.setdefault('BB_LOW_LATENCY', 'on')
    env.setdefault('BB_VBLANK_HZ', '0')
    env.setdefault('BB_FPS_LIMIT', '30')
    mouse = create_mouse(env, ini)
    return '\n'.join(part for part in (line, mouse) if part)
