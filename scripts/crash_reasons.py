"""Why the game closed: the likely cause of an unexpected exit, read from the last run's log (out/last_run.log), for
the launcher's "The game closed unexpectedly" card. Each cause has a code (GC-01...; docs/troubleshooting.md, "Game
crash codes"), a short reason and one step for the player. Table-driven: CAUSES, first match wins.

What the log holds when the game ends abnormally (run.py, src/probe.c, gpu/):
- run.py's last line "Game exited with 0x0000000N" (Windows) or "Game exited with SIGSEGV" (Linux), written only when
  the game process itself ended with a code other than 0. A normal quit (Quit Game, the window's close button, the
  in-game menu's Quit) ends the game with 0 (gpu/shim/bbgpu.cpp: std::_Exit(0)) and writes no such line. The menu's
  Apply and restart (75) starts the game again ("Restarting the game (settings menu)"): only the last session counts.
- the game's own reports before it: "Fault: ..." (fatal_exception, exit 3; "(address ffffffffffffffff = a
  non-canonical pointer ...)" under it for tickets #122/#137), "STOP: Vulkan device lost ..." (exit 0x18),
  "STOP: GPU library assertion failed" (exit 0x17; "ErrorOutOfDeviceMemory" in the lines above it when the graphics
  card's memory ran out), "CP watchdog: a wait has lasted N s" (a freeze), "Runtime: cannot commit N MiB more guest
  memory ... page file" (exit 0x15), "STOP: unsupported CPU" (0x18), "STOP: first unsupported PS4 import" (0x14), and
  Windows' own codes: 0xC0000139 (a DLL too old: the graphics driver), 0xC0000005 (access violation).
- run.py's "Game files: ... (FC-06)" near the top: the game file check's outcome (scripts/game_files.py).

Exits that are not the game going wrong are not reported (diagnose() returns None): no "Game exited with" line (a
normal quit, or run.py stopping before the game ran: the launcher says those as before), a quit the player asked for
before the exit (a crash while closing), and exits from outside the game: 0xC000013A (Ctrl+C or the console closed),
0x40010004 (ended by Windows or a debugger), Linux's SIGTERM, SIGKILL, SIGINT and SIGHUP, and 0x00000001 with nothing
in the log to say why (Task Manager's End task ends a program with 1). The launcher's own Stop is told apart by the
launcher.

usage: python scripts/crash_reasons.py [log file]   (default out/last_run.log; prints the diagnosis in English)
"""
import re
import sys
from pathlib import Path

try:  # the launcher's language (launcher/i18n.py); run on its own, English
    from i18n import N_, t
except ImportError:
    def t(text, **fields):
        return text.format(**fields) if fields else text

    def N_(text):
        return text


def english(text, **fields):
    """The English text (support reads it: Copy details)."""
    return text.format(**fields) if fields else text


EXIT_LINE = re.compile(r'^Game exited with (0x[0-9A-Fa-f]{8}|SIG[A-Z0-9]+|signal \d+)\s*$', re.M)
RESTART_LINE = 'Restarting the game (settings menu)'
# The player asked the game to close before it ended: what follows is the game shutting down.
QUIT_LINES = re.compile(r'^(Runtime: Quit Game chosen in the pause menu|.*Window closed by user)', re.M)
# Ended from outside the game (see the top).
OUTSIDE_CODES = {0xC000013A, 0x40010004}
OUTSIDE_SIGNALS = {'SIGTERM', 'SIGKILL', 'SIGINT', 'SIGHUP'}
TASK_MANAGER_CODE = 1

# Graphics drivers' and overlays' DLLs a "Fault: ... at <dll>+0x..." line can name.
DRIVERS = r'(?:nvoglv64|nvgpucomp64|nvwgf2umx|nvlddmkm|amdvlk64|amdxc64|amdxx64|atiumd\w*|atidxx64|igvk64|igc64|' \
          r'igxe\w*|ig\d+icd64|libnvidia-\w+|libvulkan_radeon|libvulkan_intel)'
OVERLAYS = r'(?:RTSSHooks64|GameOverlayRenderer64|DiscordHook64|graphics-hook64|obs-vulkan64|OWClient|ow-graphics-' \
           r'vulkan|MSIAfterburner\w*|NvCamera\w*|ReShade64)'
LINUX_OVERLAYS = r'(?:libMangoHud\w*|libvkbasalt|libobs_vkcapture\w*|gameoverlayrenderer)'
# lbppc-linux: the Linux fault handler (src/probe.c, posix_fault) writes "Guest fault (signal 11) at guest offset ...",
# "Host fault (signal 11) in /usr/lib/<library>+0x... (<symbol>)" or "Fault (signal 11) at RIP ..." and exits with
# 128 + the signal: 0x8B SIGSEGV, 0x87 SIGBUS, 0x84 SIGILL, 0x86 SIGABRT, 0x88 SIGFPE.
LINUX_FAULT = r'(?:Guest |Host )?[Ff]ault \(signal \d+\) '
LINUX_FAULT_CODES = (0x8B, 0x87, 0x84, 0x86, 0x88)

