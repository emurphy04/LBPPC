"""The launcher's crash card ("The game closed unexpectedly") and "What's new" card: when the launcher offers them
(Launcher.game_crash, offer_whats_new on stand-in objects, files in a temporary folder), and both cards built and
destroyed on a hidden Tk window without a main loop (a smoke test: nothing is looked at). Skipped where the launcher
can't be imported (no Pillow or Tk) or no window can be made.
usage: python tests/test_launcher_cards.py   (from anywhere)"""
import json
import os
import sys
import tempfile
import time
import types
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / 'scripts'), str(ROOT / 'launcher')]
try:
    import lbppc_launcher as L
except ImportError as error:  # CI's Python without Pillow or Tk
    L, SKIP = None, f'launcher not importable: {error}'
else:
    SKIP = None
import crash_reasons  # noqa: E402

FAULT_LOG = ('System: LBPPC 0.2.1; Windows 11\nGame files: all present (FC-00)\n'
             'Fault: read access to 0000000000000010 at guest offset 0x4c2b2 (thread 1)\nGame exited with 0x00000003\n')


@unittest.skipIf(L is None, SKIP)
class WhenOffered(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.saved = {name: getattr(L, name) for name in ('LOG', 'SETTINGS', 'USER', 'WhatsNewNotice')}
        folder = Path(self.temp.name)
        L.LOG, L.USER = folder / 'last_run.log', folder / 'user'
        L.SETTINGS = L.USER / 'launcher.json'
        L.USER.mkdir()
        self.shown = []
        L.WhatsNewNotice = lambda launcher, lines, kept='': self.shown.append((lines, kept))

    def tearDown(self):
        for name, value in self.saved.items():
            setattr(L, name, value)
        self.temp.cleanup()

    def launcher(self, **values):
        fake = types.SimpleNamespace(direct=False, card=None, process=None, update_kept=None, had_settings=True,
                                     settings={'whats_new_seen': ''}, appended=[], started_at=time.time(),
                                     after=lambda *_args: None)
        fake.append = fake.appended.extend
        fake.__dict__.update(values)
        return fake

    def test_crash_only_from_this_start(self):
        L.LOG.write_text(FAULT_LOG, encoding='utf-8')
        fake = self.launcher()
        self.assertEqual(L.Launcher.game_crash(fake).code, 'GC-14')
        old = time.time() - 3600
        os.utime(L.LOG, (old, old))  # run.py stopped before it wrote a new log: the old one is an earlier run's
        self.assertIsNone(L.Launcher.game_crash(fake))
        L.LOG.write_text(FAULT_LOG.replace('Game exited with 0x00000003\n', ''), encoding='utf-8')
        self.assertIsNone(L.Launcher.game_crash(fake))  # no exit line: a normal quit
        L.LOG.unlink()
        self.assertIsNone(L.Launcher.game_crash(fake))

    def test_whats_new_once_after_an_update(self):
        L.WhatsNewNotice = lambda launcher, lines, kept='': self.shown.append((lines, kept))
        fake = self.launcher(had_settings=False)  # a first install: recorded, not shown
        L.Launcher.offer_whats_new(fake)
        self.assertEqual(self.shown, [])
        self.assertEqual(json.loads(L.SETTINGS.read_text(encoding='utf-8'))['whats_new_seen'], L.VERSION)
        fake = self.launcher(settings={'whats_new_seen': L.VERSION})
        L.Launcher.offer_whats_new(fake)
        self.assertEqual(self.shown, [])  # already seen
        fake = self.launcher(settings={'whats_new_seen': '0.1.0'}, update_kept=str(L.DATA / 'user' / 'kept-after-update' / 'x'))
        L.Launcher.offer_whats_new(fake)
        # Shown when this version has lines or files were kept; remembered either way.
        self.assertEqual(self.shown, [(L.whats_new.lines(L.whats_new.load(), L.VERSION), 'user/kept-after-update/x')])
        self.assertEqual(fake.settings['whats_new_seen'], L.VERSION)
        self.shown.clear()
        L.Launcher.offer_whats_new(self.launcher(settings={'whats_new_seen': '0.1.0'}, direct=True))
        self.assertEqual(self.shown, [])  # --play: not now


@unittest.skipIf(L is None, SKIP)
class CardsBuild(unittest.TestCase):
    """Each card made and destroyed on a hidden window (no main loop)."""

    def setUp(self):
        try:
            self.root = L.tk.Tk()
        except L.tk.TclError as error:
            self.skipTest(f'no window can be made: {error}')
        self.root.withdraw()
        self.root.settings = dict(L.DEFAULTS)
        self.root.card = None
        self.root.process = None
        self.root.friends = types.SimpleNamespace(friends=[])
        self.root.started = []
        self.root.play = lambda safe=False: self.root.started.append(safe)

    def tearDown(self):
        self.root.destroy()

    def close(self, card):
        card.close()
        for _ in range(40):  # the fade-out's frames, without a main loop
            self.root.update()
            time.sleep(0.02)
        self.assertIsNone(self.root.card)

    def test_crash_card(self):
        diagnosis = crash_reasons.diagnose(FAULT_LOG)
        for frame_rate, frame_gen, safe in (('60', 'off', True), ('30', 'dlss', True), ('30', 'off', False)):
            self.root.settings.update(frame_rate=frame_rate, frame_gen=frame_gen)
            card = L.CrashNotice(self.root, diagnosis)
            self.root.update()
            self.assertIs(self.root.card, card)
            self.assertEqual(hasattr(card, 'safe_tab'), safe)
            details = card.details()
            self.assertIn('(GC-14)', details)
            self.assertIn(f'LBPPC {L.VERSION}', details)
            self.close(card)
        card = L.CrashNotice(self.root, diagnosis)
        card.safe_start()
        for _ in range(40):
            self.root.update()
            time.sleep(0.02)
        self.assertEqual(self.root.started, [True])  # the game started once, safe

    def test_whats_new_card(self):
        card = L.WhatsNewNotice(self.root, L.whats_new.lines(L.whats_new.load(), '0.2.1'),
                                'user/kept-after-update/2026-12-13 101500')
        self.root.update()
        self.assertIs(self.root.card, card)
        self.close(card)
        self.close(L.WhatsNewNotice(self.root, ['One line'], ''))


if __name__ == '__main__':
    unittest.main()
