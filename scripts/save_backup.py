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
from pathlib import Path
import shutil
import sys

KEEP = 10
STAMP = '%Y%m%d-%H%M%S'


def backups_dir(save_dir):
    """The backups of the savedata folder `save_dir`."""
    return Path(save_dir).parent / 'savedata_backups'


def list_backups(save_dir):
    """Backup names, newest first."""
    root = backups_dir(save_dir)
    return sorted((p.name for p in root.iterdir() if p.is_dir()), reverse=True) if root.is_dir() else []


def _has_saves(save_dir):
    return save_dir.is_dir() and any(p.is_file() for p in save_dir.rglob('*'))


def _prune(save_dir, keep=KEEP):
    for name in list_backups(save_dir)[keep:]:
        shutil.rmtree(backups_dir(save_dir) / name, ignore_errors=True)


def _copy(save_dir, now):
    save_dir = Path(save_dir)
    if not _has_saves(save_dir):
        return None
    root = backups_dir(save_dir)
    root.mkdir(parents=True, exist_ok=True)
    base = (now or datetime.datetime.now()).strftime(STAMP)
    target, n = root / base, 2
    while target.exists():
        target, n = root / f'{base}-{n}', n + 1
    shutil.copytree(save_dir, target)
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
    staging = save_dir.with_name(save_dir.name + '.restoring')
    shutil.rmtree(staging, ignore_errors=True)
    shutil.copytree(source, staging)
    shutil.rmtree(save_dir, ignore_errors=True)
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
