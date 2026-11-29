#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Quit Game in LBP3's own pause menu (CUSA00473 1.28), in place of Good Grief!.

The pause menu is a script, ModalOverlayStateMainMenu (patch_001.farc). Its Good Grief! button
(DoGriefReportButton) takes its label from LAMS.Translate and, pressed, opens the grief report
warning. Here the button asks Translate for two keys of LBPPC's own instead, which the runtime
answers (probe.c, quit_menu_install): QUIT_LABEL is the button's text ("Quit Game", or "Press again
to quit" after a first press), QUIT_ACTION a press. The button is also enabled offline, where the
game greys Good Grief! out.

The game finds a script by its GUID in output/orbisguids.map, which names a hash, and the hash in a
.farc's table. The edited script gets its own hash: out/file_edits.bin tells the runtime's file
layer (runtime_file.c) to show patch_001.farc with the script added after its data and a table that
includes it, and the map with that entry's size and hash changed. The game files are not changed.

Script format: ennuo's cwlib (RScript), revision 0x3f9 with compressed integers.
"""
import argparse
import bisect
import hashlib
import struct
import zlib
from pathlib import Path

SCRIPT_PATH = b'gamedata/scripts/modaloverlaystatemainmenu.ff'
SCRIPT_SHA1 = bytes.fromhex('50500623d5a50337d172c5c8f21f15407b894e1c')  # the 1.28 patch's
FARC = 'patch_001.farc'
MAP = 'output/orbisguids.map'
FUNCTION = 'DoGriefReportButton__Q5Gooeyi'
GRIEF_LABEL = -912847811                # Good Grief!'s LAMS key
QUIT_LABEL, QUIT_ACTION = 0x4C425051, 0x4C425058  # 'LBPQ', 'LBPX': probe.c's
LCi, CALL, B, NEW_OBJECT, RETURN = 0x03, 0xa4, 0xa6, 0xb5, 0xa5


class Reader:
    """Compressed-integer reads (uleb128; strings' lengths zigzag), big-endian fixed sizes."""
    def __init__(self, data):
        self.data, self.at = data, 0

    def u8(self):
        self.at += 1
        return self.data[self.at - 1]

    def i16(self):
        self.at += 2

    def uleb(self):
        value = shift = 0
        while True:
            byte = self.u8()
            value |= (byte & 0x7f) << shift
            if not byte & 0x80:
                return value
            shift += 7

    def string(self):
        n = self.uleb()
        n = (n >> 1) ^ -(n & 1)
        self.at += n
        return self.data[self.at - n:self.at]

    def resource(self):
        self.uleb()
        kind = self.u8()
        if kind & 2:
            self.uleb()
        if kind & 1:
            self.at += 20

    def rows(self, read):
        return [read() for _ in range(self.uleb())]

    def vector(self):
        n = self.uleb()
        if not n:
            return []
        width, values = self.u8(), [0] * n
        for byte in range(width):
            for i in range(n):
                values[i] |= self.u8() << (8 * byte)
        return values


def uleb(value):
    out = bytearray()
    while True:
        byte = value & 0x7f
        value >>= 7
        out.append(byte | (0x80 if value else 0))
        if not value:
            return bytes(out)


def code_of(body):
    """The bytecode (offset of its count, its end, the instructions) and each function's name and range."""
    r = Reader(body)
    r.string(); r.resource(); r.i16()
    r.rows(lambda: (r.u8(), r.u8(), r.u8(), r.u8(), r.resource(), r.uleb()))  # type references
    r.rows(lambda: (r.uleb(), r.uleb()))                                      # field references
    r.rows(lambda: (r.uleb(), r.uleb()))                                      # function references
    r.rows(lambda: (r.i16(), r.uleb(), r.uleb()))                             # fields
    r.rows(lambda: (r.i16(), r.uleb(), r.uleb(), r.uleb(), r.uleb()))         # properties

    def function():
        r.i16(); r.uleb(); name = r.uleb()
        ranges = [struct.unpack_from('>HH', body, r.at + 4 * i) for i in range(4)]
        r.at += 16
        r.uleb()
        return name, ranges[1][0], ranges[1][0] + ranges[1][1]
    functions = r.rows(function)
    r.rows(lambda: (r.uleb(), r.uleb()))                                      # arguments
    start = r.at
    code = r.rows(r.uleb)
    end = r.at
    r.rows(lambda: (r.u8(), r.u8()))                                          # line numbers (i16)
    r.rows(lambda: (r.i16(), r.uleb(), r.uleb(), r.uleb()))                   # locals
    offsets = r.vector()
    size = r.uleb()
    pool = body[r.at:r.at + size]
    names = [pool[a:pool.index(b'\0', a)] for a in offsets]
    return start, end, code, [(names[n].decode(), b, e) for n, b, e in functions]


def script_of(body):
    """The whole script layout settings_menu.py needs: the bytecode and line numbers with where they sit in
    body, each function's name, ranges (arguments, bytecode, line numbers, locals) and where its ranges are
    stored, and the "Type.function" name of every function reference (what a CALL's index names)."""
    r = Reader(body)
    r.string(); r.resource(); r.i16()
    types = r.rows(lambda: (r.u8(), r.u8(), r.u8(), r.u8(), r.resource(), r.uleb()))
    r.rows(lambda: (r.uleb(), r.uleb()))                                      # field references
    function_refs = r.rows(lambda: (r.uleb(), r.uleb()))
    r.rows(lambda: (r.i16(), r.uleb(), r.uleb()))                             # fields
    r.rows(lambda: (r.i16(), r.uleb(), r.uleb(), r.uleb(), r.uleb()))         # properties

    def function():
        r.i16(); r.uleb(); name = r.uleb()
        at = r.at
        ranges = [struct.unpack_from('>HH', body, at + 4 * i) for i in range(4)]
        r.at += 16
        r.uleb()
        return name, ranges, at
    functions = r.rows(function)
    r.rows(lambda: (r.uleb(), r.uleb()))                                      # arguments
    code_start = r.at
    code = r.rows(r.uleb)
    count = r.uleb()                                                          # line numbers (i16 each)
    lines = [body[r.at + 2 * i:r.at + 2 * i + 2] for i in range(count)]
    r.at += 2 * count
    lines_end = r.at
    r.rows(lambda: (r.i16(), r.uleb(), r.uleb(), r.uleb()))                   # locals
    offsets = r.vector()
    size = r.uleb()
    pool = body[r.at:r.at + size]
    names = [pool[a:pool.index(b'\0', a)].decode('latin-1') for a in offsets]
    type_name = lambda t: names[types[t][5]] if t < len(types) and types[t][5] < len(names) else f'type{t}'
    return {
        'code': code, 'code_start': code_start, 'lines': lines, 'lines_end': lines_end,
        'functions': [{'name': names[n], 'ranges': rg, 'ranges_at': at} for n, rg, at in functions],
        'call_names': [f'{type_name(t)}.{names[n]}' for t, n in function_refs],
    }


def high(bits, value):
    return (bits & 0xffffffff) | ((value & 0xffffffff) << 32)


def edit(code, begin, end):
    """DoGriefReportButton, checked instruction by instruction against the 1.28 script first (False: not changed)."""
    c = code[begin:end]
    s32 = lambda bits: struct.unpack('<i', struct.pack('<I', bits >> 32))[0]
    expected = [(0, LCi, GRIEF_LABEL), (2, CALL, None), (6, B, 2), (7, LCi, 2), (23, NEW_OBJECT, None), (44, RETURN, None)]
    if len(c) != 45 or any(c[i] & 0xff != op or (value is not None and s32(c[i]) != value) for i, op, value in expected):
        return False
    c[0] = high(c[0], QUIT_LABEL)    # the label: Translate(QUIT_LABEL)
    c[7] = high(c[7], 0)             # enabled offline too (2 greys it out)
    c[23] = high(c[0], QUIT_ACTION)  # pressed: Translate(QUIT_ACTION), with the label's ARG and CALL
    c[24], c[25] = c[1], c[2]
    c[26] = high(c[6], 44 - 26)      # then to the RETURN
    code[begin:end] = c
    return True


def chunks(body):
    """The resource's zlib chunks (32 KiB of script each) and their sizes."""
    parts = [body[i:i + 0x8000] for i in range(0, len(body), 0x8000)]
    packed = [zlib.compress(p, 9) for p in parts]
    sizes = b''.join(struct.pack('>HH', len(z), len(p)) for z, p in zip(packed, parts))
    return struct.pack('>HH', 1, len(parts)) + sizes + b''.join(packed)


def farc_table(path):
    with open(path, 'rb') as f:
        f.seek(0, 2)
        size = f.tell()
        f.seek(size - 8)
        count, tag = struct.unpack('>I4s', f.read(8))
        if tag != b'FARC':
            return size, size, []
        start = size - 8 - count * 28
        f.seek(start)
        table = f.read(count * 28)
    return size, start, [table[i * 28:i * 28 + 28] for i in range(count)]


def load_script(game, guid_map, entries, path, sha1=None):
    """A script of patch_001.farc: where its size and hash sit in the guid map, its resource and its
    decompressed body. sha1: the version it must be (None: the map's). A str when it can't be read."""
    at = guid_map.find(struct.pack('>H', len(path)) + path)
    fields = at + 2 + len(path) + 4  # the date, then the size and hash
    if at < 0:
        return 'not in the game\'s file list'
    listed = guid_map[fields + 4:fields + 24]
    if sha1 is not None and listed != sha1:
        return 'not the 1.28 one'
    found = [e for e in entries if e[:20] == listed]
    if not found:
        return f'not in {FARC}'
    offset, size = struct.unpack('>II', found[0][20:])
    with open(game / FARC, 'rb') as f:
        f.seek(offset)
        resource = f.read(size)
    if hashlib.sha1(resource).digest() != listed:
        return f'its copy in {FARC} does not match its hash'
    # Header: FSHb, revision, dependency table offset, branch (4), compression flags, compressed, chunks.
    count, = struct.unpack_from('>H', resource, 20)
    sizes = [struct.unpack_from('>HH', resource, 22 + 4 * i) for i in range(count)]
    data, body = 22 + 4 * count, b''
    for packed, _ in sizes:
        body += zlib.decompress(resource[data:data + packed])
        data += packed
    return fields, resource, body


def repack(resource, body):
    """The script resource with a new body (compressed again; the dependency table kept)."""
    dependencies, = struct.unpack_from('>I', resource, 8)
    flags = resource[12:18]
    packed = chunks(body)
    return resource[:8] + struct.pack('>I', 12 + len(flags) + len(packed)) + flags + packed + resource[dependencies:]


def quit_edit(body):
    """Quit Game: the pause menu's body with DoGriefReportButton changed, or a str why not."""
    start, end, code, functions = code_of(body)
    begin, stop = next(((b, e) for name, b, e in functions if name == FUNCTION), (0, 0))
    if not edit(code, begin, stop):
        return f'{FUNCTION} is not the one this was made for'
    return body[:start] + uleb(len(code)) + b''.join(uleb(c) for c in code) + body[end:]


def settings_edit(body):
    """The PC section in the Settings screen (settings_menu.py), or a str why not."""
    import settings_menu
    new = settings_menu.edit(body, uleb, script_of)
    return new if new else f'{settings_menu.FUNCTION} is not the one this was made for'


def prepare(game, out):
    """Quit Game in the pause menu and the PC section in Settings: each script changed on its own (one that
    doesn't apply leaves the other), both shown to the game through one out/file_edits.bin."""
    out.mkdir(parents=True, exist_ok=True)
    target = out / 'file_edits.bin'
    target.unlink(missing_ok=True)
    guid_map = (game / MAP).read_bytes()
    farc_size, table_start, entries = farc_table(game / FARC)
    edits = []  # (where the map lists the script's size and hash, the new resource)
    for name, path, sha1, change in (('Quit Game', SCRIPT_PATH, SCRIPT_SHA1, quit_edit),
                                     ('PC settings', b'gamedata/scripts/modaloverlaystatesettings.ff', None,
                                      settings_edit)):
        loaded = load_script(game, guid_map, entries, path, sha1)
        body = change(loaded[2]) if not isinstance(loaded, str) else loaded
        if isinstance(body, str):
            print(f'{name}: not added ({body})')
            continue
        fields, resource, _ = loaded
        new = repack(resource, body)
        edits.append((fields, new))
        print(f'{name}: added (script {hashlib.sha1(new).hexdigest()[:12]}, {len(new):,} bytes)')
    if not edits:
        return

    # The .farc as the game sees it: its data, the new scripts, the table with them added (in hash order).
    data, at, map_patches = b'', table_start, []
    for fields, new in edits:
        sha1 = hashlib.sha1(new).digest()
        keys = [e[:20] for e in entries]
        entries.insert(bisect.bisect_left(keys, sha1), sha1 + struct.pack('>II', at, len(new)))
        map_patches.append((fields, struct.pack('>I', len(new)) + sha1))
        data += new
        at += len(new)
    tail = data + b''.join(entries) + struct.pack('>I4s', len(entries), b'FARC')

    with target.open('wb') as f:
        f.write(struct.pack('<8sI', b'LBPEDIT1', 2))
        for path, original, cut, add, patches in (
                (FARC, farc_size, table_start, tail, []),
                (MAP, len(guid_map), len(guid_map), b'', map_patches)):
            name = path.encode()
            f.write(struct.pack('<H', len(name)) + name + struct.pack('<QQQ', original, cut, len(add)) + add)
            f.write(struct.pack('<I', len(patches)))
            for where, data in patches:
                f.write(struct.pack('<QI', where, len(data)) + data)


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('game', type=Path)
    p.add_argument('--out', type=Path, default=Path(__file__).resolve().parent.parent / 'out')
    p.add_argument('--update', type=Path, help='the update\'s folder, read over the game (game_view.py)')
    a = p.parse_args()
    import game_view
    a.game = game_view.open_view(a.game, a.update)
    # The game starts without the button rather than not at all.
    try:
        prepare(a.game, a.out)
    except Exception as error:  # noqa: BLE001
        (a.out / 'file_edits.bin').unlink(missing_ok=True)
        print(f'Quit Game and PC settings: not added ({type(error).__name__}: {error})')
