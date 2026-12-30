# SPDX-License-Identifier: GPL-2.0-or-later
"""The launcher's trophy key (Extras > Menus and trophies): the formats players paste, shadPS4's keys.json, the check
against the trophy file, and the key kept out of logs and the bug report. Synthetic data only: a made-up key and a
trophy file built here (never a real key or the game's files)."""
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
import zipfile

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / 'scripts'), str(ROOT / 'launcher')]
import trophies  # noqa: E402
import log_privacy  # noqa: E402

KEY = '0F1E2D3C4B5A69788796A5B4C3D2E1F0'  # made up for these tests
OTHER = '00112233445566778899AABBCCDDEEFF'
COMM_ID = 'NPWR99999_00'
XML = ('<?xml version="1.0" encoding="UTF-8"?>\n<trophyconf version="1.1"><title-name>Test Game</title-name>'
       '<title-detail>Synthetic</title-detail><trophy id="000" hidden="no" ttype="P" pid="-1"><name>All of them'
       '</name><detail>Every trophy</detail></trophy><trophy id="001" hidden="yes" ttype="B" pid="000"><name>First'
       '</name><detail>A first step</detail></trophy></trophyconf>')


def cbc_encrypt(key, iv, data):
    rounds = trophies.expand_key(key)
    data += b'\0' * (-len(data) % 16)
    out, previous = bytearray(), iv
    for i in range(0, len(data), 16):
        previous = trophies.encrypt_block(rounds, bytes(a ^ b for a, b in zip(data[i:i + 16], previous)))
        out += previous
    return bytes(out)


def make_trp(path, key_hex, comm_id=COMM_ID):
    """A TRP file as trophies.read_trp reads it: TROP.ESFM encrypted with the key, and a stand-in picture."""
    entry_key = trophies.encrypt_block(trophies.expand_key(bytes.fromhex(key_hex)),
                                       comm_id.encode('ascii').ljust(16, b'\0'))
    iv = bytes(range(16))
    files = [('TROP.ESFM', iv + cbc_encrypt(entry_key, iv, XML.encode('utf-8'))), ('TROP000.PNG', b'not a picture')]
    offset, entries, blobs = 0x60 + 64 * len(files), b'', b''
    for name, blob in files:
        entries += name.encode('ascii').ljust(32, b'\0') + struct.pack('>QQ', offset + len(blobs), len(blob)) + \
            b'\0' * 16
        blobs += blob
    header = struct.pack('>IIQII', 0xDCA24D00, 1, offset + len(blobs), len(files), 64).ljust(0x60, b'\0')
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(header + entries + blobs)


def make_game(folder, key_hex):
    make_trp(folder / 'sce_sys' / 'trophy' / 'trophy00.trp', key_hex)
    (folder / 'sce_sys' / 'npbind.dat').write_bytes(b'\0' * 40 + COMM_ID.encode('ascii') + b'\0' * 8)
    return folder


