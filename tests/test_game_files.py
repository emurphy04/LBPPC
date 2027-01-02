"""scripts/game_files.py on synthetic game folders (no game data): the forms a valid copy comes in pass, broken
copies are caught, and each outcome gets its code and plain words (what is wrong, why, what to do).
usage: python tests/test_game_files.py   (from anywhere)"""
import errno
import hashlib
import json
import os
import re
import shutil
import stat
import struct
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'scripts'))
sys.path.insert(0, str(ROOT / 'launcher'))
sys.path.insert(0, str(ROOT / 'tests'))
import game_files as G  # noqa: E402
import audio_samples  # noqa: E402  (voice files laid out as real audio)
import i18n  # noqa: E402

SEGMENT = 200 << 10  # 4 blocks of 64 KiB


def check(condition, message):
    if not condition:
        print('FAIL:', message)
        sys.exit(1)
    print('PASS:', message)


def code(seed, size=SEGMENT):
    out, block = bytearray(), seed.encode()
    while len(out) < size:
        block = hashlib.sha256(block).digest()
        out += block
    return bytes(out[:size])


def elf_header(phoff=64):
    return struct.pack('<16sHHIQQQIHHHHHH', b'\x7fELF\x02\x01\x01' + bytes(9), 0xfe10, 62, 1, 0, phoff, 0, 0, 64,
                       56, 1, 64, 0, 0)


def ph(offset, size):
    return struct.pack('<IIQQQQQQ', 1, 5, offset, 0x400000, 0x400000, size, size, 0x4000)


def plain_elf(body):
    """A plain ELF: one PT_LOAD at file offset 0x1000."""
    data = bytearray(elf_header() + ph(0x1000, len(body)))
    data += bytes(0x1000 - len(data)) + body
    return bytes(data)


def wrapped(body, encrypted=False, padding=0):
    """A PS4 wrapper around the same ELF: one segment, its data after `padding` extra bytes (another tool's
    layout)."""
    base = 32 + 32
    header = elf_header() + ph(0x1000, len(body))
    offset = base + len(header) + 0x100 + padding
    flags = 0x800 | (2 if encrypted else 0)  # loaded, segment 0
    data = bytearray(b'O\x15=\x1d' + bytes(20) + struct.pack('<H', 1) + bytes(6))
    data += struct.pack('<QQQQ', flags, offset, len(body), len(body))
    data += header
    data += bytes(offset - len(data)) + body
    return bytes(data)


def write(folder, rel, data):
    path = folder / rel
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


def sfo(title, version='01.28'):
    """A param.sfo with TITLE_ID and APP_VER."""
    keys = b'APP_VER\0TITLE_ID\0'
    values = version.encode().ljust(8, b'\0') + title.encode().ljust(12, b'\0')
    table_keys, table_values = 20 + 2 * 16, 20 + 2 * 16 + len(keys)
    data = struct.pack('<4sIIII', b'\0PSF', 0x101, table_keys, table_values, 2)
    data += struct.pack('<HHIII', 0, 0x0204, 6, 8, 0) + struct.pack('<HHIII', 8, 0x0204, 10, 12, 8)
    return data + keys + values


BODY = code('eboot')
BIG = 3 << 20  # a file the quick check samples (1 MiB and more)
GAME = {  # the known-good copy
    'eboot.bin': wrapped(BODY),
    'sce_module/libc.prx': wrapped(code('libc', 70000)),
    'gamedata_orbis/spu/spu.prx': wrapped(code('spu', 70000)),
    'base_001.farc': code('base', 300000),
    'chunk1_001.farc': code('chunk', BIG),
    'patch_001.farc': code('patch', 90000),
    'output/orbisguids.map': code('map', 5000),
    'gamedata_orbis/sku.txt': b'CUSA00473_00',
    'gamedata_orbis/videos/lbp3/lbp3_attract.bik': code('bik', 2 << 20),
    'gamedata/audio/dialogue/theme_05/level5_s020_010_eve.mp3': code('en', 3000),
    'gamedata/audio/lbp3/dialogue/languages/french/a.mp3': audio_samples.mp3('fr'),
    'gamedata/audio/dialogue/portuguese/b.mp3': audio_samples.mp3('pt'),
    'sce_discmap.plt': code('disc', 1000),
    'sce_discmap_patch.plt': code('disc2', 1000),
    'sce_sys/param.sfo': sfo('CUSA00473'),
}
JARGON = re.compile(r'\b(hash|sha|fingerprint|block|eboot|self|fself|elf|prx|farc|byte|bytes|segment)\b', re.I)

