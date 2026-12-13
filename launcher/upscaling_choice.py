# SPDX-License-Identifier: GPL-3.0-or-later
"""The Game page's Upscaler cell (0.2.0, M-R13): one Upscaler list (Off, FSR 1, FSR 3.1, FSR 4, DLSS) and, beside it
only when it means something, Quality (the temporal ones) or Sharpening (FSR 1). No Tk here (tests/test_upscaling_choice.py).

lbppc.ini `upscaling` / `upscaling_quality` hold the choice (scripts/upscaling_env.py applies it; the in-game menu
changes the same lines). launcher.json keeps 'upscaling' and 'sharpening' as before (FSR 1's sharpening is the
launcher's own: BB_RCAS). What this PC can run comes from upscalers.ini, which the game writes at each start, and from
the DLSS files beside the game; unavailable entries say why in their name and the hint.
"""

import upscaling_env as UE

try:  # the launcher's language (launcher/i18n.py): marked here, translated where shown
    from i18n import N_
except ImportError:
    def N_(text):
        return text

CHOICES = [(N_('Off'), 'off'), (N_('FSR 1 (sharpens a lower resolution)'), 'fsr1'), (N_('FSR 3.1 (any GPU)'), 'fsr3'),
           (N_('FSR 4 (AMD Radeon RX 9000)'), 'fsr4'), (N_('DLSS (NVIDIA RTX)'), 'dlss')]
# Short names when an entry cannot run here (the reason is in the hint when it is chosen anyway).
UNAVAILABLE = {'fsr3': N_('FSR 3.1 (not on this GPU)'), 'fsr4': N_('FSR 4 (not on this GPU)'),
               'dlss': N_('DLSS (not on this GPU)')}
DLSS_NOT_INSTALLED = N_('DLSS (not installed)')
# #127: an RX 9000 whose AMD driver lacks FSR 4 (the reason says to update the driver).
FSR4_OLD_DRIVER = N_('FSR 4 (update the AMD driver)')
# FSR 4's reasons, as the game writes them in upscalers.ini and its menu shows them (lbppc_upscaling.h Fsr4Reason):
# the GPU requirement, or on an RX 9000 the driver.
FSR4_NEEDS = 'needs an AMD Radeon RX 9000 GPU'
FSR4_NEEDS_DRIVER = "your AMD driver doesn't offer FSR 4: update the AMD driver"
QUALITIES = [(N_('Native AA'), 'native'), (N_('Quality'), 'quality'), (N_('Balanced'), 'balanced'),
             (N_('Performance'), 'performance')]
DEFAULT_QUALITY = UE.DEFAULT_QUALITY


def availability(data_dir, dlss_installed):
    """choice -> None (runs here, or not known yet) or the one-line reason it can't (upscalers.ini from the game's
    last start; the DLSS files checked here, as the frame generation hint does)."""
    found = {key: reason for key, reason in UE.availability(data_dir).items()}
    if 'model files' in (found.get('fsr4') or ''):  # an upscalers.ini from a build before 0.2.0-beta1's last fix
        found['fsr4'] = FSR4_NEEDS
    if not dlss_installed:
        found['dlss'] = N_('the DLSS files are not installed')
    return found


def choice_names(available):
    """The Upscaler list: (name, value), with the unavailable ones named so."""
    names = []
    for name, value in CHOICES:
        if available.get(value):
            name = DLSS_NOT_INSTALLED if value == 'dlss' and 'not installed' in available[value] else \
                FSR4_OLD_DRIVER if value == 'fsr4' and available[value] == FSR4_NEEDS_DRIVER else \
                UNAVAILABLE.get(value, name)
        names.append((name, value))
    return names


def detail(choice):
    """The second list beside the Upscaler: 'quality', 'sharpening' or None (Off)."""
    if choice in UE.TEMPORAL:
        return 'quality'
    return 'sharpening' if choice == 'fsr1' else None


def from_ini(values, settings, default=None):
    """lbppc.ini's lines into the launcher's settings (the file wins). No line: `default` (0.2.0-beta2: the default
    for this PC, upscaling_env.default_choice, as run.py starts the game with it), or launcher.json's FSR 1 / Off
    when no default is given or it is Off (an FSR 1 choice from before 0.2.0 lived only there)."""
    choice, quality = UE.choice_of(values)
    if choice is not None:
        settings['upscaling'] = choice
    elif default and default != 'off':
        settings['upscaling'] = default
    elif default == 'off' and settings.get('upscaling') != 'fsr1':
        settings['upscaling'] = 'off'
    # The quality the game will use (0.2.0-beta2): lbppc.ini's line, else the default (Quality), as run.py reads it
    # (upscaling_env.choice_of). launcher.json's own copy is never what the game runs: every launcher before saved
    # 'quality' there whether chosen or not, and a quality chosen in the launcher or the menu is always written into
    # lbppc.ini with it. So no migration marker: the file decides, every time.
    settings['upscaling_quality'] = quality
    return settings


def hint(choice, quality, resolution, available):
    """(text, fields, warn) for the cell's hint line (shown as t(text, **fields)): what the choice does at this
    Resolution, or why it can't run here."""
    reason = available.get(choice)
    if reason and choice in UE.TEMPORAL:
        fallback = 'FSR 3.1' if choice != 'fsr3' and not available.get('fsr3') else N_('Off')
        return N_('Not here ({reason}): {fallback} is used.'), {'reason': reason, 'fallback': fallback}, True
    if choice == 'off':
        return N_('Drawn at the Resolution, stretched to the window.'), {}, False
    if choice == 'fsr1':
        return N_('Sharper when the resolution is below your screen\'s.'), {}, False
    output = UE.parse_size(resolution) or (1920, 1080)
    if quality == 'native':
        return N_('Drawn at {w} x {h}, edges smoothed.'), {'w': output[0], 'h': output[1]}, False
    render = UE.render_size(output, quality)
    return N_('Scene {rw} x {rh}, shown at {w} x {h}.'), {'rw': render[0], 'rh': render[1], 'w': output[0],
                                                         'h': output[1]}, False
