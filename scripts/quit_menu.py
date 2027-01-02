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


# M-R17 (Ethan: "the PC settings button should be in the pause menu"): a second button, PC Settings, right after Quit
# Game in the same pause menu. It is a copy of the 1.28 Good Grief! button's code with its own Gooey node ID, label key
# and press key; the runtime (gpu/shim/bbport_game_menu.cpp) answers the keys and a press opens LBPPC's own menu.
PC_LABEL, PC_ACTION = 0x4C42504D, 0x4C42504E  # 'LBPM', 'LBPN': bbport_game_menu.cpp's PauseLabel / PauseAction
PC_NODE = 4100  # the copy's Gooey node ID (the game's pause menu uses small ones: Good Grief! is 110)
GRIEF_NODE = 110


def button_copy(code, label, action, node):
    """DoGriefReportButton's 45 instructions (as in the 1.28 script) as a button of ours: label Translate(label), a press
    Translate(action), enabled offline, Gooey node `node`, its last instruction (the RETURN) a branch to the next one,
    so the code after it runs. None when the code is not the one this was made for."""
    c = list(code)
    s32 = lambda bits: struct.unpack('<i', struct.pack('<I', bits >> 32))[0]
    if len(c) != 45 or c[8] & 0xff != LCi or s32(c[8]) != GRIEF_NODE or not edit(c, 0, 45):
        return None
    c[8] = high(c[8], node)
    c[0] = high(c[0], label)
    c[23] = high(c[0], action)
    c[44] = high(c[6], 1)  # B +1: on into what follows (every branch that ended the function lands here)
    return c


def pause_edit(body, pc_settings=True):
    """Quit Game (and, pc_settings, PC Settings after it): the pause menu's body, or a str why not. Without PC Settings
    the code is changed in place, as before; with it, DoGriefReportButton runs new code after the script's own:
    Quit Game's button, then the PC Settings button, then the RETURN."""
    if not pc_settings:
        return quit_edit(body)
    s = script_of(body)
    function = next((f for f in s['functions'] if f['name'] == FUNCTION), None)
    if function is None:
        return f'{FUNCTION} is not in the script'
    begin, count = function['ranges'][1]
    original = s['code'][begin:begin + count]
    quit_code = list(original)
    if not edit(quit_code, 0, len(quit_code)):
        return f'{FUNCTION} is not the one this was made for'
    pc = button_copy(original, PC_LABEL, PC_ACTION, PC_NODE)
    if pc is None:
        return f'{FUNCTION} is not the one this was made for'
    quit_code[44] = high(quit_code[6], 1)  # Quit Game's RETURN: on into PC Settings
    pc[44] = original[44]                  # PC Settings ends the function with the original RETURN
    new = quit_code + pc
    new_begin = len(s['code'])
    if new_begin + len(new) >= 0x10000:
        return 'the script has no room for the button'
    line_begin, line_count = function['ranges'][2]
    lines = s['lines'][line_begin:line_begin + line_count]
    first = lines[0] if lines else b'\0\0'
    lines = (lines + [first] * (count - len(lines)))[:count]
    code = s['code'] + new
    all_lines = s['lines'] + lines + lines
    out = bytearray(body[:s['code_start']])
    out += uleb(len(code)) + b''.join(uleb(c) for c in code)
    out += uleb(len(all_lines)) + b''.join(all_lines)
    out += body[s['lines_end']:]
    at = function['ranges_at']  # the ranges sit before the code: same offset in the new body
    out[at + 4:at + 8] = struct.pack('>HH', new_begin, len(new))
    out[at + 8:at + 12] = struct.pack('>HH', len(s['lines']), len(new))
    return bytes(out)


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


# Folders of voices in a language other than English (gamedata/audio/<language>/...,
# .../dialogue/<language>/..., .../dialogue/languages/<language>/...).
VOICE_LANGUAGES = {'arabic', 'braz_portuguese', 'danish', 'dutch', 'finnish', 'french', 'german', 'italian',
                   'latam_spanish', 'norwegian', 'polish', 'portuguese', 'russian', 'spanish', 'swedish', 'languages'}


