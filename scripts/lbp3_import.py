# SPDX-License-Identifier: GPL-3.0-or-later
"""Import from a LittleBigPlanet 3 PC install (merge step I2, PLAN section 4).

The player picks that install's folder. Copied: its saves (user/savedata: the same layout as ours, src/runtime_savedata.c)
into the save folder in use, after a backup of ours (scripts/save_backup.py); its lbp3.ini beside lbppc.ini, whose keys
lbppc.ini lacks are added (scripts/lbp3_ini_import.py, never overwriting ours); its trophy unlocks (user/trophy/*.txt),
where ours has none for that set. Not copied: shader and pipeline caches (other versions), online_id (accounts are ours),
keys of any kind (trophy key, keys.json).

Their settings and saves live in data\\ beside their launcher, or in the install folder itself (LBP3_DATA_DIR unset).
"""

import shutil
from pathlib import Path

import lbp3_ini_import
import save_backup


def find(install):
    """Their data folder's files: {'ini': Path|None, 'savedata': Path|None, 'trophy': Path|None}; all None when the
    folder holds no LittleBigPlanet 3 PC data."""
    install = Path(install)
    found = {'ini': None, 'savedata': None, 'trophy': None}
    for data in (install / 'data', install):
        if found['ini'] is None and (data / 'lbp3.ini').is_file():
            found['ini'] = data / 'lbp3.ini'
        saves = data / 'user' / 'savedata'
        if found['savedata'] is None and saves.is_dir() and any(saves.iterdir()):
            found['savedata'] = saves
        trophy = data / 'user' / 'trophy'
        if found['trophy'] is None and trophy.is_dir() and any(trophy.glob('*.txt')):
            found['trophy'] = trophy
    return found


def import_install(install, data_dir, user_dir, save_dir=None, now=None):
    """Copies what find() found. Returns a list of short lines saying what was done (empty: nothing to import)."""
    found = find(install)
    data_dir, user_dir = Path(data_dir), Path(user_dir)
    save_dir = Path(save_dir) if save_dir else user_dir / 'savedata'
    done = []
    if found['savedata'] is not None:
        if made := save_backup.backup(save_dir, now=now):
            done.append(f'backup of the saves in use: {made.name}')
        save_dir.mkdir(parents=True, exist_ok=True)
        count = 0
        for item in found['savedata'].iterdir():
            target = save_dir / item.name
            if item.is_dir():
                shutil.copytree(item, target, dirs_exist_ok=True)
            else:
                shutil.copy2(item, target)
            count += 1
        done.append(f'saves: {count} copied')
    if found['ini'] is not None:
        shutil.copy2(found['ini'], data_dir / 'lbp3.ini')
        added = lbp3_ini_import.import_ini(data_dir / 'lbp3.ini', data_dir / 'lbppc.ini')
        done.append(f'settings: {len(added or [])} added from lbp3.ini')
    if found['trophy'] is not None:
        ours = user_dir / 'trophy'
        ours.mkdir(parents=True, exist_ok=True)
        copied = 0
        for unlocks in found['trophy'].glob('*.txt'):
            if not (ours / unlocks.name).exists():
                shutil.copy2(unlocks, ours / unlocks.name)
                copied += 1
        done.append(f'trophies: {copied} set(s) copied')
    return done
