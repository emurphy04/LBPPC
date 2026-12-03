"""Checks a player's LittleBigPlanet 3 folder against a known-good copy: every file of the game and its 1.28 update by
name, size and SHA-256 (scripts/data/lbp3-1.28-us.json.gz, made from a complete, untouched copy). The list holds no
game content, only these fingerprints.

- quick check: every file is there at the right size (a second: a missing or cut-short file, a copy of another
  version);
- full check: every byte read and hashed (about a minute for the 14 GB: a damaged or modified file).

sce_sys is left out: its files depend on the account and the tool the game was extracted with.

Executables (eboot.bin, .prx, .sprx) are kept by dumps either in the PS4's own wrapper (made by different tools,
so of different sizes) or as a plain ELF: the same code, a different file. Each one's list entry also has a
fingerprint of the code the game loads (its loaded segments, the same in every form), so any form passes: the same
reading the game's loader does (prepare.parse_self). When the code differs, the list's per-block fingerprints of each
segment say how (another version, or a few places changed) for the log. The European edition has the same eboot.bin
and modules.

What is required, and what only noted (decided per file from what the game reads):
- required: the executables, the .farc archives, the chunk and GUID maps, and every other game file: missing, the
  wrong size or changed, the game fails or misbehaves, so Set up stops and the launcher warns;
- voices in a language other than English (gamedata/audio/.../<language>/): copies are found without some of them
  (#15, #51: 3,702 French and Portuguese voice files), and the game only reads them when it is played in that
  language (and then speaks English where a recording is missing, run.py #35). Noted, never an error;
- not read by LBPPC: sce_discmap.plt and sce_discmap_patch.plt (the PS4's disc-install maps: LBPPC answers the game's
  disc-map calls itself, runtime_services.c). Not checked;
- edition files (the European copy's own voices, sku.txt, SPU plugins, maps): checked only for being there.

On Linux a file whose name differs only in capital letters from the game's is found, and said: Windows doesn't
tell them apart, Linux does.

usage: python scripts/game_files.py <game folder> [--update <update folder>] [--full] [--strict]
       (--strict: voice files count as problems too, and every problem is listed: for support)
       python scripts/game_files.py --make <known-good game folder>     (writes the list)
       python scripts/game_files.py --add-code <the same folder>        (adds the executables' code fingerprints)
"""
import gzip
import hashlib
import json
import os
from pathlib import Path
import struct
import sys

try:  # the launcher's language (launcher/i18n.py); run on its own, English
    from i18n import t
except ImportError:
    def t(text, **fields):
        return text.format(**fields) if fields else text

HERE = Path(sys.executable).resolve().parent / 'scripts' if getattr(sys, 'frozen', False) \
    else Path(__file__).resolve().parent
MANIFEST = HERE / 'data' / 'lbp3-1.28-us.json.gz'
SKIP = ('sce_sys', 'app/sce_sys')  # per account / per extraction tool
# Not read by LBPPC at all (see the top): never checked, whatever their size.
UNUSED = ('sce_discmap.plt', 'sce_discmap_patch.plt')
# Files that differ by edition. The list is the US copy's; the European one (CUSA00063 1.28) has the same eboot,
# modules and .farc files, but its own French (France) and some Portuguese voice files, sku.txt, FMOD SPU plugins,
# chunk maps and disc maps. These are checked only for being there.
REGION_FILES = {'CUSA00063': ('gamedata/audio/french/', 'gamedata/audio/dialogue/french/',
                              'gamedata/audio/dialogue/dlc/dccomics/french/',
                              'gamedata/audio/lbp3/dialogue/languages/french/',
                              'gamedata/audio/lbp3/dialogue/languages/portuguese/', 'gamedata_orbis/sku.txt',
                              'gamedata_orbis/spu/', 'output/', 'sce_discmap.plt', 'sce_discmap_patch.plt')}
