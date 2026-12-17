# SPDX-License-Identifier: GPL-2.0-or-later
"""scripts/community_wide.py: the number of Community cards for each screen shape, and the changes to the two scripts'
functions on synthetic code of the same shape (no game data): the constants, that the category request asks for the
cards drawn and never for one outside the list, and that other code is refused."""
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


def init_code():
    c = [lci(0x60, 7)] * 61
    c[10], c[38], c[42], c[46], c[53] = lci(0x0c, 0), lci(0x3c, 0), lci(0x40, 2), lci(0x48, 5), lci(0x54, 3)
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

    def test_unfinished_result_is_not_kept(self):
        c = cw.keep_result(keep_code(), 4)
        self.assertEqual(len(c), 42)
        self.assertEqual(c[23], cw.compare(cw.LTi, 0x55, 0x38, 0x30))  # the result's type < 0
        self.assertEqual([at + cw.value(c[at]) for at in (18, 24)], [41, 41])
        self.assertEqual(c[25], store(0x38))

    def test_other_code_is_refused(self):
        for change, code in ((cw.init, init_code()), (cw.request, request_code()),
                             (cw.keep_result, keep_code())):
            self.assertIsNone(change(code[:-1], 4))
            self.assertIsNone(change([lci(0, 1)] * len(code), 4))
        self.assertIsNone(cw.card_position([lci(0, 1)] * 267, 4))


if __name__ == '__main__':
    unittest.main()
