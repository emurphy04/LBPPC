# SPDX-License-Identifier: GPL-2.0-or-later
"""Files in the game's own folders, handled from outside its sandbox without following a link it left there.

The game writes its saves, temp0, trophy and the other folders runtime_sandbox_prepare lists from inside its sandbox,
so it can leave a symbolic link there (on Windows also a junction). The launcher and run.py work on those folders
with the player's own rights: writing, copying or deleting through such a link would reach the player's other files.
These never go through one: a link is left out, or removed itself, never what it points to.

The folders directly in the user folder (savedata, saves, trophy, savedata_backups) are not the game's to make: it
writes in them, not beside them. A link there is the player's own (saves kept on another drive or in a synced
folder) and is followed.

Walks keep their own list of folders instead of recursing: a folder tree the game made thousands deep must not stop
the launcher or run.py (RecursionError) before the game starts.
"""
import os
from pathlib import Path
import shutil
import stat


def is_link(path):
    """A symbolic link, junction or other reparse point (not followed)."""
    try:
        info = os.lstat(path)
    except OSError:
        return False
    return stat.S_ISLNK(info.st_mode) or bool(getattr(info, 'st_file_attributes', 0) &
                                               getattr(stat, 'FILE_ATTRIBUTE_REPARSE_POINT', 0))


def real_dir(path):
    return not is_link(path) and Path(path).is_dir()


def no_links(path, root):
    """Whether no folder between root and path, nor path itself, is a link the game could have left: the folders
    directly in root are the player's (see above), deeper ones are checked. False when path is not under root."""
    path, root = Path(os.path.abspath(path)), Path(os.path.abspath(root))
    try:
        parts = path.relative_to(root).parts
    except ValueError:
        return False
    for i in range(2, len(parts) + 1):
        if is_link(root.joinpath(*parts[:i])):
            return False
    return True


def _unlink_entry(path):
    if is_link(path):
        try:
            os.unlink(path)
        except OSError:
            os.rmdir(path)  # a junction
    else:
        os.unlink(path)


def clear(folder):
    """Deletes what a folder holds, the folder itself kept, without following any link in it."""
    folders, emptied = [str(folder)], []
    while folders:
        current = folders.pop()
        emptied.append(current)
        with os.scandir(current) as entries:
            for entry in entries:
                if not is_link(entry.path) and entry.is_dir(follow_symlinks=False):
                    folders.append(entry.path)
                else:
                    _unlink_entry(entry.path)
    for current in reversed(emptied[1:]):  # the deepest first
        os.rmdir(current)


def remove(path):
    """Deletes a file or folder without following any link in it: a link goes, never what it points to."""
    path = Path(path)
    if is_link(path) or not path.is_dir():
        if os.path.lexists(path):
            _unlink_entry(path)
        return
    clear(path)
    os.rmdir(path)


def walk_files(folder):
    """The real files under folder (links and what they point to left out), as paths."""
    folders = [str(folder)]
    while folders:
        with os.scandir(folders.pop()) as entries:
            for entry in entries:
                if is_link(entry.path):
                    continue
                if entry.is_dir(follow_symlinks=False):
                    folders.append(entry.path)
                elif entry.is_file(follow_symlinks=False):
                    yield entry.path


def copy_file(source, dest):
    """Copies a file's contents to dest; a link at dest is removed first, not written through. A source that is a
    link is copied as the file it points to (the player chose it), never as a link."""
    if is_link(dest):
        remove(dest)
    shutil.copy2(source, dest)


def copy_tree(source, target, target_trusted=False):
    """Copies the real files and folders under source into target (made, or merged into); links in source are left
    out, links in target replaced. target_trusted: target itself may be a link (the player's), followed."""
    pairs = [(str(source), str(target))]
    while pairs:
        source_dir, target_dir = pairs.pop()
        if is_link(target_dir) and not (target_trusted and target_dir == str(target)):
            remove(target_dir)
        os.makedirs(target_dir, exist_ok=True)
        with os.scandir(source_dir) as entries:
            for entry in entries:
                if is_link(entry.path):
                    continue
                dest = os.path.join(target_dir, entry.name)
                if entry.is_dir(follow_symlinks=False):
                    pairs.append((entry.path, dest))
                elif entry.is_file(follow_symlinks=False):
                    if os.path.isdir(dest) and not is_link(dest):
                        remove(dest)
                    copy_file(entry.path, dest)