# Voice folders in a language other than English (as quit_menu.VOICE_LANGUAGES): any folder of that name under
# gamedata/audio. Their files are noted when missing or different, never an error.
VOICE_LANGUAGES = {'arabic': 'Arabic', 'braz_portuguese': 'Brazilian Portuguese', 'danish': 'Danish',
                   'dutch': 'Dutch', 'finnish': 'Finnish', 'french': 'French', 'german': 'German',
                   'italian': 'Italian', 'latam_spanish': 'Latin American Spanish', 'norwegian': 'Norwegian',
                   'polish': 'Polish', 'portuguese': 'Portuguese', 'russian': 'Russian', 'spanish': 'Spanish',
                   'swedish': 'Swedish'}


def skipped(rel):
    rel = rel.lower()
    return any(rel == s or rel.startswith(s + '/') for s in SKIP)


def voice_language(rel):
    """The language of a voice file (French...), or None for any other file."""
    parts = rel.lower().split('/')
    if parts[:2] != ['gamedata', 'audio']:
        return None
    return next((VOICE_LANGUAGES[p] for p in parts[2:-1] if p in VOICE_LANGUAGES), None)


def unused(rel):
    return rel.lower() in UNUSED


def sfo_title(path):
    """TITLE_ID of a param.sfo, or ''."""
    try:
        data = Path(path).read_bytes()
        magic, _version, keys, values, count = struct.unpack_from('<4sIIII', data, 0)
        if magic != b'\0PSF':
            return ''
        for i in range(count):
            key, _fmt, size, _capacity, offset = struct.unpack_from('<HHIII', data, 20 + i * 16)
            if data[keys + key:data.index(b'\0', keys + key)] == b'TITLE_ID':
                return data[values + offset:values + offset + size].rstrip(b'\0').decode('ascii')
    except (OSError, ValueError, struct.error, UnicodeDecodeError):
        pass
    return ''


def edition(folder):
    """The game folder's TITLE_ID from its param.sfo, or ''. Wherever extraction tools put it: sce_sys, or an Sc0
    inside the folder or beside it (PkgEditor's Image0 and Sc0), as game_setup.Folder reads it."""
    folder = Path(folder)
    for system in (folder / 'sce_sys', folder / 'Sc0', folder / 'sc0', folder.parent / 'Sc0', folder.parent / 'sc0'):
        title = sfo_title(system / 'param.sfo')
        if title:
            return title
    return ''


EXECUTABLE = ('eboot.bin', '.prx', '.sprx')
LOADED = (1, 2, 0x61000000, 0x61000010)  # PT_LOAD, PT_DYNAMIC, the PS4's dynamic and relro segments
BLOCK = 64 << 10  # per-block fingerprints of each loaded segment, to say where a different executable differs
SELF_MAGIC = b'O\x15=\x1d'


def executable(rel):
    return rel.lower().endswith(EXECUTABLE)


def loaded_segments(path):
    """[(type, vaddr, bytes)] of the segments the game loads, read as the game's loader reads the file (a PS4
    wrapper or a plain ELF). ValueError when it can't be read that way; ImportError without prepare.py."""
    try:
        import prepare
    except ImportError:  # run with scripts/ not on the path (python -I, another folder's script)
        sys.path.insert(0, str(HERE))
        import prepare
    try:
        elf, _header, ph, _segments, _missing = prepare.parse_self(Path(path).read_bytes())
    except struct.error as error:
        raise ValueError(f'cut short ({error})') from error
    return [(p['type'], p['vaddr'], bytes(elf[p['offset']:p['offset'] + p['filesz']]))
            for p in ph if p['type'] in LOADED and p['filesz']]


def code_fingerprint(path):
    """SHA-256 of the segments the game loads (in program-header order, with their addresses), whether the file is
    the PS4 wrapper or a plain ELF; None if it is neither."""
    try:
        segments = loaded_segments(path)
    except (OSError, ValueError, ImportError):
        return None
    digest = hashlib.sha256()
    for kind, vaddr, data in segments:
        digest.update(struct.pack('<IQQ', kind, vaddr, len(data)))
        digest.update(data)
    return digest.hexdigest()


def block_fingerprints(path):
    """[[type, vaddr, size, 'hhhhhhhh...']]: per loaded segment, 8 hex digits of SHA-256 per 64 KiB block."""
    return [[kind, vaddr, len(data), ''.join(hashlib.sha256(data[i:i + BLOCK]).hexdigest()[:8]
                                             for i in range(0, len(data), BLOCK))]
            for kind, vaddr, data in loaded_segments(path)]


