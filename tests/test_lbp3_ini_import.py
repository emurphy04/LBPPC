"""scripts/lbp3_ini_import.py: LittleBigPlanet 3 PC's lbp3.ini into lbppc.ini, once, never overwriting."""
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'scripts'))
import lbp3_ini_import as imp  # noqa: E402


class Lbp3IniImportTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.dir = Path(self.temp.name)
        self.theirs = self.dir / 'lbp3.ini'
        self.ours = self.dir / 'lbppc.ini'

    def tearDown(self):
        self.temp.cleanup()

    def test_adds_missing_keeps_ours_once(self):
        self.theirs.write_text('# lbp3\nupscaler=fsr4\nfps_limit=60\nframe_generation=fsr3\npad_map=cross:circle\n'
                               'overlay_fps=1\n', encoding='utf-8')
        self.ours.write_text('upscaler=dlss\nsharp_ui=1', encoding='utf-8')
        added = imp.import_ini(self.theirs, self.ours)
        counter = ['show_fps', 'show_frame_times', 'show_upscaling', 'show_gpu', 'show_cpu', 'show_ram',
                   'show_ram_total', 'show_vram']
        self.assertEqual(added, counter + ['fps_limit', 'frame_gen'])  # overlay_fps: translated, not copied
        values = imp.read_ini(self.ours)
        self.assertNotIn('overlay_fps', values)
        self.assertEqual({values[k] for k in counter}, {'0'})  # their show_fps missing: their overlay was off
        self.assertEqual(values['upscaler'], 'dlss')  # ours kept
        self.assertEqual(values['frame_gen'], 'fsr3')  # their name renamed
        self.assertNotIn('pad_map', values)  # input.ini, later
        self.assertEqual(values['sharp_ui'], '1')
        self.assertEqual(values[imp.DONE_KEY], '1')
        self.theirs.write_text('vsync=0\n', encoding='utf-8')
        self.assertEqual(imp.import_ini(self.theirs, self.ours), [])  # once
        self.assertNotIn('vsync', imp.read_ini(self.ours))

    def test_overlay_items_become_show_keys(self):
        # merge M-R9 (synthetic lbp3.ini): show_fps turns their overlay on, overlay_* pick its items.
        self.theirs.write_text('show_fps=1\noverlay_fps=0\noverlay_frametime=1\noverlay_upscaler=0\noverlay_gpu=1\n'
                               'overlay_cpu=0\noverlay_ram=1\noverlay_vram=1\noverlay_scale=150\noverlay_corner=2\n'
                               'overlay_opacity=70\noverlay_layout=1\n', encoding='utf-8')
        self.ours.write_text('show_cpu=1\n', encoding='utf-8')  # ours already chosen: kept
        imp.import_ini(self.theirs, self.ours)
        values = imp.read_ini(self.ours)
        expected = {'show_fps': '0', 'show_frame_times': '1', 'show_upscaling': '0', 'show_gpu': '1', 'show_cpu': '1',
                    'show_ram': '1', 'show_ram_total': '1', 'show_vram': '1', 'overlay_scale': '150',
                    'overlay_corner': '2', 'overlay_opacity': '70', 'overlay_layout': '1'}
        self.assertEqual({k: values.get(k) for k in expected}, expected)
        self.assertFalse(any(k.startswith('overlay_') and k[8:] in ('fps', 'frametime', 'upscaler', 'gpu', 'cpu', 'ram',
                                                                    'vram') for k in values))

    def test_overlay_defaults_and_layout(self):
        # Their overlay on with no item keys: fps, frame time and upscaler; their default layout (one line).
        self.theirs.write_text('show_fps=1\n', encoding='utf-8')
        imp.import_ini(self.theirs, self.ours)
        values = imp.read_ini(self.ours)
        self.assertEqual([k for k in ('show_fps', 'show_frame_times', 'show_upscaling', 'show_gpu', 'show_vram')
                          if values.get(k) == '1'], ['show_fps', 'show_frame_times', 'show_upscaling'])
        self.assertEqual(values['overlay_layout'], '0')
        # No overlay keys at all: nothing about the counter is added.
        other = self.dir / 'other.ini'
        self.theirs.write_text('vsync=1\n', encoding='utf-8')
        self.assertEqual(imp.import_ini(self.theirs, other), ['vsync'])

    def test_unknown_values_and_no_files(self):
        self.theirs.write_text('upscaler=xess\nframe_generation=off\n', encoding='utf-8')
        self.assertEqual(imp.import_ini(self.theirs, self.ours), ['frame_gen'])  # lbppc.ini made
        self.assertNotIn('upscaler', imp.read_ini(self.ours))
        self.assertEqual(imp.import_ini(self.dir / 'missing.ini', self.dir / 'other.ini'), [])
        self.assertFalse((self.dir / 'other.ini').exists())


if __name__ == '__main__':
    unittest.main()
