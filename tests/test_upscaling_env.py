# SPDX-License-Identifier: GPL-3.0-or-later
"""scripts/upscaling_env.py (0.2.0, M-R13): lbppc.ini upscaling / upscaling_quality -> the session's environment, the
same tables as gpu/shim/lbppc_upscaling.h, render sizes, jitter cycle, upscalers.ini. Synthetic data only."""
import re
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'scripts'))
import upscaling_env as up  # noqa: E402

HEADER = (ROOT / 'gpu' / 'shim' / 'lbppc_upscaling.h').read_text(encoding='utf-8')


def header_strings(name):
    body = re.search(name + r'\{([^}]*)\}', HEADER).group(1)
    return tuple(re.findall(r'"([^"]*)"', body))


class TablesTest(unittest.TestCase):
    def test_same_keys_names_and_scales_as_the_header(self):
        self.assertEqual(header_strings('ChoiceKeys'), up.CHOICES)
        self.assertEqual(header_strings('ChoiceNames'), tuple(up.NAMES[c] for c in up.CHOICES))
        self.assertEqual(header_strings('QualityKeys'), up.QUALITIES)
        self.assertEqual(header_strings('QualityNames'), tuple(up.QUALITY_NAMES[q] for q in up.QUALITIES))
        scales = re.search(r'QualityScales\{([^}]*)\}', HEADER).group(1)
        values = [float(v.strip().rstrip('f')) for v in scales.split(',')]
        self.assertEqual(values, [round(up.SCALES[q], 6) for q in up.QUALITIES])

    def test_render_sizes_as_the_cpp_test(self):
        # tests/test_lbp_upscaling.cpp's table: both sides round alike.
        cases = {((3840, 2160), 'native'): (3840, 2160), ((3840, 2160), 'quality'): (2560, 1440),
                 ((3840, 2160), 'balanced'): (2258, 1270), ((3840, 2160), 'performance'): (1920, 1080),
                 ((2560, 1440), 'quality'): (1706, 960), ((1920, 1080), 'quality'): (1280, 720),
                 ((1920, 1080), 'performance'): (960, 540), ((1280, 720), 'performance'): (640, 360),
                 ((1024, 576), 'performance'): (640, 360), ((3440, 1440), 'balanced'): (2024, 848)}
        for (output, quality), want in cases.items():
            self.assertEqual(up.render_size(output, quality), want, (output, quality))

    def test_jitter_cycle(self):
        self.assertEqual(up.jitter_phases(1920, 1920), 8)
        self.assertEqual(up.jitter_phases(1280, 1920), 18)
        self.assertEqual(up.jitter_phases(960, 1920), 32)
        self.assertEqual(up.jitter_phases(100, 3840), 256)
        self.assertEqual(up.jitter_phases(0, 1920), 8)


