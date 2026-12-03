# SPDX-License-Identifier: GPL-2.0-or-later
"""scripts/settings_menu.py and its half of scripts/quit_menu.py (merge M-R12, PR #31; M-R13: one PC settings
button): the PC section added to LBP3's Settings script, on a synthetic script built here in the same layout (no game
data). Checks the section's code (the one button, its keys and branches) in both shapes (under the "PC" heading, and
alone), the two description functions' tests, that the original code is kept and each changed function points at its
new copy, the shape checks that refuse another script, the line list against gpu/shim/bbport_game_menu.cpp, the
LBPPC_GAME_SETTINGS switch (0 leaves the script alone) and the .farc / map edit that applies the two script edits each
on its own."""
import hashlib
import struct
import sys
import tempfile
import unittest
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'scripts'))
import quit_menu  # noqa: E402
import settings_menu as sm  # noqa: E402

uleb = quit_menu.uleb
NEED = ['ModalOverlayStateSettings.DoSectionHeading__Q5GooeyiiQ35ModalOverlayStateSettings.EInfoPanei',
        'Gooey.StartFrame__', 'Gooey.SetFrameSizing__ff', 'Gooey.SetFrameLayout__ii', 'LAMS.Translate__i',
        'Gooey.DoSpaceButtonNamed__iQ6StringQ21Gooey.EGooeyTextStyleQ23Gooey.EGooeyButtonStateif',
        'Gooey.EndFrame__', 'ModalOverlayStateSettings.SetNeedsUpdate__', 'ModalOverlayStateSettings.DoSectionEnd__Q5Gooey']
CHECK_BOX = 'Gooey.DoCheckBoxLine__iQ6StringQ21Gooey.EGooeyTextStylefbi'  # PR #31's check boxes: no longer used
GET, SET, LCb, LCi, EQi = sm.GET_OBJ_MEMBER, sm.SET_OBJ_MEMBER, sm.LCb, sm.LCi, sm.EQi
NOP = sm.lci(500, 7)  # filler: a constant load into a register nothing reads
RET_TYPE = 3 << 48     # a return-type field above the function index, kept by with_dest


def ins(kind, dest=0, high=0):
    return kind | (dest & 0xffff) << 16 | (high & 0xffffffff) << 32


def display_code():
    c = [NOP] * 276
    c[9] = ins(sm.CALL, 244, 0)  # the Display heading (DoSectionHeading)
    c[25] = ins(sm.RETURN)
    c[82] = ins(SET, 148, 77)    # InfoPane = r148
    return c


def has_code():
    c = [NOP] * 192
    c[0] = ins(GET, 4, 55)
    c[3] = ins(EQi, 256, 4 | 8 << 16)
    c[140], c[141] = ins(LCb, 256, 1), ins(sm.RETURN, 0, 256)
    return c


def describe_code():
    c = [NOP] * 1077
    c[4] = ins(GET, 384, 55)
    c[7] = ins(EQi, 1578, 384 | 390 << 16)
    c[9] = ins(LCi, 400, 1234)
    c[10] = sm.arg(0, 400, sm.T_INT)
    c[11] = ins(sm.CALL, 404, 4) | RET_TYPE  # Translate
    c[16] = ins(sm.CALL, -1 & 0xffff, 1)     # DoText (any reference here)
    c[17] = ins(sm.RETURN)
    return c


