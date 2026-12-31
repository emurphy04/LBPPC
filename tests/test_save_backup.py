# SPDX-License-Identifier: GPL-2.0-or-later
"""scripts/save_backup.py (from LittleBigPlanet 3 PC's tests/test_save_backup.py; LBPPC's save files added)."""
import datetime
import sys
import tempfile
import threading
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'scripts'))
import save_backup  # noqa: E402
import save_files  # noqa: E402


def write(path, text):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding='utf-8')


class SaveBackupTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.user = Path(self.temp.name)
        self.saves = save_files.folder(self.user, save_files.MAIN)
        self.save = self.saves / '1' / 'CUSA00473' / 'LBPxSAVE' / 'bigfart1'
        self.clock = datetime.datetime(2026, 10, 9, 18, 0, 0)

    def tearDown(self):
        self.temp.cleanup()

    def tick(self):
        self.clock += datetime.timedelta(minutes=1)
        return self.clock

    def test_copies_savedata(self):
        write(self.save, 'v1')
        made = save_backup.backup(self.saves, now=self.tick())
        self.assertEqual(made.name, '20261009-180100')
        self.assertEqual(made.parent, self.user / 'savedata_backups')  # LittleBigPlanet 3 PC's folder
        self.assertEqual((made / self.save.relative_to(self.saves)).read_text(), 'v1')

    def test_other_save_file_backs_up_beside_it(self):
        name = save_files.create(self.user, 'Second')
        saves = save_files.folder(self.user, name)
        write(saves / '1' / 'CUSA00473' / 'LBPxSAVE' / 'bigfart1', 'two')
        made = save_backup.backup(saves, now=self.tick())
        self.assertEqual(made.parent, self.user / 'saves' / 'Second' / 'savedata_backups')
        self.assertEqual(save_backup.list_backups(self.saves), [])

    def test_no_backup_without_saves(self):
        self.assertIsNone(save_backup.backup(self.saves, now=self.tick()))
        self.saves.mkdir(parents=True)
        self.assertIsNone(save_backup.backup(self.saves, now=self.tick()))
        self.assertEqual(save_backup.list_backups(self.saves), [])

    def test_same_second_gets_unique_name(self):
        write(self.save, 'v1')
        first = save_backup.backup(self.saves, now=self.clock)
        second = save_backup.backup(self.saves, now=self.clock)
        self.assertNotEqual(first, second)
        self.assertEqual(len(save_backup.list_backups(self.saves)), 2)

    def test_keeps_newest_ten(self):
        write(self.save, 'v')
        made = [save_backup.backup(self.saves, now=self.tick()) for _ in range(12)]
        kept = save_backup.list_backups(self.saves)
        self.assertEqual(len(kept), save_backup.KEEP)
        self.assertEqual(kept[0], made[-1].name)  # newest first
        self.assertFalse(made[0].exists())
        self.assertFalse(made[1].exists())

    def test_restore_backs_up_current_first(self):
        write(self.save, 'old')
        old = save_backup.backup(self.saves, now=self.tick())
        write(self.save, 'new')
        write(self.save.parent / 'extra', 'x')
        safety = save_backup.restore(self.saves, old.name, now=self.tick())
        self.assertEqual(self.save.read_text(), 'old')
        self.assertFalse((self.save.parent / 'extra').exists())
        self.assertEqual((safety / self.save.relative_to(self.saves)).read_text(), 'new')

    def test_restore_oldest_when_full(self):
        write(self.save, 'oldest')
        oldest = save_backup.backup(self.saves, now=self.tick())
        write(self.save, 'later')
        for _ in range(save_backup.KEEP - 1):
            save_backup.backup(self.saves, now=self.tick())
        save_backup.restore(self.saves, oldest.name, now=self.tick())
        self.assertEqual(self.save.read_text(), 'oldest')
        self.assertEqual(len(save_backup.list_backups(self.saves)), save_backup.KEEP)

    def test_keeps_one_of_each_earlier_day(self):
        write(self.save, 'v')
        days = []
        for _ in range(10):  # two starts a day
            save_backup.backup(self.saves, now=self.clock)
            days.append(save_backup.backup(self.saves, now=self.clock + datetime.timedelta(hours=1)).name)
            self.clock += datetime.timedelta(days=1)
        made = [save_backup.backup(self.saves, now=self.tick()).name for _ in range(30)]  # a day of crashes
        kept = save_backup.list_backups(self.saves)
        self.assertEqual(kept[:save_backup.KEEP], made[::-1][:save_backup.KEEP])
        self.assertEqual(kept[save_backup.KEEP:], days[::-1][:save_backup.KEEP_DAYS])

    def test_backup_cut_short_is_not_listed(self):
        write(self.save, 'v')
        copytree = save_backup.shutil.copytree

        def cut_short(source, target):
            write(Path(target) / 'half', 'x')
            raise OSError('disk full')
        save_backup.shutil.copytree = cut_short
        try:
            with self.assertRaises(OSError):
                save_backup.backup(self.saves, now=self.tick())
        finally:
            save_backup.shutil.copytree = copytree
        self.assertEqual(save_backup.list_backups(self.saves), [])
        made = save_backup.backup(self.saves, now=self.tick())
        self.assertEqual([p.name for p in made.parent.iterdir()], [made.name])

    @unittest.skipUnless(sys.platform == 'win32', 'only Windows refuses to rename a folder with an open file')
    def test_another_program_reads_the_copy(self):
        write(self.save, 'v')
        copytree = save_backup.shutil.copytree

        def scanned(source, target):
            save_backup.shutil.copytree = copytree
            copytree(source, target)
            held = open(Path(target) / self.save.relative_to(self.saves), 'rb')
            threading.Timer(0.5, held.close).start()
        save_backup.shutil.copytree = scanned
        try:
            made = save_backup.backup(self.saves, now=self.tick())
        finally:
            save_backup.shutil.copytree = copytree
        self.assertEqual(save_backup.list_backups(self.saves), [made.name])

    def test_restore_cut_short_keeps_the_saves(self):
        write(self.save, 'mine')
        self.saves.rename(self.saves.with_name('savedata.replaced'))
        made = save_backup.backup(self.saves, now=self.tick())
        self.assertEqual(self.save.read_text(), 'mine')
        self.assertEqual((made / self.save.relative_to(self.saves)).read_text(), 'mine')

    def test_restore_rejects_unknown_or_unsafe_names(self):
        write(self.save, 'v')
        for name in ('missing', '..', '../savedata', ''):
            with self.assertRaises(ValueError):
                save_backup.restore(self.saves, name, now=self.tick())
        self.assertEqual(self.save.read_text(), 'v')

    def test_import_backups_are_separate(self):
        # save_import.py moves replaced saves to user/save_backups/<time>: not listed or pruned here.
        write(self.user / 'save_backups' / '20261001-120000' / 'LBPxSAVE' / 'bigfart1', 'imported')
        write(self.save, 'v')
        for _ in range(save_backup.KEEP + 2):
            save_backup.backup(self.saves, now=self.tick())
        self.assertTrue((self.user / 'save_backups' / '20261001-120000').is_dir())
        self.assertNotIn('20261001-120000', save_backup.list_backups(self.saves))


if __name__ == '__main__':
    unittest.main()
