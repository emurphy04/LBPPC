#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""More cards in the Community screen on a display wider than 16:9 (CUSA00473 1.28).

The Community screen (Recommended, Genres) is a script, PodStateCommunityCarouselMenu (patch_001.farc):
a ring of categories, each a card with a level of that category, drawn around the selected one. How many is
a constant: the selected card and 2 on each side, which fills 16:9. On a wider display the space beside
them stayed empty. Here the script gets the number that fits: 3 on each side at 21:9, 5 at 32:9. They are
the game's own cards with the next categories, not copies: every card keeps its category, and the buttons
act on the selected card as before.

What changes in the carousel's script:
- .init__: NumCardlistsOnScreen (5), DrawDistanceLimit (2) and InvalidateDistanceLimit (3). The first selected
  card (FirstEntryIndex, 2) shares its register with DrawDistanceLimit, so that one gets a register of its own.
- RequestVisibleCategories: it asks the server's list for the 5 categories around the selected one. It asks for as
  many as are drawn (the game fetches them in pages of 5, one at a time, each once), and no longer for a category
  outside the list, which a short list would give with more cards on each side.
In the cards' script (CommunitySearchResultCardList), UpdateResultCardPos: a card that goes around the ring from one
end to the other starts at most 5 card widths from the middle. With 4 on each side that is in view, so it is further.
PerFrameUpdate, where the cards are made: each card comes in after a delay, AnimInitialCardlistDelay plus
AnimDelayPerCardlist for each card before it, given to categories 0 to 4, the five on screen at first. With more cards
those on the left (the last categories) came in at once and those on the right last, after the others. Now the delay
goes by the card's place from the left edge of the row, and in .init__ the step is shorter, so the row comes in from
left to right in the same second as the game's five.
SetIntroAnimationTime: a card is drawn once its spin (WantSpin: by category number) is nearly done as well as its
intro. The cards on the left are the list's last categories, so their spin held them back about a second after the
row, and they looked like they were waiting for something. The spin now goes with the card's intro time, as the game
has it for its five (LBPPC_COMMUNITY_SPIN=0: as before).
UpdateCachedDefaultResultData: a card that is left keeps the level it showed. When it was left before its search was
done, "none" was kept, and scrolling quickly emptied the cards behind ("cannot find any search results") until each was
selected again. More of those are in view now, so "none" is not kept and the card shows the level it had.

LBPPC_COMMUNITY_CARDS=0 leaves the screen as it was; =3, 4 or 5 sets the cards on each side (tests).
The edited scripts reach the game as Quit Game's does (quit_menu.py: out/file_edits.bin). At 16:9 nothing is changed.
"""
import math
import os
import struct

CAROUSEL_PATH = b'gamedata/scripts/podstatecommunitycarouselmenu.ff'
CAROUSEL_SHA1 = bytes.fromhex('24b9feb8d97b3e317c962a0968822d1909db74dc')  # the 1.28 patch's
CARDS_PATH = b'gamedata/scripts/communitysearchresultcardlist.ff'
CARDS_SHA1 = bytes.fromhex('37e28396480b1256228beed442f28120e1efb7a2')
INIT, REQUEST, CARD_POSITION = '.init__', 'RequestVisibleCategories__i', 'UpdateResultCardPos__Q5Gooeyiiir'
KEEP_RESULT = 'UpdateCachedDefaultResultData__'
SET_INTRO, WANT_SPIN = 'SetIntroAnimationTime__f', 'WantSpin__Q5Gooey'
CARD_WIDTH, CARD_STEP = 480, 600  # the script's CardWidth, and with CardSpacing.x (120) from card to card
VIEW_STEPS = 4.7                  # how many card steps a 16:9 screen is wide

LCi, LCf, LTi, GTi, GEi, ADDi, SUBi, DIVi, I2F, GET_OBJ_MEMBER = \
    0x03, 0x04, 0x37, 0x39, 0x3a, 0x2a, 0x2b, 0x2d, 0xaf, 0xb3
ADDf, SUBf, MULf, RET = 0x3d, 0x3e, 0x3f, 0xa5
INTRO = 'PerFrameUpdate__Q5Gooey'
INTRO_STEP = 0.25  # the game's AnimDelayPerCardlist: 4 steps from the first of its 5 cards to the last
B, BEZ, BNEZ, SET_OBJ_MEMBER, CALL = 0xa6, 0xa7, 0xa8, 0xb4, 0xa4


def cards_each_side(environ=os.environ):
    """The cards beside the selected one that the screen's shape has room for (2, the game's own, up to 16:9)."""
    setting = environ.get('LBPPC_COMMUNITY_CARDS', '').strip()
    if setting == '0':
        return 2
    try:
        width, height = (int(n) for n in environ.get('LBPPC_RENDER_RES', '').lower().split('x'))
        aspect = width / height
    except (ValueError, ZeroDivisionError):
        return 2
    # The Resolution may be wider than the game survives (4480): with DLSS or FSR it draws the scene smaller, as wide.
    if aspect <= 16 / 9 + 0.01:
        return 2
    if setting in ('3', '4', '5'):
        return int(setting)
    # As many as reach onto the screen: the next one, half its width nearer, would be past the edge.
    half_view = VIEW_STEPS / 2 * aspect / (16 / 9)
    return max(2, min(5, math.ceil(half_view + CARD_WIDTH / CARD_STEP / 2) - 1))


def op(bits):
    return bits & 0xff


def dest(bits):
    return (bits >> 16) & 0xffff


def value(bits):
    return struct.unpack('<i', struct.pack('<I', bits >> 32))[0]


def constant(bits, n):
    return (bits & 0xffffffff) | (n & 0xffffffff) << 32


def source(bits, register):
    """A member's store (its value is in the destination field) from another register."""
    return (bits & ~(0xffff << 16)) | register << 16


