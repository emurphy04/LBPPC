"""The "What's new" card after an update: when to show it, and what it says. Pure logic (no Tk), for the launcher and
its tests.

The notes are launcher/assets/whats_new.json, shipped with the launcher: {"<version>": ["short line", ...]}, at most
MAX_LINES lines a version (the release notes in docs/releases/ are long and are not shipped with the program). The
card is shown once per version, the first time a launcher of that version starts on a player's settings
(user/launcher.json's whats_new_seen holds the last version shown or skipped):
- no launcher.json before this start: a first install, never shown (the version is recorded);
- launcher.json without whats_new_seen: it was written by a launcher from before this card (0.2.0 or older), so this
  is an update: shown;
- whats_new_seen older than this version: shown; the same version, or a newer one (an older version put back): not.
An update that kept files the player had put in LBPPC's program folders (scripts/updater.py, user/kept-after-update/)
says where they are on the same card.
"""
import json
from pathlib import Path
import re
import sys

MAX_LINES = 6
# launcher/assets in a checkout; frozen, PyInstaller's folder (packaging: --add-data launcher/assets), as lbppc_theme.ASSETS.
NOTES = Path(getattr(sys, '_MEIPASS', Path(__file__).resolve().parent)) / 'assets' / 'whats_new.json'


def version_tuple(text):
    """As updater.version_tuple: a test build (0.2.1-beta1) sorts before its release (0.2.1)."""
    match = re.search(r'(\d+)\.(\d+)\.(\d+)(-)?', text or '')
    if not match:
        return (0, 0, 0, 0)
    return tuple(int(part) for part in match.groups()[:3]) + (-1 if match.group(4) else 0,)


def load(path=NOTES):
    """The notes by version; {} when the file is missing or unreadable (nothing is shown then)."""
    try:
        data = json.loads(Path(path).read_text(encoding='utf-8'))
    except (OSError, ValueError):
        return {}
    return data if isinstance(data, dict) else {}


def lines(notes, version):
    """The lines for `version` (a test build 0.2.1-beta1 uses 0.2.1's when it has none of its own), at most
    MAX_LINES, only non-empty text."""
    found = notes.get(version)
    if found is None:
        found = notes.get(re.sub(r'-.*$', '', version or ''), [])
    if not isinstance(found, list):
        return []
    return [str(line).strip() for line in found if str(line).strip()][:MAX_LINES]


def decide(seen, version, had_settings):
    """'show' (the card, then record), 'record' (only remember this version) or 'nothing'. `seen`: launcher.json's
    whats_new_seen ('' when it has none); `had_settings`: launcher.json was there before this launcher started."""
    if seen == version:
        return 'nothing'
    if not seen:
        return 'show' if had_settings else 'record'
    return 'show' if version_tuple(seen) < version_tuple(version) else 'record'


def kept_folder(kept, data):
    """The folder an update kept the player's files in, shown from the LBPPC folder ('user/kept-after-update/...'),
    never with the full path (a Windows user name); '' when there is none."""
    if not kept:
        return ''
    path = Path(kept)
    try:
        return path.resolve().relative_to(Path(data).resolve()).as_posix()
    except (OSError, ValueError):
        parts = path.parts
        if 'user' in parts:
            return '/'.join(parts[parts.index('user'):])
        return path.name