def script(display=None, has=None, describe=None, need=NEED + [CHECK_BOX], filler=0, extra=None):
    """A synthetic script body in the layout quit_menu.script_of reads, and the code of its functions (extra: more
    functions, name -> code)."""
    names, types, refs = [], [], []

    def name(text):
        if text not in names:
            names.append(text)
        return names.index(text)
    for full in need:
        type_name, function = full.split('.', 1)
        if type_name not in [names[t] for t in types]:
            types.append(name(type_name))
        refs.append(([names[t] for t in types].index(type_name), name(function)))
    calls = [ins(sm.CALL, 10 + i, i) | RET_TYPE for i in range(len(refs))]
    parts = {'calls': calls + [ins(sm.RETURN)] + [NOP] * filler, sm.FUNCTION: display or display_code(),
             sm.HAS_DESCRIPTION: has or has_code(), sm.DESCRIBE: describe or describe_code()}
    parts.update(extra or {})
    code, ranges = [], {}
    for key, part in parts.items():
        ranges[key] = (len(code), len(part))
        code += part
    out = bytearray()
    out += uleb(len(b'synthetic') << 1) + b'synthetic'      # string
    out += uleb(0) + b'\0'                                   # resource
    out += b'\0\0'                                           # i16
    out += uleb(len(types)) + b''.join(b'\0\0\0\0' + uleb(0) + b'\0' + uleb(t) for t in types)
    out += uleb(0)                                           # field references
    out += uleb(len(refs)) + b''.join(uleb(t) + uleb(n) for t, n in refs)
    out += uleb(0) + uleb(0)                                 # fields, properties
    out += uleb(len(parts))
    for key in parts:
        begin, count = ranges[key]
        out += b'\0\0' + uleb(0) + uleb(name(key))
        out += struct.pack('>HHHHHHHH', 0, 0, begin, count, begin, count, 0, 0) + uleb(0)
    out += uleb(0)                                           # arguments
    out += uleb(len(code)) + b''.join(uleb(c) for c in code)
    out += uleb(len(code)) + b''.join(struct.pack('>H', 100 + i) for i in range(len(code)))
    out += uleb(0)                                           # locals
    pool, offsets = b'', []
    for n in names:
        offsets.append(len(pool))
        pool += n.encode() + b'\0'
    width = 2
    out += uleb(len(offsets)) + bytes([width]) + bytes(
        (o >> (8 * b)) & 0xff for b in range(width) for o in offsets)
    out += uleb(len(pool)) + pool + b'TAIL'
    return bytes(out), code


def section_calls(code, call_names):
    return [call_names[(c >> 32) & 0xffff] for c in code if sm.op(c) in (sm.CALL, sm.CALLVo)]


