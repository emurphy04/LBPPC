# SPDX-License-Identifier: GPL-2.0-or-later
"""Files in the game's own folders, handled from outside its sandbox without following a link it left there.

The game writes its saves, temp0, trophy and the other folders runtime_sandbox_prepare lists from inside its sandbox,
so it can leave a symbolic link there (on Windows also a junction). The launcher and run.py work on those folders
with the player's own rights: writing, copying or deleting through such a link would reach the player's other files.
These never go through one: a link is left out, or removed itself, never what it points to.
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
    """Whether path and each folder between root and it are not links (those that exist). Root itself is trusted."""
    path, root = Path(os.path.abspath(path)), Path(os.path.abspath(root))
    try:
        parts = path.relative_to(root).parts
    except ValueError:
        return False
    for i in range(1, len(parts) + 1):
        if is_link(root.joinpath(*parts[:i])):
            return False
    return True


def remove(path):
    """Deletes a file or folder without following any link in it: a link goes, never what it points to."""
    path = Path(path)
    if is_link(path):
        try:
            os.unlink(path)
        except OSError:
            os.rmdir(path)  # a junction
        return
    if not path.is_dir():
        path.unlink(missing_ok=True)
        return
    with os.scandir(path) as entries:
        for entry in entries:
            remove(entry.path)
    os.rmdir(path)


def copy_file(source, dest):
    """Copies a file to dest; a link at dest is removed first, not written through."""
    if is_link(dest):
        remove(dest)
    shutil.copy2(source, dest, follow_symlinks=False)


def copy_tree(source, target):
    """Copies the real files and folders under source into target (made, or merged into); links in source are left
    out, links in target replaced."""
    if is_link(target):
        remove(target)
    os.makedirs(target, exist_ok=True)
    with os.scandir(source) as entries:
        for entry in entries:
            if is_link(entry.path):
                continue
            dest = os.path.join(target, entry.name)
            if entry.is_dir(follow_symlinks=False):
                copy_tree(entry.path, dest)
            elif entry.is_file(follow_symlinks=False):
                if os.path.isdir(dest) and not is_link(dest):
                    remove(dest)
                copy_file(entry.path, dest)
