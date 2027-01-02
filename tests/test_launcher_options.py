# SPDX-License-Identifier: GPL-3.0-or-later
"""launcher/launcher_options.py (merge M-R11): every lbppc.ini key the in-game menu has a row for has a launcher
control or is on the in-game-only list with a reason; launcher names are the menu's own."""
import re
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'launcher'))
import launcher_options as LO  # noqa: E402

SETTINGS = (ROOT / 'gpu' / 'shim' / 'bbport_settings.cpp').read_text(encoding='utf-8')
# M-R13: the menu's rows take their labels from its row table (bbport_menu_rows.cpp).
OVERLAY = (ROOT / 'gpu' / 'shim' / 'bbport_overlay.cpp').read_text(encoding='utf-8') + \
    (ROOT / 'gpu' / 'shim' / 'bbport_menu_rows.cpp').read_text(encoding='utf-8')
# The menu's keys outside the three tables (Save's own lines) that came with the merge.
OTHER_MERGED = {'local_coop', 'gyro_sensitivity', 'mouse_create_speed', 'menu_tab', 'player1_pad', 'player2_pad', 'player3_pad',
                'player4_pad', 'frame_rate_limit', 'bloom', 'async_shaders', 'dlss_model', 'mute_unfocused',
                'osk_place_x', 'osk_place_y',
                'create_limit'}


def table(name):
    body = re.search(r'constexpr \w+ ' + name + r'\[\] = \{(.*?)\n\};', SETTINGS, re.S)
    return set(re.findall(r'\{"(\w+)"', body.group(1)))