class Folder(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.dir = Path(self.temp.name)

    def tearDown(self):
        self.temp.cleanup()

    def launcher(self):
        try:
            import lbppc_launcher
        except ImportError as error:  # CI's Python without Pillow or Tk
            self.skipTest(f'launcher not importable: {error}')
        return lbppc_launcher


class KeyFormatTest(unittest.TestCase):
    def test_pasted_forms(self):
        for text in (KEY, KEY.lower(), f'0x{KEY}', ' '.join(KEY[i:i + 2] for i in range(0, 32, 2)),
                     ', '.join('0x' + KEY[i:i + 2] for i in range(0, 32, 2)),
                     ':'.join(KEY[i:i + 2] for i in range(0, 32, 2)), f'  {KEY.lower()}\n', f'"{KEY}"',
                     '{ ' + ', '.join('0X' + KEY[i:i + 2].lower() for i in range(0, 32, 2)) + ' }'):
            self.assertEqual(trophies.normalize_key(text), (KEY, None), text)

    def test_problems(self):
        self.assertEqual(trophies.normalize_key(''), (None, 'empty'))
        self.assertEqual(trophies.normalize_key('  0x '), (None, 'empty'))
        self.assertEqual(trophies.normalize_key(KEY[:30]), (None, 'length'))
        self.assertEqual(trophies.normalize_key(KEY + '00'), (None, 'length'))
        self.assertEqual(trophies.normalize_key(KEY[:31] + 'g'), (None, 'not-hex'))


class KeysFileTest(Folder):
    def test_written_as_shadps4_and_others_kept(self):
        path = self.dir / 'keys.json'
        path.write_text(json.dumps({'Other': {'a': 1}, 'TrophyKeySet': {'ReleaseTrophyKey': OTHER, 'More': 'x'}}))
        trophies.write_keys_file(path, KEY)
        data = json.loads(path.read_text())
        self.assertEqual(data, {'Other': {'a': 1}, 'TrophyKeySet': {'ReleaseTrophyKey': KEY, 'More': 'x'}})
        self.assertIn('    "TrophyKeySet"', path.read_text())  # shadPS4's std::setw(4)
        self.assertEqual(trophies.read_keys_file(path), KEY)
        trophies.write_keys_file(path, '')
        self.assertEqual(trophies.read_keys_file(path), '')
        self.assertFalse((self.dir / 'keys.json.new').exists())

    def test_new_and_broken_files(self):
        path = self.dir / 'sub' / 'keys.json'
        trophies.write_keys_file(path, KEY)
        self.assertEqual(json.loads(path.read_text()), {'TrophyKeySet': {'ReleaseTrophyKey': KEY}})
        path.write_text('not json')
        self.assertEqual(trophies.read_keys_file(path), '')
        trophies.write_keys_file(path, KEY)
        self.assertEqual(trophies.read_keys_file(path), KEY)

    def test_pasted_form_in_keys_json_works(self):
        path = self.dir / 'keys.json'
        path.write_text(json.dumps({'TrophyKeySet': {'ReleaseTrophyKey': KEY.lower()}}))
        saved = {name: os.environ.pop(name, None) for name in ('LBPPC_TROPHY_KEY', 'LBP3_TROPHY_KEY')}
        try:
            self.assertEqual(trophies.trophy_key(path), bytes.fromhex(KEY))
        finally:
            os.environ.update({k: v for k, v in saved.items() if v is not None})


class CheckTest(Folder):
    def test_fits_wrong_unknown(self):
        game = make_game(self.dir / 'game', KEY)
        self.assertEqual(trophies.check_key(bytes.fromhex(KEY), game), 'fits')
        self.assertEqual(trophies.check_key(bytes.fromhex(OTHER), game), 'wrong')
        self.assertEqual(trophies.check_key(bytes.fromhex(KEY), self.dir / 'nothing'), 'unknown')
        (game / 'sce_sys' / 'npbind.dat').unlink()
        self.assertEqual(trophies.check_key(bytes.fromhex(KEY), game), 'unknown')

    def test_console_copy_wins(self):
        game = make_game(self.dir / 'game', OTHER)
        console = self.dir / 'trophy'
        make_trp(console / COMM_ID / 'TROPHY.TRP', KEY)
        self.assertEqual(trophies.check_key(bytes.fromhex(KEY), game, console), 'fits')
        self.assertEqual(trophies.check_key(bytes.fromhex(KEY), game), 'wrong')

    def test_many_wrong_keys_never_fit(self):
        game = make_game(self.dir / 'game', KEY)
        esfm = trophies.read_trp(game / 'sce_sys' / 'trophy' / 'trophy00.trp')['TROP.ESFM']
        for n in range(200):
            wrong = bytes((n * 7 + i * 13) & 0xff for i in range(16))
            self.assertFalse(trophies.key_opens(wrong, COMM_ID, esfm))

    def test_names_after_saving(self):
        """run.py's next start (trophies.py with --keys) writes the names once the key is in keys.json."""
        game = make_game(self.dir / 'game', KEY)
        keys, out = self.dir / 'keys.json', self.dir / 'out'
        env = {k: v for k, v in os.environ.items() if k not in ('LBPPC_TROPHY_KEY', 'LBP3_TROPHY_KEY')}

        def run():
            result = subprocess.run([sys.executable, '-I', str(ROOT / 'scripts' / 'trophies.py'), str(game), '--out',
                                     str(out), '--keys', str(keys)], capture_output=True, text=True, env=env)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertNotIn(KEY, result.stdout + result.stderr)
            self.assertNotIn(KEY.lower(), result.stdout + result.stderr)
            return (out / 'trophy' / 'trophies.txt').read_text(encoding='utf-8')

        self.assertEqual(run(), f'title\t{COMM_ID}\t\t\n')
        trophies.write_keys_file(keys, KEY)
        listing = run()
        self.assertIn('title\tNPWR99999_00\tTest Game\tSynthetic', listing)
        self.assertIn('1\tB\t1\t000\t-1\tFirst\tA first step', listing)


class PrivacyTest(Folder):
    def test_scrubber_hides_the_key(self):
        keys = self.dir / 'keys.json'
        trophies.write_keys_file(keys, KEY)
        scrub = log_privacy.from_environment({'LBPPC_TROPHY_KEY': ' '.join(OTHER[i:i + 2] for i in range(0, 32, 2))},
                                             keys_file=keys)
        for line in (f'x {KEY} y', f'x {KEY.lower()} y', f'spaced {" ".join(OTHER[i:i + 2] for i in range(0, 32, 2))}',
                     f'other {OTHER.lower()}', f'LBPPC_TROPHY_KEY={KEY[:20]}', f'"ReleaseTrophyKey": "{KEY[:10]}"',
                     f'trophy_key = {KEY[5:]}', f'TrophyKey: {KEY[3:]}'):
            cleaned = scrub(line)
            self.assertNotIn(KEY[:10].lower(), cleaned.lower(), line)
            self.assertNotIn(OTHER[:10].lower(), cleaned.lower(), line)
            self.assertNotIn(KEY[5:15].lower(), cleaned.lower(), line)
            self.assertIn('<trophy key>', cleaned, line)
        # Plain mentions stay.
        self.assertEqual(scrub('Trophies: no trophy key (LBP3_TROPHY_KEY or keys.json), so no names or grades'),
                         'Trophies: no trophy key (LBP3_TROPHY_KEY or keys.json), so no names or grades')
        raw = log_privacy.from_environment({'LBPPC_RAW_LOGS': '1'}, keys_file=keys)
        self.assertEqual(raw(f'key {KEY}'), 'key <trophy key>')

    def test_beta_env_switch_line(self):
        sys.path.insert(0, str(ROOT))
        import run
        saved_data, saved = run.DATA, {n: os.environ.get(n) for n in ('LBPPC_TROPHY_KEY', 'LBP3_TROPHY_KEY')}
        try:
            run.DATA = self.dir
            (self.dir / 'beta.env').write_text(f'LBPPC_TROPHY_KEY={KEY}\nLBP3_TROPHY_KEY={OTHER}\n'
                                               f'{" ".join(KEY[i:i + 2] for i in range(0, 32, 2))}\n')
            line = run.load_test_switches()
            self.assertIn('LBPPC_TROPHY_KEY=(hidden)', line)
            for secret in (KEY, OTHER, KEY[:8], OTHER[:8], KEY[:2] + ' ' + KEY[2:4]):
                self.assertNotIn(secret, line)
        finally:
            run.DATA = saved_data
            for name, value in saved.items():
                os.environ.pop(name, None)
                if value is not None:
                    os.environ[name] = value

    def test_launcher_report_leaves_the_key_out(self):
        L = self.launcher()
        names = ('DATA', 'USER', 'SETTINGS', 'INI', 'INPUT_INI', 'LOG', 'KEYS_FILE')
        saved = {name: getattr(L, name) for name in names}
        try:
            L.DATA, L.USER = self.dir, self.dir / 'user'
            L.SETTINGS, L.INI, L.INPUT_INI = L.USER / 'launcher.json', self.dir / 'lbppc.ini', self.dir / 'input.ini'
            L.LOG, L.KEYS_FILE = self.dir / 'out' / 'last_run.log', self.dir / 'keys.json'
            trophies.write_keys_file(L.KEYS_FILE, KEY)
            L.LOG.parent.mkdir(parents=True)
            L.LOG.write_text(f'Trophies: 2 in {COMM_ID}\nsomething printed {KEY.lower()}\n')
            (self.dir / 'beta.env').write_text(f'LBPPC_TROPHY_KEY={OTHER}\nLBPPC_FLIP_NOW=1\n')
            L.INI.write_text(f'trophies=1\ntrophy_key={KEY}\n')
            for place in ('savedata/1/CUSA00473/LBPxSAVE/bigfart1', 'saves/My Name/savedata/1/x', 'savedata_backups/20261224-180000/x'):
                (L.USER / place).parent.mkdir(parents=True, exist_ok=True)
                (L.USER / place).write_text('contents')
            path = L.make_report()
            with zipfile.ZipFile(path) as archive:
                self.assertNotIn('keys.json', archive.namelist())
                text = '\n'.join(archive.read(n).decode('utf-8') for n in archive.namelist())
            self.assertIn('8 1/CUSA00473/LBPxSAVE/bigfart1\nbackups: 20261224-180000', text)  # saves.txt
            self.assertNotIn('My Name', text)
            self.assertNotIn('contents', text)
            self.assertIn('LBPPC_FLIP_NOW=1', text)
            self.assertIn('Trophies: 2 in', text)
            for secret in (KEY, KEY.lower(), OTHER, KEY[:12], OTHER[:12]):
                self.assertNotIn(secret, text)
            self.assertNotIn(KEY.encode(), path.read_bytes())
        finally:
            for name, value in saved.items():
                setattr(L, name, value)

    def test_launcher_state(self):
        L = self.launcher()
        keys = self.dir / 'keys.json'
        game = make_game(self.dir / 'game', KEY)
        console = self.dir / 'trophy'
        self.assertEqual(L.trophy_key_state(str(game), keys, console), 'none')
        trophies.write_keys_file(keys, OTHER)
        self.assertEqual(L.trophy_key_state(str(game), keys, console), 'wrong')
        self.assertEqual(L.trophy_key_state('', keys, console), 'unknown')
        trophies.write_keys_file(keys, KEY)
        self.assertEqual(L.trophy_key_state(str(game), keys, console), 'fits')


class SetupStepTest(Folder):
    """0.2.0-beta2: the setup's optional Trophies step saves the key exactly as Extras > Trophy key does
    (store_trophy_key, shared) and is offered once, only while no key is saved. Synthetic key; no window."""

    def test_same_check_and_file_as_extras(self):
        L = self.launcher()
        keys = self.dir / 'keys.json'
        self.assertEqual(L.store_trophy_key(' '.join(KEY[i:i + 2] for i in range(0, 32, 2)), keys), (True, KEY))
        self.assertEqual(trophies.read_keys_file(keys), KEY)
        ok, reason = L.store_trophy_key('0x' + KEY[:30], keys)
        self.assertFalse(ok)
        self.assertIn('this has 30', reason)
        self.assertEqual(trophies.read_keys_file(keys), KEY)  # a wrong paste leaves the saved key
        ok, reason = L.store_trophy_key('G' * 32, keys)
        self.assertEqual((ok, reason), (False, 'Only 0-9 and A-F (spaces and 0x are fine).'))
        self.assertEqual(L.store_trophy_key('', keys), (True, ''))  # an empty field removes the key
        self.assertEqual(trophies.read_keys_file(keys), '')
        source = (ROOT / 'launcher' / 'lbppc_launcher.py').read_text(encoding='utf-8')
        self.assertEqual(source.count('trophies.write_keys_file('), 1)  # one place writes keys.json

    def test_offered_once_and_only_without_a_key(self):
        L = self.launcher()
        saved = {name: getattr(L, name) for name in ('KEYS_FILE', 'DATA')}
        L.KEYS_FILE, L.DATA = self.dir / 'keys.json', self.dir

        class Probe(L.TrophyStep):
            def __init__(self, launcher):  # no window: records that the card would open
                self.launcher = launcher

        class Launcher:
            card = None

            def __init__(self, **settings):
                self.settings = {'game': '', **settings}

            @staticmethod
            def winfo_exists():
                return True
        try:
            self.assertIsInstance(Probe.offer(Launcher()), Probe)
            self.assertIsNone(Probe.offer(Launcher(trophy_step_seen=True)))
            busy = Launcher()
            busy.card = object()  # another card (the update notice) is up
            self.assertIsNone(Probe.offer(busy))
            trophies.write_keys_file(L.KEYS_FILE, KEY)
            self.assertIsNone(Probe.offer(Launcher()))
            self.assertFalse(L.DEFAULTS['trophy_step_seen'])
        finally:
            for name, value in saved.items():
                setattr(L, name, value)


if __name__ == '__main__':
    unittest.main()
