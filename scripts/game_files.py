"""Checks a player's LittleBigPlanet 3 folder against a known-good copy: every file of the game and its 1.28 update by
name, size and SHA-256 (scripts/data/lbp3-1.28-us.json.gz, made from a complete, untouched copy). The list holds no
game content, only these fingerprints.

- quick check (a second or two; Set up, the launcher's start, every game start): every file is there at the right
  size, the executables' code is 1.28's, and the files of 1 MiB and more (95% of the game's bytes) have two of their
  64 KiB blocks compared, the last and the middle one: a copy that stopped partway on a drive that sets a file's
  size before writing it (a zero-filled tail at the right size) is caught there;
- full check ("Check files" in Set up: about a minute for the 14 GB): every byte read and hashed (a damaged or
  modified file anywhere in it).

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
  (#15, #51, #90: 2,109 French voice files an FTP dump leaves out), and the game only reads them when it is played in
  that language (and then speaks English where a recording is missing, run.py #35). Noted, never an error; when a
  language's whole voice set is missing (French, or Portuguese), a warning that names it (FC-17, FC-18 when the game
  is set to it);
- not read by LBPPC: sce_discmap.plt and sce_discmap_patch.plt (the PS4's disc-install maps: LBPPC answers the game's
  disc-map calls itself, runtime_services.c). Not checked;
- edition files (the European copy's own voices, sku.txt, SPU plugins, maps): checked only for being there (there is
  no list of the European copy's own files);
- the Latin American and Asian copies (UNCONFIRMED): no complete one has been compared with the list yet, so which
  files are their own isn't known. Their main program and system modules must have the US 1.28's very code (LBPPC's
  patches are made for it: FC-22 when they don't), and their archives must be whole; any other difference is noted
  (FC-21), never an error.

Names: on Linux a file whose name differs only in capital letters from the game's is found by the game
(runtime_file.c fold_case), so it is accepted and only logged. On Windows the game finds it only when the folder
ignores capital letters, as Windows folders do unless made case-sensitive (WSL): in such a folder it is a problem.

Every outcome has a code (FC-00...) that docs/troubleshooting.md explains: Result.outcome() picks it, Result.text()
says it to the player (what is wrong, the likely cause, what to do), Result.copy_text() and Result.to_dict() are for
support (the launcher's Copy details and the report zip).

usage: python scripts/game_files.py <game folder> [--update <update folder>] [--full] [--strict] [--json]
                                   [--language <the game's language number, 2 = French>]
       (--strict: voice files count as problems too, and every problem is listed: for support)
       python scripts/game_files.py --make <known-good game folder>     (writes the list)
       python scripts/game_files.py --add-code <the same folder>        (adds the executables' code fingerprints)
       python scripts/game_files.py --add-samples <the same folder>     (adds the quick check's block samples)
"""
import errno
import gzip
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import sys

try:
    import voice_audio  # is a voice file real audio (FC-19/FC-20)
except ImportError:  # run with scripts/ not on the path (python -I, another folder's script)
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import voice_audio

try:  # the launcher's language (launcher/i18n.py); run on its own, English
    from i18n import N_, t
except ImportError:
    def t(text, **fields):
        return text.format(**fields) if fields else text

    def N_(text):
        return text


def english(text, **fields):
    """The English text (support reads it: Copy details, the log, the report)."""
    return text.format(**fields) if fields else text


HERE = Path(sys.executable).resolve().parent / 'scripts' if getattr(sys, 'frozen', False) \
    else Path(__file__).resolve().parent
MANIFEST = HERE / 'data' / 'lbp3-1.28-us.json.gz'
SKIP = ('sce_sys', 'app/sce_sys')  # per account / per extraction tool
# Not read by LBPPC at all (see the top): never checked, whatever their size.
UNUSED = ('sce_discmap.plt', 'sce_discmap_patch.plt')
US, EU, LATAM, ASIA = 'CUSA00473', 'CUSA00063', 'CUSA00810', 'CUSA00693'
# The editions the list can check: the US copy it was made from, and the European one (CUSA00063 1.28), which has the
# same eboot, modules and .farc files, but its own French (France) and some Portuguese voice files, sku.txt, FMOD SPU
# plugins, chunk maps and disc maps. These are checked only for being there.
REGION_FILES = {EU: ('gamedata/audio/french/', 'gamedata/audio/dialogue/french/',
                     'gamedata/audio/dialogue/dlc/dccomics/french/',
                     'gamedata/audio/lbp3/dialogue/languages/french/',
                     'gamedata/audio/lbp3/dialogue/languages/portuguese/', 'gamedata_orbis/sku.txt',
                     'gamedata_orbis/spu/', 'output/', 'sce_discmap.plt', 'sce_discmap_patch.plt')}
# Editions that run when their code is the US 1.28's (see the top). The US eboot names them in its own edition table
# (0xac840: CUSA00810 as region A like the US one, CUSA00693 as region K), so one program serves them all.
UNCONFIRMED = (LATAM, ASIA)
CHECKABLE = (US, EU) + UNCONFIRMED
# LittleBigPlanet 3's editions (as game_setup.SUPPORTED_IDS and OTHER_LBP3), by region, for messages.
REGIONS = {US: N_('US'), EU: N_('European'), 'CUSA00762': N_('European'),
           'CUSA01072': N_('European'), 'CUSA00810': N_('Latin American'), 'CUSA01077': N_('North American'),
           'CUSA00601': N_('Japanese'), 'CUSA00693': N_('Asian'), 'CUSA00738': N_('Asian')}
SKU = 'gamedata_orbis/sku.txt'  # names the edition the game's own files come from (CUSA00473_00 in the US copy)
# Voice folders in a language other than English (as quit_menu.VOICE_LANGUAGES): any folder of that name under
# gamedata/audio. Their files are noted when missing or different, never an error.
VOICE_LANGUAGES = {'arabic': N_('Arabic'), 'braz_portuguese': N_('Brazilian Portuguese'), 'danish': N_('Danish'),
                   'dutch': N_('Dutch'), 'finnish': N_('Finnish'), 'french': N_('French'), 'german': N_('German'),
                   'italian': N_('Italian'), 'latam_spanish': N_('Latin American Spanish'),
                   'norwegian': N_('Norwegian'), 'polish': N_('Polish'), 'portuguese': N_('Portuguese'),
                   'russian': N_('Russian'), 'spanish': N_('Spanish'), 'swedish': N_('Swedish')}
# A language's whole voice set missing (#15, #51, #90: copies with 2,109 missing files that were exactly the French
# voices). The list (the US 1.28 copy) has recordings of the characters in two languages besides English: French, 2,109
# files in five folders (gamedata/audio/french, dialogue/french, dialogue/dlc/dccomics/french,
# lbp3/dialogue/languages/french, lbp3dlc/characterpack/languages/french), and Portuguese, 1,916 files in four. Every
# other language has one file there (its menu voice bank, gamedata/audio/<language>/lbp3_vo_new_ui_<xxx>.fsb): a
# missing one of those stays a note (FC-01). A language counts as missing when at least LANGUAGE_GONE of its files are.
LANGUAGE_SET_MIN = 100
LANGUAGE_GONE = 0.9
# The game's language (the PS4's numbers: the launcher's Language setting, BB_LANGUAGE) to its voice folder: the folders
# are named after the languages, and the game reads dialogue_<folder>.gsub for them (scripts/quit_menu.py). Numbers not
# here (English, and languages LBPPC doesn't offer) have no voice folder.
GAME_LANGUAGE_VOICES = {'2': 'french', '3': 'spanish', '4': 'german', '5': 'italian', '6': 'dutch', '7': 'portuguese',
                        '8': 'russian', '12': 'finnish', '13': 'swedish', '14': 'danish', '15': 'norwegian',
                        '16': 'polish', '17': 'braz_portuguese', '20': 'latam_spanish', '21': 'arabic'}