def compare(kind, to, a, b):
    return kind | to << 16 | (a | b << 16) << 32


def branch(kind, register, offset):
    return kind | register << 16 | (offset & 0xffffffff) << 32


def float_constant(bits, number):
    return (bits & 0xffffffff) | struct.unpack('<I', struct.pack('<f', number))[0] << 32


def init(code, side):
    """The carousel's constants, in place; None when the code isn't the one this was made for."""
    c = list(code)
    expected = {10: (LCi, 0), 38: (LCi, 0), 42: (LCi, 2), 46: (LCi, 5), 53: (LCi, 3)}
    if len(c) != 61 or any(op(c[i]) != kind or value(c[i]) != n for i, (kind, n) in expected.items()) or \
            op(c[48]) != LCf or c[48] >> 32 != struct.unpack('<I', struct.pack('<f', INTRO_STEP))[0] or \
            any(op(c[i]) != SET_OBJ_MEMBER for i in (39, 40, 41, 43, 47, 52, 54)) or \
            any(dest(c[i]) != dest(c[38]) for i in (39, 40, 41)) or dest(c[52]) != dest(c[42]):
        return None
    for i in (39, 40, 41):                      # these take their 0 from the first 0's register...
        c[i] = source(c[i], dest(c[10]))
    c[38] = constant(c[38], side)               # ...so the second one's is free for DrawDistanceLimit
    c[52] = source(c[52], dest(c[38]))
    c[46] = constant(c[46], 2 * side + 1)       # NumCardlistsOnScreen
    c[53] = constant(c[53], side + 1)           # InvalidateDistanceLimit
    c[48] = float_constant(c[48], INTRO_STEP * 4 / (2 * side))  # AnimDelayPerCardlist: the row in the same time
    return c


def arith(kind, to, a, b):
    return kind | to << 16 | (a | b << 16) << 32