def wrapper(path):
    """'elf', 'self', 'self-encrypted' (a PS4 wrapper whose code is still encrypted, as in a PlayStation Store
    package), or 'unknown'."""
    try:
        with open(path, 'rb') as f:
            head = f.read(4096)
    except OSError:
        return 'unknown'
    if head[:4] == b'\x7fELF':
        return 'elf'
    if head[:4] != SELF_MAGIC or len(head) < 32:
        return 'unknown'
    count, = struct.unpack_from('<H', head, 24)
    for i in range(count):
        if 32 + i * 32 + 8 > len(head):
            break
        flags, = struct.unpack_from('<Q', head, 32 + i * 32)
        if flags & 0x800 and flags & 2:  # a loaded segment, encrypted
            return 'self-encrypted'
    return 'self'


def explain_executable(path, entry):
    """(kind, detail) for an executable whose code isn't the list's: kind 'encrypted', 'unreadable', 'other' (another
    version: most of the code differs) or 'changed' (the 1.28 code with some places changed); detail for the log."""
    form = wrapper(path)
    if form == 'self-encrypted':
        return 'encrypted', 'still encrypted (PS4 wrapper with encrypted segments)'
    try:
        mine = block_fingerprints(path)
    except ImportError:
        return 'unreadable', 'not checked (prepare.py missing)'
    except (OSError, ValueError) as error:
        return 'unreadable', f'{form}: not readable as a PS4 executable ({error})'
    reference = entry[4] if len(entry) > 4 and entry[4] else None
    if not reference:
        return 'changed', f'{form}: its code differs from 1.28 (no block list to say where)'
    blocks = differ = 0
    first = None
    theirs = {(kind, vaddr): (size, hashes) for kind, vaddr, size, hashes in mine}
    for kind, vaddr, size, hashes in reference:
        count = len(hashes) // 8
        blocks += count
        other = theirs.get((kind, vaddr))
        if not other or other[0] != size:
            differ += count
            first = first if first is not None else vaddr
            continue
        for i in range(count):
            if hashes[i * 8:i * 8 + 8] != other[1][i * 8:i * 8 + 8]:
                differ += 1
                first = first if first is not None else vaddr + i * BLOCK
    where = f', first at 0x{first:x}' if first is not None else ''
    kind = 'other' if differ * 2 > blocks or len(mine) != len(reference) else 'changed'
    return kind, f'{form}: {differ} of {blocks} 64 KiB code blocks differ from 1.28{where}'


def add_code(folder):
    """Adds the code fingerprints (and per-block ones) to the list from the known-good folder it was made from (each
    executable's size and SHA-256 must still match its entry)."""
    folder = Path(folder)
    with gzip.open(MANIFEST, 'rt', encoding='utf-8') as f:
        data = json.load(f)
    added = 0
    for entry in data['files']:
        rel, size, sha = entry[:3]
        if not executable(rel):
            continue
        path = folder / rel
        if path.stat().st_size != size or hashlib.sha256(path.read_bytes()).hexdigest() != sha:
            raise SystemExit(f'{rel}: not the file the list was made from')
        code = code_fingerprint(path)
        if not code:
            raise SystemExit(f'{rel}: not a PS4 executable')
        del entry[3:]
        entry += [code, block_fingerprints(path)]
        added += 1
    with gzip.open(MANIFEST, 'wt', encoding='utf-8') as out:
        json.dump(data, out, separators=(',', ':'))
    return added


def regional(rel, title):
    return rel.lower().startswith(REGION_FILES.get(title, ()))