class SettingsMenuTest(unittest.TestCase):
    def edited(self, shape=sm.SHAPE_HEADING, **kw):
        body, code = script(**kw)
        out = sm.edit(body, uleb, quit_menu.script_of, shape)
        self.assertIsNotNone(out)
        return body, code, out, quit_menu.script_of(body), quit_menu.script_of(out)

    def test_the_section_is_added_and_the_original_code_kept(self):
        for shape in (sm.SHAPE_HEADING, sm.SHAPE_BUTTON):
            body, code, out, before, after = self.edited(shape)
            self.assertTrue(out.endswith(b'TAIL'))
            self.assertEqual(after['code'][:len(code)], code)  # nothing before moves
            self.assertEqual(len(after['lines']), len(after['code']))
            old = {f['name']: f for f in before['functions']}
            for f in after['functions']:
                begin, count = f['ranges'][1]
                o_begin, o_count = old[f['name']]['ranges'][1]
                if f['name'] in (sm.FUNCTION, sm.HAS_DESCRIPTION, sm.DESCRIBE):
                    self.assertGreaterEqual(begin, len(code))
                    self.assertEqual(f['ranges'][2][1], count)  # one line number per instruction
                    # the copy of its own code ends the new code
                    self.assertEqual(after['code'][begin + count - o_count:begin + count],
                                     code[o_begin:o_begin + o_count])
                else:
                    self.assertEqual((begin, count), (o_begin, o_count))

    def section(self, shape=sm.SHAPE_HEADING):
        _, code, _, before, after = self.edited(shape)
        f = {x['name']: x for x in after['functions']}[sm.FUNCTION]
        begin, count = f['ranges'][1]
        section = after['code'][begin:begin + count - 276]
        return section, after['code'][begin + count - 276:begin + count], before['call_names']

    def check_button(self, section, display, call_names):
        self.assertEqual(display, display_code())
        calls = section_calls(section, call_names)
        self.assertEqual(sm.LINES, ['button'])                    # M-R13: one button, PC settings
        self.assertEqual(calls.count(NEED[5]), 1)                 # DoSpaceButtonNamed
        self.assertNotIn(CHECK_BOX, calls)                        # PR #31's check boxes are gone
        self.assertNotIn('Profile.IsSectionHeadingToggled__i', calls)
        consts = [(c >> 32) & 0xffffffff for c in section if sm.op(c) == LCi]
        self.assertIn(sm.LABEL, consts)
        self.assertIn(sm.ACTION, consts)
        self.assertIn(sm.PANE, consts)
        self.assertIn(sm.FIRST_ID + 1, consts)
        self.assertFalse(any(0x4C424300 <= k < 0x4C424300 + 16 for k in consts))  # no 'LBC' key is asked
        # calls keep their function reference and return type; only the result register changes
        for c in section:
            if sm.op(c) == sm.CALL:
                self.assertEqual(c >> 48, 3)
        # the description pane: the button under the cursor sets InfoPane with the Display section's own instruction
        self.assertEqual(sum(1 for c in section if c == display_code()[82]), 1)
        return calls, consts

    def branches_land_inside(self, section, end):
        for at, c in enumerate(section):
            if sm.op(c) in (sm.B, sm.BEZ):
                target = at + struct.unpack('<i', struct.pack('<I', (c >> 32) & 0xffffffff))[0]
                self.assertGreater(target, at)
                self.assertLessEqual(target, end)

    def test_button_under_its_heading(self):
        section, display, call_names = self.section(sm.SHAPE_HEADING)
        calls, consts = self.check_button(section, display, call_names)
        self.assertEqual(calls[0], NEED[0])                       # the heading first
        self.assertEqual(calls[-1], NEED[8])                      # DoSectionEnd last, then the Display section
        self.assertIn(sm.TITLE, consts)
        self.assertIn(sm.PANE + len(sm.LINES), consts)
        # every branch stays inside the section or lands on its end (the DoSectionEnd call's arguments)
        self.branches_land_inside(section, len(section) - 1)

    def test_button_alone(self):
        section, display, call_names = self.section(sm.SHAPE_BUTTON)
        calls, consts = self.check_button(section, display, call_names)
        self.assertNotIn(NEED[0], calls)                          # no heading
        self.assertNotIn(NEED[8], calls)                          # and no section end
        self.assertEqual(calls[0], NEED[1])                       # the button's frame first
        self.assertNotIn(sm.TITLE, consts)
        # a branch may land on the section's end: the Display section's first instruction
        self.branches_land_inside(section, len(section))
        with self.assertRaises(ValueError):
            sm.edit(script()[0], uleb, quit_menu.script_of, 3)

    def test_description_functions(self):
        _, code, _, before, after = self.edited()
        f = {x['name']: x for x in after['functions']}
        for name, original, flag in ((sm.HAS_DESCRIPTION, has_code(), 256), (sm.DESCRIBE, describe_code(), 1578)):
            begin, count = f[name]['ranges'][1]
            new = after['code'][begin:begin + count]
            prologue = new[:count - len(original)]
            self.assertEqual(new[len(prologue):], original)
            bez = [i for i, c in enumerate(prologue) if sm.op(c) == sm.BEZ]
            self.assertEqual(len(bez), 1)
            target = bez[0] + ((prologue[bez[0]] >> 32) & 0xffffffff)
            self.assertEqual(target, len(prologue))  # not one of ours: straight into the function's own code
            self.assertEqual((prologue[bez[0]] >> 16) & 0xffff, flag)
            self.assertEqual(sm.op(prologue[-1]), sm.RETURN)
            self.assertIn(sm.PANE, [(c >> 32) & 0xffffffff for c in prologue if sm.op(c) == LCi])
        begin, count = f[sm.DESCRIBE]['ranges'][1]
        consts = [(c >> 32) & 0xffffffff for c in after['code'][begin:begin + 20] if sm.op(c) == LCi]
        self.assertIn((sm.DESCRIPTION - sm.PANE) & 0xffffffff, consts)

    def test_another_script_is_refused(self):
        bad = display_code()
        bad[82] = ins(SET, 149, 77)
        for kw in ({'display': display_code()[:-1]}, {'display': bad}, {'has': has_code()[:-1]},
                   {'describe': describe_code()[:-1]}):
            body, _ = script(**kw)
            self.assertIsNone(sm.edit(body, uleb, quit_menu.script_of), kw.keys())
        body, _ = script(need=NEED[:-1])
        with self.assertRaises(ValueError):
            sm.edit(body, uleb, quit_menu.script_of)
        body, _ = script(filler=0x10000 - 2000)  # the new code would not fit 16-bit ranges
        self.assertIsNone(sm.edit(body, uleb, quit_menu.script_of))
        self.assertIsInstance(quit_menu.settings_edit(script(display=display_code()[:-1])[0]), str)
        self.assertIsInstance(quit_menu.settings_edit(script()[0]), bytes)
        self.assertIsInstance(quit_menu.settings_edit(script()[0], 2), bytes)

    def test_lines_match_the_runtime(self):
        cpp = (ROOT / 'gpu/shim/bbport_game_menu.cpp').read_text(encoding='utf-8')
        self.assertIn(f'constexpr int Lines = {len(sm.LINES)};', cpp)
        self.assertIn(f'static_assert(Lines == {len(sm.LINES)}', cpp)
        self.assertIn('constexpr const char* ButtonLabel = "PC settings";', cpp)
        for name, value in (('Title', sm.TITLE), ('Label', sm.LABEL), ('Action', sm.ACTION),
                            ('Description', sm.DESCRIPTION)):
            self.assertRegex(cpp, rf'constexpr int32_t {name} = 0x{value:08X};')
        self.assertNotIn('Checked', cpp)  # PR #31's check-box key is gone with its hook (probe.c)
        probe = (ROOT / 'src/probe.c').read_text(encoding='utf-8')
        self.assertNotIn('pc_settings_checked', probe)
        self.assertNotIn('0x82304b', probe)