def map_entries(guid_map):
    """(offset of the size field, path) of each entry of a guids.map: a 4-byte revision, a count, then per entry
    a length-prefixed path, the date, the size, the SHA-1 and the GUID (big-endian)."""
    count, = struct.unpack_from('>I', guid_map, 4)
    at = 8
    for _ in range(count):
        length, = struct.unpack_from('>H', guid_map, at)
        path = guid_map[at + 2:at + 2 + length]
        fields = at + 2 + length + 4
        yield fields, path
        at = fields + 4 + 20 + 4
    if at != len(guid_map):
        raise ValueError('the map does not end after its entries')


def voice_hashes(game, guid_map):
    """#41: the map names, for every localized voice file of the copy (French: all 362 dialogue lines, the 1,480
    story lines in lbp3/dialogue/languages and 7 of its 8 sound banks), a SHA-1 that the file on disc does not
    have; the size matches. English voices match. A resource whose data does not match the map's hash fails to
    load (the game has LOAD_STATE_ERROR_BADHASH): the likely reason French story dialogue came out in English. The map is shown with the
    files' own hashes for those entries (only files of the same size, in a language folder under
    gamedata/audio, whose hash no .farc holds). LBPPC_VOICE_HASH_FIX=0 leaves the map as it is."""
    import os
    if os.environ.get('LBPPC_VOICE_HASH_FIX', '1') == '0':
        print('Voices: map hashes left as they are (LBPPC_VOICE_HASH_FIX=0)')
        return []
    in_farcs = set()
    for name in ('base_001.farc', 'chunk1_001.farc', 'craftworld_001.farc', 'intro_001.farc', 'patch_001.farc'):
        path = game / name
        if path.is_file():
            in_farcs.update(e[:20] for e in farc_table(path)[2])
    patches, checked = [], 0
    for fields, path in map_entries(guid_map):
        parts = path.split(b'/')
        if len(parts) < 4 or parts[0] != b'gamedata' or parts[1] != b'audio':
            continue
        if not any(p.decode('latin-1') in VOICE_LANGUAGES for p in parts[2:-1]):
            continue
        size, = struct.unpack_from('>I', guid_map, fields)
        want = guid_map[fields + 4:fields + 24]
        if want in in_farcs:
            continue
        file = game / path.decode('latin-1')
        if not file.is_file() or file.stat().st_size != size:
            continue
        checked += 1
        have = hashlib.sha1(file.read_bytes()).digest()
        if have != want:
            patches.append((fields + 4, have))
    print(f'Voices: {len(patches)} of {checked} localized voice files shown with their own hash')
    return patches


FARCS = ('base_001.farc', 'chunk1_001.farc', 'craftworld_001.farc', 'intro_001.farc', 'patch_001.farc')


