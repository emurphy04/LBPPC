# SPDX-License-Identifier: GPL-2.0-or-later
"""scripts/updater.py apply(): an update keeps every file that isn't LBPPC's (ticket #128)."""
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'scripts'))
import updater  # noqa: E402


def write(path, text='x'):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding='utf-8')


class ApplyTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        base = Path(self.temp.name)
        self.install, self.staging = base / 'LBPPC', base / 'staging'
        # The installed (old) version, with the player's files.
        for path in ('LBPPC.exe', 'run.py', 'scripts/updater.py', 'scripts/gone.py', 'patches/eboot.xml',
                     '_internal/python312.dll', '_internal/old.pyd'):
            write(self.install / path, 'old')
        write(self.install / 'user' / 'savedata' / 'save.bin', 'save')
        write(self.install / 'CUSA00473-UPDATE' / 'eboot.bin', 'update')  # beside the program folders: untouched
        # The player's 1.28 update folder dropped into a program folder.
        write(self.install / 'patches' / 'CUSA00473-patch' / 'eboot.bin', 'update')
        write(self.install / 'patches' / 'CUSA00473-patch' / 'sce_sys' / 'param.sfo', 'sfo')
        # The new version.
        for path in ('LBPPC.exe', 'run.py', 'scripts/updater.py', 'patches/eboot.xml', '_internal/python312.dll'):
            write(self.staging / path, 'new')
        self.log = []

    def tearDown(self):
        self.temp.cleanup()

    def kept_files(self, kept):
        return {p.relative_to(kept).as_posix() for p in kept.rglob('*') if p.is_file()}

    def test_player_files_in_program_folders_are_kept(self):
        kept = updater.apply(self.staging, self.install, self.log.append)
        self.assertEqual((self.install / 'run.py').read_text(), 'new')
        self.assertEqual((self.install / 'patches' / 'eboot.xml').read_text(), 'new')
        self.assertEqual((self.install / 'user' / 'savedata' / 'save.bin').read_text(), 'save')
        self.assertEqual((self.install / 'CUSA00473-UPDATE' / 'eboot.bin').read_text(), 'update')
        self.assertIsNotNone(kept)
        self.assertEqual(kept.parent, self.install / updater.KEPT)
        # No list of the old version's files (installed before this fix): only the frozen Python is taken as its.
        self.assertEqual(self.kept_files(kept), {'patches/CUSA00473-patch/eboot.bin',
                                                 'patches/CUSA00473-patch/sce_sys/param.sfo', 'scripts/gone.py'})
        self.assertEqual((kept / 'patches' / 'CUSA00473-patch' / 'eboot.bin').read_text(), 'update')
        self.assertTrue(any(str(kept) in line for line in self.log))
        # What clean_up deletes at the next start holds nothing of the player's.
        old = self.install / 'out' / 'update' / 'old'
        self.assertEqual([p for p in (old / 'patches').rglob('*') if p.is_file()], [old / 'patches' / 'eboot.xml'])

    def test_the_next_update_knows_its_own_files(self):
        updater.apply(self.staging, self.install, self.log.append)
        listed = updater.installed_before(self.install)
        self.assertIn('scripts/updater.py', listed)
        self.assertIn('_internal/python312.dll', listed)
        # The next version drops a script and a library; the player adds a file to patches/.
        write(self.install / 'patches' / 'my-notes.txt', 'mine')
        (self.staging / 'scripts' / 'updater.py').unlink()
        write(self.staging / 'scripts' / 'other.py', 'new')
        kept = updater.apply(self.staging, self.install, self.log.append)
        self.assertEqual(self.kept_files(kept), {'patches/my-notes.txt'})

    def test_nothing_foreign_nothing_kept(self):
        (self.install / 'scripts' / 'gone.py').unlink()
        updater.remove(self.install / 'patches' / 'CUSA00473-patch')
        self.assertIsNone(updater.apply(self.staging, self.install, self.log.append))
        self.assertFalse((self.install / updater.KEPT).exists())

    def test_failure_puts_everything_back(self):
        write(self.staging / 'zz-broken' / 'a.txt')
        original = updater.shutil.copytree

        def failing(source, target, *args, **kwargs):
            if Path(source).name == 'zz-broken':
                raise OSError('disk full')
            return original(source, target, *args, **kwargs)
        updater.shutil.copytree = failing
        try:
            with self.assertRaises(updater.UpdateError):
                updater.apply(self.staging, self.install, self.log.append)
        finally:
            updater.shutil.copytree = original
        self.assertEqual((self.install / 'run.py').read_text(), 'old')
        self.assertEqual((self.install / 'patches' / 'CUSA00473-patch' / 'eboot.bin').read_text(), 'update')
        self.assertFalse((self.install / updater.KEPT).exists())


if __name__ == '__main__':
    unittest.main()