def intro(code, side):
    """PerFrameUpdate with each new card's delay by its place from the left of the row, not by its category number
    (the game's: categories 0 to 4); None when the code isn't the one this was made for."""
    c = list(code)
    if len(c) != 215 or [op(c[i]) for i in range(136, 149)] != \
            [GET_OBJ_MEMBER, LTi, BEZ, I2F, GET_OBJ_MEMBER, 0x3f, GET_OBJ_MEMBER, 0x3d, GET_OBJ_MEMBER, 0x99, 0xa3,
             0xa3, CALL] or value(c[138]) != 11 or op(c[99]) != GET_OBJ_MEMBER or op(c[149]) != GET_OBJ_MEMBER or \
            (op(c[126]), value(c[126])) != (BEZ, 10) or (op(c[174]), value(c[174])) != (B, -75) or \
            (op(c[86]), op(c[87])) != (BNEZ, B):
        return None
    on_screen, flag, card = dest(c[136]), dest(c[137]), (c[137] >> 32) & 0xffff
    place, step, total = dest(c[139]), dest(c[140]), dest(c[141])
    zero = constant(LCi | step << 16, 0)
    block = [
        source(c[149], on_screen),                    # FirstEntryIndex
        arith(SUBi, place, card, on_screen),          # the card from the first one...
        source(c[99], total),                         # NumCategories
        constant(LCi | step << 16, 2), arith(DIVi, step, total, step),
        compare(GTi, flag, place, step), branch(BEZ, flag, 2),
        arith(SUBi, place, place, total),             # ...the other way around the ring past half of it (DoResultCards)
        constant(LCi | step << 16, side),
        arith(ADDi, place, place, step),              # its place from the left of the row
        zero, compare(LTi, flag, place, step), None,  # left of the row: no delay, as before
        c[136],                                       # NumCardlistsOnScreen
        compare(LTi, flag, place, on_screen), None,   # in the row: a delay by its place
        (c[139] & ~(0xffff << 32)) | place << 32,     # I2F of the place
    ] + c[140:149]
    block[12] = branch(BNEZ, flag, len(block) - 12)
    block[15] = branch(BEZ, flag, len(block) - 15)
    grow = len(block) - 13
    out = c[:136] + block + c[149:]
    for at, old in ((86, 175), (87, 176)):           # past the block: on by its growth
        out[at] = constant(out[at], old + grow - at)
    out[174 + grow] = constant(out[174 + grow], 99 - (174 + grow))
    return out


def request(code, side):
    """RequestVisibleCategories for 2 * side + 1 categories, skipping what isn't in the list; None: not this code."""
    c = list(code)
    if len(c) != 44 or any(op(c[i]) != LCi or value(c[i]) != 5 for i in (4, 5)) or op(c[22]) != LTi or \
            (op(c[28]), value(c[28])) != (B, 5) or (op(c[32]), value(c[32])) != (BNEZ, 9) or op(c[38]) != CALL or \
            (op(c[17]), value(c[17])) != (BEZ, 8) or (op(c[40]), value(c[40])) != (B, -24) or \
            (op(c[43]), value(c[43])) != (B, -10):
        return None
    count = 2 * side + 1
    c[4], c[5] = constant(c[4], count), constant(c[5], count)
    total, index, zero, flag = dest(c[7]), dest(c[20]), dest(c[21]), dest(c[22])
    check = [
        constant(c[21], 0),
        compare(LTi, flag, index, zero), branch(BNEZ, flag, 11),   # below the list: the next one
        compare(GTi, flag, total, zero), branch(BEZ, flag, 3),     # no list yet: asked for as before
        compare(GEi, flag, index, total), branch(BNEZ, flag, 7),     # past the list: the next one
    ]
    n = len(check)                              # before the call's arguments, so what follows moves on by n
    c[32] = constant(c[32], 9 + n)
    c[40] = constant(c[40], -24 - n)
    c[43] = constant(c[43], -10 - n)
    return c[:33] + check + c[33:]


def card_position(code, side):
    """Where a card that goes around the ring starts: out of view (in card widths); None: not this code."""
    c = list(code)
    if len(c) != 267 or op(c[92]) != LCi or value(c[92]) != 5:
        return None
    c[92] = constant(c[92], max(5, math.ceil((side + 1) * CARD_STEP / CARD_WIDTH)))
    return c


def keep_result(code, side):
    """UpdateCachedDefaultResultData that leaves at "none" (-1, its search isn't done); None: not this code."""
    c = list(code)
    if len(c) != 40 or (op(c[16]), value(c[16])) != (LCi, 0) or op(c[17]) != GEi or \
            (op(c[18]), value(c[18])) != (BEZ, 21) or op(c[22]) != CALL or op(c[23]) != SET_OBJ_MEMBER or \
            dest(c[22]) != dest(c[23]):
        return None
    flag = dest(c[17])
    check = [compare(LTi, flag, dest(c[22]), dest(c[16])), branch(BNEZ, flag, 17)]
    c[18] = constant(c[18], 21 + len(check))
    return c[:23] + check + c[23:]


