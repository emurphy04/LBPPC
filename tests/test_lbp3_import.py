# SPDX-License-Identifier: GPL-3.0-or-later
"""scripts/lbp3_import.py: import from a LittleBigPlanet 3 PC install (merge I2). Synthetic folders, no game data."""
import datetime
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'scripts'))
import lbp3_import  # noqa: E402


class Lbp3ImportTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.theirs = self.root / 'LittleBigPlanet 3 PC'
        self.data = self.root / 'lbppc'
        self.user = self.data / 'user'
        self.user.mkdir(parents=True)

    def their_install(self, under_data=True):
        base = self.theirs / 'data' if under_data else self.theirs
        save = base / 'user' / 'savedata' / '1' / 'CUSA00473-SAVE'
        save.mkdir(parents=True)
        (save / 'GAMEDATA').write_bytes(b'theirs')
        (base / 'lbp3.ini').write_text('frame_rate_limit=60\nupscaler=fsr3\nonline_id=someone\n', encoding='utf-8')
        trophy = base / 'user' / 'trophy'
        trophy.mkdir(parents=True)
        (trophy / 'NPWR00000_00.txt').write_text('1 1700000000\n', encoding='utf-8')
        return base

    def test_nothing_found(self):
        self.theirs.mkdir()
        self.assertEqual(lbp3_import.find(self.theirs), {'ini': None, 'savedata': None, 'trophy': None})
        self.assertEqual(lbp3_import.import_install(self.theirs, self.data, self.user), [])

    def test_both_layouts_are_found(self):
        for under_data in (True, False):
            with self.subTest(under_data=under_data):
                self.setUp()
                base = self.their_install(under_data)
                found = lbp3_import.find(self.theirs)
                self.assertEqual(found['ini'], base / 'lbp3.ini')
                self.assertEqual(found['savedata'], base / 'user' / 'savedata')

    def test_import_copies_saves_after_a_backup_and_keeps_our_settings(self):
        self.their_install()
        ours = self.user / 'savedata' / '1' / 'CUSA00473-SAVE'
        ours.mkdir(parents=True)
        (ours / 'GAMEDATA').write_bytes(b'ours')
        (self.data / 'lbppc.ini').write_text('upscaler=dlss\n', encoding='utf-8')
        done = lbp3_import.import_install(self.theirs, self.data, self.user,
                                          now=datetime.datetime(2026, 11, 26, 12, 0, 0))
        self.assertTrue(any(line.startswith('backup') for line in done), done)
        self.assertEqual((ours / 'GAMEDATA').read_bytes(), b'theirs')
        backups = list((self.user / 'savedata_backups').iterdir())
        self.assertEqual(len(backups), 1)
        self.assertEqual(next(backups[0].rglob('GAMEDATA')).read_bytes(), b'ours')
        ini = (self.data / 'lbppc.ini').read_text(encoding='utf-8')
        self.assertIn('upscaler=dlss', ini)
        self.assertNotIn('upscaler=fsr3', ini)
        self.assertIn('frame_rate_limit=60', ini)
        self.assertNotIn('online_id', ini)
        self.assertTrue((self.user / 'trophy' / 'NPWR00000_00.txt').is_file())

    def test_our_trophy_unlocks_are_not_replaced(self):
        self.their_install()
        (self.user / 'trophy').mkdir()
        (self.user / 'trophy' / 'NPWR00000_00.txt').write_text('2 1800000000\n', encoding='utf-8')
        lbp3_import.import_install(self.theirs, self.data, self.user)
        self.assertEqual((self.user / 'trophy' / 'NPWR00000_00.txt').read_text(encoding='utf-8'), '2 1800000000\n')


if __name__ == '__main__':
    unittest.main()