def game_language_name(number):
    """The voice language (French...) of a game language number ('2'), or '' when it has none or isn't known."""
    folder = GAME_LANGUAGE_VOICES.get(str(number or '').strip())
    return VOICE_LANGUAGES[folder] if folder else ''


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


def sfo_values(path):
    """param.sfo's text values by key, or {}."""
    out = {}
    try:
        data = Path(path).read_bytes()
        magic, _version, keys, values, count = struct.unpack_from('<4sIIII', data, 0)
        if magic != b'\0PSF':
            return {}
        for i in range(count):
            key, fmt, size, _capacity, offset = struct.unpack_from('<HHIII', data, 20 + i * 16)
            name = data[keys + key:data.index(b'\0', keys + key)].decode('ascii', 'replace')
            if fmt != 0x404:
                out[name] = data[values + offset:values + offset + size].rstrip(b'\0').decode('utf-8', 'replace')
    except (OSError, ValueError, struct.error):
        pass
    return out


def system_sfo(folder):
    """The param.sfo values of a game or update folder, wherever extraction tools put it: sce_sys, or an Sc0 inside
    the folder or beside it (PkgEditor's Image0 and Sc0), as game_setup.Folder reads it."""
    folder = Path(folder)
    for system in (folder / 'sce_sys', folder / 'Sc0', folder / 'sc0', folder.parent / 'Sc0', folder.parent / 'sc0'):
        values = sfo_values(system / 'param.sfo')
        if values.get('TITLE_ID'):
            return values
    return {}


def sfo_title(path):
    """TITLE_ID of a param.sfo, or ''."""
    return sfo_values(path).get('TITLE_ID', '')


def edition(folder):
    """The game folder's TITLE_ID from its param.sfo, or ''."""
    return system_sfo(folder).get('TITLE_ID', '')


EXECUTABLE = ('eboot.bin', '.prx', '.sprx')
LOADED = (1, 2, 0x61000000, 0x61000010)  # PT_LOAD, PT_DYNAMIC, the PS4's dynamic and relro segments
BLOCK = 64 << 10  # per-block fingerprints of each loaded segment, to say where a different executable differs
SELF_MAGIC = b'O\x15=\x1d'
# The quick check's samples: files of this size and more have their middle and last 64 KiB compared.
SAMPLE_MIN = 1 << 20


def executable(rel):
    return rel.lower().endswith(EXECUTABLE)


