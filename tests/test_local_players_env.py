# SPDX-License-Identifier: GPL-3.0-or-later
"""scripts/local_players_env.py: local co-op without a count to choose (2026-12-01). lbppc.ini's old local_players line
(the launcher's former "Players on this PC" box, #45) is ignored; a tester's LBPPC_LOCAL_PLAYERS fixes the count."""
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'scripts'))
import local_players_env as lp  # noqa: E402


class LocalPlayersEnvTest(unittest.TestCase):
    def ini(self, text):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        path = Path(folder.name) / 'lbppc.ini'
        path.write_text(text, encoding='utf-8')
        return path

    def test_default_joins_with_a_press(self):
        env = {}
        line = lp.session(env, self.ini('frame_rate_limit=60\n'))
        self.assertIn('up to 4 players', line)
        self.assertIn('Options / Start', line)
        self.assertNotIn('ignored', line)
        self.assertNotIn(lp.NAME, env)
        self.assertIn('up to 4', lp.session(env, Path('missing.ini')))
        self.assertNotIn(lp.NAME, env)

    def test_old_ini_line_is_ignored(self):
        # A player who chose 2 on the old launcher box is not stuck on the fixed count.
        for text in ('local_players=2\n', 'local_players=1\n', 'local_players=4\nlocal_players=3\n', 'local_players=x\n'):
            env = {}
            line = lp.session(env, self.ini(text))
            self.assertNotIn(lp.NAME, env, text)
            self.assertIn('ignored', line, text)
        self.assertEqual(lp.read_players(self.ini('local_players=3\nlocal_players=2\n')), '2')
        self.assertIsNone(lp.read_players(self.ini('frame_rate_limit=60\n')))

    def test_local_coop_switch(self):
        # Only the log: the game reads local_coop itself, so the menu can turn it on again in the same session.
        env = {}
        self.assertIn('Local co-op: off', lp.session(env, self.ini('local_coop=0\n')))
        self.assertNotIn(lp.NAME, env)
        for text in ('local_coop=1\n', 'show_fps=1\n', 'local_players=1\n'):
            self.assertIn('up to 4 players', lp.session({}, self.ini(text)))
        base = {lp.NAME: '2'}  # the tester's switch wins
        self.assertIn('fixed', lp.session(dict(base), self.ini('local_coop=0\n'), base=base))

    def test_restart_drops_an_earlier_value(self):
        # A restart from the menu: the session's env may hold a value an older launcher's run.py set; the base has none.
        env = {lp.NAME: '3'}
        lp.session(env, self.ini('local_players=3\n'), base={})
        self.assertNotIn(lp.NAME, env)

    def test_tester_switch_wins(self):
        for value in ('1', '2', '4'):
            base = {lp.NAME: value}
            env = dict(base)
            line = lp.session(env, self.ini('local_players=2\n'), base=base)
            self.assertIn('fixed', line)
            self.assertIn(value, line)
            self.assertEqual(env[lp.NAME], value)


if __name__ == '__main__':
    unittest.main()
