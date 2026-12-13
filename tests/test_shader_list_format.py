# SPDX-License-Identifier: GPL-2.0-or-later
"""scripts/shader_list_format.py: lists from other players read as hostile bytes (no game data).

- its LAYOUT table is the one tests/test_shader_list.cpp checks against this build's C++ types (its LAYOUT lines);
- a valid list is read whole, written back byte for byte, and the same entries always give the same bytes;
- every truncation, every huge count and a file over the cap are refused (ListError, nothing else);
- hostile entries are left out, the rest kept (an SRT walker, a geometry stage, a bitset std::bitset would throw on,
  old memory in unused slots, pointers in the multisample state, a path as a file name, ...);
- random mutations raise nothing but ListError, and whatever is kept passes the checks again.
usage: python tests/test_shader_list_format.py"""
import random
import re
import struct
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tests'))
import shader_list_fixture as X  # noqa: E402
import shader_list_format as F  # noqa: E402


def reread(data):
    lst, left_out = F.read(data)
    again, left_again = F.read(F.write(lst))
    assert not left_again and F.write(again) == F.write(lst)
    return lst, left_out


class LayoutTest(unittest.TestCase):
    def test_layout_matches_the_cpp_test(self):
        source = (ROOT / 'tests' / 'test_shader_list.cpp').read_text(encoding='utf-8')
        lines = dict(re.findall(r'LAYOUT\("([^"]+)", (\d+),', source))
        self.assertEqual(set(lines), set(F.LAYOUT), 'the same names in both tables')
        for name, value in lines.items():
            self.assertEqual(int(value), F.LAYOUT[name], name)