def spin(want_spin):
    """SetIntroAnimationTime that also sets the card's spin by its intro time; want_spin is WantSpin's code.

    A card is drawn only once its spin (GenreSwapAnimationTime, WantSpin: 1 + 0.1 * its category number, counted
    down at twice the frame time) is below 0.1 as well as its intro time below 1.2. On a wide screen the cards on the
    left are the list's last categories (15 and 16 of 17), so they waited 1.2 s for their spin, well after the row had
    come in, and looked like they were waiting for something. Now the spin goes with the intro time as the game has it
    for its five cards (intro 2 + 0.25 i, spin 1 + 0.1 i): spin = 1 + 0.4 * (intro - 2)."""
    w = list(want_spin)
    if len(w) != 8 or op(w[6]) != SET_OBJ_MEMBER or dest(w[6]) != dest(w[5]) or op(w[7]) != RET:
        return lambda code, side: None

    def change(code, side):
        c = list(code)
        if len(c) != 2 or op(c[0]) != SET_OBJ_MEMBER or op(c[1]) != RET:
            return None
        intro, a, b = dest(c[0]), 0x8, 0xc  # the function's frame has room for two more (16 bytes)
        return [
            c[0],                                                   # IntroAnimationTime = the time given
            float_constant(LCf | a << 16, 2.0), compare(SUBf, a, intro, a),
            float_constant(LCf | b << 16, 0.4), compare(MULf, a, a, b),
            float_constant(LCf | b << 16, 1.0), compare(ADDf, a, a, b),
            source(w[6], a),                                        # GenreSwapAnimationTime
            c[1],
        ]
    return change


def replaced(body, s, function, code, uleb):
    """body with `code` as the function's: in place when the length is the same, else after the script's own code,
    with the function pointed at it (as settings_menu.py's relocate)."""
    begin, count = function['ranges'][1]
    all_code, lines = list(s['code']), list(s['lines'])
    out = bytearray(body[:s['code_start']])
    if len(code) == count:
        all_code[begin:begin + count] = code
    else:
        line_begin, line_count = function['ranges'][2]
        own = lines[line_begin:line_begin + line_count]
        at = function['ranges_at']
        out[at + 4:at + 8] = struct.pack('>HH', len(all_code), len(code))
        out[at + 8:at + 12] = struct.pack('>HH', len(lines), len(code))
        all_code += code
        lines += (own + [own[-1] if own else b'\0\0'] * len(code))[:len(code)]
    if len(all_code) >= 0x10000:
        return None
    out += uleb(len(all_code)) + b''.join(uleb(c) for c in all_code)
    out += uleb(len(lines)) + b''.join(lines)
    return bytes(out + body[s['lines_end']:])


def edit(body, changes, side, uleb, script_of):
    """A script with each (function name, its new code from the old) of `changes`, or a str why not."""
    for name, change in changes:
        s = script_of(body)
        function = next((f for f in s['functions'] if f['name'] == name), None)
        if function is None:
            return f'{name} is not in the script'
        begin, count = function['ranges'][1]
        code = change(s['code'][begin:begin + count], side)
        body = replaced(body, s, function, code, uleb) if code else None
        if body is None:
            return f'{name} is not the one this was made for'
    return body


def carousel_edit(body, side, uleb, script_of):
    return edit(body, [(INIT, init), (REQUEST, request), (INTRO, intro)], side, uleb, script_of)


def cards_edit(body, side, uleb, script_of):
    changes = [(CARD_POSITION, card_position), (KEEP_RESULT, keep_result)]
    if os.environ.get('LBPPC_COMMUNITY_SPIN', '').strip() != '0':
        s = script_of(body)
        want = next((f for f in s['functions'] if f['name'] == WANT_SPIN), None)
        if want is None:
            return f'{WANT_SPIN} is not in the script'
        begin, count = want['ranges'][1]
        changes.append((SET_INTRO, spin(s['code'][begin:begin + count])))
    return edit(body, changes, side, uleb, script_of)
