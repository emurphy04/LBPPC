"""scripts/crash_reasons.py: the likely cause of an unexpected exit, from synthetic log snippets shaped like the lines
run.py, src/probe.c and gpu/ print. Normal quits and exits from outside are not reported.
usage: python tests/test_crash_reasons.py   (from anywhere)"""
import json
import re
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / 'scripts'), str(ROOT / 'launcher')]
import crash_reasons as C  # noqa: E402
import i18n  # noqa: E402

HEADER = ('System: LBPPC 0.2.1; Windows 11 (10.0.26200); AMD Ryzen 7 7800X3D, 16 threads; 32 GB RAM\n'
          'Game files: all present (FC-00)\nTest switches: none (defaults)\n'
          'Frame rate: limit 60, extra frames on (mode 23)\n'
          'GPU: NVIDIA GeForce RTX 4090, 24138 MiB VRAM, driver NVIDIA 617.14.0.0 (617.14), Vulkan 1.4.351\n'
          'Frame stats: 60.0 FPS, worst frame 21.0 ms\n')


def log(*lines, header=HEADER):
    return header + ''.join(line + '\n' for line in lines)


FAULT = ('Fault: read access to FFFFFFFFFFFFFFFF at guest offset 0x4c2b2 (thread 1234)\n'
         '  (address ffffffffffffffff = a non-canonical pointer, not -1: see the instruction\'s base register below)\n'
         '  rax=0000000000000000 rbx=0000000000000000')

# (expected code, log) for every cause in the table.
CASES = {
    'GC-01': log('GPUFAULT: device lost: vkQueueSubmit (ErrorDeviceLost); report in gpu_fault_report.txt',
                 'STOP: Vulkan device lost (GPU driver reset or GPU fault) in vkQueueSubmit', 'Game exited with 0x00000018'),
    'GC-02': log('GPU: video memory full: no memory for a 3840x2160 image after freeing 0 MiB of unused textures',
                 'GPU [Debug] <Critical> texture_cache.cpp:4191 operator(): Failed allocating image with error '
                 'ErrorOutOfDeviceMemory', 'STOP: GPU library assertion failed (see GPU log above)',
                 'Game exited with 0x00000017'),
    'GC-03': log('Runtime: cannot commit 512 MiB more guest memory (error 1455): Windows\' page file is too small for '
                 'this resolution; let Windows manage its size, or use a lower output resolution',
                 'STOP: committing guest memory failed at 0000001000000000 (+0x20000000), error 1455',
                 'Game exited with 0x00000015'),
    'GC-04': log('STOP: unsupported CPU Intel(R) Core(TM)2 Quad: missing AVX, POPCNT (needs Intel Core 4th generation '
                 'or newer, or AMD Ryzen)', 'Game exited with 0x00000018', header=HEADER.split('Frame rate')[0]),
    'GC-05': log('Game exited with 0xC0000139', 'A file the game needs is too old or missing, most often the graphics '
                 'driver. Install the latest driver for your graphics card, restart the PC and start LBPPC again.',
                 header=HEADER.split('GPU:')[0]),
    'GC-06': log("LBPPC: this copy's eboot.bin isn't LittleBigPlanet 3 version 1.28 (US). LBPPC runs only that "
                 'version: open the launcher and use Set up... to add the 1.28 update to your game folder.',
                 'Game exited with 0x00000003'),
    'GC-07': log(FAULT, 'Game exited with 0x00000003',
                 header=HEADER.replace('all present (FC-00)', "Can't play (FC-06): Your game copy is incomplete. "
                                                             'Missing files: 12. ...')),
    'GC-08': log("LBPPC: stopped at start: no memory for the game's patches within 2 GiB of the game's code "
                 '(VirtualAlloc2 failed, error 8; ...). Start it again; if this repeats, restart the PC and send this '
                 'log.', 'Game exited with 0x00000006'),
    'GC-09': log('Fault: read access to 0000000000000010 at nvoglv64.dll+0x1a2b3c (thread 4321)',
                 '  unwind #0 nvoglv64.dll+0x1a2b3c', 'Game exited with 0x00000003'),
    'GC-10': log('Fault: write access to 0000000000000000 at RTSSHooks64.dll+0x5123 (thread 99)',
                 'Game exited with 0x00000003'),
    'GC-11': log('CP watchdog: a wait has lasted 10.0 s (LBPPC_CP_WATCHDOG; a freeze if it does not end)',
                 '  queue 0 WAIT_REG_MEM ...', 'Game exited with 0xC0000409'),
    'GC-12': log('GPU [Debug] <Critical> buffer_cache.cpp:1461 operator(): Assertion Failed!',
                 'Game memory binding failed: ErrorUnknown', 'STOP: GPU library assertion failed (see GPU log above)',
                 'Game exited with 0x00000017'),
    'GC-13': log('STOP: first unsupported PS4 import: sceFooBar (index 12)', 'API: libSceFoo',
                 'Game exited with 0x00000014'),
    'GC-14': log(FAULT, 'Game exited with 0x00000003'),
}


