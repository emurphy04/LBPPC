#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Backups of the game's saves before every start, and their restore (from LittleBigPlanet 3 PC, sethlikepie and
Emre_exe, scripts/save_backup.py; adapted for LBPPC's save files).

A save file's savedata folder (save_files.py: <user>/savedata for Main, <user>/saves/<name>/savedata for the others)
is copied to the savedata_backups folder beside it: <user>/savedata_backups/<time> for Main (the folder LittleBigPlanet
3 PC uses, so its backups appear here after an import of its user folder), <user>/saves/<name>/savedata_backups/<time>
for the others. run.py makes one before every start; the launcher's Saves page lists them and restores one. A restore
first backs up the current saves, so it can always be undone. The newest KEEP stay.

Not these: user/save_backups/<time>, where an import (save_import.py) moves the saves it replaces.

usage: python scripts/save_backup.py <savedata folder> [--list | --restore <name>]
"""
import datetime
import os
from pathlib import Path
import sys

import safe_paths

KEEP = 10
STAMP = '%Y%m%d-%H%M%S'


def backups_dir(save_dir):
    """The backups of the savedata folder `save_dir`."""
    return Path(save_dir).parent / 'savedata_backups'


# The game writes its savedata folder (and, for the other save files, the folder its backups are in) from inside its
# sandbox, so it can leave a link there (safe_paths.py): a link to the player's documents copied into a backup and
# restored into savedata would hand those files to the game, and a link deleted as a backup must not take its target
# with it. Main's savedata and savedata_backups sit directly in the user folder, where the game makes nothing: a link
# there is the player's (saves on another drive, in a synced folder) and is followed. The other save files' folders
# are in saves/, which the game writes: links there are not.
_is_link = safe_paths.is_link
_remove, _copy_tree = safe_paths.remove, safe_paths.copy_tree


def _in_saves(save_dir):
    """Another save file's folder (<user>/saves/<name>/savedata, save_files.py): inside the game's saves/."""
    return Path(save_dir).parent.parent.name == 'saves'


def _usable_dir(path, save_dir):
    """A folder to work in: a real one, or for Main's save folder and its backups also a link the player made."""
    return safe_paths.real_dir(path) or (not _in_saves(save_dir) and Path(path).is_dir())


def _remove_quietly(path):
    try:
        _remove(path)
    except OSError:
        pass


def list_backups(save_dir):
    """Backup names, newest first."""
    root = backups_dir(save_dir)
    if not _usable_dir(root, save_dir):
        return []
    return sorted((p.name for p in root.iterdir() if safe_paths.real_dir(p)), reverse=True)


def _has_saves(save_dir):
    """A real file somewhere under it (links in it left out)."""
    return _usable_dir(save_dir, save_dir) and next(safe_paths.walk_files(save_dir), None) is not None


def _prune(save_dir, keep=KEEP):
    for name in list_backups(save_dir)[keep:]:
        _remove_quietly(backups_dir(save_dir) / name)


def _copy(save_dir, now):
    save_dir = Path(save_dir)
    if not _has_saves(save_dir):
        return None
    root = backups_dir(save_dir)
    if _is_link(root) and not _usable_dir(root, save_dir):
        raise OSError(f'{root} is a link, not a folder: no backup made')
    root.mkdir(parents=True, exist_ok=True)
    base = (now or datetime.datetime.now()).strftime(STAMP)
    target, n = root / base, 2
    while os.path.lexists(target):
        target, n = root / f'{base}-{n}', n + 1
    _copy_tree(save_dir, target)
    return target


def backup(save_dir, now=None, keep=KEEP):
    """Copies the savedata folder; returns the new backup folder, or None when there is nothing to save."""
    made = _copy(save_dir, now)
    if made:
        _prune(save_dir, keep)
    return made


def restore(save_dir, name, now=None):
    """Replaces the savedata folder with backup `name`; returns the backup of the saves it replaced."""
    if not name or name not in list_backups(save_dir):
        raise ValueError(f'No save backup named {name!r}')
    save_dir = Path(save_dir)
    source = backups_dir(save_dir) / name
    # Pruning waits until the copy is done: the restored backup may be the oldest one.
    safety = _copy(save_dir, now)
    if _is_link(save_dir) and _usable_dir(save_dir, save_dir):
        # The player's link (Main's saves elsewhere): it stays, what it holds is replaced.
        safe_paths.clear(save_dir)
        _copy_tree(source, save_dir, target_trusted=True)
    else:
        staging = save_dir.with_name(save_dir.name + '.restoring')
        if os.path.lexists(staging):
            _remove_quietly(staging)
        _copy_tree(source, staging)
        if os.path.lexists(save_dir):
            _remove_quietly(save_dir)
        staging.rename(save_dir)
    _prune(save_dir)
    return safety


def main(argv):
    if len(argv) < 2:
        print(__doc__.strip().splitlines()[-1])
        return 2
    save_dir = Path(argv[1])
    if len(argv) == 2:
        made = backup(save_dir)
        print(f'Saves backed up to {made}' if made else 'No saves to back up')
    elif argv[2] == '--list':
        for name in list_backups(save_dir):
            print(name)
    elif argv[2] == '--restore' and len(argv) == 4:
        safety = restore(save_dir, argv[3])
        print(f'Restored {argv[3]}' + (f'; the saves it replaced are in {safety}' if safety else ''))
    else:
        print(__doc__.strip().splitlines()[-1])
        return 2
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