def voice_fallback(game, guid_map):
    """#35: the GUIDs of the voice lists (gamedata/audio/dialogue_<language>.gsub) whose recordings this copy
    doesn't have. Each list swaps the English lines for the language's own (LBP3 loads the system language's at
    start, probe.c voice_fallback_install). The US copy has only the French ones: in Spanish, Latin American Spanish,
    German and 12 more, every main character line was swapped for a file that isn't there and was silent. A list
    goes when more than half of the files it swaps to are neither in a .farc nor on disk as real audio; the runtime
    then leaves it out, so the English lines play and the text stays in the language. A file on disk that isn't audio
    counts as not there (voice_audio.is_real_audio): copies made without a language pack have placeholder voice files
    in its place, and the game played gibberish. LBPPC_VOICE_FALLBACK=0 keeps them all."""
    import os
    import re
    if os.environ.get('LBPPC_VOICE_FALLBACK', '1') == '0':
        print('Voices: every language keeps its own voice list (LBPPC_VOICE_FALLBACK=0)')
        return []
    farcs = {}
    for name in FARCS:
        if (game / name).is_file():
            for e in farc_table(game / name)[2]:
                farcs[e[:20]] = (name,) + struct.unpack('>II', e[20:])
    by_guid, lists = {}, []
    for fields, path in map_entries(guid_map):
        guid, = struct.unpack_from('>I', guid_map, fields + 24)
        by_guid[guid] = (path, guid_map[fields + 4:fields + 24])
        if re.fullmatch(rb'gamedata/audio/dialogue_[a-z_]+\.gsub', path):
            lists.append((path, guid))

    import voice_audio
    audio = {}  # path: whether it is real audio (several lists can swap to the same file)

    def found(guid):
        path, sha1 = by_guid.get(guid, (b'', b''))
        if sha1 in farcs:
            return True
        if not path:
            return False
        file = game / path.decode('latin-1')
        if file not in audio:
            audio[file] = file.is_file() and voice_audio.is_real_audio(file)
        return audio[file]

    silent, kept = [], 0
    for path, guid in sorted(lists):
        language = path.decode()[len('gamedata/audio/dialogue_'):-len('.gsub')]
        sha1 = by_guid[guid][1]
        if sha1 in farcs:
            name, offset, size = farcs[sha1]
            with open(game / name, 'rb') as f:
                f.seek(offset)
                data = f.read(size)
        elif (game / path.decode()).is_file():
            data = (game / path.decode()).read_bytes()
        else:
            continue
        if data[:4] != b'GSBt':  # only the text form is read; the list stays
            continue
        targets = [int(g) for g in re.findall(rb'To\.guid (\d+)', data)]
        missing = sum(not found(g) for g in targets)
        if targets and missing * 2 > len(targets):
            silent.append((language, guid))
        else:
            kept += 1
    placeholders = sum(1 for file, real in audio.items() if not real and file.is_file())
    if placeholders:
        print(f'Voices: {placeholders} voice files in this copy are not audio (placeholders: a language pack that was '
              'not installed on the PS4 the copy was made on); they count as missing')
    if silent:
        print(f'Voices: no character recordings in this copy for {len(silent)} languages, English character voices there '
              f'({", ".join(language for language, _ in silent)}); {kept} keep their own')
    else:
        print(f'Voices: all {kept} languages\' recordings are in this copy')
    return [guid for _, guid in silent]


def voice_paths(game, guid_map):
    """The US copy has the European Portuguese story recordings on disc (gamedata/audio/lbp3/dialogue/languages/
    portuguese, 1,480 files), but the map's entries for them have no path, size or hash: the Portuguese voice list
    (dialogue_portuguese.gsub) swaps the English lines for files the game cannot find. Each Portuguese line is the
    French one's file name in the portuguese folder (both lists swap the same English lines): those entries get that
    path and the file's size and hash. A line with no Portuguese file there (the character pack's) gets the English
    one, so it is not silent. Returns the map as the game is to see it (the same entries in the same order) and the
    offset of its first changed byte, or (guid_map, None). LBPPC_VOICE_PATHS=0 leaves the map as it is."""
    import os
    import re
    if os.environ.get('LBPPC_VOICE_PATHS', '1') == '0':
        print('Voices: Portuguese recordings left out of the map (LBPPC_VOICE_PATHS=0)')
        return guid_map, None
    farcs = {}
    for name in FARCS:
        if (game / name).is_file():
            for e in farc_table(game / name)[2]:
                farcs[e[:20]] = (name,) + struct.unpack('>II', e[20:])
    entries, by_guid, by_path = [], {}, {}
    for fields, path in map_entries(guid_map):
        guid, = struct.unpack_from('>I', guid_map, fields + 24)
        by_guid[guid] = len(entries)
        by_path[path] = guid
        entries.append((fields - 4 - len(path) - 2, fields, path))

    def text(path):
        guid = by_path.get(path)
        if guid is None:
            return b''
        _, fields, _ = entries[by_guid[guid]]
        sha1 = guid_map[fields + 4:fields + 24]
        if sha1 in farcs:
            name, offset, size = farcs[sha1]
            with open(game / name, 'rb') as f:
                f.seek(offset)
                return f.read(size)
        return (game / path.decode('latin-1')).read_bytes() if (game / path.decode('latin-1')).is_file() else b''

    def pairs(data):
        return dict(zip((int(g) for g in re.findall(rb'From\.guid (\d+)', data)),
                        (int(g) for g in re.findall(rb'To\.guid (\d+)', data))))
    french = pairs(text(b'gamedata/audio/dialogue_french.gsub'))
    portuguese = pairs(text(b'gamedata/audio/dialogue_portuguese.gsub'))
    changes, found, english = {}, 0, 0
    for source, target in portuguese.items():
        if target not in by_guid or source not in by_guid:
            continue
        _, fields, path = entries[by_guid[target]]
        if path or struct.unpack_from('>I', guid_map, fields)[0]:
            continue  # the map names a file for it already
        name = b''
        if source in french and french[source] in by_guid:
            french_path = entries[by_guid[french[source]]][2]
            if b'/french/' in french_path:
                name = french_path.replace(b'/french/', b'/portuguese/')
        if name and (game / name.decode('latin-1')).is_file():
            found += 1
        else:
            _, english_fields, name = entries[by_guid[source]]
            if not name or not (game / name.decode('latin-1')).is_file():
                continue
            english += 1
        data = (game / name.decode('latin-1')).read_bytes()
        changes[by_guid[target]] = (name, struct.pack('>I', len(data)) + hashlib.sha1(data).digest())
    if not found:
        print('Voices: no Portuguese recordings to add to the map')
        return guid_map, None
    first = min(changes)
    parts = [guid_map[:entries[first][0]]]
    for i in range(first, len(entries)):
        start, fields, path = entries[i]
        end = fields + 4 + 20 + 4
        if i in changes:
            name, size_hash = changes[i]
            parts.append(struct.pack('>H', len(name)) + name + guid_map[fields - 4:fields] + size_hash +
                         guid_map[fields + 24:end])
        else:
            parts.append(guid_map[start:end])
    print(f'Voices: {found} Portuguese recordings added to the map ({english} lines with none keep the English one)')
    return b''.join(parts), entries[first][0]