def resource(body):
    packed = quit_menu.chunks(body)
    return b'FSHb' + b'\0\0\x03\xf9' + struct.pack('>I', 18 + len(packed)) + b'\0' * 6 + packed + b'DEPS'


def guid_map(entries):
    out = struct.pack('>II', 0x3e2, len(entries))
    for path, data in entries:
        out += struct.pack('>H', len(path)) + path + b'DATE' + struct.pack('>I', len(data)) + \
            hashlib.sha1(data).digest() + struct.pack('>I', 1000 + len(out))
    return out


def unpack(res):
    count, = struct.unpack_from('>H', res, 20)
    data, body = 22 + 4 * count, b''
    for i in range(count):
        packed, _ = struct.unpack_from('>HH', res, 22 + 4 * i)
        body += zlib.decompress(res[data:data + packed])
        data += packed
    return body


class ScriptEditsTest(unittest.TestCase):
    """quit_menu.script_edits on a synthetic patch_001.farc and map: both edits, or each one alone."""

    def game(self, pause=b'pause menu body', settings=None):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        game = Path(folder.name)
        (game / 'output').mkdir()
        settings = settings if settings is not None else script()[0]
        files = [(quit_menu.SCRIPT_PATH, resource(pause)), (quit_menu.SETTINGS_PATH, resource(settings)),
                 (b'gamedata/other.bin', b'other data')]
        data, table = b'', []
        for _, res in files:
            table.append(hashlib.sha1(res).digest() + struct.pack('>II', len(data), len(res)))
            data += res
        table.sort()
        (game / quit_menu.FARC).write_bytes(data + b''.join(table) + struct.pack('>I4s', len(table), b'FARC'))
        (game / quit_menu.MAP).write_bytes(guid_map(files))
        return game, files

    def apply(self, game, quit_sha1, quit_change=None):
        """The Settings screen's button (LBPPC_GAME_SETTINGS=settings) and Quit Game, the pause menu as quit_change."""
        old = quit_menu.SCRIPT_SHA1, quit_menu.quit_edit
        quit_menu.SCRIPT_SHA1 = quit_sha1
        if quit_change:
            quit_menu.quit_edit = quit_change
        try:
            return quit_menu.script_edits(game, (game / quit_menu.MAP).read_bytes(), 'settings')
        finally:
            quit_menu.SCRIPT_SHA1, quit_menu.quit_edit = old

    def check(self, game, files, farc_edit, map_patches, want):
        name, size, cut, tail, patches = farc_edit
        farc = (game / quit_menu.FARC).read_bytes()
        self.assertEqual((name, size, patches), (quit_menu.FARC, len(farc), []))
        shown = farc[:cut] + tail
        count, tag = struct.unpack('>I4s', shown[-8:])
        self.assertEqual((tag, count), (b'FARC', len(files) + len(want)))
        table = [shown[len(shown) - 8 - count * 28 + 28 * i:][:28] for i in range(count)]
        self.assertEqual(table, sorted(table))
        by_hash = {e[:20]: struct.unpack('>II', e[20:]) for e in table}
        guid = bytearray((game / quit_menu.MAP).read_bytes())
        self.assertEqual(len(map_patches), len(want))
        for (where, data), body in zip(map_patches, want):
            guid[where:where + len(data)] = data
            new_size, sha1 = struct.unpack('>I', data[:4])[0], data[4:]
            offset, length = by_hash[sha1]
            res = shown[offset:offset + length]
            self.assertEqual((hashlib.sha1(res).digest(), len(res), new_size), (sha1, length, length))
            self.assertEqual(unpack(res), body)
            self.assertTrue(res.endswith(b'DEPS'))
        for _, res in files:  # the game's own files stay where they were
            offset, length = by_hash[hashlib.sha1(res).digest()]
            self.assertEqual(shown[offset:offset + length], res)

    def test_both_edits(self):
        game, files = self.game()
        farc_edit, patches = self.apply(game, hashlib.sha1(files[0][1]).digest(), lambda body: body + b' + quit')
        settings = sm.edit(script()[0], uleb, quit_menu.script_of)
        self.check(game, files, farc_edit, patches, [b'pause menu body + quit', settings])

    def test_each_on_its_own(self):
        game, files = self.game()
        # the pause menu is not the 1.28 one: the PC section still goes in
        farc_edit, patches = self.apply(game, b'\0' * 20)
        self.check(game, files, farc_edit, patches, [sm.edit(script()[0], uleb, quit_menu.script_of)])
        # Quit Game's edit fails with an exception: the same
        def boom(body):
            raise IndexError('synthetic')
        farc_edit, patches = self.apply(game, hashlib.sha1(files[0][1]).digest(), boom)
        self.assertEqual(len(patches), 1)
        # the Settings script is not the one the section was made for: Quit Game still goes in
        game, files = self.game(settings=script(display=display_code()[:-1])[0])
        farc_edit, patches = self.apply(game, hashlib.sha1(files[0][1]).digest(), lambda body: body + b'!')
        self.check(game, files, farc_edit, patches, [b'pause menu body!'])
        # neither
        self.assertEqual(self.apply(game, b'\0' * 20), (None, []))

    def test_settings_switch(self):
        game, files = self.game()
        farc_edit, patches = quit_menu.script_edits(game, (game / quit_menu.MAP).read_bytes(), settings=None)
        self.assertEqual((farc_edit, patches), (None, []))  # the synthetic pause menu is not the 1.28 one
        # M-R17: the default puts PC Settings in the pause menu: the Settings script is the game's own
        farc_edit, patches = quit_menu.script_edits(game, (game / quit_menu.MAP).read_bytes())
        self.assertEqual((farc_edit, patches), (None, []))
        # LBPPC_GAME_SETTINGS=2: the Settings screen's button without its heading
        farc_edit, patches = quit_menu.script_edits(game, (game / quit_menu.MAP).read_bytes(), 'settings-button')
        self.check(game, files, farc_edit, patches, [sm.edit(script()[0], uleb, quit_menu.script_of, sm.SHAPE_BUTTON)])

    def test_switch_values(self):
        # prepare's reading of LBPPC_GAME_SETTINGS (0 off, settings / 2 the Settings screen, anything else the pause menu)
        import inspect
        source = inspect.getsource(quit_menu.prepare)
        self.assertIn("{'0': None, 'settings': 'settings', '2': 'settings-button'}.get(switch, 'pause')", source)