def sample_offsets(size):
    """Where the quick check reads a file of `size` bytes: the 64 KiB block in the middle, and the last 64 KiB."""
    return [size // 2 // BLOCK * BLOCK, size - BLOCK] if size >= SAMPLE_MIN else []


def segments_of(data):
    """[(type, vaddr, bytes)] of the segments the game loads, read as the game's loader reads the file (a PS4
    wrapper or a plain ELF). ValueError when it can't be read that way; ImportError without prepare.py."""
    try:
        import prepare
    except ImportError:  # run with scripts/ not on the path (python -I, another folder's script)
        sys.path.insert(0, str(HERE))
        import prepare
    try:
        elf, _header, ph, _segments, _missing = prepare.parse_self(data)
    except (struct.error, IndexError, KeyError, OverflowError, MemoryError) as error:
        raise ValueError(f'cut short or malformed ({type(error).__name__}: {error})') from error
    return [(p['type'], p['vaddr'], bytes(elf[p['offset']:p['offset'] + p['filesz']]))
            for p in ph if p['type'] in LOADED and p['filesz']]


def loaded_segments(path):
    return segments_of(Path(path).read_bytes())


def code_of(data):
    """SHA-256 of the segments the game loads (in program-header order, with their addresses), whether the file is
    the PS4 wrapper or a plain ELF; None if it is neither."""
    try:
        segments = segments_of(data)
    except (ValueError, ImportError):
        return None
    digest = hashlib.sha256()
    for kind, vaddr, segment in segments:
        digest.update(struct.pack('<IQQ', kind, vaddr, len(segment)))
        digest.update(segment)
    return digest.hexdigest()


def code_fingerprint(path):
    try:
        return code_of(Path(path).read_bytes())
    except OSError:
        return None


def blocks_of(data):
    """[[type, vaddr, size, 'hhhhhhhh...']]: per loaded segment, 8 hex digits of SHA-256 per 64 KiB block."""
    return [[kind, vaddr, len(segment), ''.join(hashlib.sha256(segment[i:i + BLOCK]).hexdigest()[:8]
                                                for i in range(0, len(segment), BLOCK))]
            for kind, vaddr, segment in segments_of(data)]


def block_fingerprints(path):
    return blocks_of(Path(path).read_bytes())


def wrapper_of(head):
    """'elf', 'self', 'self-encrypted' (a PS4 wrapper whose code is still encrypted, as in a PlayStation Store
    package), or 'unknown', from the file's first bytes."""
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


def wrapper(path):
    try:
        with open(path, 'rb') as f:
            return wrapper_of(f.read(4096))
    except OSError:
        return 'unknown'


def explain_code(data, entry):
    """(kind, detail) for an executable whose code isn't the list's: kind 'encrypted', 'unreadable' (not a PS4
    program at all: cut short or damaged), 'other' (another version: most of the code differs) or 'changed' (the 1.28
    code with some places changed); detail for the log."""
    form = wrapper_of(data[:4096])
    if form == 'self-encrypted':
        return 'encrypted', 'still encrypted (PS4 wrapper with encrypted segments)'
    try:
        mine = blocks_of(data)
    except ImportError:
        return 'unreadable', 'not checked (prepare.py missing)'
    except ValueError as error:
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


def explain_executable(path, entry):
    try:
        return explain_code(Path(path).read_bytes(), entry)
    except OSError as error:
        return 'unreadable', f'not readable ({error})'


def load_list():
    with gzip.open(MANIFEST, 'rt', encoding='utf-8') as f:
        return json.load(f)


def save_list(data):
    with gzip.open(MANIFEST, 'wt', encoding='utf-8') as out:
        json.dump(data, out, separators=(',', ':'))


def file_sha(path):
    digest = hashlib.sha256()
    with open(path, 'rb') as f:
        for block in iter(lambda: f.read(8 << 20), b''):
            digest.update(block)
    return digest.hexdigest()


def add_code(folder):
    """Adds the code fingerprints (and per-block ones) to the list from the known-good folder it was made from (each
    executable's size and SHA-256 must still match its entry)."""
    folder = Path(folder)
    data = load_list()
    added = 0
    for entry in data['files']:
        rel, size, sha = entry[:3]
        if not executable(rel):
            continue
        path = folder / rel
        if path.stat().st_size != size or file_sha(path) != sha:
            raise SystemExit(f'{rel}: not the file the list was made from')
        code = code_fingerprint(path)
        if not code:
            raise SystemExit(f'{rel}: not a PS4 executable')
        del entry[3:]
        entry += [code, block_fingerprints(path)]
        added += 1
    save_list(data)
    return added


def samples_of(path, size):
    """8 hex digits of SHA-256 per sampled block (sample_offsets), as one string."""
    out = []
    with open(path, 'rb') as f:
        for offset in sample_offsets(size):
            f.seek(offset)
            out.append(hashlib.sha256(f.read(BLOCK)).hexdigest()[:8])
    return ''.join(out)


def add_samples(folder):
    """Adds the quick check's block samples to the list from the known-good folder it was made from (each sampled
    file's size and SHA-256 must still match its entry: every byte of those files is read)."""
    folder = Path(folder)
    data = load_list()
    samples = {}
    for entry in data['files']:
        rel, size, sha = entry[:3]
        if executable(rel) or not sample_offsets(size):
            continue
        path = folder / rel
        if path.stat().st_size != size or file_sha(path) != sha:
            raise SystemExit(f'{rel}: not the file the list was made from')
        samples[rel] = samples_of(path, size)
    data['samples'] = samples
    save_list(data)
    return len(samples)


def same_code_needed(rel):
    """The executables an UNCONFIRMED edition must share with the US one: the main program and the system modules. (The
    SPU plugins differ in the European copy too, and run.)"""
    return rel == MAIN or rel.startswith('sce_module/')


def whole_archive(path):
    """Does a .farc end as one does (its tag is its last four bytes)? One cut short or ending in zeros doesn't."""
    with _open(path, 'rb') as f:
        f.seek(0, os.SEEK_END)
        if f.tell() < 8:
            return False
        f.seek(-4, os.SEEK_END)
        return f.read(4) == b'FARC'


def regional(rel, title):
    return rel.lower().startswith(REGION_FILES.get(title, ()))


def make(folder):
    """The list from a known-good folder: {"files": [[path, size, sha256(, code, blocks)], ...], "samples":
    {path: blocks}}."""
    folder = Path(folder)
    files, samples = [], {}
    for path in sorted(p for p in folder.rglob('*') if p.is_file()):
        rel = path.relative_to(folder).as_posix()
        if skipped(rel):
            continue
        size = path.stat().st_size
        entry = [rel, size, file_sha(path)]
        if executable(rel):
            entry += [code_fingerprint(path), block_fingerprints(path)]
        elif sample_offsets(size):
            samples[rel] = samples_of(path, size)
        files.append(entry)
    MANIFEST.parent.mkdir(parents=True, exist_ok=True)
    save_list({'game': US, 'version': '01.28', 'files': files, 'samples': samples})
    return len(files)


_LOADED = None


def manifest():
    """The list's files ([path, size, sha256(, code, blocks)]); its samples in samples()."""
    global _LOADED
    if _LOADED is None:
        data = load_list()
        _LOADED = data['files']
        _LOADED_SAMPLES.clear()
        _LOADED_SAMPLES.update(data.get('samples') or {})
    return _LOADED


_LOADED_SAMPLES = {}


def samples():
    manifest()
    return _LOADED_SAMPLES


UPDATE_FILE = 'patch_001.farc'  # the 1.28 update's own archive (1.2 GB): never in the game without the update
MAIN = 'eboot.bin'


def gb(size):
    return f'{size / 1e9:.1f}'


# How a file that is there couldn't be read: from the error (classify).
LOCKED, DISK, CLOUD, OTHER = 'locked', 'disk', 'cloud', 'other'
# Windows error numbers: 5 access denied, 32/33 in use by another program (sharing/lock violation), 225 blocked as a
# virus (Windows Defender), 1920 the file can't be accessed by the system; 21 drive not ready, 23 CRC (data) error,
# 1117 I/O device error, 483 hardware error, 1392 file corrupt, 1005 unrecognised volume, 55 network drive gone;
# 362-404 the cloud file provider (OneDrive) errors.
WIN_LOCKED = {5, 32, 33, 225, 1920}
WIN_DISK = {21, 23, 55, 483, 1005, 1117, 1392, 1393}


def classify(error):
    """What kind of read error `error` (an OSError) is: LOCKED (permission, in use, antivirus), DISK (drive or data
    error, drive gone), CLOUD (OneDrive couldn't fetch it) or OTHER."""
    code = getattr(error, 'winerror', None)
    if code is not None and 362 <= code <= 404:
        return CLOUD
    if code in WIN_LOCKED or isinstance(error, PermissionError) or error.errno in (errno.EACCES, errno.EPERM,
                                                                                  errno.EBUSY):
        return LOCKED
    if code in WIN_DISK or error.errno in (errno.EIO, errno.ENXIO, errno.ENODEV) or \
            isinstance(error, FileNotFoundError):
        return DISK
    return OTHER


# Windows' attributes of a cloud placeholder (OneDrive "online-only"): reading it downloads it first.
ONLINE_ONLY = 0x1000 | 0x40000 | 0x400000  # OFFLINE, RECALL_ON_OPEN, RECALL_ON_DATA_ACCESS
PATH_LIMIT = 260  # Windows' MAX_PATH: longer paths open only with long paths turned on


def long_paths_enabled():
    """Windows lets programs that ask for it (LBPPC-Game.exe does: longPathAware) open paths longer than 260
    characters only when LongPathsEnabled is on."""
    try:
        import winreg
        with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r'SYSTEM\CurrentControlSet\Control\FileSystem') as key:
            return bool(winreg.QueryValueEx(key, 'LongPathsEnabled')[0])
    except (ImportError, OSError):
        return False


# Seams for the tests (a read error, a placeholder or a case-sensitive Windows folder can't be made on every PC).
_stat = os.stat
_open = open
_windows = os.name == 'nt'


def windows_path(path):
    """`path` as Windows opens it whatever its length (the \\\\?\\ form for a long one)."""
    text = os.path.abspath(str(path))
    if _windows and os.name == 'nt' and len(text) >= PATH_LIMIT and not text.startswith('\\\\?\\'):
        return Path('\\\\?\\' + text)
    return Path(text)


class Folders:
    """The game folder with the update's files over it, each file found as the game asks for it. Windows' names don't
    tell capital letters apart (unless the folder is made case-sensitive); elsewhere a file whose name differs only
    in them is found by a second look (one walk of the folder, only when a name isn't found as it is), as the game
    finds it (runtime_file.c)."""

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
        """(path, stat, name as found or None when the same as `rel`, error) of the file the game reads for `rel`:
        (None, None, None, None) when it isn't there; error: an OSError the file's details couldn't be read with."""
        for root in self.roots:
            path = windows_path(root / rel) if _windows else root / rel
            try:
                found = _stat(path)
            except FileNotFoundError:
                continue
            except NotADirectoryError:
                continue
            except OSError as error:
                return path, None, None, error
            if not (found.st_mode & 0o170000) == 0o100000:  # not a regular file
                continue
            return path, found, None, None
        for root in self.roots:
            name = self.index(root).get(rel.lower())
            if name:
                path = windows_path(root / name) if _windows else root / name
                try:
                    return path, _stat(path), name, None
                except OSError as error:
                    return path, None, name, error
        return None, None, None, None


# What each outcome is: its code, how bad it is, and its words. Severity: 'block' (the game can't run right: Set up
# stops, the launcher warns), 'warn' (it may misbehave; Set up goes on), 'note' (nothing to do) or 'ok'.
SEVERITY = {'block': N_("Can't play"), 'warn': N_('May crash'), 'note': N_('Note'), 'ok': N_('OK'),
            'unchecked': N_('Not checked')}