def prepare(game, out):
    out.mkdir(parents=True, exist_ok=True)
    target = out / 'file_edits.bin'
    target.unlink(missing_ok=True)
    guid_map = (game / MAP).read_bytes()
    (out / 'voice_fallback.txt').unlink(missing_ok=True)
    try:
        voices = voice_hashes(game, guid_map)
    except Exception as error:  # noqa: BLE001 (the voices stay as they are, the rest goes on)
        voices = []
        print(f'Voices: map hashes left as they are ({type(error).__name__}: {error})')
    # M-R17 (Ethan): PC Settings is a button of the pause menu, after Quit Game; the Settings screen is the game's own.
    # LBPPC_GAME_SETTINGS=0: no PC Settings button anywhere; =settings: the M-R13 button in the Settings screen instead
    # (under its "PC" heading; =2 without it), a way back if the pause menu's button misbehaves.
    import os
    switch = os.environ.get('LBPPC_GAME_SETTINGS', '1').strip().lower()
    settings = {'0': None, 'settings': 'settings', '2': 'settings-button'}.get(switch, 'pause')
    if not settings:
        print('PC settings: not added (LBPPC_GAME_SETTINGS=0)')
    try:
        farc_edit, map_patches = script_edits(game, guid_map, settings)
    except Exception as error:  # noqa: BLE001 (the game starts without the buttons rather than not at all)
        farc_edit, map_patches = None, []
        print(f'Quit Game and PC settings: not added ({type(error).__name__}: {error})')
    # The map with the Portuguese recordings' paths: rebuilt from the first entry that changes (the patches
    # above are written into it; those before it stay patches).
    patches = sorted(map_patches + voices)
    shown, first = guid_map, None
    try:
        patched = bytearray(guid_map)
        for where, data in patches:
            patched[where:where + len(data)] = data
        shown, first = voice_paths(game, bytes(patched))
    except Exception as error:  # noqa: BLE001 (the map stays as it was, the rest goes on)
        shown, first = guid_map, None
        print(f'Voices: Portuguese recordings left out of the map ({type(error).__name__}: {error})')
    # The voice lists the runtime leaves out (out/voice_fallback.txt, run.py passes it on as LBPPC_VOICE_FALLBACK),
    # judged on the map as the game sees it.
    try:
        silent = voice_fallback(game, shown)
        if silent:
            (out / 'voice_fallback.txt').write_text(','.join(str(g) for g in silent) + '\n')
    except Exception as error:  # noqa: BLE001 (the voices stay as they are, the rest goes on)
        print(f'Voices: every language keeps its own voice list ({type(error).__name__}: {error})')
    files = []
    if farc_edit:
        files.append(farc_edit)
    if first is not None:
        files.append((MAP, len(guid_map), first, shown[first:],
                      [(where, data) for where, data in patches if where + len(data) <= first]))
    elif patches:
        files.append((MAP, len(guid_map), len(guid_map), b'', patches))
    if not files:
        return
    with target.open('wb') as f:
        f.write(struct.pack('<8sI', b'LBPEDIT1', len(files)))
        for path, original, cut, add, patches in files:
            name = path.encode()
            f.write(struct.pack('<H', len(name)) + name + struct.pack('<QQQ', original, cut, len(add)) + add)
            f.write(struct.pack('<I', len(patches)))
            for where, data in patches:
                f.write(struct.pack('<QI', where, len(data)) + data)


