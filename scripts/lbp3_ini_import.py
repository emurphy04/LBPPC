"""Settings of LittleBigPlanet 3 PC (sethlikepie, Emre_exe; its lbp3.ini) into LBPPC's lbppc.ini, once (merge step G2,
docs/merge/PLAN.md section 4).

Every key of lbp3.ini that lbppc.ini does not have yet is added under its own name (their features read them as they
arrive; the game keeps keys it does not know when it saves, bbport_settings.cpp). A key lbppc.ini already has is never
overwritten. Different names for one thing: their frame_generation is our frame_gen; their overlay's show_fps +
overlay_fps .. overlay_vram are our counter's show_* keys (OVERLAY_ITEMS; the game reads a lbp3.ini the same way,
bbport_settings.cpp TranslateTheirOverlay). Not imported: pad_map / key_map
(their button mapping, which LBPPC keeps in input.ini: converted later, with their Controllers page), and an upscaler or
frame generation value LBPPC does not have (xess, fsr1: LBPPC's default stays). lbp3.ini itself is left in place;
lbppc.ini gets lbp3_ini_imported=1, so it happens once.

usage: python scripts/lbp3_ini_import.py <lbp3.ini> <lbppc.ini>
"""
from pathlib import Path
import sys

DONE_KEY = 'lbp3_ini_imported'
RENAMED = {'frame_generation': 'frame_gen'}
# Their performance overlay (lbp3_settings.cpp): show_fps=1 turns it on, overlay_fps .. overlay_vram choose its items
# (fps, frame time and upscaler when the file has none of them). LBPPC's counter has one show_* key per readout, and
# its show_fps is the FPS readout only, so these are translated, not copied (merge M-R9). Their RAM item is "used /
# total": our RAM row and PC RAM row. Their VRAM item is LBPPC's VRAM row (the driver's own figures, their exact
# numbers, are show_vram_driver: a separate choice, off). overlay_scale / overlay_corner / overlay_opacity /
# overlay_layout have the same names and meanings here (copied as they are); their default layout was one line (0).
OVERLAY_ITEMS = (  # their key, its default with show_fps=1, LBPPC's keys
    ('overlay_fps', '1', ('show_fps',)),
    ('overlay_frametime', '1', ('show_frame_times',)),
    ('overlay_upscaler', '1', ('show_upscaling',)),
    ('overlay_gpu', '0', ('show_gpu',)),
    ('overlay_cpu', '0', ('show_cpu',)),
    ('overlay_ram', '0', ('show_ram', 'show_ram_total')),
    ('overlay_vram', '0', ('show_vram',)),
)
OVERLAY_KEYS = {item[0] for item in OVERLAY_ITEMS} | {'show_fps'}
# pad_map / key_map: the Controllers page and input.ini. online_id: accounts are LBPPC's (PLAN section 4, never their
# fixed-code sign-in). lbp3_60fps / lbp3_60fps_rate: their old 60 fps keys (frame_rate_limit is the one setting).
SKIPPED = {'pad_map', 'key_map', 'online_id', 'lbp3_60fps', 'lbp3_60fps_rate'}
VALUES = {  # LBPPC's names (bbport_settings.cpp UpscalerName / FrameGenName)
    'upscaler': {'off', 'fsr3', 'fsr4', 'fsr411', 'taa', 'dlss', 'fsr412'},
    'frame_gen': {'off', 'fsr3', 'dlss', 'fsr401', 'fsr402'},
}


def read_ini(path):
    """key -> value of an ini file (empty when it does not exist); comments and other lines skipped."""
    try:
        lines = Path(path).read_text(encoding='utf-8', errors='replace').splitlines()
    except OSError:
        return {}
    values = {}
    for line in lines:
        if '=' in line and not line.lstrip().startswith(('#', ';', '[')):
            key, value = line.split('=', 1)
            values.setdefault(key.strip(), value.strip())
    return values


def overlay_keys(theirs):
    """Their overlay settings as LBPPC's counter keys (key -> '0' / '1'); empty when lbp3.ini has none of them."""
    if not any(key in theirs for key in OVERLAY_KEYS):
        return {}
    on = theirs.get('show_fps', '0') not in ('', '0')
    keys = {}
    for key, default, ours in OVERLAY_ITEMS:
        shown = on and theirs.get(key, default) not in ('', '0')
        for name in ours:
            keys[name] = '1' if shown or keys.get(name) == '1' else '0'
    if on and 'overlay_layout' not in theirs:
        keys['overlay_layout'] = '0'  # their default: one line
    return keys


def import_ini(lbp3_ini, lbppc_ini):
    """Adds lbp3.ini's keys lbppc.ini lacks. Returns the keys added (empty when done before or nothing to add)."""
    lbppc_ini = Path(lbppc_ini)
    ours = read_ini(lbppc_ini)
    if ours.get(DONE_KEY) == '1' or not Path(lbp3_ini).is_file():
        return []
    added = []
    theirs = read_ini(lbp3_ini)
    for key, value in overlay_keys(theirs).items():
        if key not in ours:
            ours[key] = value
            added.append(key)
    for key, value in theirs.items():
        key = RENAMED.get(key, key)
        if key in SKIPPED or key in OVERLAY_KEYS or key in ours or key == DONE_KEY or \
                not key.replace('_', '').isalnum():
            continue
        if key in VALUES and value not in VALUES[key]:
            continue
        ours[key] = value
        added.append(key)
    text = lbppc_ini.read_text(encoding='utf-8') if lbppc_ini.is_file() else ''
    if text and not text.endswith('\n'):
        text += '\n'
    text += ''.join(f'{key}={ours[key]}\n' for key in added) + f'{DONE_KEY}=1\n'
    lbppc_ini.write_text(text, encoding='utf-8')
    return added


if __name__ == '__main__':
    if len(sys.argv) != 3:
        sys.exit(__doc__.strip().splitlines()[-1])
    keys = import_ini(sys.argv[1], sys.argv[2])
    print(f'{len(keys)} settings imported from {sys.argv[1]}' + (f': {", ".join(keys)}' if keys else ''))
