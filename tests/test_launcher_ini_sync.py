# SPDX-License-Identifier: GPL-2.0-or-later
"""The launcher and the in-game menu share lbppc.ini's frame_gen and frame_rate_limit (design C1,
docs/merge/SETTINGS-OVERLAY-DESIGN.md step 1): the launcher's save no longer puts back the values it read at its start;
60 is the default frame rate and a 30 the merge betas wrote by default is dropped once; 0.2.0-beta2's defaults
(frame generation Off, the old default DLSS dropped once; the Upscaler's default for this PC). Synthetic files in a
temporary folder; no launcher window."""
import json
from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / 'scripts'), str(ROOT / 'launcher')]
try:
    import lbppc_launcher as L
except ImportError as error:  # CI's Python without Pillow or Tk
    L, SKIP = None, f'launcher not importable: {error}'
else:
    SKIP = None


class LauncherFiles(unittest.TestCase):
    """launcher.json and lbppc.ini in a temporary folder."""
    NAMES = ('DATA', 'USER', 'SETTINGS', 'INI')

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        folder = Path(self.temp.name)
        self.saved = {name: getattr(L, name) for name in self.NAMES}
        L.DATA, L.USER, L.INI = folder, folder / 'user', folder / 'lbppc.ini'
        L.SETTINGS = L.USER / 'launcher.json'
        L.USER.mkdir()

    def tearDown(self):
        for name, value in self.saved.items():
            setattr(L, name, value)
        L._INI_SYNCED.clear()
        self.temp.cleanup()

    def launcher_json(self, **values):
        L.SETTINGS.write_text(json.dumps({'frame_rate_default': '60', **values}), encoding='utf-8')

    def ini(self):
        return dict(line.split('=', 1) for line in L.INI.read_text(encoding='utf-8').splitlines() if '=' in line)

    def game_sets(self, **values):
        """What the in-game menu's Save does: the lines replaced, the others kept."""
        lines = [line for line in L.INI.read_text(encoding='utf-8').splitlines()
                 if line.split('=', 1)[0] not in values]
        L.INI.write_text('\n'.join(lines + [f'{k}={v}' for k, v in values.items()]) + '\n', encoding='utf-8')