def grief_code():
    """The 1.28 pause menu's DoGriefReportButton, as far as quit_menu.edit checks it (the rest: filler)."""
    c = [NOP] * 45
    c[0] = ins(LCi, 192, quit_menu.GRIEF_LABEL)
    c[1] = sm.arg(0, 192, sm.T_INT)
    c[2] = ins(sm.CALL, 196, 4) | RET_TYPE
    c[6] = ins(sm.B, 0xffff, 2)
    c[7] = ins(LCi, 200, 2)
    c[8] = ins(LCi, 204, quit_menu.GRIEF_NODE)
    c[22] = ins(sm.BEZ, 245, 22)
    c[23] = ins(quit_menu.NEW_OBJECT, 228, 655360)
    c[44] = ins(sm.RETURN)
    return c


class PauseMenuTest(unittest.TestCase):
    """M-R17: PC Settings after Quit Game in the pause menu (quit_menu.pause_edit), on a synthetic script."""

    def test_two_buttons(self):
        body, code = script(extra={quit_menu.FUNCTION: grief_code()})
        out = quit_menu.pause_edit(body, True)
        self.assertIsInstance(out, bytes)
        before, after = quit_menu.script_of(body), quit_menu.script_of(out)
        self.assertEqual(after['code'][:len(code)], code)  # nothing before moves
        self.assertEqual(len(after['lines']), len(after['code']))
        f = {x['name']: x for x in after['functions']}[quit_menu.FUNCTION]
        begin, count = f['ranges'][1]
        self.assertEqual((begin, count), (len(code), 90))
        new = after['code'][begin:begin + count]
        s32 = lambda bits: struct.unpack('<i', struct.pack('<I', bits >> 32))[0]
        consts = [s32(c) for c in new if sm.op(c) == LCi]
        for key in (quit_menu.QUIT_LABEL, quit_menu.QUIT_ACTION, quit_menu.PC_LABEL, quit_menu.PC_ACTION,
                    quit_menu.PC_NODE):
            self.assertIn(key, consts)
        self.assertNotIn(quit_menu.GRIEF_LABEL, consts)
        self.assertEqual(new[:44], [c for c in new[:44]])
        self.assertEqual(s32(new[8]), quit_menu.GRIEF_NODE)   # Quit Game keeps the button's own node
        self.assertEqual(s32(new[45 + 8]), quit_menu.PC_NODE)  # PC Settings has its own
        self.assertEqual(sm.op(new[44]), sm.B)                 # Quit Game runs on into PC Settings
        self.assertEqual(sm.op(new[89]), sm.RETURN)
        self.assertEqual(sum(1 for c in new if sm.op(c) == sm.RETURN), 1)
        for at, c in enumerate(new):  # every branch stays in its button or ends on the next one / the RETURN
            if sm.op(c) in (sm.B, sm.BEZ):
                self.assertLessEqual(at + s32(c), 89)
                self.assertGreater(at + s32(c), at)
                self.assertEqual(at < 45, at + s32(c) <= 45)
        # the other functions are where they were
        old = {x['name']: x['ranges'] for x in before['functions']}
        for x in after['functions']:
            if x['name'] != quit_menu.FUNCTION:
                self.assertEqual(x['ranges'], old[x['name']])
        # LBPPC_GAME_SETTINGS=0 / settings: Quit Game alone, in place, as before
        self.assertEqual(quit_menu.pause_edit(body, False), quit_menu.quit_edit(body))

    def test_another_script_is_refused(self):
        bad = grief_code()
        bad[8] = ins(LCi, 204, 111)
        body, _ = script(extra={quit_menu.FUNCTION: bad})
        self.assertIsInstance(quit_menu.pause_edit(body, True), str)
        body, _ = script()
        self.assertIsInstance(quit_menu.pause_edit(body, True), str)

    def test_runtime_keys(self):
        cpp = (ROOT / 'gpu/shim/bbport_game_menu.cpp').read_text(encoding='utf-8')
        self.assertIn(f'constexpr int32_t PauseLabel = 0x{quit_menu.PC_LABEL:08X};', cpp)
        self.assertIn(f'constexpr int32_t PauseAction = 0x{quit_menu.PC_ACTION:08X};', cpp)
        self.assertIn('constexpr const char* PauseButtonLabel = "PC Settings";', cpp)


if __name__ == '__main__':
    unittest.main()