def make(folder):
    """The list from a known-good folder: {"files": [[path, size, sha256(, code, blocks)], ...]}."""
    folder = Path(folder)
    files = []
    for path in sorted(p for p in folder.rglob('*') if p.is_file()):
        rel = path.relative_to(folder).as_posix()
        if skipped(rel):
            continue
        digest = hashlib.sha256()
        with open(path, 'rb') as f:
            for block in iter(lambda: f.read(8 << 20), b''):
                digest.update(block)
        entry = [rel, path.stat().st_size, digest.hexdigest()]
        if executable(rel):
            entry += [code_fingerprint(path), block_fingerprints(path)]
        files.append(entry)
    MANIFEST.parent.mkdir(parents=True, exist_ok=True)
    with gzip.open(MANIFEST, 'wt', encoding='utf-8') as out:
        json.dump({'game': 'CUSA00473', 'version': '01.28', 'files': files}, out, separators=(',', ':'))
    return len(files)


_LOADED = None


def manifest():
    global _LOADED
    if _LOADED is None:
        with gzip.open(MANIFEST, 'rt', encoding='utf-8') as f:
            _LOADED = json.load(f)['files']
    return _LOADED


UPDATE_FILE = 'patch_001.farc'  # the 1.28 update's own archive (1.2 GB): never in the game without the update
MAIN = 'eboot.bin'


def gb(size):
    return f'{size / 1e9:.1f}'


def mb(size):
    return f'{size / 1e6:,.1f}' if size < 10e6 else f'{size / 1e6:,.0f}'


class Folders:
    """The game folder with the update's files over it, each file found as the game asks for it. Windows' names don't
    tell capital letters apart; elsewhere a file whose name differs only in them is found by a second look (one walk
    of the folder, only when a name isn't found as it is)."""

    def __init__(self, folder, update=None):
        self.roots = [Path(update)] if update else []
        self.roots.append(Path(folder))
        self._index = {}

    def index(self, root):
        if root not in self._index:
            names = {}
            for base, _dirs, files in os.walk(root):
                rel_base = Path(base).relative_to(root).as_posix()
                for name in files:
                    rel = name if rel_base == '.' else f'{rel_base}/{name}'
                    names.setdefault(rel.lower(), rel)
            self._index[root] = names
        return self._index[root]

    def find(self, rel):
        """(path, name as found or None when the same as `rel`), or (None, None)."""
        for root in self.roots:
            if (root / rel).is_file():
                return root / rel, None
        if os.name == 'nt':
            return None, None
        for root in self.roots:
            found = self.index(root).get(rel.lower())
            if found:
                return root / found, found
        return None, None


