"""Builds the logo's icon files from launcher/assets/logo.png (Ethan's Transparent.png from LBPPC-Icons, cropped square
to the globe, its pixels unchanged):

- launcher/assets/lbppc.ico: 16, 20, 24, 32, 40, 48, 64, 96, 128 and 256 px frames, each made for its size by
  lbppc_theme.logo_icon (smoothed and colour-lifted up to 32 px, halving shrinks, light sharpening, crisp edge), stored
  as 32-bit alpha bitmaps up to 128 px and PNG at 256 px. LBPPC.exe (PyInstaller --icon),
  LBPPC-Game.exe (packaging/windows/LBPPC-Game.rc), the launcher window and the desktop shortcut use it.
- launcher/assets/logo-128.rgba: the game window's icon (run.py, LBPPC_ICON), raw 128 x 128 RGBA.
- launcher/assets/logo-256.png: the AppImage's and Linux menu entry's icon.

Up to 32 px the globe fills the frame (every pixel counts), from 40 px it keeps a 4 % margin as before.

usage: python tools/make_icons.py [--check]   (--check: only say whether the files match what this would write)
"""
import io
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'launcher'))
from PIL import Image  # noqa: E402

import lbppc_theme as theme  # noqa: E402

SIZES = (16, 20, 24, 32, 40, 48, 64, 96, 128, 256)


def frame(size):
    margin = 0.0 if size <= 32 else 0.04
    inner = max(1, round(size * (1 - 2 * margin)))
    globe = theme.logo_icon(inner)
    if inner == size:
        return globe
    out = Image.new('RGBA', (size, size), (0, 0, 0, 0))
    out.alpha_composite(globe, ((size - inner) // 2, (size - inner) // 2))
    return out


def bmp_frame(img):
    """One .ico image as a 32-bit DIB: BITMAPINFOHEADER (height doubled for the mask), BGRA rows bottom up, then the
    1-bit AND mask (rows padded to 4 bytes; set where fully transparent, for old readers)."""
    w, h = img.size
    rows = [img.crop((0, y, w, y + 1)).tobytes('raw', 'BGRA') for y in range(h - 1, -1, -1)]
    mask_stride = ((w + 31) // 32) * 4
    alpha = img.getchannel('A')
    mask = bytearray()
    for y in range(h - 1, -1, -1):
        row = bytearray(mask_stride)
        for x in range(w):
            if alpha.getpixel((x, y)) == 0:
                row[x // 8] |= 0x80 >> (x % 8)
        mask += row
    header = struct.pack('<IiiHHIIiiII', 40, w, h * 2, 1, 32, 0, w * h * 4 + len(mask), 0, 0, 0, 0)
    return header + b''.join(rows) + bytes(mask)


def ico_bytes():
    """The .ico by hand: 16-128 px as 32-bit bitmaps with alpha, 256 px as PNG (as Windows' own icons are; Explorer's
    extra-large view and the Start menu take it)."""
    images = []
    for size in SIZES:
        img = frame(size)
        if size >= 256:
            buf = io.BytesIO()
            img.save(buf, format='PNG', optimize=True)
            images.append(buf.getvalue())
        else:
            images.append(bmp_frame(img))
    out = struct.pack('<HHH', 0, 1, len(SIZES))
    offset = 6 + 16 * len(SIZES)
    for size, data in zip(SIZES, images):
        out += struct.pack('<BBBBHHII', size % 256, size % 256, 0, 0, 1, 32, len(data), offset)
        offset += len(data)
    return out + b''.join(images)


def main():
    check = '--check' in sys.argv[1:]
    assets = ROOT / 'launcher' / 'assets'
    png = io.BytesIO()
    frame(256).save(png, format='PNG', optimize=True)
    outputs = {assets / 'lbppc.ico': ico_bytes(), assets / 'logo-128.rgba': frame(128).tobytes(),
               assets / 'logo-256.png': png.getvalue()}
    stale = [path for path, data in outputs.items() if not path.is_file() or path.read_bytes() != data]
    if check:
        print('stale: ' + ', '.join(p.name for p in stale) if stale else 'icons up to date')
        return 1 if stale else 0
    for path, data in outputs.items():
        path.write_bytes(data)
        print(f'{path.relative_to(ROOT)}: {len(data)} bytes')
    print('frames', sorted(Image.open(assets / 'lbppc.ico').ico.sizes()))
    return 0


if __name__ == '__main__':
    sys.exit(main())