class CrashReasonsTest(unittest.TestCase):
    def test_every_cause(self):
        for code, text in CASES.items():
            with self.subTest(code=code):
                found = C.diagnose(text)
                self.assertIsNotNone(found)
                self.assertEqual(found.code, code)
                self.assertTrue(found.reason_text(C.english) and found.step_text(C.english))
        self.assertEqual(sorted(CASES), sorted(code for code, *_rest in C.CAUSES))

    def test_details(self):
        found = C.diagnose(CASES['GC-09'])
        self.assertEqual(found.detail, 'nvoglv64')
        self.assertIn('nvoglv64', found.reason_text(C.english))
        self.assertTrue(found.evidence.startswith('Fault: read access'))
        found = C.diagnose(CASES['GC-07'])
        self.assertIn('FC-06', found.reason_text(C.english))
        text = C.diagnose(CASES['GC-14']).copy_text('LBPPC 0.2.1; LittleBigPlanet 3 CUSA00473 01.28')
        self.assertIn('(GC-14)', text)
        self.assertIn('Game exited with 0x00000003', text)
        self.assertIn('LBPPC 0.2.1', text)

    def test_linux(self):
        """lbppc-linux: the Linux fault handler's lines (src/probe.c) and its exit, 128 + the signal."""
        found = C.diagnose(log('Guest fault (signal 11) at guest offset 0x4010000, address 0x89c4000',
                               '  #2 0x89c4000', 'Game exited with 0x0000008B'))
        self.assertEqual((found.code, found.evidence[:12]), ('GC-14', 'Guest fault '))
        found = C.diagnose(log('Host fault (signal 11) in /usr/lib/libnvidia-glcore.so.620.85.02+0x1a2b3c (?), '
                               'address 0x10', 'Game exited with 0x0000008B'))
        self.assertEqual((found.code, found.detail), ('GC-09', 'libnvidia-glcore'))
        found = C.diagnose(log('Host fault (signal 11) in /usr/lib/mangohud/libMangoHud.so+0x5123 (?), address 0x0',
                               'Game exited with 0x0000008B'))
        self.assertEqual((found.code, found.detail), ('GC-10', 'libMangoHud'))
        self.assertEqual(C.diagnose(log('Game exited with 0x0000008B')).code, 'GC-14')
        self.assertIsNone(C.diagnose(log('Game exited with SIGTERM')))

    def test_exit_codes_alone(self):
        self.assertEqual(C.diagnose(log('Game exited with 0xC0000005')).code, 'GC-14')
        self.assertEqual(C.diagnose(log('Game exited with 0xC0000017')).code, 'GC-03')
        self.assertEqual(C.diagnose(log('Game exited with 0xC0000135')).code, 'GC-05')

    def test_unknown_is_said(self):
        found = C.diagnose(log('STOP: semaphore host error 22', 'Game exited with 0x00000015'))
        self.assertEqual(found.code, 'GC-99')
        self.assertEqual(found.reason_text(C.english), "The log doesn't show a known cause.")
        self.assertEqual(found.evidence, 'STOP: semaphore host error 22')
        self.assertEqual(C.diagnose(log('Game exited with SIGSEGV')).code, 'GC-99')
        self.assertEqual(C.diagnose(log('Game exited with SIGSEGV')).exit_text, 'SIGSEGV')

    def test_not_a_crash(self):
        # A normal quit: the game ends with 0 and run.py writes no exit line.
        self.assertIsNone(C.diagnose(log('Runtime: Quit Game chosen in the pause menu')))
        self.assertIsNone(C.diagnose(log('Frame stats: 60.0 FPS')))
        self.assertIsNone(C.diagnose(''))
        # A crash while the game was closing on the player's word.
        self.assertIsNone(C.diagnose(log('Runtime: Quit Game chosen in the pause menu', FAULT,
                                         'Game exited with 0x00000003')))
        self.assertIsNone(C.diagnose(log('GPU [Frontend] <Info> bbgpu.cpp:329 operator(): Window closed by user',
                                         FAULT, 'Game exited with 0x00000003')))
        # Ended from outside: Ctrl+C or the console closed, Windows or a debugger, Task Manager, a Linux signal.
        for ended in ('0xC000013A', '0x40010004', '0x00000001', 'SIGTERM', 'SIGKILL', 'SIGINT', 'SIGHUP'):
            self.assertIsNone(C.diagnose(log(f'Game exited with {ended}')), ended)
        # ... but 1 with an error in the log is reported.
        self.assertEqual(C.diagnose(log('ERROR: VirtualProtect failed', 'Game exited with 0x00000001')).code, 'GC-99')
        self.assertEqual(C.diagnose(log(FAULT, 'Game exited with 0x00000001')).code, 'GC-14')

    def test_only_the_last_session(self):
        text = log('Runtime: Quit Game chosen in the pause menu', 'Runtime: restart requested',
                   'Restarting the game (settings menu)', 'Frame rate: limit 30', FAULT, 'Game exited with 0x00000003')
        self.assertEqual(C.diagnose(text).code, 'GC-14')  # the quit line was in the session before the restart
        text = log('STOP: Vulkan device lost (GPU driver reset or GPU fault) in vkQueueSubmit',
                   'Restarting the game (settings menu)', FAULT, 'Game exited with 0x00000003')
        self.assertEqual(C.diagnose(text).code, 'GC-14')

    def test_freeze_that_ended(self):
        text = log('CP watchdog: a wait has lasted 10.0 s (LBPPC_CP_WATCHDOG; a freeze if it does not end)',
                   'CP watchdog: the wait reported ended after 12.5 s', FAULT, 'Game exited with 0x00000003')
        self.assertEqual(C.diagnose(text).code, 'GC-14')

    def test_harmless_lines_are_not_causes(self):
        # The port making room in video memory, and a recovered device-loss probe, are not the cause of a later crash.
        text = log('GPU: video memory full: 512 MiB of unused textures freed for a 3840x2160 scene target', FAULT,
                   'Game exited with 0x00000003')
        self.assertEqual(C.diagnose(text).code, 'GC-14')
        text = log('Game files: Note (FC-01): Some voice recordings in French are missing', FAULT,
                   'Game exited with 0x00000003')
        self.assertEqual(C.diagnose(text).code, 'GC-14')
        text = log('Game files: Warning (FC-17): French voices are missing from your copy.', FAULT,
                   'Game exited with 0x00000003')
        self.assertEqual(C.diagnose(text).code, 'GC-14')

    def test_read_log(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / 'last_run.log'
            body = 'Frame stats: 60.0 FPS\n' * 400000  # ~8.8 MB: the start and the end are read
            path.write_bytes((HEADER.replace('all present (FC-00)', "Can't play (FC-08): damaged") + body + FAULT +
                              '\r\nGame exited with 0x00000003\r\n').encode())
            text = C.read_log(path)
            self.assertLess(len(text), 5 << 20)
            self.assertEqual(C.diagnose(text).code, 'GC-07')
            self.assertEqual(C.read_log(Path(folder) / 'none.log'), '')

    def test_documented_and_listed(self):
        docs = (ROOT / 'docs' / 'troubleshooting.md').read_text(encoding='utf-8')
        section = docs.split('## Game crash codes', 1)
        self.assertEqual(len(section), 2, 'docs/troubleshooting.md has a "Game crash codes" section')
        for code in [c for c, *_rest in C.CAUSES] + [C.UNKNOWN[0]]:
            self.assertRegex(section[1], r'\| ' + re.escape(code) + r' \|', code)
        listed = json.loads((ROOT / 'launcher' / 'lang' / 'strings.json').read_text(encoding='utf-8'))
        for _code, _key, _scope, _pattern, _codes, reason, step in C.CAUSES:
            self.assertIn(reason, listed)
            self.assertIn(step, listed)
        self.assertIn('scripts/crash_reasons.py', i18n.SOURCES)


if __name__ == '__main__':
    unittest.main()