class Result:
    def __init__(self):
        # Required files (problems: the game won't run right): name lists; `found` holds each one's found size.
        self.missing, self.wrong_size, self.damaged, self.unreadable, self.renamed = [], [], [], [], []
        self.checked = 0
        self.expected_bytes = self.present_bytes = 0  # the required files' total; what of it is there at its size
        self.expected, self.found, self.names = {}, {}, {}  # name: the list's size; the size found; the name found
        self.executables = {}  # name: (kind, detail) for executables whose code isn't 1.28's
        self.forms = {}  # name: 'elf' / 'self' for executables accepted in another form than the list's
        self.voices = {}  # language: [names] of voice files missing or different (noted, never a problem)
        self.strict = False  # voices count as problems (support)

    @property
    def problems(self):
        return self.missing + self.wrong_size + self.damaged + self.unreadable + self.renamed

    @property
    def ok(self):
        return not self.problems and not (self.strict and self.voices)

    def note(self):
        """The voices missing or different, in words, or ''."""
        if not self.voices:
            return ''
        count = sum(len(names) for names in self.voices.values())
        languages = ' and '.join(sorted(self.voices)) if len(self.voices) <= 3 else t('{count} languages',
                                                                                     count=len(self.voices))
        return t('{count} {languages} voice files are missing or different: only needed to play in that language '
                 '(English voices are used where one is missing).', count=f'{count:,}', languages=languages)

    def describe(self, name):
        """One problem file, with what was expected."""
        if name in self.missing:
            return t('{file} is missing', file=name)
        if name in self.renamed:
            return t('{file} is named {found} in your copy (Linux tells capital letters apart: rename it)',
                     file=name, found=self.names.get(name))
        if name in self.wrong_size:
            return t('{file} is {found} bytes, 1.28 has {expected}', file=name, found=f'{self.found.get(name):,}',
                     expected=f'{self.expected.get(name):,}')
        if name in self.unreadable:
            return t("{file} couldn't be read (a disk, network drive or antivirus error)", file=name)
        return t('{file} is different from 1.28 (damaged or modified)', file=name)

    def summary(self, full):
        """In words for the player: what is wrong, which file, what to do."""
        if self.ok:
            text = (t('All {count} game files checked: they match LittleBigPlanet 3 1.28.', count=self.checked)
                    if full else t('All {count} game files are there.', count=self.checked))
            return text + (' ' + self.note() if self.voices else '')
        if not self.problems:  # strict, voices only
            return self.note()
        # What went wrong, in one sentence, before the counts: the update not there at all, the game's executable
        # not 1.28's, or a copy cut short.
        if UPDATE_FILE in self.missing:
            return t("The 1.28 update's files aren't in your game (missing: {count}, among them patch_001.farc, "
                     '1.2 GB). Choose the complete 1.28 update folder: about 1.3 GB, with eboot.bin and '
                     'patch_001.farc inside.', count=len(self.missing))
        main = self.executables.get(MAIN, (None,))[0]
        others = len(self.problems) - (MAIN in self.problems)
        more = (' ' + t('Also {count} other files: for example {file}.', count=others,
                        file=self.describe(next(n for n in self.problems if n != MAIN)))) if others else ''
        if main == 'encrypted':
            return t("eboot.bin is still encrypted, as in a package straight from the PlayStation Store: it can't "
                     'run on a PC. LBPPC needs your game and its 1.28 update dumped from your own PS4, where they '
                     'are decrypted.') + more
        if main == 'other':
            return t("eboot.bin isn't the one of LittleBigPlanet 3 1.28 (it's another version). Choose the 1.28 "
                     'update folder, and check its eboot.bin came with it.') + more
        if main == 'changed':
            return t("eboot.bin is 1.28's, but changed in places (by a patch, a mod or a tool that rebuilt the "
                     "package). LBPPC's fixes are made for the unchanged file, and changed ones have crashed at the start: "
                     'use the eboot.bin of an unmodified 1.28 update.') + more
        if main == 'unreadable':
            return t("eboot.bin can't be read as a PS4 program: it's damaged or cut short. Extract the 1.28 update "
                     'again.') + more
        if self.missing and self.present_bytes < self.expected_bytes * 0.97:
            return t('Your copy has {have} GB of the {want} GB LittleBigPlanet 3 1.28 has (missing: {count}, for '
                     'example {file}). The extraction stopped partway or skipped files: extract the game again, '
                     'and check there is enough free space for it.', have=gb(self.present_bytes),
                     want=gb(self.expected_bytes), count=len(self.missing), file=self.missing[0])
        parts = []
        if self.missing:
            parts.append(t('{count} missing', count=len(self.missing)))
        if self.wrong_size:
            parts.append(t('{count} the wrong size', count=len(self.wrong_size)))
        if self.damaged:
            parts.append(t('{count} damaged or changed', count=len(self.damaged)))
        if self.unreadable:
            parts.append(t("{count} couldn't be read", count=len(self.unreadable)))
        if self.renamed:
            parts.append(t('{count} named with other capital letters', count=len(self.renamed)))
        what = (t('Extract it again from the same source, or check the drive.') if self.unreadable == self.problems
                else t('Rename them as the game names them, or extract with a tool that keeps the names.')
                if self.renamed == self.problems else t('Extract the game and the 1.28 update again.'))
        return t('Game files: {problems}. For example {example}. {what}', problems=', '.join(parts),
                 example=self.describe(self.problems[0]), what=what)

    def details(self, limit=20):
        """Lines for the log (support): each problem with what was expected and found, the executables' diagnosis,
        accepted executable forms and the voices noted."""
        lines = [f'  {self.describe(name)}' + (f' [{self.executables[name][1]}]' if name in self.executables else '')
                 for name in self.problems[:limit]]
        if len(self.problems) > limit:
            lines.append(f'  ... and {len(self.problems) - limit} more')
        if self.forms:
            lines.append('  accepted in another form (same code): ' +
                         ', '.join(f'{name} ({form})' for name, form in sorted(self.forms.items())))
        for language, names in sorted(self.voices.items()):
            lines.append(f'  voices noted: {language} {len(names)} (for example {names[0]})')
        return lines


