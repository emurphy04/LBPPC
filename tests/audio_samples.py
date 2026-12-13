"""Synthetic voice files for the tests: tiny MP3s and FMOD banks laid out as the game's are (scripts/voice_audio.py
accepts them), with no real audio in them. Deterministic from a seed."""
import hashlib
import struct

FRAME = bytes.fromhex('fffb9040')  # MPEG-1 Layer III, 128 kbit/s, 44.1 kHz, no padding: 417 bytes a frame
FRAME_LENGTH = 417


def noise(seed, size):
    out, block = bytearray(), str(seed).encode()
    while len(out) < size:
        block = hashlib.sha256(block).digest()
        out += block
    return bytes(out[:size])


def frames(seed, count):
    body = noise(seed, count * (FRAME_LENGTH - 4))
    return b''.join(FRAME + body[i * (FRAME_LENGTH - 4):(i + 1) * (FRAME_LENGTH - 4)] for i in range(count))


def mp3(seed, count=5, id3=True):
    """An MP3: an ID3v2.4 tag (with a title frame) and `count` MPEG frames."""
    tag = b''
    if id3:
        title = b'TIT2' + struct.pack('>I', 6) + b'\0\0' + b'\x03line'
        size = len(title)
        tag = b'ID3\x04\x00\x00' + bytes(((size >> 21) & 0x7F, (size >> 14) & 0x7F, (size >> 7) & 0x7F, size & 0x7F)) \
            + title
    return tag + frames(seed, count)


def fsb5(seed, mpeg=True, count=6):
    """An FMOD 5 bank with one sample: MPEG frames (codec 11), or ADPCM-like bytes (codec 7)."""
    data = frames(seed, count) if mpeg else noise(seed, 4096)
    word = (1000 << 34) | (0 << 7) | (8 << 1)  # 1,000 samples, data offset 0, a frequency index
    headers = struct.pack('<Q', word)
    header = b'FSB5' + struct.pack('<6I', 1, 1, len(headers), 0, len(data), 11 if mpeg else 7) + bytes(60 - 28)
    return header + headers + data


def fsb4(seed, count=6):
    """An FMOD 4 bank with one sample of MPEG frames."""
    data = frames(seed, count)
    sample = struct.pack('<H', 80) + bytes(34) + struct.pack('<I', len(data)) + bytes(80 - 40)
    header = b'FSB4' + struct.pack('<5I', 1, len(sample), len(data), 0x40000, 0) + bytes(48 - 24)
    return header + sample + data