work = Path(tempfile.mkdtemp(prefix='lbppc-game-files-'))
real_stat, real_open, real_windows = G._stat, G._open, G._windows
try:
    good = work / 'good'
    for rel, data in GAME.items():
        write(good, rel, data)
    G.MANIFEST = work / 'list.json.gz'
    check(G.make(good) == len(GAME) - 1, 'the list is made from the known-good folder (sce_sys left out)')
    G._LOADED = None
    check(set(G.samples()) == {'chunk1_001.farc', 'gamedata_orbis/videos/lbp3/lbp3_attract.bik'},
          'the files of 1 MiB and more (not executables) get block samples')

    def copy(name, changes=(), removes=()):
        folder = work / name
        shutil.copytree(good, folder)
        for rel in removes:
            (folder / rel).unlink()
        for rel, data in changes:
            write(folder, rel, data)
        return folder

    def codes(result):
        return [o.code for o in result.outcomes()]

    r = G.check(good, full=True)
    check(r.ok and not r.voices and r.checked == len(GAME) - 3 and codes(r) == ['FC-00'],
          'the known-good copy passes the full check (FC-00)')
    r = G.check(good)
    check(r.ok and r.sampled == 2 and codes(r) == ['FC-00'] and 'complete' in r.text(),
          'the known-good copy passes the quick check, its two large files sampled')

    # --- Valid copies in other forms: no false alarms.
    folder = copy('elf', [('eboot.bin', plain_elf(BODY))])
    r = G.check(folder)
    check(r.ok and r.forms.get('eboot.bin') == 'elf', 'a plain-ELF eboot.bin (a PS4 dumper) passes the quick check')
    check(G.check(folder, full=True).ok, '... and the full check')
    r = G.check(copy('rewrapped', [('eboot.bin', wrapped(BODY, padding=4096))]), full=True)
    check(r.ok and r.forms.get('eboot.bin') == 'self', 'eboot.bin wrapped by another tool (another size) passes')
    r = G.check(copy('rewrapped_prx', [('sce_module/libc.prx', plain_elf(code('libc', 70000)))]))
    check(r.ok and r.forms.get('sce_module/libc.prx') == 'elf', 'a plain-ELF module (.prx) passes too')
    r = G.check(copy('nodisc', removes=['sce_discmap.plt', 'sce_discmap_patch.plt']))
    check(r.ok, 'a copy without the disc maps (LBPPC never reads them) passes')
    r = G.check(copy('novoices', removes=['gamedata/audio/lbp3/dialogue/languages/french/a.mp3',
                                          'gamedata/audio/dialogue/portuguese/b.mp3']))
    check(r.ok and set(r.voices) == {'French', 'Portuguese'} and codes(r) == ['FC-01'] and r.severity == 'note',
          'French and Portuguese voices missing (#90: 2,109 French files): a note (FC-01), not an error')
    check('French and Portuguese' in r.text() and 'Nothing to do' in r.text(), '... saying which and that it plays')
    folder = work / 'novoices'
    check(not G.check(folder, strict=True).ok, '... but an error in strict mode (support)')
    r = G.check(copy('extra', [('gamedata/dlc/extra.farc', b'dlc'), ('LBPDLC/x.bin', b'x'),
                               ('base_001.farc.lbppc-part', b'half')]))
    check(r.ok, 'extra files (DLC merged in, an old setup\'s .lbppc-part) are not errors')
    folder = copy('readonly')
    for path in folder.rglob('*'):
        if path.is_file():
            path.chmod(stat.S_IREAD)
    check(G.check(folder, full=True).ok, 'read-only files (as extractions leave them) pass')
    for path in folder.rglob('*'):
        if path.is_file():
            path.chmod(stat.S_IREAD | stat.S_IWRITE)

    # The update in its own folder (shadPS4's layout), read over a base game without it.
    base = copy('base', [('eboot.bin', wrapped(code('old eboot'))), ('sce_sys/param.sfo', sfo('CUSA00473', '01.00'))],
                removes=['patch_001.farc'])
    update = work / 'update'
    write(update, 'eboot.bin', GAME['eboot.bin'])
    write(update, 'patch_001.farc', GAME['patch_001.farc'])
    write(update, 'sce_sys/param.sfo', GAME['sce_sys/param.sfo'])
    check(G.check(base, update=update, full=True).ok, 'base game + separate 1.28 update folder passes')
    r = G.check(base)
    check(not r.ok and codes(r) == ['FC-02'] and 'version 1' in r.text(),
          'base game without the update: FC-02, the update is missing (found version 1.00), nothing else said')

    # The European edition, its param.sfo in an Sc0 beside Image0 (PkgEditor): its own sku.txt accepted.
    eu = work / 'eu'
    shutil.copytree(good, eu / 'Image0')
    shutil.rmtree(eu / 'Image0' / 'sce_sys')
    write(eu, 'Sc0/param.sfo', sfo('CUSA00063'))
    write(eu, 'Image0/gamedata_orbis/sku.txt', b'CUSA00063_00 EU')
    write(eu, 'Image0/gamedata_orbis/spu/spu.prx', wrapped(code('eu spu', 70000)))
    check(G.edition(eu / 'Image0') == 'CUSA00063', 'the edition is read from an Sc0 beside Image0')
    r = G.check(eu / 'Image0')
    check(r.ok and codes(r) == ['FC-00'] and r.regional > 0,
          "the European copy's own sku.txt and SPU plugin (other sizes, other code) pass")
    check(any('checked for being there only' in line for line in r.details()), '... and the log says those files '
          'were only checked for being there')

    # Names in other capital letters: found by the game on Linux (accepted), not in a case-sensitive Windows folder.
    folder = copy('case', removes=['output/orbisguids.map'], changes=[('Output/OrbisGuids.map', GAME['output/orbisguids.map'])])

    def case_sensitive_stat(path, *args, **kwargs):
        """os.stat as in a case-sensitive folder (Linux, or Windows with WSL's case sensitivity)."""
        path = Path(str(path).removeprefix('\\\\?\\'))
        if path.exists() and path.name not in os.listdir(path.parent):
            raise FileNotFoundError(errno.ENOENT, 'not found', str(path))
        parts = Path(path).parts
        for i in range(1, len(parts)):
            parent = Path(*parts[:i])
            if parent.is_dir() and parts[i] not in os.listdir(parent):
                raise FileNotFoundError(errno.ENOENT, 'not found', str(path))
        return real_stat(path, *args, **kwargs)

    G._stat, G._windows = case_sensitive_stat, False
    r = G.check(folder)
    check(r.ok and list(r.case_names) == ['output/orbisguids.map'] and codes(r) == ['FC-00'],
          'Linux: a name in other capital letters is accepted (the game finds it: runtime_file.c fold_case)')
    G._windows = True
    r = G.check(folder)
    check(not r.ok and codes(r) == ['FC-14'] and r.renamed == ['output/orbisguids.map'],
          'a case-sensitive Windows folder (WSL): the game would not find it, FC-14')
    G._stat, G._windows = real_stat, real_windows

    # Long paths on Windows (the limit made small to test it): a problem only while Windows' long paths are off.
    folder = copy('long')
    G._windows, G.PATH_LIMIT = True, len(str(folder)) + 20
    enabled = G.long_paths_enabled
    G.long_paths_enabled = lambda: False
    r = G.check(folder)
    check(not r.ok and codes(r) == ['FC-13'] and 'gamedata/audio/dialogue/theme_05/level5_s020_010_eve.mp3' in
          r.long_path and 'base_001.farc' not in r.long_path, 'paths over the limit with long paths off: FC-13')
    G.long_paths_enabled = lambda: True
    check(G.check(folder).ok, '... and fine with long paths on (LBPPC-Game.exe is longPathAware)')
    G._windows, G.PATH_LIMIT, G.long_paths_enabled = real_windows, 260, enabled

    # Other editions: no list to check them against, said as such (not a pass, not a fail).
    r = G.check(copy('japan', [('sce_sys/param.sfo', sfo('CUSA00601'))]))
    check(r.ok and codes(r) == ['FC-15'] and r.severity == 'unchecked' and 'CUSA00601' in r.text(),
          "another edition (Japanese): FC-15, \"can't be checked\" rather than a pass or a fail")

    # The Latin American and Asian editions: the US program needed, their other files only noted.
    FARC = code('asian base', 200000) + b'FARC'
    for title, region in (('CUSA00810', 'Latin American'), ('CUSA00693', 'Asian')):
        own = ('sce_sys/param.sfo', sfo(title))
        r = G.check(copy(f'{title} same', [own]))
        check(r.ok and codes(r) == ['FC-00'] and not r.executables, f'{region}: a copy with the US files passes')
        for full in (False, True):
            r = G.check(copy(f'{title} own {full}', [
                own, ('base_001.farc', FARC), ('gamedata_orbis/sku.txt', b'HP9000'),
                ('gamedata_orbis/spu/spu.prx', wrapped(code('own spu', 70000))),
                ('gamedata_orbis/videos/lbp3/lbp3_attract.bik', code('own bik', 2 << 20))],
                removes=['gamedata/audio/lbp3/dialogue/languages/french/a.mp3']), full=full)
            check(r.ok and codes(r) == ['FC-21'] and len(r.own_files) == (5 if full else 4) and region in r.text(),
                  f'{region} (full={full}): its own archive, sku, SPU plugin, video and voices are a note (FC-21)')
        check('base_001.farc' in '\n'.join(r.details()), '... named in the details for support')
        r = G.check(copy(f'{title} cut', [own, ('base_001.farc', FARC[:-1000])]))
        check(not r.ok and codes(r) == ['FC-07'], f'{region}: an archive cut short is still caught')
        r = G.check(copy(f'{title} noarchive', [own], removes=['base_001.farc']))
        check(not r.ok and codes(r) == ['FC-06'], f'{region}: a missing archive is still caught')
        r = G.check(copy(f'{title} program', [own, ('eboot.bin', wrapped(code(title)))]))
        check(not r.ok and codes(r) == ['FC-22'] and r.executables and region in r.text(),
              f'{region}: another main program: FC-22, never started')
        r = G.check(copy(f'{title} module', [own, ('sce_module/libc.prx', wrapped(code(title, 70000)))]))
        check(not r.ok and codes(r) == ['FC-22'], '... nor with another system module')
        r = G.check(copy(f'{title} old', [('sce_sys/param.sfo', sfo(title, '01.00')),
                                          ('eboot.bin', wrapped(code('old')))], removes=['patch_001.farc']))
        check(codes(r) == ['FC-02'], f'{region}: the base game alone still asks for the update (FC-02)')

    # --- Broken copies, caught.
    changed = bytearray(BODY)
    changed[70000] ^= 1  # one byte in block 2 of 4
    r = G.check(copy('changed', [('eboot.bin', plain_elf(bytes(changed)))]))
    check(not r.ok and r.executables['eboot.bin'][0] == 'changed' and '1 of 4' in r.executables['eboot.bin'][1],
          'an eboot.bin with one block changed: caught, the log says 1 of 4 blocks differ')
    check(codes(r) == ['FC-05'] and 'modified' in r.text(), '... FC-05: the main program has been modified')
    r = G.check(copy('other', [('eboot.bin', plain_elf(code('1.00 eboot')))]))
    check(not r.ok and r.executables['eboot.bin'][0] == 'other' and codes(r) == ['FC-03'],
          "another version's eboot.bin: FC-03, not version 1.28")
    check('even though the copy says 1.28' in r.text(), '... saying the copy is labelled 1.28 all the same')
    r = G.check(copy('encrypted', [('eboot.bin', wrapped(BODY, encrypted=True, padding=16)),
                                   ('sce_module/libc.prx', wrapped(code('libc', 70000), encrypted=True))]))
    check(not r.ok and codes(r) == ['FC-04'] and 'encrypted' in r.text(),
          'encrypted executables (a Store package): FC-04 alone, not also "damaged"')
    r = G.check(copy('garbage', [('eboot.bin', b'O\x15=\x1d' + bytes(len(GAME['eboot.bin']) - 4))]))
    check(not r.ok and r.executables['eboot.bin'][0] == 'unreadable' and codes(r) == ['FC-08'],
          'an eboot.bin of the right size that is no program at all: damaged (FC-08), no exception')
    r = G.check(copy('cut_eboot', [('eboot.bin', GAME['eboot.bin'][:5000])]))
    check(not r.ok and codes(r) == ['FC-07'] and 'eboot.bin is 5,000 bytes' in r.copy_text(),
          'a cut-short eboot.bin: incomplete (FC-07), sizes in the details')
    r = G.check(copy('short', [('base_001.farc', GAME['base_001.farc'][:-1000])]))
    check(not r.ok and r.wrong_size == ['base_001.farc'] and codes(r) == ['FC-07'] and
          'base_001.farc is 299,000 bytes, 1.28 has 300,000' in '\n'.join(r.details()),
          'a cut-short .farc: FC-07, both sizes in the details for support')
    check('size' in r.text() and 'stopped partway' in r.text(), '... the player is told why in plain words')

    # #150: the main program of another version and a 276-byte stand-in for a 127 MB video.
    r = G.check(copy('t150', [('eboot.bin', plain_elf(code('1.27 eboot'))),
                              ('gamedata_orbis/videos/lbp3/lbp3_attract.bik', bytes(276))]))
    check(codes(r) == ['FC-03', 'FC-07'] and 'stand-in' in r.text() and 'Also:' in r.text(),
          '#150: FC-03 first, then FC-07 naming tiny stand-in files')

    # Same size, wrong contents: a copy that stopped partway on a drive that sets the size first (zeros after).
    big = bytearray(GAME['chunk1_001.farc'])
    big[len(big) - (1 << 20):] = bytes(1 << 20)
    r = G.check(copy('zerotail', [('chunk1_001.farc', bytes(big))]))
    check(not r.ok and r.damaged == ['chunk1_001.farc'] and codes(r) == ['FC-08'],
          'a same-size file with a zero-filled tail: caught by the quick check (FC-08)')
    big = bytearray(GAME['chunk1_001.farc'])
    big[len(big) // 2 + 10] ^= 1
    check(not G.check(copy('middle', [('chunk1_001.farc', bytes(big))])).ok,
          'one byte changed in the middle block: caught by the quick check')
    bad = bytearray(GAME['base_001.farc'])
    bad[1234] ^= 0xff
    folder = copy('flipped', [('base_001.farc', bytes(bad))])
    check(G.check(folder).ok, 'a same-size change outside the samples passes the quick check (its known limit)')
    r = G.check(folder, full=True)
    check(not r.ok and r.damaged == ['base_001.farc'] and codes(r) == ['FC-08'],
          '... and is caught by the full check (Check files)')
    r = G.check(copy('nomap', removes=['output/orbisguids.map']))
    check(not r.ok and r.missing == ['output/orbisguids.map'] and codes(r) == ['FC-06'] and 'Missing files: 1' in
          r.text(), 'a missing required file: FC-06 with the count')
    check(any('orbisguids.map' in line for line in r.details()), '... and named in the log details')
    r = G.check(copy('nopatch', removes=['patch_001.farc']))
    check(codes(r) == ['FC-06'], 'a 1.28 copy (param.sfo and program) without patch_001.farc: incomplete (FC-06), '
          'not "the update is missing"')
    many = [rel for rel in GAME if rel.endswith(('.map', '.bik', 'sku.txt', '.mp3')) and 'french' not in rel and
            'portuguese' not in rel]
    r = G.check(copy('incomplete', removes=many))
    check(codes(r) == ['FC-06'] and 'interrupted' in r.text(), 'an incomplete copy: "interrupted" as the likely cause')

    # Mixed regions (#140): a US update over European game files.
    r = G.check(copy('mixed', [('gamedata_orbis/sku.txt', b'CUSA00063_00'),
                               ('gamedata_orbis/spu/spu.prx', wrapped(code('eu spu', 70000)))]))
    check(not r.ok and codes(r) == ['FC-09'] and 'two regions' in r.text() and 'US' in r.text(),
          '#140: US update over European game files: FC-09, both regions named')
    r = G.check(copy('mixed_sku', [('gamedata_orbis/sku.txt', b'CUSA00063_00')]))
    check(r.ok and codes(r) == ['FC-09'] and r.severity == 'warn',
          'only sku.txt names the other region: FC-09 as a warning (may crash), Set up goes on')

    # --- Robustness: read errors are said as what they are, never "missing" or "the wrong size".
    class WinError(OSError):
        def __init__(self, winerror, text):
            super().__init__(errno.EINVAL, text)
            self.winerror = winerror

    def failing_open(names, error):
        def fake(path, *args, **kwargs):
            if any(str(path).replace('\\', '/').endswith(name) for name in names):
                raise error
            return real_open(path, *args, **kwargs)
        return fake

    for name, error, code_ in (('permission denied', PermissionError(errno.EACCES, 'Permission denied'), 'FC-10'),
                               ('in use (antivirus)', WinError(32, 'being used by another process'), 'FC-10'),
                               ('blocked as a virus', WinError(225, 'contains a virus'), 'FC-10'),
                               ('a disk error', OSError(errno.EIO, 'Input/output error'), 'FC-11'),
                               ('a CRC error', WinError(23, 'data error (cyclic redundancy check)'), 'FC-11'),
                               ('OneDrive offline', WinError(362, 'The cloud file provider is not running'), 'FC-12')):
        G._open = failing_open(['eboot.bin', 'chunk1_001.farc'], error)
        r = G.check(good)
        check(not r.ok and codes(r) == [code_] and not r.missing and not r.wrong_size and
              sorted(r.unreadable) == ['chunk1_001.farc', 'eboot.bin'], f'quick check, {name}: {code_}')
        r = G.check(good, full=True)
        check(not r.ok and codes(r) == [code_], f'full check, {name}: {code_}')
    G._open = real_open

    def stat_with(names, attributes=0, error=None):
        class Stat:
            def __init__(self, real):
                self.st_mode, self.st_size, self.st_file_attributes = real.st_mode, real.st_size, attributes

        def fake(path, *args, **kwargs):
            if any(str(path).replace('\\', '/').endswith(name) for name in names):
                if error:
                    raise error
                return Stat(real_stat(path, *args, **kwargs))
            return real_stat(path, *args, **kwargs)
        return fake

    opened = []

    def watching_open(path, *args, **kwargs):
        opened.append(str(path).replace('\\', '/'))
        return real_open(path, *args, **kwargs)

    G._stat, G._open = stat_with(['chunk1_001.farc', 'eboot.bin'], attributes=0x400000), watching_open
    r = G.check(good)
    check(r.ok and codes(r) == ['FC-12'] and r.severity == 'warn' and len(r.online_only) == 2 and
          not any(p.endswith(('chunk1_001.farc', 'eboot.bin')) for p in opened),
          'OneDrive online-only files: FC-12 as a warning, and not read (reading would download them)')
    G._stat, G._open = stat_with(['base_001.farc'], error=PermissionError(errno.EACCES, 'Permission denied')), real_open
    r = G.check(good)
    check(not r.ok and codes(r) == ['FC-10'] and not r.missing, "a file whose details can't be read: FC-10, not missing")
    G._stat = real_stat
    r = G.check(work / 'unplugged')
    check(not r.ok and codes(r) == ['FC-16'], 'the game folder gone (a drive unplugged): FC-16, not 7,000 missing files')
    G._open = failing_open(['base_001.farc'], OSError(errno.EIO, 'Input/output error'))
    r = G.check(good, full=True)
    check(not r.ok and r.unreadable == ['base_001.farc'] and codes(r) == ['FC-11'], 'a drive error midway through '
          'the full check: FC-11')
    G._open = real_open
    loaded = G.manifest

    def broken():
        raise RuntimeError('bug')
    G.manifest = broken
    result, error = G.check_safely(good)
    check(result is None and 'RuntimeError' in error and 'FC-99' in G.failed_text(error),
          'an unexpected error inside the check: FC-99 words, no traceback')
    G.manifest = loaded

    # --- What the player and support get.
    r = G.check(copy('report', [('eboot.bin', plain_elf(code('1.00 eboot')))], removes=['output/orbisguids.map']))
    data = json.loads(json.dumps(r.to_dict(), default=str))
    check(data['outcomes'][0]['code'] == 'FC-03' and data['missing'] == ['output/orbisguids.map'] and
          data['executables']['eboot.bin'][0] == 'other', 'to_dict: the whole result, machine-readable (report zip)')
    text = r.copy_text()
    check('FC-03' in text and 'FC-06' in text and 'output/orbisguids.map is missing' in text and
          'code blocks differ' in text, 'Copy details: every outcome, file and diagnosis, in English')

    # Every outcome's main line in plain words (no jargon), with a cause and an action, in a code the docs explain.
    samples = {}
    for name, result in (('ok', G.check(good)), ('ok full', G.check(good, full=True))):
        samples[name] = result
    fake = G.Result()
    fake.missing, fake.wrong_size, fake.damaged = ['a', G.UPDATE_FILE], ['b'], ['c']
    fake.found, fake.expected = {'b': 1}, {'b': 2}
    samples['no update'] = fake
    every = G.Result()
    every.missing, every.wrong_size, every.damaged, every.renamed, every.long_path = ['a'], ['b'], ['c'], ['d'], ['e']
    every.found, every.online_only = {'b': 1}, ['f']
    every.errors = {'g': (G.LOCKED, 'x'), 'h': (G.DISK, 'x')}
    every.voices = {'French': ['v']}
    every.executables = {'eboot.bin': ('changed', 'x')}
    every.title, every.sku, every.damaged = 'CUSA00473', 'CUSA00063', ['c', 'eboot.bin']
    samples['everything'] = every
    for kind in ('encrypted', 'other'):
        one = G.Result()
        one.executables, one.damaged = {'eboot.bin': (kind, 'x')}, ['eboot.bin']
        samples[kind] = one
    for language in ('', 'French'):  # a whole language's voices missing (FC-17), the game set to it (FC-18)
        one = G.Result()
        names = [f'gamedata/audio/dialogue/french/{i}.mp3' for i in range(G.LANGUAGE_SET_MIN)]
        one.voice_files, one.voices_missing, one.voices = {'French': len(names)}, {'French': names}, {'French': names}
        one.language = language
        samples[f'language {language}'] = one
        fake = G.Result()  # the same files there but placeholders, not audio (FC-19, FC-20)
        fake.voice_files, fake.voices_placeholder, fake.voices = {'French': len(names)}, {'French': names}, \
            {'French': names}
        fake.language = language
        samples[f'placeholder {language}'] = fake
    for key in ('gone', 'unchecked_edition'):
        one = G.Result()
        setattr(one, key, 'CUSA00693' if key == 'unchecked_edition' else True)
        samples[key] = one
    for key in ('own_files', 'program'):  # the editions not compared with the list yet (FC-21, FC-22)
        one = G.Result()
        one.title, one.version = 'CUSA00693', '01.28'
        if key == 'own_files':
            one.own_files = ['gamedata/a.bin']
        else:
            one.executables, one.damaged = {'eboot.bin': ('other', 'x')}, ['eboot.bin']
        samples[key] = one
    seen = set()
    for name, result in samples.items():
        for outcome in result.outcomes():
            seen.add(outcome.code)
            headline = outcome.say(outcome.headline, G.english)
            check(not JARGON.search(headline), f'{outcome.code} headline has no jargon: {headline}')
            if outcome.code != 'FC-00':
                check(outcome.cause and outcome.action, f'{outcome.code} says why and what to do')
    check(seen >= {code_ for code_, _s in G.OUTCOMES.values() if code_ != 'FC-99'},
          f'every outcome code is reached by the message tests ({len(seen)})')
    check(codes(every)[:3] == ['FC-09', 'FC-05', 'FC-10'], 'with many problems, the most telling one comes first')
    check(len(every.text().splitlines()) == len(every.outcomes()) + 1, '... the others one line each ("Also:")')
    docs = (ROOT / 'docs' / 'troubleshooting.md').read_text(encoding='utf-8')
    missing_docs = [code_ for code_, _s in G.OUTCOMES.values() if code_ not in docs]
    check(not missing_docs, f'every code is explained in docs/troubleshooting.md {missing_docs}')
    listed = json.loads((ROOT / 'launcher' / 'lang' / 'strings.json').read_text(encoding='utf-8'))
    untracked = [text for text in i18n.extract(ROOT) if text not in listed]
    check(not untracked, f'every launcher text is in strings.json for translators (i18n.py --extract) {untracked[:3]}')
    short = G.check(copy('short2', [('base_001.farc', b'x')])).short()
    check('FC-07' in short and '\n' not in short, "the launcher's one-line status names the code")

    # Set up (scripts/game_setup.py) stops on "can't play" with the outcome's words, and goes on with a warning.
    import game_setup  # noqa: E402
    try:
        game_setup.Plan(work / 'nomap')
        check(False, 'Set up stops on a missing file')
    except game_setup.SetupError as error:
        check('FC-06' in str(error) and 'Copy the game from your PS4 again' in str(error),
              'Set up stops on a missing file with FC-06, its cause and what to do')
    plan = game_setup.Plan(work / 'mixed_sku')
    check(plan.files.severity == 'warn' and plan.files.outcome().code == 'FC-09',
          'Set up goes on with a warning (FC-09 from sku.txt only), kept for the launcher to show')
    check(game_setup.Plan(good).files.ok, 'Set up of the known-good copy: no file problem')
finally:
    G._stat, G._open, G._windows = real_stat, real_open, real_windows
    for path in work.rglob('*'):
        try:
            path.chmod(stat.S_IREAD | stat.S_IWRITE | stat.S_IEXEC)
        except OSError:
            pass
    shutil.rmtree(work, ignore_errors=True)
print('All game file checks passed.')