SETTINGS_PATH = b'gamedata/scripts/modaloverlaystatesettings.ff'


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


def settings_edit(body, shape=1):
    """The PC settings button in the Settings screen (settings_menu.py; shape 1 with its heading, 2 without),
    or a str why not."""
    import settings_menu
    new = settings_menu.edit(body, uleb, script_of, shape)
    return new if new else f'{settings_menu.FUNCTION} is not the one this was made for'


def script_edits(game, guid_map, settings='pause'):
    """Quit Game in the pause menu and the PC Settings button (settings: 'pause' after Quit Game in the pause menu, the
    default; 'settings' in the Settings screen under its "PC" heading, 'settings-button' there without it; None / ''
    Quit Game only): each script changed on its own (one that doesn't apply, or fails, leaves the other). Returns the
    patch_001.farc edit (its data with the new scripts and a table that has them) and the map patches (each script's
    size and hash), or (None, [])."""
    farc_size, table_start, entries = farc_table(game / FARC)
    edits = []  # (where the map lists the script's size and hash, the new resource)
    pause = settings == 'pause'
    jobs = [('Quit Game and PC Settings' if pause else 'Quit Game', SCRIPT_PATH, SCRIPT_SHA1,
             lambda body: pause_edit(body, pause))]
    if settings in ('settings', 'settings-button'):
        shape = 2 if settings == 'settings-button' else 1
        jobs.append(('PC settings', SETTINGS_PATH, None, lambda body: settings_edit(body, shape)))
    import community_wide  # more cards in the Community screen on a wide display (both scripts or neither)
    side = community_wide.cards_each_side()
    wide = []
    if side > 2:
        for path, sha1, change in ((community_wide.CAROUSEL_PATH, community_wide.CAROUSEL_SHA1, community_wide.carousel_edit),
                                   (community_wide.CARDS_PATH, community_wide.CARDS_SHA1, community_wide.cards_edit)):
            try:
                loaded = load_script(game, guid_map, entries, path, sha1)
                body = change(loaded[2], side, uleb, script_of) if not isinstance(loaded, str) else loaded
            except Exception as error:  # noqa: BLE001 (the screen stays as it is rather than the game not starting)
                body = f'{type(error).__name__}: {error}'
            if isinstance(body, str):
                print(f'Community screen: cards left at 5 ({body})')
                wide = []
                break
            wide.append((loaded[0], repack(loaded[1], body)))
        if wide:
            print(f'Community screen: {2 * side + 1} cards across on this wide display')
    for name, path, sha1, change in jobs:
        try:
            loaded = load_script(game, guid_map, entries, path, sha1)
            body = change(loaded[2]) if not isinstance(loaded, str) else loaded
        except Exception as error:  # noqa: BLE001 (the game starts without this edit rather than not at all)
            body = f'{type(error).__name__}: {error}'
        if isinstance(body, str):
            print(f'{name}: not added ({body})')
            continue
        fields, resource, _ = loaded
        new = repack(resource, body)
        edits.append((fields, new))
        where = 'the pause menu' if path == SCRIPT_PATH else \
            'the Settings screen' + (' (button without heading)' if settings == 'settings-button' else '')
        print(f'{name}: added to {where} (script {hashlib.sha1(new).hexdigest()[:12]}, {len(new):,} bytes)')
    edits += wide
    if not edits:
        return None, []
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
    return (FARC, farc_size, table_start, tail, []), map_patches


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