# code, key, where to look ('session': the last session's lines; 'log': the whole log), pattern or None, exit codes
# (any of which also matches), reason, step. First match wins: the specific causes come before the general ones. The
# pattern's last match in the log is the one quoted. CLEARED: a cause whose last match is followed by this line is over
# (a wait the watchdog reported that ended after all).
CAUSES = (
    ('GC-01', 'device_lost', 'session',
     r'^(?:STOP: Vulkan device lost|GPUFAULT: device lost|GPU: device lost)', (),
     N_('The graphics card stopped responding, and its driver reset it.'),
     N_('Update your graphics driver and restart the PC. If it keeps happening, try a lower Resolution.')),
    # Only the fatal forms: "GPU: video memory full: ... freed for a ... scene target" alone is the port making room.
    ('GC-02', 'gpu_memory', 'session',
     r'(?:with error |Result=)ErrorOutOfDeviceMemory|^GPU: video memory full: no (?:memory|room)', (),
     N_('The graphics card ran out of memory.'),
     N_('Close other programs that use the graphics card, or choose a lower Resolution.')),
    ('GC-03', 'pc_memory', 'session',
     r'^(?:Out of memory|Runtime: cannot commit \d+ MiB more guest memory|Runtime: cannot create \d+ MiB of guest '
     r'memory)|ErrorOutOfHostMemory', (0xC0000017, 0xC000012D),
     N_('Your PC ran out of memory.'),
     N_('Close other programs and start the game again. If it keeps happening, let Windows manage the page file '
        'size.')),
    ('GC-04', 'cpu', 'session', r'^STOP: unsupported CPU', (),
     N_("This processor can't run the game."),
     N_('LBPPC needs an Intel Core of the 4th generation (2013) or newer, or an AMD Ryzen.')),
    ('GC-05', 'old_driver', 'session', None, (0xC0000139, 0xC0000135),
     N_('A file the game needs is too old or missing, most often the graphics driver.'),
     N_('Install the latest driver for your graphics card, restart the PC and start LBPPC again.')),
    ('GC-06', 'wrong_version', 'session', r"eboot\.bin isn't LittleBigPlanet 3 version 1\.28", (),
     N_("This copy of the game isn't version 1.28."),
     N_('Open Set up and choose the 1.28 update folder.')),
    ('GC-07', 'game_files', 'log', r'^Game files: .*\((FC-(?:0[2-9]|1[0-6]))\)', (),
     N_("Some of the game's files are missing or damaged ({detail})."),
     N_('Open Set up and click Check files. If files are missing, copy the game again from your own PS4 or disc.')),
    ('GC-08', 'start_memory', 'session', r"stopped at start: no memory for the game's patches", (),
     N_("The game couldn't set itself up in memory as it started."),
     N_('Start it again. If it keeps happening, restart the PC.')),
    ('GC-09', 'driver_crash', 'session', r'^(?:Fault: .* at |Host fault \(signal \d+\) in (?:\S*/)?)(' + DRIVERS + r')\.(?:dll|so)', (),
     N_('The game crashed inside the graphics driver ({detail}).'),
     N_('Update your graphics driver and restart the PC.')),
    ('GC-10', 'overlay', 'session', r'^(?:Fault: .* at (' + OVERLAYS + r')\.dll|Host fault \(signal \d+\) in (?:\S*/)?(' + LINUX_OVERLAYS + r')\.so)', (),
     N_("The game crashed inside another program's overlay ({detail})."),
     N_('Turn off overlays (such as RivaTuner, Discord or recording tools) for LBPPC and start the game again.')),
    ('GC-11', 'freeze', 'session', r'^CP watchdog: a wait has lasted', (),
     N_('The game froze before it closed.'),
     N_('Click Create report and send it to us: it shows where the game was stuck.')),
    ('GC-12', 'gpu_error', 'session', r'^STOP: GPU library assertion failed', (),
     N_("The game's graphics hit an error they couldn't recover from."),
     N_('Update your graphics driver. If it happens again, click Create report and send it to us.')),
    ('GC-13', 'unsupported', 'session', r'^STOP: first unsupported PS4 import', (),
     N_("The game used a PS4 feature LBPPC doesn't support yet."),
     N_('Click Create report and send it to us, with what you were doing.')),
    ('GC-14', 'crash', 'session', r'^(?:Fault: |' + LINUX_FAULT + ')',
     (0xC0000005, 0xC00000FD, 0xC0000374, 0xC0000409, 0xC000001D) + LINUX_FAULT_CODES,
     N_('The game crashed.'),
     N_('Start it again. If it happens again in the same place, click Create report and send it to us.')),
)
CLEARED = {'freeze': re.compile(r'^CP watchdog: the wait reported ended', re.M)}
UNKNOWN = ('GC-99', 'unknown', N_("The log doesn't show a known cause."),
           N_('Click Create report and send it to us so we can look at it.'))