class SessionTest(unittest.TestCase):
    def folder(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        return Path(folder.name)

    def ini(self, text):
        path = self.folder() / 'lbppc.ini'
        path.write_text(text, encoding='utf-8')
        return path

    def test_no_line_and_no_default_changes_nothing(self):
        # No upscaling line on a PC whose default is Off (no RTX, no FSR 4): as before 0.2.0.
        env = {'LBPPC_RENDER_RES': '2560x1440', 'BB_FSR1': '1'}
        self.assertEqual(up.session(env, self.ini('upscaler=fsr3\nframe_gen=dlss\n'), adapters=[]), '')
        self.assertEqual(env, {'LBPPC_RENDER_RES': '2560x1440', 'BB_FSR1': '1'})
        self.assertEqual(up.session(env, Path('missing-dir/lbppc.ini'), adapters=['AMD Radeon RX 6800']), '')

    def test_default_quality_is_quality(self):
        self.assertEqual(up.DEFAULT_QUALITY, 'quality')
        self.assertIn('inline constexpr int DefaultQuality = Quality;', HEADER)

    def test_default_choice_before_the_first_start(self):
        # A new install (no upscalers.ini yet): Windows' adapter names. DLSS on an NVIDIA RTX with the DLSS files.
        data, game = self.folder(), self.folder()
        rtx = ['Intel(R) UHD Graphics 770', 'NVIDIA GeForce RTX 4070 Laptop GPU']
        self.assertEqual(up.default_choice(data, None, rtx), 'dlss')
        self.assertEqual(up.default_choice(data, game, rtx), 'off')  # the DLSS files are not beside the game
        (game / 'nvngx_dlss.dll').write_bytes(b'')
        self.assertEqual(up.default_choice(data, game, rtx), 'off')  # the runtime alone is not enough
        (game / 'lbppc_dlss.dll').write_bytes(b'')
        self.assertEqual(up.default_choice(data, game, rtx), 'dlss')
        for others in (['NVIDIA GeForce GTX 1660 SUPER'], ['AMD Radeon RX 9070 XT'], ['AMD Radeon RX 7900 XTX'],
                       ['Intel(R) Arc(TM) A770 Graphics'], []):
            # FSR 4 waits for the game's own check (upscalers.ini): never asked before it.
            self.assertEqual(up.default_choice(data, game, others), 'off', others)
        self.assertTrue(up.nvidia_rtx('NVIDIA RTX A4000') and up.nvidia_rtx('Quadro RTX 5000'))
        self.assertFalse(up.nvidia_rtx('NVIDIA GeForce GTX 1080') or up.nvidia_rtx('AMD Radeon RX 7600'))

    def test_default_choice_after_the_game_checked_the_gpu(self):
        data = self.folder()
        ini = data / up.AVAILABILITY_FILE

        def found(text):
            ini.write_text('# written by the game\n' + text, encoding='utf-8')
            return up.default_choice(data, None, [])
        rtx = 'fsr3=ok\nfsr4=needs an AMD Radeon RX 9000 GPU\ndlss=ok\ngpu_vendor=0x10de\ngpu=NVIDIA GeForce RTX 4090\n'
        self.assertEqual(found(rtx), 'dlss')
        self.assertEqual(found(rtx.replace('dlss=ok', 'dlss=the DLSS files are not installed')), 'off')
        rx9000 = 'fsr3=ok\nfsr4=ok\ndlss=needs an NVIDIA RTX GPU\ngpu_vendor=0x1002\ngpu=AMD Radeon RX 9070 XT\n'
        self.assertEqual(found(rx9000), 'fsr4')
        # The tester's case: FSR 4 not offered (no route works): Off, not FSR 3.1.
        self.assertEqual(found(rx9000.replace('fsr4=ok', 'fsr4=needs an AMD Radeon RX 9000 GPU')), 'off')
        # FSR 4 ok on another vendor (a developer's INT8 model files): not the default.
        self.assertEqual(found('fsr3=ok\nfsr4=ok\ndlss=needs an NVIDIA RTX GPU\ngpu_vendor=0x10de\ngpu=GTX\n'), 'off')
        # An upscalers.ini from before 0.2.0-beta2 (no gpu lines): the adapters' names say AMD.
        ini.write_text('fsr3=ok\nfsr4=ok\ndlss=needs an NVIDIA RTX GPU\n', encoding='utf-8')
        self.assertEqual(up.default_choice(data, None, ['AMD Radeon RX 9060 XT']), 'fsr4')
        self.assertEqual(up.default_choice(data, None, ['Intel(R) Arc(TM) B580']), 'off')
        self.assertEqual(up.game_gpu(data), None)
        found(rx9000)
        self.assertEqual(up.game_gpu(data), (0x1002, 'AMD Radeon RX 9070 XT'))
        self.assertEqual(up.availability(data), {'fsr3': None, 'fsr4': None, 'dlss': 'needs an NVIDIA RTX GPU'})

    def test_default_session_quality_at_1080p(self):
        # 0.2.0-beta2 (Ethan): a new install on an RTX PC starts with DLSS at Quality: scene 1280x720, output 1920x1080.
        env = {'LBPPC_RENDER_RES': '1920x1080', 'BB_FSR1': '0'}
        line = up.session(env, self.ini('frame_rate_limit=60\n'), adapters=['NVIDIA GeForce RTX 3060'])
        self.assertEqual(line, 'Upscaler: DLSS Quality (default for this PC): scene 1280x720, output 1920x1080')
        self.assertEqual((env['LBPPC_UPSCALING'], env['LBPPC_UPSCALE_PROFILE'], env['BB_UPSCALE_PRESET']),
                         ('dlss', 'lbp3', '1'))
        self.assertEqual((env['LBPPC_RENDER_RES'], env['LBPPC_OUTPUT_RES']), ('1280x720', '1920x1080'))
        # A saved quality without a choice (the in-game menu changed only the quality): kept with the default.
        env = {'LBPPC_RENDER_RES': '1920x1080'}
        up.session(env, self.ini('upscaling_quality=native\n'), adapters=['NVIDIA GeForce RTX 3060'])
        self.assertEqual(env['LBPPC_RENDER_RES'], '1920x1080')
        self.assertNotIn('LBPPC_OUTPUT_RES', env)
        # A choice made (the line) always wins over the default, Off included.
        env = {'LBPPC_RENDER_RES': '1920x1080'}
        self.assertEqual(up.session(env, self.ini('upscaling=off\n'), adapters=['NVIDIA GeForce RTX 3060']),
                         'Upscaler: Off')
        self.assertNotIn('LBPPC_UPSCALING', env)

    def test_fsr1_and_off(self):
        env = {'LBPPC_RENDER_RES': '1280x720', 'BB_FSR1': '0'}
        self.assertEqual(up.session(env, self.ini('upscaling=fsr1\n')), 'Upscaler: FSR 1')
        self.assertEqual(env, {'LBPPC_RENDER_RES': '1280x720', 'BB_FSR1': '1'})
        self.assertEqual(up.session(env, self.ini('upscaling=off\n')), 'Upscaler: Off')
        self.assertEqual(env['BB_FSR1'], '0')
        self.assertNotIn('LBPPC_UPSCALING', env)

    def test_temporal_quality(self):
        env = {'LBPPC_RENDER_RES': '3840x2160'}
        line = up.session(env, self.ini('upscaling=dlss\nupscaling_quality=quality\n'))
        self.assertEqual(line, 'Upscaler: DLSS Quality: scene 2560x1440, output 3840x2160')
        self.assertEqual(env['LBPPC_RENDER_RES'], '2560x1440')
        self.assertEqual(env['LBPPC_OUTPUT_RES'], '3840x2160')
        self.assertEqual(env['LBPPC_UPSCALING'], 'dlss')
        self.assertEqual(env['LBPPC_UPSCALE_PROFILE'], 'lbp3')
        self.assertEqual(env['BB_UPSCALE_PRESET'], '1')
        self.assertEqual(env['BB_FSR1'], '0')

    def test_native_aa_has_no_output_size(self):
        env = {'LBPPC_RENDER_RES': '1920x1080'}
        up.session(env, self.ini('upscaling=fsr3\nupscaling_quality=native\n'))
        self.assertEqual(env['LBPPC_RENDER_RES'], '1920x1080')
        self.assertNotIn('LBPPC_OUTPUT_RES', env)
        self.assertEqual(env['BB_UPSCALE_PRESET'], '0')

    def test_default_quality_and_default_resolution(self):
        env = {}
        up.session(env, self.ini('upscaling=fsr4\nupscaling_quality=nonsense\n'))
        # 0.2.0-beta2: Quality when the quality is missing or unknown, at the default 1920x1080.
        self.assertEqual((env['LBPPC_RENDER_RES'], env['LBPPC_OUTPUT_RES']), ('1280x720', '1920x1080'))

    def test_restart_starts_from_the_base(self):
        # A restart from the menu: the base (before any session) again, then the file's new choice.
        base = {'LBPPC_RENDER_RES': '2560x1440'}
        env = dict(base)
        up.session(env, self.ini('upscaling=fsr3\nupscaling_quality=performance\n'), base=base)
        self.assertEqual(env['LBPPC_RENDER_RES'], '1280x720')
        up.session(env, self.ini('upscaling=off\n'), base=base)
        self.assertEqual(env['LBPPC_RENDER_RES'], '2560x1440')
        for name in ('LBPPC_OUTPUT_RES', 'LBPPC_UPSCALING', 'LBPPC_UPSCALE_PROFILE', 'BB_UPSCALE_PRESET'):
            self.assertNotIn(name, env)

    def test_tester_switch_wins(self):
        base = {'LBPPC_RENDER_RES': '1920x1080', 'LBPPC_UPSCALING': 'fsr3', 'LBPPC_UPSCALE_QUALITY': 'balanced'}
        env = dict(base)
        up.session(env, self.ini('upscaling=dlss\n'), base=base)
        self.assertEqual(env['LBPPC_UPSCALING'], 'fsr3')
        self.assertEqual(env['LBPPC_RENDER_RES'], '1130x636')

    def test_availability_file(self):
        folder = self.folder()
        self.assertEqual(up.availability(folder), {})
        (folder / up.AVAILABILITY_FILE).write_text(
            '# written by the game\nfsr3=ok\nfsr4=needs an AMD Radeon RX 9000 GPU\ndlss=needs an NVIDIA RTX GPU\n',
            encoding='utf-8')
        self.assertEqual(up.availability(folder), {'fsr3': None, 'fsr4': 'needs an AMD Radeon RX 9000 GPU',
                                                   'dlss': 'needs an NVIDIA RTX GPU'})


if __name__ == '__main__':
    unittest.main()
