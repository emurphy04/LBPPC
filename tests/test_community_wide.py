# SPDX-License-Identifier: GPL-2.0-or-later
"""scripts/community_wide.py: the number of Community cards for each screen shape, and the changes to the two scripts'
functions on synthetic code of the same shape (no game data): the constants, that the category request asks for the
cards drawn and never for one outside the list, and that other code is refused."""
import struct
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'scripts'))
import community_wide as cw  # noqa: E402

TOTAL, INDEX, ZERO, FLAG = 0x14, 0x40, 0x30, 0x57


def lci(to, n):
    return cw.constant(cw.LCi | to << 16, n)


def store(register):
    return cw.SET_OBJ_MEMBER | register << 16


def keep_code():
    c = [lci(0x60, 7)] * 40
    c[16], c[17], c[18] = lci(0x30, 0), cw.compare(cw.GEi, 0x55, 0x2c, 0x30), cw.branch(cw.BEZ, 0x55, 21)
    c[22], c[23] = cw.CALL | 0x38 << 16, store(0x38)
    return c


def member(to, field):
    return cw.GET_OBJ_MEMBER | to << 16 | field << 48


FIRST, CARDS, ON_SCREEN, CARD = 1, 2, 3, 0xc4


def intro_code():
    """PerFrameUpdate's shape around the cards' intro (136 to 148), with fields 1 to 5 standing for FirstEntryIndex,
    NumCategories, NumCardlistsOnScreen, AnimDelayPerCardlist and AnimInitialCardlistDelay."""
    c = [lci(0x60, 7)] * 215
    c[86], c[87] = cw.branch(cw.BNEZ, 0x13a, 89), cw.branch(cw.B, 0, 89)
    c[99], c[126], c[174] = member(0xc8, CARDS), cw.branch(cw.BEZ, 0x142, 10), cw.branch(cw.B, 0, -75)
    c[136], c[137], c[138] = member(0x100, ON_SCREEN), cw.compare(cw.LTi, 0x13d, CARD, 0x100), cw.branch(cw.BEZ, 0x13d, 11)
    c[139], c[140] = cw.I2F | 0x104 << 16 | CARD << 32, member(0x108, 4)
    c[141], c[142], c[143] = 0x3f | 0x10c << 16 | (0x104 | 0x108 << 16) << 32, member(0x110, 5), 0x3d | 0x114 << 16
    c[144], c[145], c[146], c[147], c[148] = member(0x118, 6), 0x99, 0xa3, 0xa3, cw.CALL
    c[149] = member(0x120, FIRST)
    return c


def init_code():
    c = [lci(0x60, 7)] * 61
    c[10], c[38], c[42], c[46], c[53] = lci(0x0c, 0), lci(0x3c, 0), lci(0x40, 2), lci(0x48, 5), lci(0x54, 3)
    c[48] = cw.float_constant(cw.LCf | 0x4c << 16, 0.25)
    c[39] = c[40] = c[41] = store(0x3c)
    c[43] = c[52] = store(0x40)
    c[47], c[54] = store(0x48), store(0x54)
    return c


def request_code():
    c = [lci(0x60, 7)] * 44
    c[4], c[5] = lci(8, 5), lci(0x0c, 5)
    c[7], c[20] = 0x0a | TOTAL << 16, 0x0a | INDEX << 16
    c[21], c[22] = lci(ZERO, 0), cw.compare(cw.LTi, FLAG, INDEX, ZERO)
    c[17], c[28], c[32] = cw.branch(cw.BEZ, 0x56, 8), cw.branch(cw.B, 0, 5), cw.branch(cw.BNEZ, 0x58, 9)
    c[38], c[40], c[43] = cw.CALL, cw.branch(cw.B, 0, -24), cw.branch(cw.B, 0, -10)
    return c