OUTCOMES = {
    'ok': ('FC-00', 'ok'),
    'voices': ('FC-01', 'note'),
    'no_update': ('FC-02', 'block'),
    'version': ('FC-03', 'block'),
    'encrypted': ('FC-04', 'block'),
    'modified': ('FC-05', 'block'),
    'missing': ('FC-06', 'block'),
    'size': ('FC-07', 'block'),
    'damaged': ('FC-08', 'block'),
    'regions': ('FC-09', 'block'),
    'locked': ('FC-10', 'block'),
    'disk': ('FC-11', 'block'),
    'cloud': ('FC-12', 'warn'),
    'long_path': ('FC-13', 'block'),
    'case': ('FC-14', 'block'),
    'edition': ('FC-15', 'unchecked'),
    'gone': ('FC-16', 'block'),
    'language': ('FC-17', 'warn'),
    'own_language': ('FC-18', 'warn'),
    'placeholder': ('FC-19', 'warn'),
    'own_placeholder': ('FC-20', 'warn'),
    'own_files': ('FC-21', 'note'),
    'program': ('FC-22', 'block'),
    'error': ('FC-99', 'unchecked'),
}
# Warnings that are not about crashing: said with this word instead of SEVERITY's "May crash".
LABELS = {'language': N_('Warning'), 'own_language': N_('Warning'), 'placeholder': N_('Warning'),
          'own_placeholder': N_('Warning')}
# Which outcomes come first when there are several: the one that explains the rest.
ORDER = ('gone', 'edition', 'encrypted', 'no_update', 'regions', 'program', 'version', 'modified', 'locked', 'disk',
         'cloud', 'long_path', 'missing', 'size', 'damaged', 'case', 'own_language', 'own_placeholder', 'language',
         'placeholder', 'voices', 'own_files', 'ok')
# Outcomes another one already explains (without the update, the update's files are missing and the base game's
# older ones are other sizes and contents): not said again. Files other outcomes account for are left out of the
# general ones in outcomes().
EXPLAINS = {'no_update': {'missing', 'size', 'damaged', 'version', 'modified', 'program'}}
# Next step for the launcher: what the player does (a button or a hint can follow it).
NEXT = {'no_update': 'choose_update', 'version': 'recopy_update', 'encrypted': 'redump', 'modified': 'recopy_update',
        'missing': 'recopy', 'size': 'recopy', 'damaged': 'recopy', 'regions': 'recopy', 'locked': 'check_again',
        'disk': 'move', 'cloud': 'keep_on_device', 'long_path': 'move', 'case': 'move', 'edition': 'choose_game',
        'gone': 'choose_game', 'error': 'check_again', 'voices': 'none', 'language': 'recopy',
        'own_language': 'recopy', 'placeholder': 'language_pack', 'own_placeholder': 'language_pack',
        'own_files': 'none', 'program': 'report', 'ok': 'none'}


class Outcome:
    """One outcome: `key` (OUTCOMES), its code and severity, and its words as (text, fields) pairs, said in the
    player's language by text() or in English for support by text(english)."""

    def __init__(self, key, headline, cause=None, action=None, severity=None, files=()):
        self.key = key
        self.code, self.severity = OUTCOMES[key][0], severity or OUTCOMES[key][1]
        self.headline, self.cause, self.action = headline, cause, action
        self.files = list(files)
        self.next = NEXT[key]

    @staticmethod
    def say(part, tr):
        if not part:
            return ''
        text, fields = part
        return tr(text, **{k: tr(v) if isinstance(v, Translated) else v for k, v in fields.items()})

    def text(self, tr=t):
        """What is wrong, then why and what to do."""
        label = LABELS.get(self.key) if self.severity == 'warn' else None
        head = tr(N_('{severity} ({code}): {headline}'), severity=tr(label or SEVERITY[self.severity]), code=self.code,
                  headline=self.say(self.headline, tr))
        rest = ' '.join(p for p in (self.say(self.cause, tr), self.say(self.action, tr)) if p)
        return head + ('\n' + rest if rest else '')

    def line(self, tr=t, cause=False):
        """One line: the headline and its code (and the cause: under another outcome, "Also: ...")."""
        text = tr(N_('{headline} ({code})'), headline=self.say(self.headline, tr), code=self.code)
        return text + (' ' + self.say(self.cause, tr) if cause and self.cause else '')

    def to_dict(self):
        return {'code': self.code, 'key': self.key, 'severity': self.severity, 'next': self.next,
                'text': self.text(english), 'files': self.files}


class Translated(str):
    """A field value that is itself a text to translate (a language or region name)."""


def count(n):
    return f'{n:,}'