class LauncherOptionsTest(unittest.TestCase):
    def test_every_menu_key_has_a_place(self):
        keys = table('Readouts') | table('Switches') | table('IntKeys') | OTHER_MERGED
        self.assertGreater(len(keys), 30)
        placed = LO.launcher_keys() | set(LO.IN_GAME_ONLY)
        self.assertEqual(sorted(keys - placed), [], 'menu keys with no launcher control and no in-game-only reason')
        self.assertEqual(sorted(set(LO.IN_GAME_ONLY) & LO.launcher_keys()), [])

    def test_names_are_the_menus(self):
        named = LO.COUNTER_MAIN + LO.COUNTER_MORE + LO.RECORDING + LO.REPORTS + LO.GAME_EXTRAS + LO.CONTROLS
        for key, name, _on in named:
            self.assertIn(f'"{name}"', OVERLAY, f'{key}: "{name}" is not a menu name')
        for name in LO.MENU_LOOKS:
            self.assertIn(f'"{name}"', OVERLAY)
        for key, name, _on, _hint in LO.DEBUG:
            self.assertIn(f'"{name}"', OVERLAY)

    def test_menu_looks(self):
        # M-R13: three looks, by menu_style value; a kept look 1 / 2 listed while chosen; look 0 never moved shows LBPPC.
        self.assertEqual(LO.menu_looks({}), (LO.MENU_LOOKS, [4, 3, 0], 0))
        self.assertEqual(LO.menu_looks({'menu_style': '0'})[2], 0)
        self.assertEqual(LO.menu_looks({'menu_style': '0', 'menu_style_seen': '4'})[2], 2)
        self.assertEqual(LO.menu_looks({'menu_style': '3'})[2], 1)
        names, styles, index = LO.menu_looks({'menu_style': '2', 'menu_style_seen': '4'})
        self.assertEqual((names[index], styles[index]), ('Craft', 2))
        self.assertEqual(LO.menu_looks({'menu_style': 'x'})[2], 0)
        self.assertIn('"Dark"', OVERLAY)
        self.assertIn('"Craft"', OVERLAY)

    def test_trophy_popups(self):
        # The menu's row, choices and values (bbport_settings.h TrophyPopupsOff, On, Auto); Automatic without a line.
        self.assertIn('"Trophy pop-ups"', OVERLAY)
        names = ', '.join(f'"{name}"' for name, _value in LO.TROPHY_POPUPS)
        self.assertIn(f'popups[] = {{{names}}}', OVERLAY)
        self.assertEqual([LO.trophy_popups({}), LO.trophy_popups({'trophy_popups': '1'}),
                          LO.trophy_popups({'trophy_popups': '0'}), LO.trophy_popups({'trophy_popups': 'x'})],
                         [0, 1, 2, 0])
        header = (ROOT / 'gpu' / 'shim' / 'bbport_settings.h').read_text(encoding='utf-8')
        self.assertIn('{ TrophyPopupsOff, TrophyPopupsOn, TrophyPopupsAuto,', header)
        self.assertIn('trophy_popups{TrophyPopupsAuto}', header)

    def test_game_page_names_are_the_menus(self):
        # The Game page's Settings lists with a menu row of the same thing (OPTIONS in lbppc_launcher.py; its
        # resolution, low latency, FSR 1 upscaling and language are the launcher's own start settings).
        launcher = (ROOT / 'launcher' / 'lbppc_launcher.py').read_text(encoding='utf-8')
        options = dict(re.findall(r"^\s*(?:OPTIONS = \[)?\('(\w+)', N_\('([^']+)'\)", launcher, re.M))
        menu = (ROOT / 'gpu' / 'shim' / 'lbp3_menu_options.h').read_text(encoding='utf-8')
        self.assertIn('FrameRateName = "Frame rate";', menu)
        self.assertEqual(options['frame_rate'], 'Frame rate')
        for key, name in (('frame_gen', 'Frame generation'), ('display', 'Display mode')):
            self.assertEqual(options[key], name)
            self.assertIn(f'"{name}"', OVERLAY)

    def test_no_player_count_to_choose(self):
        # Local co-op (2026-12-01): players join in the game with Options / Start; the launcher writes no
        # local_players line and shows no "Players on this PC" box, only how to join.
        launcher = (ROOT / 'launcher' / 'lbppc_launcher.py').read_text(encoding='utf-8')
        self.assertNotIn('local_players', LO.launcher_keys())
        self.assertNotIn("t('Players on this PC')", launcher)
        self.assertNotIn('LOCAL_PLAYERS_KEY', launcher)
        self.assertIn('LO.LOCAL_COOP_HINT', launcher)
        self.assertIn('Options / Start', LO.LOCAL_COOP_HINT[True])
        self.assertIn('any controller plays as player 1', LO.LOCAL_COOP_HINT[False])
        self.assertIn(('local_coop', 'Local co-op', True), LO.CONTROLS)  # on / off, on by default
        strings = (ROOT / 'launcher' / 'lang' / 'strings.json').read_text(encoding='utf-8')
        for text in (*LO.LOCAL_COOP_HINT.values(), LO.CONTROLLERS_HINT, 'Local co-op'):
            self.assertIn(f'"{text}"', strings)  # python launcher/i18n.py --extract
        # The game's own Players page says the same.
        self.assertIn('press Options / Start to join', OVERLAY)

    def test_defaults_are_the_games(self):
        header = (ROOT / 'gpu' / 'shim' / 'bbport_settings.h').read_text(encoding='utf-8')
        members = dict(re.findall(r'\{"(\w+)", &Values::(\w+)\}', SETTINGS))
        for key, _name, on in LO.COUNTER_MAIN + LO.COUNTER_MORE + LO.RECORDING + LO.REPORTS + LO.GAME_EXTRAS + \
                LO.CONTROLS + [(k, n, o) for k, n, o, _h in LO.DEBUG]:
            member = members.get(key, key)  # mute_unfocused: Save's own line, the member's name
            default = re.search(r'std::atomic<bool> (?:\w+\{\w+\}, )*' + member + r'\{(\w+)\}', header)
            self.assertIsNotNone(default, key)
            self.assertEqual(default.group(1) == 'true', on, key)


if __name__ == '__main__':
    unittest.main()
