"""scripts/voice_audio.py (is a voice file real audio?) on synthetic files laid out as the game's voices are, and
against several kinds of filler of the same size; and scripts/quit_menu.py voice_fallback counting placeholder voice
files as missing. No game data.
usage: python tests/test_voice_audio.py   (from anywhere)"""
import hashlib
import os
import struct
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / 'scripts'), str(ROOT / 'tests')]
import audio_samples as A  # noqa: E402
import quit_menu  # noqa: E402
import voice_audio as V  # noqa: E402


class VoiceAudioTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.count = 0

    def file(self, data):
        self.count += 1
        path = Path(self.temp.name) / f'{self.count}.bin'
        path.write_bytes(data)
        return path

    def real(self, data, size=None):
        return V.is_real_audio(self.file(data), size)

    def test_real_forms(self):
        self.assertTrue(self.real(A.mp3('a')))  # ID3v2.4 + frames (the US copy's 3,880 lines)
        v23 = bytearray(A.mp3('b'))
        v23[3] = 3
        self.assertTrue(self.real(bytes(v23)))  # ID3v2.3
        self.assertTrue(self.real(A.mp3('c', id3=False)))  # raw MPEG from the first byte (129 Portuguese lines)
        self.assertTrue(self.real(A.mp3('d', count=40)))
        self.assertTrue(self.real(A.mp3('e', count=3)))  # short: 3 frames to its end
        self.assertTrue(self.real(A.mp3('f', count=3) + b'TAG' + bytes(125)))  # an ID3v1 tag closing it
        tagged = A.mp3('g')
        cut = tagged.index(A.FRAME)  # the tag's end
        self.assertTrue(self.real(tagged[:cut] + bytes(300) + tagged[cut:]))  # zero padding after the tag
        self.assertTrue(self.real(A.fsb5('h')))  # FSB5, MPEG
        self.assertTrue(self.real(A.fsb5('i', mpeg=False)))  # FSB5, another codec
        self.assertTrue(self.real(A.fsb4('j')))
        self.assertTrue(self.real(A.mp3('k'), size=len(A.mp3('k'))))
        # FMOD's bank layout: frames 16-byte aligned or after a few padding bytes.
        data = bytearray(A.fsb5('l'))
        start = 60 + 8
        spaced = bytes(data[:start]) + b''.join(
            A.FRAME + bytes(A.FRAME_LENGTH - 4) + b'\xff' * 11 for _ in range(6))
        fixed = bytearray(spaced)
        struct.pack_into('<I', fixed, 20, len(spaced) - start)
        self.assertTrue(self.real(bytes(fixed)))

    def test_fillers_of_the_same_size(self):
        for real in (A.mp3('m', count=8), A.mp3('n', id3=False, count=8), A.fsb5('o'), A.fsb5('p', mpeg=False),
                     A.fsb4('q')):
            n = len(real)
            fillers = {
                'zeros': bytes(n), 'random': A.noise('r' + str(n), n), '0xFF': b'\xff' * n,
                'a cut-short start, zeros': real[:40] + bytes(n - 40),
                'a cut-short start, 0xFF': real[:40] + b'\xff' * (n - 40),
                'another game file': (b'FARC' + hashlib.sha256(b'farc').digest() * (n // 32 + 1))[:n],
                'text': (b'gamedata/audio/dialogue_french.gsub ' * (n // 36 + 1))[:n],
                'ID3 tag then noise': real[:real.index(A.FRAME)] + A.noise('s', n - real.index(A.FRAME))
                if real[:3] == b'ID3' else bytes(n),
            }
            for kind, data in fillers.items():
                with self.subTest(real=real[:4], kind=kind):
                    self.assertEqual(len(data), n)
                    self.assertFalse(self.real(data), kind)
            self.assertFalse(self.real(real[:n // 2], size=n))  # cut short: not the size the game's file has
            self.assertFalse(self.real(real, size=n + 1))

    def test_broken_headers(self):
        good = A.mp3('t')
        for at, value in ((3, 9), (5, 0x0F), (6, 0x80)):  # ID3 version, undefined flags, a size byte not syncsafe
            bad = bytearray(good)
            bad[at] = value
            self.assertFalse(self.real(bytes(bad)), (at, value))
        second = good.index(A.FRAME) + A.FRAME_LENGTH
        self.assertEqual(good[second:second + 4], A.FRAME)
        bad = bytearray(good)
        bad[second + 2] = 0xF0  # the second frame's bitrate index 15
        self.assertFalse(self.real(bytes(bad)))
        bad = bytearray(good)
        bad[second + 2] = 0x94  # the second frame at 48 kHz: not the same stream
        self.assertFalse(self.real(bytes(bad)))
        bank = bytearray(A.fsb5('u'))
        struct.pack_into('<I', bank, 20, 1)  # data size not the file's
        self.assertFalse(self.real(bytes(bank)))
        bank = bytearray(A.fsb4('v'))
        struct.pack_into('<I', bank, 48 + 36, 5)  # compressed length not the data's
        self.assertFalse(self.real(bytes(bank)))
        self.assertFalse(V.is_real_audio(Path(self.temp.name) / 'none.mp3'))


def guid_map(entries):
    """A guids.map (quit_menu.map_entries' format): revision, count, then per entry a length-prefixed path, the date,
    the size, the SHA-1 and the GUID (big-endian)."""
    out = struct.pack('>II', 1, len(entries))
    for path, size, sha1, guid in entries:
        out += struct.pack('>H', len(path)) + path + struct.pack('>II', 0, size) + sha1 + struct.pack('>I', guid)
    return out


class VoiceFallbackTest(unittest.TestCase):
    """quit_menu.voice_fallback: a language's voice list is left out (English lines) when more than half of the files
    it swaps to are missing, and now also when they are there but not audio."""

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.game = Path(self.temp.name)
        entries, self.lines = [], []
        guid = 1000
        for i in range(10):
            rel = f'gamedata/audio/dialogue/french/line{i}.mp3'.encode()
            data = A.mp3(f'line {i}')
            (self.game / rel.decode()).parent.mkdir(parents=True, exist_ok=True)
            (self.game / rel.decode()).write_bytes(data)
            entries.append((rel, len(data), hashlib.sha1(data).digest(), guid))
            self.lines.append((rel.decode(), guid))
            guid += 1
        listing = b'GSBt\n' + b''.join(f'From.guid {g + 500} To.guid {g}\n'.encode() for _rel, g in self.lines)
        (self.game / 'gamedata/audio/dialogue_french.gsub').write_bytes(listing)
        entries.append((b'gamedata/audio/dialogue_french.gsub', len(listing), hashlib.sha1(listing).digest(), 77))
        self.map = guid_map(entries)
        os.environ.pop('LBPPC_VOICE_FALLBACK', None)

    def fallback(self):
        """The voice lists left out: ['french'] (its GUID, 77) or []."""
        return ['french' if guid == 77 else guid for guid in quit_menu.voice_fallback(self.game, self.map)]

    def test_real_voices_keep_their_list(self):
        self.assertEqual(self.fallback(), [])

    def test_missing_voices_fall_back(self):
        for rel, _guid in self.lines[:6]:
            (self.game / rel).unlink()
        self.assertEqual(self.fallback(), ['french'])

    def test_placeholder_voices_fall_back(self):
        for rel, _guid in self.lines[:6]:
            size = (self.game / rel).stat().st_size
            (self.game / rel).write_bytes(A.noise(rel, size))  # same names and sizes, not audio
        self.assertEqual(self.fallback(), ['french'])
        os.environ['LBPPC_VOICE_FALLBACK'] = '0'
        try:
            self.assertEqual(self.fallback(), [])  # still switched off by the tester's switch
        finally:
            os.environ.pop('LBPPC_VOICE_FALLBACK', None)

    def test_threshold_kept(self):
        for rel, _guid in self.lines[:5]:  # half: not more than half
            (self.game / rel).write_bytes(bytes((self.game / rel).stat().st_size))
        self.assertEqual(self.fallback(), [])


if __name__ == '__main__':
    unittest.main()
