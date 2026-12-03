"""scripts/game_files.py on synthetic game folders (no game data): the forms a valid copy comes in pass, and broken
copies are caught with a message that names the file.
usage: python tests/test_game_files.py   (from anywhere)"""
import hashlib
import shutil
import struct
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'scripts'))
import game_files as G  # noqa: E402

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
GAME = {  # the known-good copy
    'eboot.bin': wrapped(BODY),
    'sce_module/libc.prx': wrapped(code('libc', 70000)),
    'base_001.farc': code('base', 300000),
    'patch_001.farc': code('patch', 90000),
    'output/orbisguids.map': code('map', 5000),
    'gamedata_orbis/sku.txt': b'US' + bytes(10),
    'gamedata/audio/dialogue/theme_05/level5_s020_010_eve.mp3': code('en', 3000),
    'gamedata/audio/lbp3/dialogue/languages/french/a.mp3': code('fr', 2000),
    'gamedata/audio/dialogue/portuguese/b.mp3': code('pt', 2000),
    'sce_discmap.plt': code('disc', 1000),
    'sce_discmap_patch.plt': code('disc2', 1000),
    'sce_sys/param.sfo': sfo('CUSA00473'),
}

work = Path(tempfile.mkdtemp(prefix='lbppc-game-files-'))
try:
    good = work / 'good'
    for rel, data in GAME.items():
        write(good, rel, data)
    G.MANIFEST = work / 'list.json.gz'
    check(G.make(good) == len(GAME) - 1, 'the list is made from the known-good folder (sce_sys left out)')
    G._LOADED = None

    def copy(name, changes=(), removes=()):
        folder = work / name
        shutil.copytree(good, folder)
        for rel in removes:
            (folder / rel).unlink()
        for rel, data in changes:
            write(folder, rel, data)
        return folder

    r = G.check(good, full=True)
    check(r.ok and not r.voices and r.checked == len(GAME) - 3, 'the known-good copy passes the full check')

    # Valid copies in other forms.
    folder = copy('elf', [('eboot.bin', plain_elf(BODY))])
    r = G.check(folder)
    check(r.ok and r.forms.get('eboot.bin') == 'elf', 'a plain-ELF eboot.bin (a PS4 dumper) passes the quick check')
    check(G.check(folder, full=True).ok, '... and the full check')
    r = G.check(copy('rewrapped', [('eboot.bin', wrapped(BODY, padding=4096))]), full=True)
    check(r.ok and r.forms.get('eboot.bin') == 'self', 'eboot.bin wrapped by another tool (another size) passes')
    r = G.check(copy('nodisc', removes=['sce_discmap.plt', 'sce_discmap_patch.plt']))
    check(r.ok, 'a copy without the disc maps (LBPPC never reads them) passes')
    r = G.check(copy('novoices', removes=['gamedata/audio/lbp3/dialogue/languages/french/a.mp3',
                                          'gamedata/audio/dialogue/portuguese/b.mp3']))
    check(r.ok and set(r.voices) == {'French', 'Portuguese'} and 'voice' in r.summary(False),
          'French and Portuguese voices missing: noted, not an error')
    folder = work / 'novoices'
    check(not G.check(folder, strict=True).ok, '... but an error in strict mode (support)')
    r = G.check(copy('extra', [('gamedata/dlc/extra.farc', b'dlc'), ('LBPDLC/x.bin', b'x')]))
    check(r.ok, 'extra files (DLC merged in) are not errors')

    # The update in its own folder (shadPS4's layout), read over a base game without it.
    base = copy('base', [('eboot.bin', wrapped(code('old eboot'))), ('sce_sys/param.sfo', sfo('CUSA00473', '01.00'))],
                removes=['patch_001.farc'])
    update = work / 'update'
    write(update, 'eboot.bin', GAME['eboot.bin'])
    write(update, 'patch_001.farc', GAME['patch_001.farc'])
    write(update, 'sce_sys/param.sfo', GAME['sce_sys/param.sfo'])
    check(G.check(base, update=update, full=True).ok, 'base game + separate 1.28 update folder passes')
    r = G.check(base)
    check(not r.ok and 'update' in r.summary(False), 'base game without the update: says the update is missing')

    # The European edition, its param.sfo in an Sc0 beside Image0 (PkgEditor): its own sku.txt accepted.
    eu = work / 'eu'
    shutil.copytree(good, eu / 'Image0')
    shutil.rmtree(eu / 'Image0' / 'sce_sys')
    write(eu, 'Sc0/param.sfo', sfo('CUSA00063'))
    write(eu, 'Image0/gamedata_orbis/sku.txt', b'EU' + bytes(20))
    check(G.edition(eu / 'Image0') == 'CUSA00063', 'the edition is read from an Sc0 beside Image0')
    check(G.check(eu / 'Image0').ok, "the European copy's own sku.txt (another size) passes")

    # Broken copies, caught with the file named.
    changed = bytearray(BODY)
    changed[70000] ^= 1  # one byte in block 2 of 4
    r = G.check(copy('changed', [('eboot.bin', plain_elf(bytes(changed)))]))
    check(not r.ok and r.executables['eboot.bin'][0] == 'changed' and '1 of 4' in r.executables['eboot.bin'][1],
          'an eboot.bin with one block changed: caught, the log says 1 of 4 blocks differ')
    check('changed in places' in r.summary(False), '... and the player is told to use an unmodified 1.28 eboot.bin')
    r = G.check(copy('other', [('eboot.bin', plain_elf(code('1.00 eboot')))]))
    check(not r.ok and r.executables['eboot.bin'][0] == 'other' and 'another version' in r.summary(False),
          "another version's eboot.bin: caught as another version")
    r = G.check(copy('encrypted', [('eboot.bin', wrapped(BODY, encrypted=True, padding=16))]))
    check(not r.ok and 'encrypted' in r.summary(False), 'an encrypted eboot.bin (a Store package): says so')
    r = G.check(copy('short', [('base_001.farc', GAME['base_001.farc'][:-1000])]))
    check(not r.ok and r.wrong_size == ['base_001.farc'] and '299,000 bytes, 1.28 has 300,000' in r.summary(False),
          'a cut-short .farc: the wrong size, with both sizes in the message')
    bad = bytearray(GAME['base_001.farc'])
    bad[1234] ^= 0xff
    folder = copy('flipped', [('base_001.farc', bytes(bad))])
    check(G.check(folder).ok, 'a same-size changed .farc passes the quick check (sizes only)')
    r = G.check(folder, full=True)
    check(not r.ok and r.damaged == ['base_001.farc'], '... and is caught by the full check')
    r = G.check(copy('nomap', removes=['output/orbisguids.map']))
    check(not r.ok and r.missing == ['output/orbisguids.map'] and 'output/orbisguids.map is missing' in r.summary(False),
          'a missing required file is named in the message')
    check(any('orbisguids.map' in line for line in r.details()), '... and in the log details')
finally:
    shutil.rmtree(work, ignore_errors=True)
print('All game file checks passed.')