class ListTest(unittest.TestCase):
    def setUp(self):
        self.lst = X.sample_list()
        self.data = F.write(self.lst)

    def test_valid_list_read_whole(self):
        lst, left_out = F.read(self.data)
        self.assertEqual(left_out, [])
        self.assertEqual(lst.counts(), {'locations': 2, 'metas': 3, 'keys': 2, 'sharps': 1})
        self.assertEqual(F.write(lst), self.data)
        self.assertEqual(F.header_build(self.data), X.BUILD)
        self.assertEqual(F.read(self.data, build=X.BUILD)[0].build, X.BUILD)
        with self.assertRaises(F.ListError):
            F.read(self.data, build='fedcba9876543210')

    def test_same_entries_same_bytes(self):
        other = F.ShaderList(self.lst.versions, self.lst.build)
        for attr in ('metas', 'keys', 'locations', 'sharps'):
            setattr(other, attr, dict(reversed(list(getattr(self.lst, attr).items()))))
        self.assertEqual(F.write(other), self.data)

    def test_truncations_refused(self):
        for n in range(len(self.data)):
            with self.assertRaises(F.ListError, msg=n):
                F.read(self.data[:n])
        with self.assertRaises(F.ListError):
            F.read(self.data + b'\0')

    def test_caps(self):
        with self.assertRaises(F.ListError):
            F.read(self.data, max_bytes=len(self.data) - 1)
        for value in (0xffffffff, F.MAX_METAS + 1, 100000):
            bad = bytearray(self.data)
            struct.pack_into('<I', bad, 36, value)  # the locations count
            with self.assertRaises(F.ListError):
                F.read(bytes(bad))
        bad = bytearray(self.data)
        bad[:8] = b'LBPSLST4'
        with self.assertRaises(F.ListError):
            F.read(bytes(bad))

    def spoiled(self, spoil):
        lst = X.sample_list()
        spoil(lst)
        return F.read(F.write(lst))

    def test_hostile_entries_left_out(self):
        f_name = next(n for n, b in self.lst.metas.items() if F.parse_meta(b).sw == F.SW_FRAGMENT)
        v_name = next(n for n, b in self.lst.metas.items() if F.parse_meta(b).sw == F.SW_VERTEX)
        g_name = next(n for n in self.lst.keys if n.startswith('g_'))
        L = F.LAYOUT
        ri = 24 + L['Bindings']

        def meta_edit(name, at, value, fmt='<Q'):
            def spoil(lst):
                blob = bytearray(lst.metas[name])
                struct.pack_into(fmt, blob, at if at >= 0 else len(blob) + at, value)
                lst.metas[name] = bytes(blob)
            return spoil

        def key_edit(at, value, fmt='<Q'):
            def spoil(lst):
                blob = bytearray(lst.keys[g_name])
                struct.pack_into(fmt, blob, at if at >= 0 else len(blob) + at, value)
                lst.keys[g_name] = bytes(blob)
            return spoil

        info_at = lambda name: len(self.lst.metas[name]) - 24 - 8 - 64 - L['InfoPersistent']
        cases = {
            'walker size': (meta_edit(f_name, -16, 64), 'meta'),
            'walker pointer': (meta_edit(f_name, -24, 0x401000), 'meta'),
            'geometry stage': (meta_edit(f_name, ri, (4 << 32) | 2), 'meta'),
            'bitset letter': (meta_edit(f_name, ri + L['RuntimeInfo'] + 8 + 5, ord('x'), '<B'), 'meta'),
            'resources past their list': (meta_edit(f_name, info_at(f_name) + L['buffers.size_at'], 1 << 32), 'meta'),
            'old memory in an unused slot': (meta_edit(f_name, info_at(f_name) + 100, 7, '<B'), 'meta'),
            'vertex motion vectors': (meta_edit(v_name, ri + L['RuntimeInfo.hw'] + 24, 1, '<B'), 'meta'),
            'permutation hash not program+index': (meta_edit(f_name, 16, 5), 'meta'),
            'multisample pNext': (key_edit(-16 - 48 + 8, 0xdeadbeef), 'key'),
            'nine attachments': (key_edit(8 + L['GPK.num_color_attachments'], 9, '<I'), 'key'),
            'motion vectors key': (key_edit(8 + L['GPK.motion_vectors'], 1, '<I'), 'key'),
            'primitive type': (key_edit(8 + L['GPK.prim_bits'], 7, '<B'), 'key'),
            'stage not listed': (key_edit(8, 0x42), 'key'),
        }
        for what, (spoil, kind) in cases.items():
            lst, left_out = self.spoiled(spoil)
            self.assertTrue(left_out and left_out[0][0] == kind, f'{what}: {left_out}')
            reread(F.write(lst))
        for what, path in (('path', '../../x.farc'), ('drive', 'C:\\x.farc'), ('other', 'x.exe')):
            lst, left_out = self.spoiled(lambda l: l.locations.update({X.PROGRAMS['fragment']: (path, b'\1' * 20, 0)}))
            self.assertEqual(len(lst.locations), 1, what)

    def test_identity(self):
        """Two sessions' recordings of the same shaders: other addresses, the same identities; another
        specialization (or another name) is another identity."""
        a, b = X.sample_list(), X.sample_list(address=0x1234560)
        ea = {(k, n): F.identity(k, n, d) for k, n, d in a.entries()}
        eb = {(k, n): F.identity(k, n, d) for k, n, d in b.entries()}
        self.assertNotEqual(F.write(a), F.write(b))
        self.assertEqual(ea, eb)
        name = next(n for n, blob in a.metas.items() if F.parse_meta(blob).sw == F.SW_FRAGMENT)
        other, _ = X.meta(X.FRAGMENT, X.PROGRAMS['fragment'], 0, flat=20)
        self.assertNotEqual(F.identity('meta', name, other), ea[('meta', name)])
        self.assertNotEqual(F.identity('meta', '0x0000000000000001', a.metas[name]), ea[('meta', name)])

    def test_gunzip_limited(self):
        import gzip
        self.assertEqual(F.gunzip_limited(gzip.compress(self.data)), self.data)
        bomb = gzip.compress(bytes(F.MAX_UPLOAD_BYTES + 1))  # about 8 KB that would unpack to 8 MiB + 1
        self.assertLess(len(bomb), 64 << 10)
        for bad in (bomb, gzip.compress(self.data)[:-9], gzip.compress(self.data) + b'x', b'not gzip'):
            with self.assertRaises(F.ListError):
                F.gunzip_limited(bad)
        with self.assertRaises(F.ListError):
            F.gunzip_limited(gzip.compress(self.data), limit=len(self.data) - 1)

    def test_cache_form(self):
        """A cache file's meta (walker, slack, trailer) parses to the list form."""
        listed, perm = X.meta(X.FRAGMENT, 7, 0)
        cached, _ = X.meta(X.FRAGMENT, 7, 0, walker=b'\x90' * 11 + b'\xc3', slack=40, trailer=0x1234)
        self.assertEqual(F.parse_meta(cached, '0x%016x' % perm, cache=True).canonical, listed)
        with self.assertRaises(F.EntryError):
            F.parse_meta(cached, '0x%016x' % perm)  # a list never has a walker
        with self.assertRaises(F.EntryError):
            F.parse_meta(cached + b'\1', cache=True)  # not zeros after the walker

    def test_random_mutations(self):
        rng = random.Random(1234)
        refused = kept = 0
        for round_ in range(4000):
            bad = bytearray(self.data)
            kind = round_ % 4
            if kind == 0:
                for _ in range(rng.randint(1, 8)):
                    bad[rng.randrange(len(bad))] = rng.randrange(256)
            elif kind == 1:
                at = rng.randrange(len(bad) - 8)
                bad[at:at + 8] = struct.pack('<Q', rng.choice([0, 1, 0xff, 0xffffffff, 1 << 40, (1 << 64) - 1, 16]))
            elif kind == 2:
                at = rng.randrange(len(bad))
                if rng.random() < 0.5:
                    bad[at:at] = bytes(rng.randrange(256) for _ in range(rng.randint(1, 64)))
                else:
                    del bad[at:at + rng.randint(1, 64)]
            else:
                bad = bad[:36] + bytes(rng.randrange(256) for _ in range(rng.randrange(4096)))
            try:
                reread(bytes(bad))
                kept += 1
            except F.ListError:
                refused += 1
        print(f'random mutations: {refused} refused, {kept} read (entries re-checked)')


if __name__ == '__main__':
    unittest.main(verbosity=1)
