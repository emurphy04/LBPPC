"""launcher/whats_new.py: the "What's new" card is shown once per version after an update, never on a first install,
with the short lines shipped in launcher/assets/whats_new.json.
usage: python tests/test_whats_new.py   (from anywhere)"""
import json
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / 'scripts'), str(ROOT / 'launcher')]
import whats_new as W  # noqa: E402


class WhatsNewTest(unittest.TestCase):
    def test_when(self):
        self.assertEqual(W.decide('', '0.2.1', had_settings=False), 'record')  # first install: never shown
        self.assertEqual(W.decide('', '0.2.1', had_settings=True), 'show')  # settings of 0.2.0 or older: an update
        self.assertEqual(W.decide('0.2.0', '0.2.1', had_settings=True), 'show')
        self.assertEqual(W.decide('0.2.1', '0.2.1', had_settings=True), 'nothing')  # once per version
        self.assertEqual(W.decide('0.2.1-beta2', '0.2.1', had_settings=True), 'show')  # beta to its release
        self.assertEqual(W.decide('0.2.1', '0.2.1-beta3', had_settings=True), 'record')  # an older build put back
        self.assertEqual(W.decide('0.3.0', '0.2.1', had_settings=True), 'record')

    def test_lines(self):
        notes = {'0.2.1': [f'line {i}' for i in range(9)] + [' ', ''], '0.2.2': 'not a list'}
        self.assertEqual(W.lines(notes, '0.2.1'), [f'line {i}' for i in range(W.MAX_LINES)])
        self.assertEqual(W.lines(notes, '0.2.1-beta1'), W.lines(notes, '0.2.1'))  # a test build: its release's
        self.assertEqual(W.lines(notes, '0.2.2'), [])
        self.assertEqual(W.lines(notes, '9.9.9'), [])
        with tempfile.TemporaryDirectory() as folder:
            self.assertEqual(W.load(Path(folder) / 'none.json'), {})
            (Path(folder) / 'bad.json').write_text('[1, 2', encoding='utf-8')
            self.assertEqual(W.load(Path(folder) / 'bad.json'), {})

    def test_shipped_notes(self):
        notes = W.load()
        self.assertEqual(W.NOTES, ROOT / 'launcher' / 'assets' / 'whats_new.json')  # shipped with assets/
        self.assertEqual(json.loads(W.NOTES.read_text(encoding='utf-8')), notes)
        lines = W.lines(notes, '0.2.1')
        self.assertTrue(1 <= len(lines) <= W.MAX_LINES)
        self.assertEqual(len(lines), len(notes['0.2.1']))  # none cut off
        for line in lines:
            self.assertLessEqual(len(line), 80, line)
            self.assertFalse(line.endswith('.'), line)

    def test_kept_folder(self):
        with tempfile.TemporaryDirectory() as folder:
            data = Path(folder) / 'LBPPC'
            kept = data / 'user' / 'kept-after-update' / '2026-12-13 101500'
            self.assertEqual(W.kept_folder(str(kept), data), 'user/kept-after-update/2026-12-13 101500')
            other = Path(folder) / 'elsewhere' / 'user' / 'kept-after-update' / 'x'
            self.assertEqual(W.kept_folder(str(other), data), 'user/kept-after-update/x')  # no full path
        self.assertEqual(W.kept_folder(None, ROOT), '')


if __name__ == '__main__':
    unittest.main()