@unittest.skipIf(L is None, SKIP)
class IniSyncTest(LauncherFiles):
    def test_in_game_change_is_kept(self):
        self.launcher_json(frame_gen='off')
        L.INI.write_text('show_fps=1\nframe_gen=off\nframe_rate_limit=30\n', encoding='utf-8')
        settings = L.load_settings()
        self.assertEqual((settings['frame_gen'], settings['frame_rate']), ('off', '30'))
        self.game_sets(frame_gen='fsr3', frame_rate_limit='120')
        L.save_settings(settings)  # finished() -> refresh_game() -> store() before the fix put off / 30 back
        self.assertEqual((self.ini()['frame_gen'], self.ini()['frame_rate_limit']), ('fsr3', '120'))
        self.assertEqual(self.ini()['show_fps'], '1')
        L.read_ini_choices(settings)  # finished() re-reads the file
        self.assertEqual((settings['frame_gen'], settings['frame_rate']), ('fsr3', '120'))
        L.save_settings(settings)
        self.assertEqual((self.ini()['frame_gen'], self.ini()['frame_rate_limit']), ('fsr3', '120'))

    def test_launcher_change_is_written(self):
        self.launcher_json()
        L.INI.write_text('frame_gen=off\nframe_rate_limit=30\n', encoding='utf-8')
        settings = L.load_settings()
        settings.update(frame_gen='dlss', frame_rate='120')
        L.save_settings(settings)
        self.assertEqual((self.ini()['frame_gen'], self.ini()['frame_rate_limit']), ('dlss', '120'))
        settings['frame_rate'] = '30'
        L.save_settings(settings)
        self.assertEqual(self.ini()['frame_rate_limit'], '30')

    def test_latest_wins(self):
        self.launcher_json()
        L.INI.write_text('frame_gen=off\nframe_rate_limit=60\n', encoding='utf-8')
        settings = L.load_settings()
        # The game first, then the launcher: the launcher's.
        self.game_sets(frame_rate_limit='120', frame_gen='fsr3')
        settings['frame_rate'] = '30'
        L.save_settings(settings)
        self.assertEqual((self.ini()['frame_rate_limit'], self.ini()['frame_gen']), ('30', 'fsr3'))
        # The launcher first (while the game runs), then the game: the game's.
        settings['frame_gen'] = 'dlss'
        L.save_settings(settings)
        self.assertEqual(self.ini()['frame_gen'], 'dlss')
        self.game_sets(frame_gen='off', frame_rate_limit='0')
        L.save_settings(settings)
        self.assertEqual((self.ini()['frame_gen'], self.ini()['frame_rate_limit']), ('off', '0'))

    def test_local_coop_is_the_files(self):
        # The Controls page reads and writes lbppc.ini only: launcher.json's saves never touch the line, whoever wrote
        # it last, and the box follows the file after the game closes (IniSwitches.reload).
        self.launcher_json()
        L.INI.write_text('show_fps=1\n', encoding='utf-8')
        settings = L.load_settings()
        switches = L.IniSwitches.__new__(L.IniSwitches)

        class Scene:
            images = {'ini:local_coop:box': [1]}
            coords = staticmethod(lambda _item: (0, 0))
            image = staticmethod(lambda *_args, **_kw: None)
        switches.scene, switches.on, switches.defaults = Scene, {'local_coop': True}, {'local_coop': True}
        switches.reload()
        self.assertTrue(switches.on['local_coop'])  # no line = on
        self.game_sets(local_coop='0')
        L.save_settings(settings)
        self.assertEqual(self.ini()['local_coop'], '0')
        switches.reload()
        self.assertFalse(switches.on['local_coop'])
        L.ini_set('local_coop', '1')
        L.save_settings(settings)
        self.assertEqual(self.ini()['local_coop'], '1')

    def test_custom_limit_kept(self):
        self.launcher_json()
        L.INI.write_text('frame_rate_limit=144\n', encoding='utf-8')
        settings = L.load_settings()
        self.assertEqual(settings['frame_rate'], L.FRAME_RATE_CUSTOM)
        L.save_settings(settings)
        self.assertEqual(self.ini()['frame_rate_limit'], '144')

    def test_default_60_not_written(self):
        settings = L.load_settings()  # a new install: no files
        self.assertEqual(settings['frame_rate'], '60')
        L.save_settings(settings)
        self.assertNotIn('frame_rate_limit', self.ini())
        self.assertIn('frame_gen', self.ini())
        self.assertEqual(json.loads(L.SETTINGS.read_text())['frame_rate_default'], '60')

    def test_written_by_default_30_is_dropped_once(self):
        # 0.1.7-beta1 / 0.2.0-beta1 wrote frame_rate_limit=30 on every save; their launcher.json has no marker.
        L.SETTINGS.write_text(json.dumps({'frame_gen': 'dlss', 'frame_rate': '30'}), encoding='utf-8')
        L.INI.write_text('frame_gen=dlss\nframe_rate_limit=30\nshow_fps=1\n', encoding='utf-8')
        settings = L.load_settings()
        self.assertEqual(settings['frame_rate'], '60')
        self.assertNotIn('frame_rate_limit', self.ini())
        self.assertEqual(self.ini()['show_fps'], '1')
        L.save_settings(settings)
        self.assertNotIn('frame_rate_limit', self.ini())
        # Chosen again after that: 30 stays 30.
        settings['frame_rate'] = '30'
        L.save_settings(settings)
        self.assertEqual(L.load_settings()['frame_rate'], '30')
        self.assertEqual(self.ini()['frame_rate_limit'], '30')

    def test_explicit_30_with_marker_stays(self):
        self.launcher_json()
        L.INI.write_text('frame_rate_limit=30\n', encoding='utf-8')
        self.assertEqual(L.load_settings()['frame_rate'], '30')
        self.assertEqual(self.ini()['frame_rate_limit'], '30')

    def test_other_limits_survive_the_migration(self):
        L.SETTINGS.write_text(json.dumps({'frame_rate': '120'}), encoding='utf-8')
        L.INI.write_text('frame_rate_limit=120\n', encoding='utf-8')
        self.assertEqual(L.load_settings()['frame_rate'], '120')
        self.assertEqual(self.ini()['frame_rate_limit'], '120')