class Result:
    def __init__(self):
        # Required files (problems: the game won't run right): name lists; `found` holds each one's found size.
        self.missing, self.wrong_size, self.damaged, self.unreadable, self.renamed = [], [], [], [], []
        self.errors = {}  # name: (LOCKED / DISK / CLOUD / OTHER, the error) of each unreadable file
        self.online_only = []  # OneDrive placeholders: there, but stored online only (not read, not a problem)
        self.long_path = []  # paths Windows opens only with long paths on (and they are off)
        self.case_names = {}  # name: the name found, differing only in capital letters, accepted (Linux)
        self.checked = self.sampled = 0
        self.expected_bytes = self.present_bytes = 0  # the required files' total; what of it is there at its size
        self.expected, self.found, self.names = {}, {}, {}  # name: the list's size; the size found; the name found
        self.executables = {}  # name: (kind, detail) for executables whose code isn't 1.28's
        self.forms = {}  # name: 'elf' / 'self' for executables accepted in another form than the list's
        self.voices = {}  # language: [names] of voice files missing or different (noted, never a problem)
        self.voices_missing = {}  # language: [names] of its voice files that aren't there at all
        self.voices_placeholder = {}  # language: [names] of its voice files that are there but aren't audio
        self.audio_checked = 0  # voice files whose contents were checked to be audio (voice_audio)
        self.voice_files = {}  # language: how many voice files the list has for it
        self.language = ''  # the voice language the game is set to (French...), '' when not known or English
        self.regional = 0  # the edition's own files, checked for being there only
        self.own_files = []  # an UNCONFIRMED edition's files that aren't there or aren't the US copy's (noted)
        self.own_missing = set()  # ... those of them that aren't there
        self.strict = False  # voices count as problems (support)
        self.full = False
        self.title = self.version = self.sku = ''  # the edition and version the copy reads as; sku.txt's edition
        self.game = self.update = ''
        self.gone = False  # the game folder couldn't be reached at all
        self.unchecked_edition = ''  # an edition there is no list for

    @property
    def problems(self):
        return self.missing + self.wrong_size + self.damaged + self.unreadable + self.renamed + self.long_path

    def outcomes(self):
        """Every outcome that applies, the one that explains the rest first."""
        found = {}
        main = self.executables.get(MAIN, (None,))[0]
        executables = {kind for kind, _detail in self.executables.values()}
        if self.gone:
            found['gone'] = Outcome('gone', (N_("The game folder can't be reached."), {}),
                                    (N_('The drive may have been unplugged, or the folder moved or renamed.'), {}),
                                    (N_('Reconnect the drive, or choose the game folder again.'), {}))
            return list(found.values())
        if self.unchecked_edition:
            found['edition'] = Outcome('edition', (N_("This edition of the game ({id}) can't be checked."),
                                                   {'id': self.unchecked_edition}),
                                       (N_('LBPPC only has a list of the US and European versions\' files.'), {}),
                                       (N_('Use the US (CUSA00473) or European (CUSA00063) version.'), {}))
            return list(found.values())
        if 'encrypted' in executables:
            found['encrypted'] = Outcome(
                'encrypted', (N_("This copy is still encrypted, so it can't run on a PC."), {}),
                (N_('It comes from a PlayStation Store package file, not from a PS4 dump.'), {}),
                (N_('Dump the game and the 1.28 update from your own PS4: the PS4 decrypts them while dumping.'), {}),
                files=[n for n, (k, _d) in self.executables.items() if k == 'encrypted'])
        # The update's archive missing: the update isn't there, unless the copy is 1.28 by its param.sfo and its main
        # program (then it is a 1.28 copy that lost a file: incomplete, FC-06).
        if UPDATE_FILE in self.missing and (self.version != '01.28' or MAIN in self.executables or
                                            MAIN in self.missing):
            version =self.version.lstrip('0') if self.version and self.version != '01.28' else ''
            found['no_update'] = Outcome(
                'no_update', (N_('The 1.28 update is missing from this copy.'), {}),
                (N_('Only the base game was found (version {version}).'), {'version': version}) if version else
                (N_('Only the base game was found.'), {}),
                (N_('Choose the folder with the 1.28 update (about 1.3 GB) as the update folder.'), {}),
                files=[UPDATE_FILE])
        mixed = self.region_mix()
        if mixed:
            other, files = mixed
            fields = {'a': Translated(REGIONS.get(self.title, self.title)), 'b': Translated(REGIONS.get(other, other))}
            if files:
                found['regions'] = Outcome(
                    'regions', (N_('This copy mixes two regions: a {a} update with {b} game files.'), fields),
                    (N_('The game and its update must come from the same region.'), {}),
                    (N_('Copy the game and the 1.28 update of the same region from your PS4: both US (CUSA00473) or '
                        'both European (CUSA00063).'), {}), files=files)
            else:
                found['regions'] = Outcome(
                    'regions', (N_('This copy may mix two regions: a {a} update with {b} game files.'), fields),
                    (N_('The game and its update should come from the same region, or the game may crash.'), {}),
                    (N_('Copy the game and the 1.28 update of the same region from your PS4: both US (CUSA00473) or '
                        'both European (CUSA00063).'), {}), severity='warn', files=[SKU])
        # An UNCONFIRMED edition at 1.28 with another program than the US one: LBPPC's patches don't fit it.
        program = [n for n, (k, _d) in self.executables.items() if k in ('other', 'changed')] \
            if self.title in UNCONFIRMED and self.version == '01.28' else []
        if program:
            found['program'] = Outcome(
                'program', (N_("LBPPC can't run the program in this copy ({region} version, {id})."),
                            {'region': Translated(REGIONS[self.title]), 'id': self.title}),
                (N_("It isn't the same as the US version's, which LBPPC is made for. A patch or a mod can also cause "
                    'this.'), {}),
                (N_('If your copy is unmodified, make a report and send it on the Discord.'), {}), files=program)
            main = None
        if main == 'other':
            version = self.version.lstrip('0') if self.version and self.version != '01.28' else ''
            found['version'] = Outcome(
                'version', (N_('The update in this copy is not version 1.28.'), {}),
                (N_("The game's main program is from version {version}."), {'version': version}) if version else
                (N_("The game's main program is from another version, even though the copy says 1.28."), {}),
                (N_('Copy the 1.28 update from your PS4 again and choose that folder.'), {}), files=[MAIN])
        if main == 'changed':
            found['modified'] = Outcome(
                'modified', (N_("The game's main program has been modified."), {}),
                (N_('A patch, a mod or a tool that rebuilt the package changed it, and modified copies crash at the '
                    'start.'), {}),
                (N_('Use an unmodified 1.28 update: copy it from your PS4 again.'), {}), files=[MAIN])
        kinds = {}
        for name, (kind, _error) in self.errors.items():
            kinds.setdefault(kind, []).append(name)
        locked = kinds.get(LOCKED, []) + kinds.get(OTHER, [])
        if locked:
            found['locked'] = Outcome(
                'locked', (N_("Your PC wouldn't let LBPPC read some game files (files affected: {count})."),
                           {'count': count(len(locked))}),
                (N_('Another program may be using them (an antivirus scan is the usual one), or your account isn\'t '
                    'allowed to read that folder.'), {}),
                (N_('Close other programs and check again. If it keeps happening, move the game folder to a simple '
                    'place such as C:\\Games.'), {}), files=locked)
        if kinds.get(DISK):
            found['disk'] = Outcome(
                'disk', (N_("Some game files can't be read because of a drive error (files affected: {count})."),
                         {'count': count(len(kinds[DISK]))}),
                (N_('The drive may be failing, or it was unplugged during the check.'), {}),
                (N_('Copy the game to another drive and choose it there.'), {}), files=kinds[DISK])
        cloud = kinds.get(CLOUD, []) + self.online_only
        if cloud:
            found['cloud'] = Outcome(
                'cloud', (N_('Some game files are stored only online in OneDrive, not on this PC (files affected: '
                             '{count}).'), {'count': count(len(cloud))}),
                (N_('OneDrive has to download them while the game runs, which can make it stutter, or fail without '
                    'internet.'), {}),
                (N_('In File Explorer, right-click the game folder and choose "Always keep on this device", or move '
                    'the game out of OneDrive.'), {}),
                severity='block' if kinds.get(CLOUD) else 'warn', files=cloud)
        if self.long_path:
            found['long_path'] = Outcome(
                'long_path', (N_('The game folder is too deep for Windows to open some files (files affected: '
                                 '{count}).'), {'count': count(len(self.long_path))}),
                (N_('Their full path is longer than Windows allows (260 characters).'), {}),
                (N_('Move the game folder to a shorter place, such as C:\\Games\\LBP3, and choose it again.'), {}),
                files=self.long_path)
        missing = [n for n in self.missing if n != UPDATE_FILE or 'no_update' not in found]
        if missing:
            share = self.present_bytes / self.expected_bytes if self.expected_bytes else 1
            found['missing'] = Outcome(
                'missing', (N_('Your game copy is incomplete. Missing files: {count}.'), {'count': count(len(missing))}),
                (N_('This usually happens when the copy from the PS4 was interrupted, or the drive ran out of '
                    'space.'), {}) if share < 0.97 or len(missing) > 20 else
                (N_('Some files were left out when the game was copied.'), {}),
                (N_('Copy the game from your PS4 again, with enough free space on the drive.'), {}), files=missing)
        # Files an outcome above already accounts for (the other region's own files, the main program of another
        # version or modified, encrypted executables) aren't counted again below.
        explained = {n for key in ('regions', 'program', 'version', 'modified', 'encrypted') if key in found
                     for n in found[key].files}
        size_files = [n for n in self.wrong_size if n not in explained]
        size_files += [n for n in self.damaged if n in self.found and n not in size_files and n not in explained]
        if size_files:
            stand_ins = [n for n in size_files if self.found.get(n, 1 << 40) < 4096 <= self.expected.get(n, 0) // 256]
            found['size'] = Outcome(
                'size', (N_("Some game files are incomplete or don't belong to this game (files affected: {count})."),
                         {'count': count(len(size_files))}),
                (N_('Some are tiny stand-in files instead of the real ones, as in copies that had files removed '
                    'to make them smaller.'), {}) if stand_ins else
                (N_("Their size doesn't match LittleBigPlanet 3 1.28: usually a copy that stopped partway, or files "
                    'from another version mixed in.'), {}),
                (N_('Copy the game and the 1.28 update from your PS4 again.'), {}), files=size_files)
        damaged = [n for n in self.damaged if n not in size_files and n not in explained]
        if damaged:
            found['damaged'] = Outcome(
                'damaged', (N_('Some game files are damaged (files affected: {count}).'), {'count': count(len(damaged))}),
                (N_('They are the right size, but their contents are wrong: a copy that was interrupted, a failing '
                    'drive, or files changed by a mod.'), {}),
                (N_('Copy the game from your PS4 again. If it keeps happening, check the drive for errors.'), {}),
                files=damaged)
        if self.renamed:
            found['case'] = Outcome(
                'case', (N_('Some file names differ from the game\'s in capital letters only (files affected: '
                            '{count}).'), {'count': count(len(self.renamed))}),
                (N_('This folder treats capital letters as different (it was made case-sensitive, for example by '
                    'WSL), so the game can\'t find them.'), {}),
                (N_('Copy the game into a normal folder, such as C:\\Games\\LBP3, and choose it there.'), {}),
                files=self.renamed)
        gone = self.languages_missing()
        if gone:
            fields = {f'l{i}': Translated(name) for i, name in enumerate(gone[:2])}
            files = [n for language in gone for n in self.voices.get(language, [])]
            severity = 'block' if self.strict else None
            if self.language in gone:
                # The game is set to a language whose voices are missing: said first, by name.
                found['own_language'] = Outcome(
                    'own_language', (N_('{language} voices are missing from your copy, and your game is set to '
                                        '{language}.'), {'language': Translated(self.language)}),
                    (N_('Characters will speak English instead, and some lines may be silent.'), {}),
                    (N_('To get them, copy the game again from your own PS4 or disc.'), {}),
                    severity=severity, files=files)
            else:
                headline = (N_('{l0} voices are missing from your copy.'),
                            N_('{l0} and {l1} voices are missing from your copy.'))[len(gone) - 1] if len(gone) <= 2 \
                    else N_('Voices in {count} languages are missing from your copy.')
                fields['count'] = count(len(gone))
                found['language'] = Outcome(
                    'language', (headline, fields),
                    (N_('When the game is set to {l0}, characters speak English instead, and some lines may be '
                        'silent.'), fields) if len(gone) == 1 else
                    (N_('When the game is set to one of these languages, characters speak English instead, and some '
                        'lines may be silent.'), {}),
                    (N_('To get them, copy the game again from your own PS4 or disc.'), {}),
                    severity=severity, files=files)
        fake = self.languages_placeholder()
        if fake:
            fields = {f'l{i}': Translated(name) for i, name in enumerate(fake[:2])}
            files = [n for language in fake for n in self.voices.get(language, [])]
            severity = 'block' if self.strict else None
            action = (N_('To get them, install the language pack on your own PS4 and copy the game again.'), {})
            if self.language in fake:
                found['own_placeholder'] = Outcome(
                    'own_placeholder', (N_('{language} voices in your copy are placeholders, and your game is set to '
                                           '{language}.'), {'language': Translated(self.language)}),
                    (N_("The {language} language pack wasn't installed on the PS4 when the copy was made. Characters "
                        'will speak English instead.'), {'language': Translated(self.language)}),
                    action, severity=severity, files=files)
            else:
                headline = (N_('{l0} voices in your copy are placeholders.'),
                            N_('{l0} and {l1} voices in your copy are placeholders.'))[len(fake) - 1] \
                    if len(fake) <= 2 else N_('Voices in {count} languages in your copy are placeholders.')
                fields['count'] = count(len(fake))
                found['placeholder'] = Outcome(
                    'placeholder', (headline, fields),
                    (N_("The {l0} language pack wasn't installed on the PS4 when the copy was made. When the game is "
                        'set to {l0}, characters speak English instead.'), fields) if len(fake) == 1 else
                    (N_("Those language packs weren't installed on the PS4 when the copy was made. When the game is set "
                        'to one of these languages, characters speak English instead.'), {}),
                    action, severity=severity, files=files)
        voices = {language: names for language, names in self.voices.items() if language not in gone + fake}
        if voices:
            total = sum(len(names) for names in voices.values())
            languages = sorted(voices)
            fields = {'count': count(total)}
            if len(languages) <= 3:
                fields.update({f'l{i}': Translated(name) for i, name in enumerate(languages)})
                headline = (N_('Some voice recordings in {l0} are missing or different (files: {count}).'),
                            N_('Some voice recordings in {l0} and {l1} are missing or different (files: {count}).'),
                            N_('Some voice recordings in {l0}, {l1} and {l2} are missing or different (files: {count}).'))[
                    len(languages) - 1]
            else:
                fields['languages'] = count(len(languages))
                headline = N_('Some voice recordings in other languages are missing or different (languages: {languages}, files: {count}).')
            found['voices'] = Outcome(
                'voices', (headline, fields),
                (N_("They're only used when the game is played in that language; English voices are used instead."),
                 {}),
                (N_('Nothing to do: the game plays fine.'), {}),
                severity='block' if self.strict else 'note',
                files=[n for names in voices.values() for n in names])
        if self.own_files:
            found['own_files'] = Outcome(
                'own_files', (N_('This is the {region} version, and some of its files are its own (files: {count}).'),
                              {'region': Translated(REGIONS[self.title]), 'count': count(len(self.own_files))}),
                (N_("LBPPC has no list of this version's files yet, so it can't tell if those are damaged."), {}),
                (N_('Nothing to do. If the game crashes or looks wrong, make a report.'), {}), files=self.own_files)
        if not found:
            found['ok'] = (Outcome('ok', (N_('Your game copy is fine: every file matches LittleBigPlanet 3 1.28.'), {}))
                           if self.full else
                           Outcome('ok', (N_('Your game copy is complete.'), {}),
                                   None, (N_('If the game crashes or looks wrong, click Check files in Set up to '
                                             'check every byte.'), {})))
        hidden = set()
        for key in ORDER:
            if key in found and key not in hidden:
                hidden |= EXPLAINS.get(key, set())
        ordered = [found[key] for key in ORDER if key in found and key not in hidden]
        return ordered or [found[key] for key in ORDER if key in found][:1]

    def languages_gone(self):
        """{language: (missing, placeholders)} of the languages whose voice set (LANGUAGE_SET_MIN files or more in the
        list) is missing or placeholders for LANGUAGE_GONE of its files or more; files only different don't count."""
        out = {}
        for language, total in self.voice_files.items():
            missing = len(self.voices_missing.get(language, ()))
            fake = len(self.voices_placeholder.get(language, ()))
            if total >= LANGUAGE_SET_MIN and missing + fake >= LANGUAGE_GONE * total:
                out[language] = (missing, fake)
        return out

    def languages_missing(self):
        """The languages whose whole voice set (or nearly all of it) isn't in the copy, sorted (FC-17/FC-18): more of
        it missing than placeholders."""
        return sorted(language for language, (missing, fake) in self.languages_gone().items() if missing >= fake)

    def languages_placeholder(self):
        """The languages whose voice files are there but mostly not audio, sorted (FC-19/FC-20): a copy made on a PS4
        without that language pack (voice_audio)."""
        return sorted(language for language, (missing, fake) in self.languages_gone().items() if fake > missing)

    def outcome(self):
        return self.outcomes()[0]

    @property
    def severity(self):
        severities = [o.severity for o in self.outcomes()]
        return next((s for s in ('block', 'warn', 'unchecked', 'note', 'ok') if s in severities), 'ok')

    @property
    def ok(self):
        """Nothing stops the game: Set up goes on (a warning or a note may still be said)."""
        return self.severity != 'block'

    def region_mix(self):
        """(the other edition, [its files that differ]) when the copy reads as one edition and its own files (sku.txt)
        name another, else None."""
        if not self.sku or not self.title or self.sku == self.title or self.sku not in REGIONS or \
                self.title not in REGIONS:
            return None
        if self.title in UNCONFIRMED:  # what its sku.txt names hasn't been seen: only logged (details)
            return None
        prefixes = REGION_FILES.get(self.sku, ()) + REGION_FILES.get(self.title, ())
        files = [n for n in self.wrong_size + self.damaged if n.lower().startswith(prefixes) or n == SKU]
        return self.sku, files

    def text(self, tr=t):
        """For the player: the first outcome in full, one line for each other one."""
        outcomes = self.outcomes()
        lines = [outcomes[0].text(tr)]
        lines += [tr(N_('Also: {problem}'), problem=o.line(tr, cause=True)) for o in outcomes[1:]]
        return '\n'.join(lines)

    def short(self, tr=t):
        """One line for the launcher's game status."""
        return tr(N_('{problem} Click Set up... for what to do.'), problem=self.outcome().line(tr))

    def summary(self, full=None):
        """In words for the player (as text())."""
        return self.text()

    def note(self):
        """The voices missing or different, in words, or ''."""
        voices = [o for o in self.outcomes() if o.key == 'voices']
        return voices[0].text() if voices else ''

    def describe(self, name, tr=english):
        """One problem file, with what was expected (for support)."""
        if name in self.missing:
            return tr('{file} is missing', file=name)
        if name in self.long_path:
            return tr('{file}: its path is too long for Windows', file=name)
        if name in self.renamed:
            return tr('{file} is named {found} in your copy', file=name, found=self.names.get(name))
        if name in self.found:
            return tr('{file} is {found} bytes, 1.28 has {expected}', file=name, found=f'{self.found.get(name):,}',
                      expected=f'{self.expected.get(name):,}')
        if name in self.errors:
            return tr("{file} couldn't be read ({kind}: {error})", file=name, kind=self.errors[name][0],
                      error=self.errors[name][1])
        return tr('{file} is different from 1.28 (damaged or modified)', file=name)

    def details(self, limit=20):
        """Lines for the log (support): each problem with what was expected and found, the executables' diagnosis,
        accepted executable forms, names and the voices noted. English."""
        lines = [f'  {self.describe(name)}' + (f' [{self.executables[name][1]}]' if name in self.executables else '')
                 for name in self.problems[:limit]]
        if len(self.problems) > limit:
            lines.append(f'  ... and {len(self.problems) - limit} more')
        if self.online_only:
            lines.append(f'  stored online only (OneDrive): {len(self.online_only)}, for example {self.online_only[0]}')
        if self.forms:
            lines.append('  accepted in another form (same code): ' +
                         ', '.join(f'{name} ({form})' for name, form in sorted(self.forms.items())))
        if self.case_names:
            lines.append(f'  found with other capital letters (the game finds them too): {len(self.case_names)}, '
                         f'for example {next(iter(self.case_names.values()))}')
        if self.regional:
            lines.append(f'  {self.title} edition files checked for being there only: {self.regional}')
        if self.own_files:
            lines.append(f'  {self.title} files missing or not the US copy\'s (noted): {len(self.own_files)}')
            lines += [f'    {name}: ' + (f'{self.found[name]:,} bytes, US {self.expected.get(name, 0):,}'
                                         if name in self.found else 'same size, other contents'
                                         if name not in self.own_missing else 'not there')
                      for name in sorted(self.own_files, key=lambda n: bool(voice_language(n)))[:limit]]  # voices last
        if self.sku and self.sku != self.title:
            lines.append(f'  sku.txt names {self.sku}, param.sfo {self.title or "?"}')
        gone = self.languages_missing()
        for language in gone:
            lines.append(f'  voices missing as a whole: {language}, {len(self.voices_missing.get(language, ()))} of '
                         f'{self.voice_files.get(language, 0)} files')
        fake = self.languages_placeholder()
        for language in fake:
            lines.append(f'  voices not audio (placeholders) as a whole: {language}, '
                         f'{len(self.voices_placeholder.get(language, ()))} of {self.voice_files.get(language, 0)} files')
        for language, names in sorted(self.voices_placeholder.items()):
            if language not in fake:
                lines.append(f'  voice files not audio: {language} {len(names)} (for example {names[0]})')
        if self.language:
            lines.append(f'  game language: {self.language}')
        for language, names in sorted(self.voices.items()):
            if language not in gone + fake:
                lines.append(f'  voices noted: {language} {len(names)} (for example {names[0]})')
        return lines

    def copy_text(self):
        """Everything support needs, in English, to paste into a help post."""
        lines = ['LBPPC file check (' + ('full: every byte' if self.full else 'quick: sizes, code and samples') + ')']
        lines += [o.text(english).replace('\n', ' ') for o in self.outcomes()]
        lines.append(f'Edition {self.title or "?"} version {self.version or "?"}; {self.checked} files checked, '
                     f'{self.sampled} sampled; {gb(self.present_bytes)} of {gb(self.expected_bytes)} GB there')
        lines += self.details(200)
        return '\n'.join(lines)

    def to_dict(self):
        """The whole result, for the report zip (machine-readable)."""
        return {'version': 1, 'full': self.full, 'strict': self.strict, 'severity': self.severity,
                'outcomes': [o.to_dict() for o in self.outcomes()],
                'game': self.game, 'update': self.update, 'edition': self.title, 'app_version': self.version,
                'sku': self.sku, 'checked': self.checked, 'sampled': self.sampled,
                'expected_bytes': self.expected_bytes, 'present_bytes': self.present_bytes,
                'missing': self.missing, 'wrong_size': {n: [self.found.get(n), self.expected.get(n)]
                                                        for n in self.wrong_size},
                'damaged': self.damaged, 'unreadable': {n: [k, str(e)] for n, (k, e) in self.errors.items()},
                'online_only': self.online_only, 'long_path': self.long_path, 'renamed': self.renamed,
                'case_names': self.case_names, 'executables': self.executables, 'forms': self.forms,
                'voices': self.voices, 'voice_files': self.voice_files,
                'languages_missing': self.languages_missing(), 'voices_placeholder': self.voices_placeholder,
                'languages_placeholder': self.languages_placeholder(), 'audio_checked': self.audio_checked,
                'game_language': self.language,
                'regional': self.regional, 'own_files': self.own_files, 'own_missing': sorted(self.own_missing)}


def sku_title(folders):
    """The edition sku.txt names (CUSA00473), or ''."""
    path, found, _name, _error = folders.find(SKU)
    if not found or found.st_size > 4096:
        return ''
    try:
        with _open(path, 'rb') as f:
            match = re.search(rb'CUSA\d{5}', f.read(4096))
    except OSError:
        return ''
    return match.group().decode() if match else ''


def check(folder, full=False, progress=None, cancelled=lambda: False, update=None, strict=False, language=None,
          audio=True):
    """Result for `folder` (the one holding eboot.bin), with `update`'s files over it when the update is kept in a
    folder of its own (as shadPS4 keeps it). progress(done_bytes, total_bytes) during a full check.
    None when cancelled. `strict`: voice files count as problems. `language`: the game's language number ('2') when
    the caller knows it (the launcher's setting, BB_LANGUAGE), for the voices' words. `audio`: voice files are read a
    little to see they are audio, not placeholders (FC-19/FC-20; about 0.3 s for the 4,038 of a complete copy, warm
    cache). Never raises for the player's
    files (each problem is in the result); OSError / ValueError only when the list itself can't be read."""
    entries = manifest()
    sampled = samples()
    result = Result()
    result.strict, result.full = strict, full
    result.language = game_language_name(language)
    result.game, result.update = str(folder), str(update or '')
    if not Path(folder).is_dir() or (update and not Path(update).is_dir()):
        result.gone = True
        return result
    folders = Folders(folder, update)
    info = (system_sfo(update) if update else {}) or system_sfo(folder)
    title = result.title = info.get('TITLE_ID', '')
    result.version = info.get('APP_VER', '')
    if title and title not in CHECKABLE:
        result.unchecked_edition = title
        return result
    result.sku = sku_title(folders)
    unconfirmed = title in UNCONFIRMED
    long_ok = None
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
        if voice:
            result.voice_files[voice] = result.voice_files.get(voice, 0) + 1
        else:
            result.expected_bytes += size
        result.expected[rel] = size
        path, found, renamed, error = folders.find(rel)
        if error is not None:
            result.errors[rel] = (classify(error), error)
            result.unreadable.append(rel)
            done += size
            continue
        if found is None:
            if unconfirmed and not same_code_needed(rel) and '/' in rel and not rel.startswith('output/'):
                result.own_files.append(rel)  # perhaps never in this edition; the archives and maps always are
                result.own_missing.add(rel)
                if not voice:
                    result.expected_bytes -= size
            elif voice:
                result.voices.setdefault(voice, []).append(rel)
                result.voices_missing.setdefault(voice, []).append(rel)
            else:
                result.missing.append(rel)
            done += size
            continue
        actual = found.st_size
        if renamed:
            result.names[rel] = renamed
            if _windows:  # a case-sensitive Windows folder: the game asks for the name as it is, and isn't found
                result.renamed.append(rel)
                done += size
                continue
            result.case_names[rel] = renamed
        if _windows and len(os.path.abspath(str(Path(str(path).removeprefix('\\\\?\\'))))) >= PATH_LIMIT:
            if long_ok is None:
                long_ok = long_paths_enabled()
            if not long_ok:
                result.long_path.append(rel)
                done += size
                continue
        # A voice file there is read a little to see it is audio (voice_audio): copies made on a PS4 without that
        # language pack have placeholders of the right names. Not for OneDrive's online-only files (reading downloads).
        if voice and audio and not unconfirmed and not getattr(found, 'st_file_attributes', 0) & ONLINE_ONLY:
            result.audio_checked += 1
            if not voice_audio.is_real_audio(path):
                result.voices.setdefault(voice, []).append(rel)
                result.voices_placeholder.setdefault(voice, []).append(rel)
                done += size
                continue
        if unconfirmed and not same_code_needed(rel) and not getattr(found, 'st_file_attributes', 0) & ONLINE_ONLY:
            try:
                same = actual == size and (file_sha(path) == sha if full else samples_of(path, size) == sampled[rel]
                                           if rel in sampled else True)
                broken = not same and rel.endswith('.farc') and not whole_archive(path)
            except OSError as read_error:
                result.errors[rel] = (classify(read_error), read_error)
                result.unreadable.append(rel)
                done += size
                continue
            result.sampled += rel in sampled and not full
            if actual != size:
                result.found[rel] = actual
            if broken:
                (result.wrong_size if actual != size else result.damaged).append(rel)
            else:
                if not same:
                    result.own_files.append(rel)
                if not voice:
                    result.present_bytes += size
            done += size
            if progress and full:
                progress(done, total)
            continue
        if regional(rel, title):  # this edition's own version of the file: only its presence is checked
            result.present_bytes += size
            result.regional += 1
            done += size
            continue
        if getattr(found, 'st_file_attributes', 0) & ONLINE_ONLY:  # reading it would download it: not read
            result.online_only.append(rel)
            if not voice:
                result.present_bytes += size if actual == size else 0
            if actual != size:
                result.found[rel] = actual
                (result.voices.setdefault(voice, []) if voice else result.wrong_size).append(rel)
            done += size
            continue
        # An executable: its code decides (in another form, another size), read even in the quick check (the 8 are
        # 20 MB): a same-size changed or still-encrypted one is caught there too.
        if code and (actual != size or not full):
            try:
                with _open(path, 'rb') as f:
                    data = f.read()
            except OSError as read_error:
                result.errors[rel] = (classify(read_error), read_error)
                result.unreadable.append(rel)
                done += size
                continue
            if code_of(data) != code:
                kind = explain_code(data, entry)
                if kind[0] == 'unreadable' and 'prepare.py' in kind[1]:
                    pass  # can't be judged here (no loader): not called damaged
                else:
                    result.executables[rel] = kind
                    if actual != size and kind[0] == 'unreadable':
                        result.found[rel] = actual  # not a program at all, and another size: cut short
                    result.damaged.append(rel)
            else:
                if actual != size:
                    result.forms[rel] = wrapper_of(data[:4096])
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
                with _open(path, 'rb') as f:
                    for block in iter(lambda: f.read(8 << 20), b''):
                        digest.update(block)
                        done += len(block)
                        if progress:
                            progress(done, total)
                        if cancelled():
                            return None
            except OSError as read_error:
                result.errors[rel] = (classify(read_error), read_error)
                result.unreadable.append(rel)
                if not voice:
                    result.present_bytes -= size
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
        elif rel in sampled:
            # The quick check's samples: a file the right size whose middle or end isn't the game's (a copy that
            # stopped partway, the rest of the file zeros).
            try:
                with _open(path, 'rb') as f:
                    mine = []
                    for offset in sample_offsets(size):
                        f.seek(offset)
                        mine.append(hashlib.sha256(f.read(BLOCK)).hexdigest()[:8])
            except OSError as read_error:
                result.errors[rel] = (classify(read_error), read_error)
                result.unreadable.append(rel)
                if not voice:
                    result.present_bytes -= size
                done += size
                continue
            result.sampled += 1
            if ''.join(mine) != sampled[rel]:
                if voice:
                    result.voices.setdefault(voice, []).append(rel)
                else:
                    result.damaged.append(rel)
                    result.present_bytes -= size
            done += size
        else:
            done += size
    return result


def check_safely(folder, **options):
    """check(), with anything unexpected as an outcome (FC-99) rather than an exception: (result or None, error
    text or None)."""
    try:
        return check(folder, **options), None
    except (OSError, ValueError) as error:
        return None, f'no file list ({error})'
    except Exception as error:  # noqa: BLE001 - a bug here must never stop Set up or the game
        return None, f'{type(error).__name__}: {error}'


def failed_text(error, tr=t):
    """The player's words for a check that couldn't run at all (FC-99)."""
    outcome = Outcome('error', (N_("The game files couldn't be checked."), {}), (N_('Error: {error}'), {'error': error}),
                      (N_('Try again. If it keeps happening, make a report.'), {}))
    return outcome.text(tr)


if __name__ == '__main__':
    argv = sys.argv[1:]
    update_arg = argv[argv.index('--update') + 1] if '--update' in argv and argv.index('--update') + 1 < len(argv) \
        else None
    language_arg = argv[argv.index('--language') + 1] if '--language' in argv and \
        argv.index('--language') + 1 < len(argv) else None
    args = [a for a in argv if not a.startswith('--') and a not in (update_arg, language_arg)]
    if '--add-code' in argv and args:
        print(f'{add_code(args[0])} executables fingerprinted in {MANIFEST}')
    elif '--add-samples' in argv and args:
        print(f'{add_samples(args[0])} files sampled in {MANIFEST}')
    elif '--make' in argv and args:
        print(f'{make(args[0])} files listed in {MANIFEST}')
    elif args:
        full, strict = '--full' in argv, '--strict' in argv
        shown = [-1]

        def show(done, whole):
            percent = done * 100 // max(whole, 1)
            if percent != shown[0]:
                shown[0] = percent
                print(f'\r{percent:3d}%', end='', flush=True)
        r = check(args[0], full, show if full else None, update=update_arg, strict=strict,
                  language=language_arg)
        if '--json' in argv:
            print(json.dumps(r.to_dict(), indent=1, default=str))
        else:
            print(('\n' if full else '') + r.text(english))
            for line in r.details(10 ** 6 if strict else 20):
                print(line)
        sys.exit(0 if r.ok else 1)
    else:
        sys.exit(__doc__)
