#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""A PC section in LBP3's own Settings screen (CUSA00473 1.28), drawn by the game itself.

The Settings screen is a script, ModalOverlayStateSettings (patch_001.farc). Each of its sections
(Display, Audio...) is a function that draws a heading (DoSectionHeading: the title comes from
LAMS.Translate, the section opens and closes like the game's own) and then one line per option.
Here the Display section's function gets a PC section in front of it, built from the calls the
Display section makes for its own lines: buttons (Gooey.DoSpaceButtonNamed) for the settings with
more than two values, then one frame of check boxes (Gooey.DoCheckBoxLine) for the on/off ones.

Every text and every press goes through LAMS.Translate with keys of LBPPC's own, which the runtime
answers (probe.c, quit_menu_translate, and bbgpu_settings_menu_text in the graphics layer):
TITLE is the section's name, LABEL + n line n's text, ACTION + n a press of line n (the setting
changes and is saved; the screen redraws), DESCRIPTION + n the text the description pane shows for
line n (DESCRIPTION + LINE_COUNT for the heading). A check box's state comes from
Profile.IsSectionHeadingToggled, asked for CHECKED + n, which the runtime answers too (probe.c,
pc_settings_checked_install). The lines are listed in gpu/shim/bbport_game_menu.cpp; LINES here
must match it, line for line.

The description pane: a line under the cursor sets the screen's InfoPane to PANE + n, as the game's
own lines set theirs. HasSettingsDescription and DoSettingsDescription (which pick the pane's text
by InfoPane) get a test in front of their code: PANE and above show Translate(DESCRIPTION + the
pane's line).

How the script changes: new code is added after the script's bytecode, followed by a copy of each
changed function's own code, and the function is pointed at it. No other function moves, and the
original code is unchanged (its branches are relative). Line numbers are added to match. Registers
are ones the function itself uses for the same kinds of values (its frame holds them all). The
edited script reaches the game as Quit Game's does (quit_menu.py: out/file_edits.bin).

Script format: ennuo's cwlib (RScript, the instruction classes), revision 0x3f9.
"""
import struct

SCRIPT_PATH = b'gamedata/scripts/modaloverlaystatesettings.ff'
FUNCTION = 'DoDisplaySettings__Q5Gooeyi'
HAS_DESCRIPTION = 'HasSettingsDescription__'
DESCRIBE = 'DoSettingsDescription__Q5Gooeyb'
# The runtime's keys: 'LBPS', 'LBL' + n, 'LBA' + n, 'LBD' + n, 'LBC' + n.
TITLE, LABEL, ACTION, DESCRIPTION, CHECKED = 0x4C425053, 0x4C424C00, 0x4C424100, 0x4C424400, 0x4C424300
# Line n's kind, in order: 'button' (a value that steps on each press) or 'check' (on/off). The buttons
# come first, the check boxes after them in one frame (as the Display section has its own).
LINES = ['button', 'button'] + ['check'] * 12
PANE = 1000  # InfoPane values of the lines (PANE + n) and the heading (PANE + len(LINES)): the game's end at 60
FIRST_ID = 4000  # Gooey node IDs of the heading and the lines: unused by the game's own Settings screen

# Instructions (cwlib InstructionType): the low byte; registers and constants in fixed fields.
LCb, LCi, LCf = 0x01, 0x03, 0x04
ADDi, BIT_ANDi, GTEi, EQi = 0x2a, 0x35, 0x3a, 0x3b
ARG, CALL, RETURN, B, BEZ, BOOLi = 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xb1
GET_OBJ_MEMBER, SET_OBJ_MEMBER, CALLVo = 0xb3, 0xb4, 0xc0
T_BOOL, T_INT, T_FLOAT, T_OBJECT = 1, 3, 4, 11  # argument machine types


def op(bits):
    return bits & 0xff


def lci(dest, value):
    return LCi | (dest & 0xffff) << 16 | (value & 0xffffffff) << 32


def lcf(dest, value):
    return LCf | (dest & 0xffff) << 16 | struct.unpack('<I', struct.pack('<f', value))[0] << 32


def arg(offset, source, kind):
    return ARG | kind << 8 | (source & 0xffff) << 16 | (offset & 0xffff) << 32


def with_dest(call_bits, dest):
    """A call as the game encodes it (function reference, return type), its result in `dest`."""
    return (call_bits & ~(0xffff << 16)) | (dest & 0xffff) << 16


def branch(kind, source, offset):
    return kind | (source & 0xffff) << 16 | (offset & 0xffffffff) << 32


def binary(kind, dest, a, b):
    return kind | (dest & 0xffff) << 16 | ((a & 0xffff) | (b & 0xffff) << 16) << 32


def to_bool(dest, a):
    return BOOLi | (dest & 0xffff) << 16 | (a & 0xffff) << 32


def calls_by_name(code, begin, end, names):
    """The first CALL / CALLVo of each named function in code[begin:end], as encoded there."""
    found = {}
    for bits in code[begin:end]:
        if op(bits) in (CALL, CALLVo):
            name = names[(bits >> 32) & 0xffff]
            found.setdefault(name, bits)
    return found


class Code:
    """Instructions with forward branches to named labels."""

    def __init__(self):
        self.code, self.fixups, self.labels = [], [], {}

    def emit(self, *bits):
        self.code.extend(bits)

    def jump(self, kind, source, label):
        self.fixups.append((len(self.code), label))
        self.emit(branch(kind, source, 0))

    def label(self, name):
        self.labels[name] = len(self.code)

    def done(self):
        for at, name in self.fixups:
            self.code[at] = (self.code[at] & 0xffffffff) | ((self.labels[name] - at) & 0xffffffff) << 32
        return self.code


def pc_section(calls, set_pane):
    """The PC section's code: a heading, the lines, the section's end. Registers as the Display section
    uses them. set_pane: the Display section's own `InfoPane = r148`. Falls through to what follows."""
    need = ['ModalOverlayStateSettings.DoSectionHeading__Q5GooeyiiQ35ModalOverlayStateSettings.EInfoPanei',
            'Gooey.StartFrame__', 'Gooey.SetFrameSizing__ff', 'Gooey.SetFrameLayout__ii', 'LAMS.Translate__i',
            'Gooey.DoSpaceButtonNamed__iQ6StringQ21Gooey.EGooeyTextStyleQ23Gooey.EGooeyButtonStateif',
            'Gooey.EndFrame__', 'ModalOverlayStateSettings.SetNeedsUpdate__', 'ModalOverlayStateSettings.DoSectionEnd__Q5Gooey',
            'Gooey.SetFrameBorders__ff', 'Gooey.SetFrameHighlightStyle__i', 'Profile.IsSectionHeadingToggled__i',
            'Gooey.DoCheckBoxLine__iQ6StringQ21Gooey.EGooeyTextStylefbi']
    missing = [n for n in need if n not in calls]
    if missing:
        raise ValueError(f'calls not found: {", ".join(missing)}')
    (heading, start, sizing, layout, translate, button, end_frame, update, section_end, borders, highlight,
     toggled, check_box) = (calls[n] for n in need)
    c = Code()

    def pressed_and_hovered(n, result):
        """After line n's control (its result in `result`): pressed (& 256), Translate(ACTION + n) and a
        redraw; under the cursor (& 0x400000), the description pane shows the line's text."""
        c.emit(lci(116, 256), binary(BIT_ANDi, 120, result, 116), to_bool(248, 120))
        c.jump(BEZ, 248, f'hover{n}')
        c.emit(lci(88, ACTION + n), arg(0, 88, T_INT), with_dest(translate, 92), arg(0, 0, T_OBJECT), update)
        c.label(f'hover{n}')
        c.emit(lci(136, 0x400000), binary(BIT_ANDi, 140, result, 136), to_bool(251, 140))
        c.jump(BEZ, 251, f'line_end{n}')
        c.emit(lci(148, PANE + n), set_pane)
        c.label(f'line_end{n}')

    # Heading: DoSectionHeading(this, gooey, id, TITLE, its pane, r8); closed: to the end.
    c.emit(lci(32, FIRST_ID), lci(36, TITLE), lci(40, PANE + len(LINES)),
           arg(0, 0, T_OBJECT), arg(4, 4, T_OBJECT), arg(8, 32, T_INT), arg(12, 36, T_INT), arg(16, 40, T_INT),
           arg(20, 8, T_INT), with_dest(heading, 244))
    c.jump(BEZ, 244, 'end')
    buttons = [n for n, kind in enumerate(LINES) if kind == 'button']
    checks = [n for n, kind in enumerate(LINES) if kind == 'check']
    assert buttons + checks == list(range(len(LINES))), 'buttons first, then the check boxes'
    for n in buttons:
        # A frame as the Display section's buttons have (StartFrame false: not drawn now, skip it).
        c.emit(arg(0, 4, T_OBJECT), with_dest(start, 246))
        c.jump(BEZ, 246, f'next{n}')
        c.emit(lcf(76, -1.0), lcf(80, 0.0), arg(0, 4, T_OBJECT), arg(4, 76, T_FLOAT), arg(8, 80, T_FLOAT), sizing,
               lci(84, 3), arg(0, 4, T_OBJECT), arg(4, 84, T_INT), arg(8, 84, T_INT), layout)
        # DoSpaceButtonNamed(gooey, id, Translate(LABEL + n), style 4, state 0, r8, 0f).
        c.emit(lci(88, LABEL + n), arg(0, 88, T_INT), with_dest(translate, 92),
               lci(96, FIRST_ID + 1 + n), lci(100, 4), lci(104, 0),
               arg(0, 4, T_OBJECT), arg(4, 96, T_INT), arg(8, 92, T_OBJECT), arg(12, 100, T_INT), arg(16, 104, T_INT),
               arg(20, 8, T_INT), arg(24, 80, T_FLOAT), with_dest(button, 108))
        pressed_and_hovered(n, 108)
        c.emit(arg(0, 4, T_OBJECT), end_frame)
        c.label(f'next{n}')
    if checks:
        # The check boxes' frame, as the Display section's (sizing -1, 0; borders 32, 0; highlight style 16).
        c.emit(arg(0, 4, T_OBJECT), with_dest(start, 253))
        c.jump(BEZ, 253, 'checks_end')
        c.emit(lcf(76, -1.0), lcf(80, 0.0), arg(0, 4, T_OBJECT), arg(4, 76, T_FLOAT), arg(8, 80, T_FLOAT), sizing,
               lcf(52, 32.0), arg(0, 4, T_OBJECT), arg(4, 52, T_FLOAT), arg(8, 80, T_FLOAT), borders,
               lci(200, 16), arg(0, 4, T_OBJECT), arg(4, 200, T_INT), highlight)
        for n in checks:
            # DoCheckBoxLine(gooey, id, Translate(LABEL + n), style 4, 64f, IsSectionHeadingToggled(CHECKED + n), r8).
            c.emit(lci(88, LABEL + n), arg(0, 88, T_INT), with_dest(translate, 92),
                   lci(124, CHECKED + n), arg(0, 124, T_INT), with_dest(toggled, 249),
                   lci(96, FIRST_ID + 1 + n), lci(100, 4), lcf(236, 64.0),
                   arg(0, 4, T_OBJECT), arg(4, 96, T_INT), arg(8, 92, T_OBJECT), arg(12, 100, T_INT),
                   arg(16, 236, T_FLOAT), arg(20, 249, T_BOOL), arg(24, 8, T_INT), with_dest(check_box, 108))
            pressed_and_hovered(n, 108)
        c.emit(arg(0, 4, T_OBJECT), end_frame)
        c.label('checks_end')
    c.label('end')
    c.emit(arg(0, 0, T_OBJECT), arg(4, 4, T_OBJECT), with_dest(section_end, -1))
    return c.done()


def has_description(original):
    """HasSettingsDescription: InfoPane >= PANE has one. Its own first instruction reads InfoPane into r4;
    140 and 141 are its `return true`."""
    if len(original) != 192 or op(original[0]) != GET_OBJ_MEMBER or op(original[3]) != EQi or \
            op(original[140]) != LCb or op(original[141]) != RETURN:
        return None
    flag = (original[3] >> 16) & 0xffff  # r256, the bool its first test sets
    return [original[0], lci(12, PANE), binary(GTEi, flag, 4, 12), branch(BEZ, flag, 3),
            original[140], original[141]]


def describe(original, calls):
    """DoSettingsDescription: InfoPane >= PANE shows DoText(Translate(DESCRIPTION + InfoPane - PANE), style 6),
    as each of the game's panes is drawn (its instructions 4 and 9 to 17: InfoPane into r384, the text, return)."""
    if len(original) != 1077 or op(original[4]) != GET_OBJ_MEMBER or op(original[7]) != EQi or \
            op(original[9]) != LCi or op(original[11]) != CALL or op(original[16]) != CALL or \
            op(original[17]) != RETURN:
        return None
    pane = (original[4] >> 16) & 0xffff  # r384
    flag = (original[7] >> 16) & 0xffff  # r1578
    key = (original[9] >> 16) & 0xffff   # r400
    test = [original[4], lci(392, PANE), binary(GTEi, flag, pane, 392)]
    text = [lci(key, DESCRIPTION - PANE), binary(ADDi, key, pane, key)] + original[10:18]
    return test + [branch(BEZ, flag, 1 + len(text))] + text


def relocate(s, function, prologue):
    """Adds prologue + the function's own code after the script's code and points the function at it.
    Returns the new code and line numbers, and the function's new ranges."""
    begin, count = function['ranges'][1]
    original = s['code'][begin:begin + count]
    new_begin = len(s['code'])
    s['code'] = s['code'] + prologue + original
    # Line numbers (2 bytes each, for the game's script errors): the new code shows the function's first.
    line_begin, line_count = function['ranges'][2]
    first_line = s['lines'][line_begin] if line_count else b'\0\0'
    new_line_begin = len(s['lines'])
    s['lines'] = s['lines'] + [first_line] * len(prologue) + s['lines'][line_begin:line_begin + line_count] + \
        [first_line] * (count - line_count)
    return function['ranges_at'], (new_begin, len(prologue) + count), (new_line_begin, len(prologue) + count)


def edit(body, uleb, code_of_full):
    """The Settings script with the PC section, or None when it isn't the script this was made for.
    code_of_full(body) -> dict: code, code range, line numbers (range, values), function names and
    each function's ranges and their position in body, function reference names."""
    s = code_of_full(body)
    functions = {f['name']: f for f in s['functions']}
    if any(name not in functions for name in (FUNCTION, HAS_DESCRIPTION, DESCRIBE)):
        return None
    code_of = lambda name: s['code'][functions[name]['ranges'][1][0]:sum(functions[name]['ranges'][1])]
    display = code_of(FUNCTION)
    # The 1.28 Display section: 276 instructions, its heading called at 9, its one RETURN at 25 (after
    # DoSectionEnd; the code below it branches back there), `InfoPane = r148` at 82.
    if len(display) != 276 or op(display[9]) != CALL or op(display[25]) != RETURN or \
            op(display[82]) != SET_OBJ_MEMBER or (display[82] >> 16) & 0xffff != 148:
        return None
    calls = calls_by_name(s['code'], 0, len(s['code']), s['call_names'])
    section = pc_section(calls, display[82])
    has = has_description(code_of(HAS_DESCRIPTION))
    text = describe(code_of(DESCRIBE), calls)
    if has is None or text is None:
        return None
    moves = [relocate(s, functions[FUNCTION], section), relocate(s, functions[HAS_DESCRIPTION], has),
             relocate(s, functions[DESCRIBE], text)]
    if len(s['code']) >= 0x10000:
        return None
    out = bytearray(body[:s['code_start']])
    out += uleb(len(s['code'])) + b''.join(uleb(c) for c in s['code'])
    out += uleb(len(s['lines'])) + b''.join(s['lines'])
    out += body[s['lines_end']:]
    # Each function now runs its new code (the ranges sit before the code: same offset).
    for at, code_range, line_range in moves:
        out[at + 4:at + 8] = struct.pack('>HH', *code_range)
        out[at + 8:at + 12] = struct.pack('>HH', *line_range)
    return bytes(out)
