#!/usr/bin/env python3
"""quit_menu.missing_chinese_fonts: on disk, in a .farc, in the update folder, or not there. Made-up files only."""
from pathlib import Path
import hashlib
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'scripts'))
import game_view  # noqa: E402
import quit_menu  # noqa: E402

FONTS = ['gamedata/fonts/ch-tall.fnt', 'gamedata/fonts/ch-body-md.fnt']


def sha1(path):
    return hashlib.sha1(path.encode()).digest()


def guid_map(paths):
    out = struct.pack('>II', 1, len(paths))
    for n, path in enumerate(paths):
        out += struct.pack('>H', len(path)) + path.encode() + bytes(4) + struct.pack('>I', 9) + sha1(path) + \
            struct.pack('>I', n + 1)
    return out


class ChineseFonts(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.game, self.update = Path(folder.name) / 'game', Path(folder.name) / 'update'
        self.write(self.game, 'output/orbisguids.map', guid_map(['gamedata/fonts/tall.fnt'] + FONTS))
        self.write(self.update, 'x', b'')

    def write(self, root, path, data):
        (root / path).parent.mkdir(parents=True, exist_ok=True)
        (root / path).write_bytes(data)

    def missing(self):
        return quit_menu.missing_chinese_fonts(game_view.open_view(self.game, self.update))

    def test_none(self):
        self.assertEqual(self.missing(), FONTS)

    def test_on_disk_and_in_the_update(self):
        self.write(self.game, FONTS[0], b'font')
        self.assertEqual(self.missing(), FONTS[1:])
        self.write(self.update, FONTS[1], b'font')
        self.assertEqual(self.missing(), [])

    def test_in_an_archive(self):
        table = b''.join(sha1(f) + struct.pack('>II', 0, 9) for f in sorted(FONTS, key=sha1))
        self.write(self.game, 'base_001.farc', bytes(9) + table + struct.pack('>I4s', len(FONTS), b'FARC'))
        self.assertEqual(self.missing(), [])

    def test_a_map_without_them(self):
        self.write(self.game, 'output/orbisguids.map', guid_map(['gamedata/fonts/tall.fnt']))
        self.assertEqual(self.missing(), [])


if __name__ == '__main__':
    unittest.main()
