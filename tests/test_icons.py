# SPDX-License-Identifier: GPL-3.0-or-later
"""lbppc.ico (LBPPC.exe, LBPPC-Game.exe, the launcher window): every size Windows asks for, each made for itself by
tools/make_icons.py, 256 px as PNG, the rest 32-bit with alpha (0.2.0-beta1: "the logo on the EXE is blurry")."""
import struct
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import make_icons  # noqa: E402

ICO = ROOT / 'launcher' / 'assets' / 'lbppc.ico'


class IconsTest(unittest.TestCase):
    def entries(self):
        data = ICO.read_bytes()
        reserved, kind, count = struct.unpack_from('<HHH', data)
        self.assertEqual((reserved, kind), (0, 1))
        out = []
        for i in range(count):
            w, h, _, _, _, bpp, size, offset = struct.unpack_from('<BBBBHHII', data, 6 + 16 * i)
            out.append((w or 256, bpp, data[offset:offset + size]))
        return out

    def test_every_size_once(self):
        self.assertEqual([size for size, _, _ in self.entries()], list(make_icons.SIZES))
        self.assertEqual(make_icons.SIZES, (16, 20, 24, 32, 40, 48, 64, 96, 128, 256))

    def test_formats(self):
        for size, bpp, image in self.entries():
            self.assertEqual(bpp, 32, size)
            if size == 256:
                self.assertEqual(image[:8], b'\x89PNG\r\n\x1a\n')
            else:
                header = struct.unpack_from('<IiiHH', image)
                self.assertEqual(header, (40, size, size * 2, 1, 32), size)

    def test_files_are_what_the_tool_makes(self):
        # A changed logo.png or logo_icon needs `python tools/make_icons.py` (and a rebuild of both exes).
        self.assertEqual(ICO.read_bytes(), make_icons.ico_bytes())

    def test_small_frames_are_not_just_shrunk(self):
        # The 16 px frame is smoothed and colour-lifted, so it differs from a plain Lanczos shrink of logo.png.
        from PIL import Image, ImageChops
        import lbppc_theme as theme
        made = theme.logo_icon(16)
        plain = Image.open(theme.ASSETS / 'logo.png').convert('RGBA').resize((16, 16), Image.LANCZOS)
        diff = ImageChops.difference(made.convert('RGB'), plain.convert('RGB'))
        self.assertGreater(max(high for _, high in diff.getextrema()), 20)

    def test_launcher_logo_at_every_scale(self):
        # The launcher's globes are made at the shown size, and scaled text keeps the height it was drawn at.
        import lbppc_theme as theme
        import ui_scale
        kept = ui_scale.U
        try:
            for ui_scale.U in (0.6, 0.75, 0.9, 1.5):
                for logo in (theme.title_globe(52), theme.exact_logo(176, theme.shadowed_logo)):
                    size = round(logo.width * ui_scale.U)
                    make = logo.info['exact'][2]
                    self.assertEqual(ui_scale.image(logo).tobytes(), make(size).tobytes())
                text = theme.text_image('Password', 13, theme.TEXT, 'Medium')
                drawn = text.info['redraw'][2](ui_scale.U * 2)
                self.assertGreaterEqual(ui_scale.image(text).height, round(drawn.height / 2))
        finally:
            ui_scale.U = kept


if __name__ == '__main__':
    unittest.main()