class CommunityWide(unittest.TestCase):
    def test_cards_for_screen_shape(self):
        for size, side in (('1920x1080', 2), ('1280x800', 2), ('2560x1080', 3), ('3440x1440', 3), ('3840x1600', 3),
                           ('3840x1080', 5), ('5120x1440', 5), ('', 2), ('x', 2), ('100x0', 2)):
            self.assertEqual(cw.cards_each_side({'LBPPC_RENDER_RES': size}), side, size)

    def test_switch(self):
        size = {'LBPPC_RENDER_RES': '3840x1080'}
        self.assertEqual(cw.cards_each_side({**size, 'LBPPC_COMMUNITY_CARDS': '0'}), 2)
        self.assertEqual(cw.cards_each_side({**size, 'LBPPC_COMMUNITY_CARDS': '3'}), 3)
        self.assertEqual(cw.cards_each_side({'LBPPC_RENDER_RES': '1920x1080', 'LBPPC_COMMUNITY_CARDS': '4'}), 2)

    def test_init(self):
        c = cw.init(init_code(), 4)
        self.assertEqual([cw.value(c[i]) for i in (38, 42, 46, 53)], [4, 2, 9, 5])
        self.assertAlmostEqual(struct.unpack('<f', struct.pack('<I', c[48] >> 32))[0], 0.125)
        self.assertEqual([cw.dest(c[i]) for i in (39, 40, 41, 43, 52)], [0x0c, 0x0c, 0x0c, 0x40, 0x3c])

    def test_request_only_categories_in_the_list(self):
        for side in (3, 4, 5):
            c = cw.request(request_code(), side)
            self.assertEqual([cw.value(c[i]) for i in (4, 5)], [2 * side + 1] * 2)
            for total in range(40):
                for index in range(-6, 45):
                    self.assertEqual(self.asked(c, index, total), 0 <= index and (index < total or not total),
                                     (index, total))

    def asked(self, c, index, total):
        """Runs the added check from its start: whether it reaches the call (True) or the loop's next turn."""
        r, at = {TOTAL: total, INDEX: index}, 33
        while True:
            bits, after = c[at], at + 1
            kind, to, a, b = cw.op(bits), cw.dest(bits), (bits >> 32) & 0xffff, bits >> 48
            if at == 45:
                return True
            if at == 46:
                return False
            if kind == cw.LCi:
                r[to] = cw.value(bits)
            elif kind in (cw.LTi, cw.GTi, cw.GEi):
                r[to] = {cw.LTi: r[a] < r[b], cw.GTi: r[a] > r[b], cw.GEi: r[a] >= r[b]}[kind]
            elif kind in (cw.BEZ, cw.BNEZ):
                after = at + cw.value(bits) if bool(r[to]) == (kind == cw.BNEZ) else after
            at = after

    def test_branches_follow_the_added_code(self):
        c, n = cw.request(request_code(), 4), 7
        self.assertEqual(len(c), 44 + n)
        for at, target in ((17, 25), (28, 33), (32, 41 + n), (40 + n, 16), (43 + n, 33)):
            self.assertEqual(at + cw.value(c[at]), target)

    def test_ring_start(self):
        code = [lci(0x60, 7)] * 267
        code[92] = lci(0x98, 5)
        for side, widths in ((3, 5), (4, 7), (5, 8)):
            self.assertEqual(cw.value(cw.card_position(code, side)[92]), widths)
            self.assertGreaterEqual(widths * cw.CARD_WIDTH, (side + 1) * cw.CARD_STEP)

    def test_intro_by_place_in_the_row(self):
        for side in (3, 4, 5):
            c = cw.intro(intro_code(), side)
            self.assertIsNotNone(c)
            grow = len(c) - 215
            for at, target in ((86, 175 + grow), (87, 176 + grow), (174 + grow, 99), (126, 136)):
                self.assertEqual(at + cw.value(c[at]), target)
            self.assertEqual(c[148 + grow], cw.CALL)
            for total in (17, 8, 2 * side + 1):
                places = {card: self.place(c, card, total, side) for card in range(total)}
                drawn = sorted(p for p in places.values() if p is not None)
                self.assertEqual(drawn, list(range(min(total, 2 * side + 1)))
                                 if total >= 2 * side + 1 else drawn)
                self.assertEqual(places[2], side)                    # the first one in the middle
                if total == 17:
                    self.assertEqual(places[(2 - side) % total], 0)  # the left end first

    def place(self, c, card, total, side):
        """Runs the new block for one card: its place (the delay's step count), None when it gets no delay."""
        r, at = {CARD: card}, 136
        fields = {FIRST: 2, CARDS: total, ON_SCREEN: 2 * side + 1}
        while True:
            bits = c[at]
            kind, to, a, b = cw.op(bits), cw.dest(bits), (bits >> 32) & 0xffff, bits >> 48
            after = at + 1
            if kind == cw.GET_OBJ_MEMBER:
                if b == 4:                                   # AnimDelayPerCardlist: this card gets a delay
                    return r[0x104]
                r[to] = fields[b]
            elif kind == cw.LCi:
                r[to] = cw.value(bits)
            elif kind in (cw.ADDi, cw.SUBi, cw.DIVi):
                r[to] = {cw.ADDi: r[a] + r[b], cw.SUBi: r[a] - r[b], cw.DIVi: r[a] // r[b]}[kind]
            elif kind in (cw.LTi, cw.GTi):
                r[to] = r[a] < r[b] if kind == cw.LTi else r[a] > r[b]
            elif kind == cw.I2F:
                r[to] = r[a]
            elif kind in (cw.BEZ, cw.BNEZ):
                if bool(r[to]) == (kind == cw.BNEZ):
                    after = at + cw.value(bits)
                    if after >= 149 + len(c) - 215:          # past the call: no delay
                        return None
            at = after

    def test_unfinished_result_is_not_kept(self):
        c = cw.keep_result(keep_code(), 4)
        self.assertEqual(len(c), 42)
        self.assertEqual(c[23], cw.compare(cw.LTi, 0x55, 0x38, 0x30))  # the result's type < 0
        self.assertEqual([at + cw.value(c[at]) for at in (18, 24)], [41, 41])
        self.assertEqual(c[25], store(0x38))

    def test_spin_follows_the_intro(self):
        spin_store = store(0x1c) | 0 << 32 | 9 << 48             # r0->GenreSwapAnimationTime = r1c
        want = [lci(0x8, 0)] * 5 + [lci(0x1c, 1), spin_store, cw.RET]
        change = cw.spin(want)
        c = change([store(0x4) | 7 << 48, cw.RET], 5)
        self.assertEqual(len(c), 9)
        self.assertEqual(c[7], cw.source(spin_store, 0x8))       # the spin, from r8

        def run(intro):
            r = {0x4: intro}
            for bits in c[1:7]:
                kind, to, a, b = cw.op(bits), cw.dest(bits), (bits >> 32) & 0xffff, bits >> 48
                if kind == cw.LCf:
                    r[to] = struct.unpack('<f', struct.pack('<I', bits >> 32))[0]
                else:
                    r[to] = {cw.SUBf: r[a] - r[b], cw.MULf: r[a] * r[b], cw.ADDf: r[a] + r[b]}[kind]
            return r[0x8]
        for i in range(5):                                        # the game's: intro 2 + 0.25 i, spin 1 + 0.1 i
            self.assertAlmostEqual(run(2 + 0.25 * i), 1 + 0.1 * i, places=5)
        self.assertIsNone(change([cw.RET], 5))
        self.assertIsNone(cw.spin(want[:-1])([store(0x4), cw.RET], 5))

    def test_other_code_is_refused(self):
        for change, code in ((cw.init, init_code()), (cw.request, request_code()), (cw.intro, intro_code()),
                             (cw.keep_result, keep_code())):
            self.assertIsNone(change(code[:-1], 4))
            self.assertIsNone(change([lci(0, 1)] * len(code), 4))
        self.assertIsNone(cw.card_position([lci(0, 1)] * 267, 4))


if __name__ == '__main__':
    unittest.main()
