# SPDX-License-Identifier: GPL-2.0-or-later
"""LittleBigPlanet 3 PC's variable names (LBP3_*) in LBPPC. From LittleBigPlanet 3 PC (sethlikepie, Emre_exe;
scripts/lbp3_compat.py), adapted.

LBP3_X sets BB_X when X is a name LBPPC inherited, LBPPC_X otherwise, or nothing for the few the table marks as not
mapped (lbp3_env_aliases.py, made by tools/merge/env_aliases.py), unless the new name is set already. The LBP3_X
variable is removed either way, so the game (src/runtime_env_compat.c does the same for starts without run.py) and
its child processes see one name.
"""
import os

from lbp3_env_aliases import ALIASES

PREFIX = 'LBP3_'


def lbppc_name(suffix):
    """(name LBP3_<suffix> stands for, or None; why)."""
    name, reason = ALIASES.get(suffix.upper(), (None, None))
    if reason is None:
        return 'LBPPC_' + suffix.upper(), 'new name'
    return name, reason


def map_lbp3_environment(env=None):
    """Returns (mapped "old->new" pairs, ignored entries); env is changed in place (os.environ by default)."""
    env = os.environ if env is None else env
    mapped, ignored = [], []
    for old in sorted(n for n in env if n.upper().startswith(PREFIX) and len(n) > len(PREFIX)):
        new, reason = lbppc_name(old[len(PREFIX):])
        if new is None:
            ignored.append(f'{old} is not used ({reason})')
        elif new in env:
            ignored.append(f'{old} is ignored, set: {new}')
        else:
            env[new] = env[old]
            mapped.append(f'{old}->{new}')
        del env[old]
    return mapped, ignored


def report_lbp3_environment(env=None):
    """map_lbp3_environment with its log lines."""
    mapped, ignored = map_lbp3_environment(env)
    if mapped:
        print('Compat: LittleBigPlanet 3 PC variables mapped: ' + ', '.join(mapped), flush=True)
    if ignored:
        print('Compat: LittleBigPlanet 3 PC variables: ' + ', '.join(ignored), flush=True)
    return mapped, ignored
