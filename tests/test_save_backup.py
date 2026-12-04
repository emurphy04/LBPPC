# SPDX-License-Identifier: GPL-2.0-or-later
"""scripts/save_backup.py (from LittleBigPlanet 3 PC's tests/test_save_backup.py; LBPPC's save files added)."""
import datetime
import inspect
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'scripts'))
import save_backup  # noqa: E402
import safe_paths  # noqa: E402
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


def link_folder(link, target):
    """A link the game could leave in its folders: a junction on Windows (no rights needed), else a symbolic link."""
    link.parent.mkdir(parents=True, exist_ok=True)
    if sys.platform == 'win32':
        # Backslashes: MSYS2's Python writes D:/a/... paths, and cmd would read /a as a switch.
        win = [str(p).replace('/', '\\') for p in (link, target)]
        subprocess.run(['cmd', '/c', 'mklink', '/J', *win], check=True, capture_output=True)
    else:
        os.symlink(target, link, target_is_directory=True)


class SaveBackupLinkTest(unittest.TestCase):
    """The game writes its saves from inside its sandbox: a link it leaves there is never followed out of it."""

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.user = Path(self.temp.name) / 'user'
        self.private = Path(self.temp.name) / 'documents'  # the player's own files, outside the game's reach
        write(self.private / 'secret.txt', 'secret')
        self.saves = save_files.folder(self.user, save_files.MAIN)
        self.save = self.saves / '1' / 'CUSA00473' / 'LBPxSAVE' / 'bigfart1'
        self.clock = datetime.datetime(2026, 10, 9, 18, 0, 0)

    def tearDown(self):
        self.temp.cleanup()

    def tick(self):
        self.clock += datetime.timedelta(minutes=1)
        return self.clock

    def test_link_in_saves_not_copied(self):
        write(self.save, 'v1')
        link_folder(self.saves / 'documents', self.private)
        made = save_backup.backup(self.saves, now=self.tick())
        self.assertEqual((made / self.save.relative_to(self.saves)).read_text(), 'v1')
        self.assertFalse(os.path.lexists(made / 'documents'))

    def test_link_alone_is_no_save(self):
        self.saves.mkdir(parents=True)
        link_folder(self.saves / 'documents', self.private)
        self.assertIsNone(save_backup.backup(self.saves, now=self.tick()))

    def test_planted_backup_link_not_listed_restored_or_emptied(self):
        write(self.save, 'v')
        link_folder(self.user / 'savedata_backups' / '29991231-235959', self.private)  # sorts newest
        self.assertNotIn('29991231-235959', save_backup.list_backups(self.saves))
        with self.assertRaises(ValueError):
            save_backup.restore(self.saves, '29991231-235959', now=self.tick())
        for _ in range(save_backup.KEEP + 2):
            save_backup.backup(self.saves, now=self.tick())
        self.assertEqual((self.private / 'secret.txt').read_text(), 'secret')

    def test_other_save_files_backups_link_refused(self):
        # saves/<name>/ is the game's to write: a savedata_backups link there could be its own.
        name = save_files.create(self.user, 'Second')
        saves = save_files.folder(self.user, name)
        write(saves / '1' / 'CUSA00473' / 'LBPxSAVE' / 'bigfart1', 'two')
        link_folder(saves.parent / 'savedata_backups', self.private)
        with self.assertRaises(OSError):
            save_backup.backup(saves, now=self.tick())
        self.assertEqual(sorted(p.name for p in self.private.iterdir()), ['secret.txt'])

    def test_other_save_file_linked_savedata_not_read(self):
        name = save_files.create(self.user, 'Second')
        saves = save_files.folder(self.user, name)
        if saves.exists():
            saves.rmdir()
        link_folder(saves, self.private)
        self.assertIsNone(save_backup.backup(saves, now=self.tick()))

    def test_players_own_links_for_main_followed(self):
        # Main's savedata and its backups directly in the user folder: the game can't make those, the player can
        # (saves kept on another drive or in a synced folder).
        elsewhere = Path(self.temp.name) / 'synced'
        write(elsewhere / 'saves' / '1' / 'CUSA00473' / 'LBPxSAVE' / 'bigfart1', 'v1')
        (elsewhere / 'backups').mkdir()
        self.user.mkdir(parents=True, exist_ok=True)
        link_folder(self.saves, elsewhere / 'saves')
        link_folder(self.user / 'savedata_backups', elsewhere / 'backups')
        made = save_backup.backup(self.saves, now=self.tick())
        self.assertEqual(made.name, '20261009-180100')
        self.assertTrue((elsewhere / 'backups' / made.name).is_dir())
        self.save.write_text('v2')
        save_backup.restore(self.saves, made.name, now=self.tick())
        self.assertTrue(save_backup._is_link(self.saves))  # still the player's link
        self.assertEqual((elsewhere / 'saves' / '1' / 'CUSA00473' / 'LBPxSAVE' / 'bigfart1').read_text(), 'v1')

    def test_deep_folders_no_recursion_error(self):
        # A tree deeper than the recursion limit (the game can make one thousands deep): the limit lowered so that a
        # short path, which Windows takes, is deeper than it.
        deep = self.saves
        for _ in range(60):
            deep = deep / 'a'
        os.makedirs(deep)
        write(deep / 'f', 'x')
        write(self.save, 'v')
        limit = sys.getrecursionlimit()
        sys.setrecursionlimit(len(inspect.stack()) + 40)
        try:
            made = save_backup.backup(self.saves, now=self.tick())
            safe_paths.remove(self.saves)
        finally:
            sys.setrecursionlimit(limit)
        self.assertTrue((made / deep.relative_to(self.saves) / 'f').is_file())
        self.assertFalse(self.saves.exists())

    def test_restore_removes_link_not_its_target(self):
        write(self.save, 'v1')
        name = save_backup.backup(self.saves, now=self.tick()).name
        link_folder(self.saves / 'documents', self.private)
        save_backup.restore(self.saves, name, now=self.tick())
        self.assertEqual(self.save.read_text(), 'v1')
        self.assertFalse(os.path.lexists(self.saves / 'documents'))
        self.assertEqual((self.private / 'secret.txt').read_text(), 'secret')

    def test_linked_save_file_not_listed(self):
        link_folder(self.user / 'saves' / 'Documents', self.private)
        self.assertEqual(save_files.names(self.user), [save_files.MAIN])

    def test_lbp3_import_not_through_links(self):
        import lbp3_import
        install = Path(self.temp.name) / 'lbp3'
        write(install / 'user' / 'savedata' / '1' / 'CUSA00473' / 'LBPxSAVE' / 'bigfart1', 'theirs')
        write(install / 'user' / 'trophy' / 'NPWR07221_00.txt', 'unlocks')
        # A link inside the save folder is replaced by their folder, not written through.
        link_folder(self.saves / '1', self.private)
        lbp3_import.import_install(install, Path(self.temp.name), self.user, now=self.tick())
        self.assertEqual(self.save.read_text(), 'theirs')
        self.assertEqual(sorted(p.name for p in self.private.iterdir()), ['secret.txt'])
        # Another save file's folder a link (saves/ is the game's to write): nothing imported.
        other = save_files.folder(self.user, save_files.create(self.user, 'Second'))
        if other.exists():
            other.rmdir()
        link_folder(other, self.private)
        with self.assertRaises(OSError):
            lbp3_import.import_install(install, Path(self.temp.name), self.user, save_dir=other, now=self.tick())
        self.assertEqual(sorted(p.name for p in self.private.iterdir()), ['secret.txt'])


if __name__ == '__main__':
    unittest.main()