# Lines worth quoting in Copy details when no cause matched.
NOTABLE = re.compile(r'^(?:Fault: |' + LINUX_FAULT + '|STOP: |ERROR: |GPUFAULT: |LBPPC: stopped)', re.M)


class Diagnosis:
    """Why the game closed: code (GC-..), key, the reason and step (texts to translate, with `detail` filled in), the
    log line that showed it (`evidence`) and how the game exited (`exit_text`: '0x00000003', 'SIGSEGV')."""

    def __init__(self, code, key, reason, step, evidence='', exit_text='', detail=''):
        self.code, self.key, self.reason, self.step = code, key, reason, step
        self.evidence, self.exit_text, self.detail = evidence, exit_text, detail

    def reason_text(self, tr=t):
        return tr(self.reason, detail=self.detail) if '{detail}' in self.reason else tr(self.reason)

    def step_text(self, tr=t):
        return tr(self.step)

    def copy_text(self, versions=''):
        """For a help post, in English: the code, the reason, how the game exited, the line that showed it, and the
        versions (`versions`: "LBPPC 0.2.1; LittleBigPlanet 3 CUSA00473 01.28")."""
        lines = [f'LBPPC: the game closed unexpectedly ({self.code})', self.reason_text(english),
                 f'Game exited with {self.exit_text or "?"}']
        if self.evidence:
            lines.append(f'Log: {self.evidence[:240]}')
        if versions:
            lines.append(versions)
        return '\n'.join(lines)


def exit_code(exit_text):
    """The number of a Windows exit ('0x00000003' -> 3), or None for a signal's name."""
    try:
        return int(exit_text, 16) if exit_text.startswith('0x') else None
    except ValueError:
        return None


def last_session(text):
    """The lines since the last restart from the in-game menu (each restart starts a new game process)."""
    at = text.rfind(RESTART_LINE)
    return text if at < 0 else text[at + len(RESTART_LINE):]


def diagnose(text):
    """A Diagnosis for a log whose game ended abnormally, or None when it didn't (see the top)."""
    exits = EXIT_LINE.findall(text or '')
    if not exits:
        return None
    exit_text = exits[-1]
    number = exit_code(exit_text)
    session = last_session(text)
    if number in OUTSIDE_CODES or exit_text in OUTSIDE_SIGNALS:
        return None
    if QUIT_LINES.search(session):
        return None  # the player was closing the game
    for code, key, scope, pattern, codes, reason, step in CAUSES:
        where = session if scope == 'session' else text
        match = None
        for match in re.finditer(pattern, where, re.M | re.I) if pattern else ():
            pass
        if match and key in CLEARED and CLEARED[key].search(where, match.end()):
            match = None
        if match or (number is not None and number in codes):
            evidence = where[where.rfind('\n', 0, match.start()) + 1:].split('\n', 1)[0].strip() if match else ''
            detail = next((part for part in match.groups() if part), '') if match else ''
            return Diagnosis(code, key, reason, step, evidence, exit_text, detail)
    if number == TASK_MANAGER_CODE and not NOTABLE.search(session):
        return None  # ended with 1 and nothing said: closed from outside (Task Manager's End task)
    notable = NOTABLE.findall(session)
    evidence = ''
    if notable:
        found = list(NOTABLE.finditer(session))[-1]
        evidence = session[found.start():].split('\n', 1)[0].strip()
    code, key, reason, step = UNKNOWN
    return Diagnosis(code, key, reason, step, evidence, exit_text)


def read_log(path, head=256 << 10, tail=4 << 20):
    """The log's start (its header: the game file check) and its end (the last session's reports), as text; '' when it
    can't be read. A long play session's log can be hundreds of MB."""
    try:
        with open(path, 'rb') as log:
            log.seek(0, 2)
            size = log.tell()
            log.seek(0)
            if size <= head + tail:
                data = log.read()
            else:
                start = log.read(head)
                log.seek(size - tail)
                data = start + b'\n' + log.read()
    except OSError:
        return ''
    return data.decode('utf-8', 'replace').replace('\r\n', '\n')


if __name__ == '__main__':
    source = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parent.parent / 'out' / 'last_run.log'
    found = diagnose(read_log(source))
    if found is None:
        print('No unexpected exit in this log (a normal quit, or the game never ran).')
    else:
        print(found.copy_text())
        print(f'Step: {found.step_text(english)}')
