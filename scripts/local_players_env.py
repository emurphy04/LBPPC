# SPDX-License-Identifier: GPL-3.0-or-later
"""Local co-op at the game's start (run.py). Since 2026-12-01 there is no count to choose: the game lets up to 4
players join, a further controller with Options / Start (src/runtime_pad.c), as on a PS4.

The launcher's old "Players on this PC" box (#45) wrote lbppc.ini `local_players`. That line is now ignored (only
named in the log): read as a fixed count it would keep a player who once chose 2 on the old behaviour for ever, with
no box left to change it, and as a cap it would quietly stop a third friend from joining.

LBPPC_LOCAL_PLAYERS stays a tester's switch (beta.env, the shell): set, the game uses the old fixed count instead
(1 = one player only, no joining; 2..4 = each further controller is another player as soon as it is connected).
"""

from pathlib import Path

NAME = 'LBPPC_LOCAL_PLAYERS'
KEY = 'local_players'
SWITCH = 'local_coop'  # 0 = off; no line = on (BbSettings::Values::local_coop)
MAX_PLAYERS = 4  # runtime_pad.c MAX_PLAYERS


def read_players(ini: Path, wanted: str = KEY):
    """lbppc.ini's old local_players line (the last one wins, as the game reads the file) as written, or None.
    `wanted`: another key's line the same way."""
    found = None
    try:
        for line in ini.read_text(encoding='utf-8', errors='replace').splitlines():
            key, sep, value = line.partition('=')
            if sep and key.strip() == wanted:
                found = value.strip()
    except OSError:
        pass
    return found


def session(env: dict, ini: Path, base: dict = None) -> str:
    """Keeps a tester's LBPPC_LOCAL_PLAYERS from `base` (the environment before any session, default env itself) and
    otherwise removes it, so the game joins players with a press; the log line."""
    base = env if base is None else base
    if base.get(NAME):
        env[NAME] = base[NAME]
        return f'Players on this PC: {base[NAME]}, fixed ({NAME})'
    env.pop(NAME, None)
    old = read_players(ini)
    note = f' (lbppc.ini {KEY}={old} ignored)' if old is not None else ''
    # The on / off switch (launcher and in-game menu). The game reads the line itself and the menu changes it live, so
    # nothing goes into the environment: only the log says how the session starts.
    if read_players(ini, SWITCH) == '0':
        return f'Local co-op: off (lbppc.ini {SWITCH}=0), one player{note}'
    return f'Local co-op: up to {MAX_PLAYERS} players, a further controller joins with Options / Start{note}'