def check(folder, full=False, progress=None, cancelled=lambda: False, update=None, strict=False):
    """Result for `folder` (the one holding eboot.bin), with `update`'s files over it when the update is kept in a
    folder of its own (as shadPS4 keeps it). progress(done_bytes, total_bytes) during a full check.
    None when cancelled. `strict`: voice files count as problems."""
    folders = Folders(folder, update)
    result = Result()
    result.strict = strict
    entries = manifest()
    title = edition(update) if update else ''
    title = title or edition(folder)
    total = sum(entry[1] for entry in entries) if full else 0
    done = 0
    for entry in entries:
        rel, size, sha = entry[:3]
        code = entry[3] if len(entry) > 3 else None
        if cancelled():
            return None
        if unused(rel):
            done += size
            continue
        result.checked += 1
        voice = voice_language(rel)
        if not voice:
            result.expected_bytes += size
        result.expected[rel] = size
        path, renamed = folders.find(rel)
        try:
            actual = path.stat().st_size if path else None
        except OSError:
            actual = None
        if actual is None:
            if voice:
                result.voices.setdefault(voice, []).append(rel)
            else:
                result.missing.append(rel)
            done += size
            continue
        if renamed:
            result.names[rel] = renamed
            result.renamed.append(rel)
        if regional(rel, title):  # this edition's own version of the file: only its presence is checked
            result.present_bytes += size
            done += size
            continue
        # An executable: its code decides (in another form, another size), read even in the quick check (the 8 are
        # 20 MB): a same-size changed or still-encrypted one is caught there too.
        if code and (actual != size or not full):
            if code_fingerprint(path) != code:
                result.executables[rel] = explain_executable(path, entry)
                if result.executables[rel][0] == 'unreadable' and 'prepare.py' in result.executables[rel][1]:
                    del result.executables[rel]  # can't be judged here (no loader): not called damaged
                else:
                    result.damaged.append(rel)
            else:
                if actual != size:
                    result.forms[rel] = wrapper(path)
                result.present_bytes += size
            done += size
            continue
        if actual != size:
            result.found[rel] = actual
            if voice:
                result.voices.setdefault(voice, []).append(rel)
            else:
                result.wrong_size.append(rel)
            done += size
            continue
        if not voice:
            result.present_bytes += size
        if full:
            digest = hashlib.sha256()
            try:
                with open(path, 'rb') as f:
                    for block in iter(lambda: f.read(8 << 20), b''):
                        digest.update(block)
                        done += len(block)
                        if progress:
                            progress(done, total)
                        if cancelled():
                            return None
            except OSError:
                result.unreadable.append(rel)
                continue
            if digest.hexdigest() != sha:
                if code and code_fingerprint(path) == code:
                    result.forms[rel] = wrapper(path)
                elif voice:
                    result.voices.setdefault(voice, []).append(rel)
                else:
                    if code:
                        result.executables[rel] = explain_executable(path, entry)
                    result.damaged.append(rel)
    return result


if __name__ == '__main__':
    argv = sys.argv[1:]
    update_arg = argv[argv.index('--update') + 1] if '--update' in argv and argv.index('--update') + 1 < len(argv) \
        else None
    args = [a for a in argv if not a.startswith('--') and a != update_arg]
    if '--add-code' in argv and args:
        print(f'{add_code(args[0])} executables fingerprinted in {MANIFEST}')
    elif '--make' in argv and args:
        print(f'{make(args[0])} files listed in {MANIFEST}')
    elif args:
        full, strict = '--full' in argv, '--strict' in argv
        r = check(args[0], full, (lambda d, total: print(f'\r{d * 100 // max(total, 1):3d}%', end='')) if full
                  else None, update=update_arg, strict=strict)
        print(('\n' if full else '') + r.summary(full))
        for line in r.details(10 ** 6 if strict else 20):
            print(line)
        sys.exit(0 if r.ok else 1)
    else:
        sys.exit(__doc__)
