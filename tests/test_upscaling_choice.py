# SPDX-License-Identifier: GPL-3.0-or-later
"""launcher/upscaling_choice.py (0.2.0, M-R13): the Game page's Upscaler cell without Tk: the list and its unavailable
entries, the second list beside it, lbppc.ini into the settings, the hint. Synthetic data only."""
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'scripts'))
sys.path.insert(0, str(ROOT / 'launcher'))
import upscaling_choice as UC  # noqa: E402


class UpscalingChoiceTest(unittest.TestCase):
    def folder(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        return Path(folder.name)

    def test_one_list_with_every_choice(self):
        self.assertEqual([value for _name, value in UC.CHOICES], ['off', 'fsr1', 'fsr3', 'fsr4', 'dlss'])
        self.assertEqual(UC.choice_names({}), UC.CHOICES)

    def test_unavailable_entries_are_named_so(self):
        data = self.folder()
        (data / 'upscalers.ini').write_text('fsr3=ok\nfsr4=needs an AMD Radeon RX 9000 GPU\ndlss=ok\n',
                                            encoding='utf-8')
        available = UC.availability(data, dlss_installed=False)
        self.assertEqual(available, {'fsr3': None, 'fsr4': 'needs an AMD Radeon RX 9000 GPU',
                                     'dlss': 'the DLSS files are not installed'})
        names = dict((value, name) for name, value in UC.choice_names(available))
        self.assertEqual(names['fsr4'], 'FSR 4 (not on this GPU)')
        self.assertEqual(names['dlss'], 'DLSS (not installed)')
        self.assertEqual(names['fsr3'], 'FSR 3.1 (any GPU)')
        (data / 'upscalers.ini').write_text('dlss=needs an NVIDIA RTX GPU\n', encoding='utf-8')
        names = dict((value, name) for name, value in UC.choice_names(UC.availability(data, True)))
        self.assertEqual(names['dlss'], 'DLSS (not on this GPU)')

    def test_fsr4_reason_is_the_gpu_requirement(self):
        # 0.2.0: the launcher and the in-game menu give the same reason; an older upscalers.ini's files reason too.
        data = self.folder()
        (data / 'upscalers.ini').write_text('fsr4=the FSR 4 model files are not installed\n', encoding='utf-8')
        self.assertEqual(UC.availability(data, True)['fsr4'], 'needs an AMD Radeon RX 9000 GPU')
        gpu = Path(__file__).resolve().parent.parent / 'gpu'
        source = (gpu / 'shadps4' / 'video_core' / 'renderer_vulkan' / 'vk_temporal_upscaler.cpp').read_text(
            encoding='utf-8')
        self.assertIn('support.fsr4_reason = LbpUpscaling::Fsr4Reason(', source)
        self.assertNotIn('model files are not installed"', source)
        # The launcher's texts are the game's (lbppc_upscaling.h), word for word.
        header = (gpu / 'shim' / 'lbppc_upscaling.h').read_text(encoding='utf-8')
        self.assertIn(f'Fsr4NeedsRx9000 = "{UC.FSR4_NEEDS}";', header)
        self.assertIn(f'Fsr4NeedsDriver = "{UC.FSR4_NEEDS_DRIVER}";', header)

    def test_fsr4_on_an_rx_9000_without_the_driver_says_update_the_driver(self):
        # #127: an RX 9070 XT whose AMD driver lacks FSR 4 was told it needs an RX 9000.
        data = self.folder()
        (data / 'upscalers.ini').write_text(f'fsr3=ok\nfsr4={UC.FSR4_NEEDS_DRIVER}\ndlss=needs an NVIDIA RTX GPU\n'
                                            'gpu_vendor=0x1002\ngpu=AMD Radeon RX 9070 XT\n', encoding='utf-8')
        available = UC.availability(data, dlss_installed=True)
        self.assertEqual(available['fsr4'], UC.FSR4_NEEDS_DRIVER)
        names = dict((value, name) for name, value in UC.choice_names(available))
        self.assertEqual(names['fsr4'], 'FSR 4 (update the AMD driver)')
        text, fields, warn = UC.hint('fsr4', 'quality', '1920x1080', available)
        self.assertEqual(text.format(**fields),
                         "Not here (your AMD driver doesn't offer FSR 4: update the AMD driver): FSR 3.1 is used.")
        self.assertTrue(warn)
        self.assertNotIn('RX 9000', text.format(**fields))

    def test_before_the_first_start_nothing_is_greyed_but_missing_dlss_files(self):
        self.assertEqual(UC.availability(self.folder(), dlss_installed=True), {})

    def test_second_list(self):
        self.assertIsNone(UC.detail('off'))
        self.assertEqual(UC.detail('fsr1'), 'sharpening')
        for choice in ('fsr3', 'fsr4', 'dlss'):
            self.assertEqual(UC.detail(choice), 'quality')
        self.assertEqual([value for _name, value in UC.QUALITIES], ['native', 'quality', 'balanced', 'performance'])

    def test_settings_from_lbppc_ini(self):
        settings = UC.from_ini({}, {'upscaling': 'fsr1'})
        self.assertEqual(settings, {'upscaling': 'fsr1', 'upscaling_quality': 'quality'})  # no line: as before
        # 0.2.0-beta2: no line = the default for this PC (upscaling_env.default_choice), at Quality.
        self.assertEqual(UC.DEFAULT_QUALITY, 'quality')
        self.assertEqual(UC.from_ini({}, {'upscaling': 'off'}, default='dlss')['upscaling'], 'dlss')
        self.assertEqual(UC.from_ini({}, {'upscaling': 'dlss'}, default='off')['upscaling'], 'off')
        self.assertEqual(UC.from_ini({}, {'upscaling': 'fsr1'}, default='off')['upscaling'], 'fsr1')
        self.assertEqual(UC.from_ini({'upscaling': 'off'}, {'upscaling': 'off'}, default='dlss')['upscaling'], 'off')
        settings = UC.from_ini({'upscaling': 'dlss', 'upscaling_quality': 'performance'}, {'upscaling': 'off'})
        self.assertEqual((settings['upscaling'], settings['upscaling_quality']), ('dlss', 'performance'))
        # Unknown lines: launcher.json's choice; the quality the game will use (run.py reads an unknown one as the
        # default), never launcher.json's own.
        settings = UC.from_ini({'upscaling': 'xess', 'upscaling_quality': 'ultra'},
                               {'upscaling': 'fsr1', 'upscaling_quality': 'balanced'})
        self.assertEqual((settings['upscaling'], settings['upscaling_quality']), ('fsr1', 'quality'))

    def test_quality_shown_is_the_one_the_game_uses(self):
        # 0.2.0-beta2 smoke run: launcher.json's own 'upscaling_quality' is never what the game runs (no line in
        # lbppc.ini: the default, Quality since the final beta2 build). A stale Native AA there is not shown either.
        stale = {'upscaling': 'off', 'upscaling_quality': 'native'}
        self.assertEqual(UC.from_ini({}, dict(stale), default='dlss')['upscaling_quality'], 'quality')
        self.assertEqual(UC.from_ini({'upscaling': 'dlss'}, dict(stale))['upscaling_quality'], 'quality')
        # A quality in lbppc.ini (chosen in the launcher or the menu) is shown as it is.
        for quality in ('quality', 'balanced', 'performance', 'native'):
            got = UC.from_ini({'upscaling_quality': quality}, dict(stale), default='dlss')
            self.assertEqual((got['upscaling'], got['upscaling_quality']), ('dlss', quality))
        # Each agrees with what run.py starts the game with.
        for values in ({}, {'upscaling_quality': 'balanced'}, {'upscaling_quality': 'nonsense'}):
            self.assertEqual(UC.from_ini(values, dict(stale))['upscaling_quality'], UC.UE.choice_of(values)[1])

    def test_hints(self):
        text, fields, warn = UC.hint('dlss', 'quality', '3840x2160', {})
        self.assertEqual(text.format(**fields), 'Scene 2560 x 1440, shown at 3840 x 2160.')
        self.assertFalse(warn)
        text, fields, warn = UC.hint('fsr3', 'native', '1920x1080', {})
        self.assertEqual(text.format(**fields), 'Drawn at 1920 x 1080, edges smoothed.')
        text, fields, warn = UC.hint('fsr4', 'quality', '1920x1080', {'fsr4': 'needs an AMD Radeon RX 9000 GPU'})
        self.assertEqual(text.format(**fields), 'Not here (needs an AMD Radeon RX 9000 GPU): FSR 3.1 is used.')
        self.assertTrue(warn)
        text, fields, warn = UC.hint('fsr1', 'quality', '1280x720', {})
        self.assertFalse(warn)
        self.assertEqual(fields, {})


if __name__ == '__main__':
    unittest.main()