@unittest.skipIf(L is None, SKIP)
class DefaultsTest(LauncherFiles):
    """0.2.0-beta2 (Ethan): frame generation Off (the old default DLSS dropped once), 1920x1080, 60, the Upscaler's
    default for this PC at Quality, the Create mouse on (an old default mouse_create=0 dropped once)."""

    def setUp(self):
        super().setUp()
        self.default_choice = L.UC.UE.default_choice
        self.pc_default = 'dlss'
        L.UC.UE.default_choice = lambda data, game_dir=None, adapters=None: self.pc_default

    def tearDown(self):
        L.UC.UE.default_choice = self.default_choice
        super().tearDown()

    def test_new_install_defaults(self):
        settings = L.load_settings()  # no launcher.json, no lbppc.ini
        self.assertEqual((settings['frame_gen'], settings['resolution'], settings['frame_rate']),
                         ('off', '1920x1080', '60'))
        self.assertEqual((settings['upscaling'], settings['upscaling_quality']), ('dlss', 'quality'))
        self.assertEqual(L.DEFAULTS['frame_gen'], 'off')
        self.assertTrue(dict((k, on) for k, _n, on in L.LO.CONTROLS)['mouse_create'])
        L.save_settings(settings)
        self.assertEqual(self.ini()['frame_gen'], 'off')
        self.assertNotIn('upscaling', self.ini())  # the default stays a default: it follows the PC
        self.assertNotIn('frame_rate_limit', self.ini())
        stored = json.loads(L.SETTINGS.read_text())
        self.assertEqual((stored['frame_gen_default'], stored['frame_rate_default']), ('off', '60'))
        self.pc_default = 'off'  # e.g. the game found no DLSS: Off, as before 0.2.0
        self.assertEqual(L.load_settings()['upscaling'], 'off')

    def test_old_default_dlss_frame_generation_becomes_off_once(self):
        # Every launcher up to 0.2.0-beta1: DLSS frame generation by default, in launcher.json and written into
        # lbppc.ini (the game's Save writes it back too); no frame_gen_default marker.
        L.SETTINGS.write_text(json.dumps({'frame_gen': 'dlss', 'frame_rate_default': '60'}), encoding='utf-8')
        L.INI.write_text('frame_gen=dlss\nframe_gen_multiplier=2\nshow_fps=1\n', encoding='utf-8')
        settings = L.load_settings()
        self.assertEqual(settings['frame_gen'], 'off')
        self.assertNotIn('frame_gen', self.ini())
        self.assertEqual((self.ini()['show_fps'], self.ini()['frame_gen_multiplier']), ('1', '2'))
        L.save_settings(settings)
        self.assertEqual(self.ini()['frame_gen'], 'off')
        self.assertEqual(json.loads(L.SETTINGS.read_text())['frame_gen_default'], 'off')
        # Chosen again after that (launcher or in-game menu): DLSS stays.
        settings['frame_gen'] = 'dlss'
        L.save_settings(settings)
        self.assertEqual(L.load_settings()['frame_gen'], 'dlss')
        self.assertEqual(self.ini()['frame_gen'], 'dlss')
        self.game_sets(frame_gen='dlss')
        self.assertEqual(L.load_settings()['frame_gen'], 'dlss')

    def test_chosen_frame_generation_survives_the_migration(self):
        for chosen in ('fsr3', 'off'):
            L.SETTINGS.write_text(json.dumps({'frame_gen': chosen}), encoding='utf-8')
            L.INI.write_text(f'frame_gen={chosen}\n', encoding='utf-8')
            self.assertEqual(L.load_settings()['frame_gen'], chosen)
            self.assertEqual(self.ini()['frame_gen'], chosen)
        # The in-game menu's FSR 3.1 over the launcher's old default DLSS: the file's choice stays.
        L.SETTINGS.write_text(json.dumps({'frame_gen': 'dlss'}), encoding='utf-8')
        L.INI.write_text('frame_gen=fsr3\n', encoding='utf-8')
        self.assertEqual(L.load_settings()['frame_gen'], 'fsr3')

    def test_beta1_player_sees_what_the_game_runs(self):
        # The 0.2.0-beta2 smoke run's case: a beta 1 launcher.json (DLSS frame generation, quality 'native' left by an
        # earlier build, never chosen) and an lbppc.ini with only frame_gen=dlss. The launcher must show what run.py
        # starts: Quality, scene 1280x720 at 1920x1080.
        L.SETTINGS.write_text(json.dumps({'frame_gen': 'dlss', 'upscaling': 'off', 'upscaling_quality': 'native',
                                          'frame_rate_default': '60'}), encoding='utf-8')
        L.INI.write_text('frame_gen=dlss\n', encoding='utf-8')
        settings = L.load_settings()
        self.assertEqual((settings['frame_gen'], settings['upscaling'], settings['upscaling_quality']),
                         ('off', 'dlss', 'quality'))
        env = {'LBPPC_RENDER_RES': settings['resolution']}
        line = L.UC.UE.session(env, L.INI)
        self.assertEqual(line, 'Upscaler: DLSS Quality (default for this PC): scene 1280x720, output 1920x1080')
        self.assertEqual(env['BB_UPSCALE_PRESET'], str(L.UC.UE.QUALITIES.index(settings['upscaling_quality'])))
        hint, fields, _warn = L.UC.hint(settings['upscaling'], settings['upscaling_quality'], settings['resolution'],
                                        {})
        self.assertEqual(hint.format(**fields), 'Scene 1280 x 720, shown at 1920 x 1080.')
        L.save_settings(settings)
        self.assertNotIn('upscaling_quality', self.ini())  # still the default, still following the PC
        self.assertEqual(L.load_settings()['upscaling_quality'], 'quality')
        # A quality the player chose (in lbppc.ini) stays, shown and used.
        L.INI.write_text('upscaling_quality=native\n', encoding='utf-8')
        settings = L.load_settings()
        self.assertEqual((settings['upscaling'], settings['upscaling_quality']), ('dlss', 'native'))
        env = {'LBPPC_RENDER_RES': '1920x1080'}
        self.assertIn('DLSS Native AA', L.UC.UE.session(env, L.INI))

    def test_old_mouse_off_becomes_on_once(self):
        # Up to 0.2.0-beta1 the mouse was off by default and the game's Save wrote mouse_create=0 every time; no
        # mouse_create_default marker in launcher.json.
        self.launcher_json(frame_gen='off', frame_gen_default='off')
        L.INI.write_text('frame_gen=off\nmouse_create=0\nmouse_create_buttons=1\nshow_fps=1\n', encoding='utf-8')
        L.load_settings()
        self.assertNotIn('mouse_create', self.ini())  # no line = on
        self.assertEqual((self.ini()['show_fps'], self.ini()['mouse_create_buttons']), ('1', '1'))
        # The marker is in launcher.json at once (no save needed), the other keys kept.
        stored = json.loads(L.SETTINGS.read_text())
        self.assertEqual((stored['mouse_create_default'], stored['frame_gen_default']), ('on', 'off'))
        # Turned off again (the Controls page writes only lbppc.ini; the game's Save writes the line too): stays off.
        L.ini_set('mouse_create', '0')
        L.load_settings()
        self.assertEqual(self.ini()['mouse_create'], '0')
        self.game_sets(mouse_create='0')
        settings = L.load_settings()
        L.save_settings(settings)
        self.assertEqual(self.ini()['mouse_create'], '0')
        self.assertEqual(json.loads(L.SETTINGS.read_text())['mouse_create_default'], 'on')

    def test_mouse_migration_keeps_on_and_other_files(self):
        # mouse_create=1 (chosen, or written by a beta2 game) stays; no lbppc.ini: nothing written there.
        self.launcher_json()
        L.INI.write_text('mouse_create=1\n', encoding='utf-8')
        L.load_settings()
        self.assertEqual(self.ini()['mouse_create'], '1')
        L.INI.unlink()
        L.SETTINGS.unlink()
        L.load_settings()
        self.assertFalse(L.INI.exists())
        self.assertEqual(json.loads(L.SETTINGS.read_text()), {'mouse_create_default': 'on'})
        # The password's locked copy and every other launcher.json key survive the marker's write.
        L.SETTINGS.write_text(json.dumps({'password_protected': 'AAAA', 'game': 'D:/LBP3'}), encoding='utf-8')
        L.store_marker('mouse_create_default', 'on')
        self.assertEqual(json.loads(L.SETTINGS.read_text()),
                         {'password_protected': 'AAAA', 'game': 'D:/LBP3', 'mouse_create_default': 'on'})

    def test_fsr1_choice_from_before_0_2_0_is_kept(self):
        # FSR 1 lived only in launcher.json: written into lbppc.ini once, so the PC's default does not replace it.
        L.SETTINGS.write_text(json.dumps({'upscaling': 'fsr1', 'frame_gen_default': 'off'}), encoding='utf-8')
        L.INI.write_text('show_fps=1\n', encoding='utf-8')
        self.assertEqual(L.load_settings()['upscaling'], 'fsr1')
        self.assertEqual(self.ini()['upscaling'], 'fsr1')
        # A choice in the file always wins over the default.
        L.INI.write_text('upscaling=off\n', encoding='utf-8')
        self.assertEqual(L.load_settings()['upscaling'], 'off')


@unittest.skipIf(L is None, SKIP)
class CloseTest(unittest.TestCase):
    """0.2.0-beta2: LBPPC.exe (PyInstaller --windowed) has sys.stdout / sys.stderr None; close() must still reach
    os._exit (before, their flush() raised and Python's shutdown with Tk half gone panicked Tcl: APPCRASH in
    tcl86t.dll, 0x80000003, on every close with the window's X)."""

    def test_close_exits_without_console_streams(self):
        calls = []

        class Fake:
            process = None

            def store(self):
                calls.append('store')

            def destroy(self):
                calls.append('destroy')

        saved = sys.stdout, sys.stderr, L.os._exit
        sys.stdout = sys.stderr = None
        L.os._exit = lambda code: calls.append(('exit', code))
        try:
            L.Launcher.close(Fake())
        finally:
            sys.stdout, sys.stderr, L.os._exit = saved
        self.assertEqual(calls, ['store', 'destroy', ('exit', 0)])


if __name__ == '__main__':
    unittest.main()
