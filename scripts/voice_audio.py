"""Is a voice file real audio? Copies made on a PS4 without a language pack have that language's voice files with the
right names but placeholder contents (Seth, 2026-12): the game then plays gibberish in that language, and the checks
that only look for missing files (game_files FC-17, quit_menu.voice_fallback) pass them. What the placeholders hold
is not known (no such copy has been seen), so this does not look for any particular filler: it accepts a file only
when its start parses as the audio the game's voice files are, and rejects everything else.

Measured on a complete US copy (CUSA00473 1.28; 4,038 voice files in the language folders): every one is
- an MP3 (.mp3, and 7 of French's 8 .fsb banks): an ID3v2 tag (v2.3 or v2.4) then MPEG audio frames, or raw MPEG
  frames from the first byte (129 Portuguese lines); or
- an FMOD sound bank: FSB5 (MPEG or another codec) or FSB4.
So the content decides, not the name's extension. The rule below passes all 4,038, and all 6,821 .mp3 and .fsb files of
that copy (music and English voices too); it rejects same-size files of zeros, random bytes, 0xFF, a real file's
first 600 bytes followed by zeros, and bytes of another game file (tested on 429 of the voice files each).

The rule (is_real_audio):
- MP3: an optional ID3v2 tag ("ID3", major version 2-4, flags with no undefined bits, four syncsafe size bytes each
  below 0x80, the tag inside the file), then, right after it (only 0x00 padding may come between, at most 4 KiB),
  MPEG_FRAMES consecutive MPEG audio frame headers: 11 sync bits, a defined version (1, 2 or 2.5), layer (I, II or III),
  bitrate index (1-14, not free or bad), sample rate index (0-2) and emphasis (not the reserved 2), every frame of the
  same version, layer and sample rate, each starting exactly where the previous one's length (from its bitrate,
  sample rate and padding bit) ends. A file too short for MPEG_FRAMES frames passes when its frames chain to its end
  (an ID3v1 "TAG" of 128 bytes may close it), with at least 2 frames.
- FSB5: "FSB5", version 0 or 1, at least one sample, the header's three sizes adding up to the file's size exactly
  (header 60 bytes in version 1, 64 in version 0); every sample header's data offset inside the data, the first at 0,
  in order, each with samples; the extra chunks inside the sample headers. When the codec is MPEG (mode 11), the data
  also starts with MPEG_FRAMES chained MPEG frames, each where the previous one's length ends or, as FMOD lays banks
  out, up to BANK_SLACK bytes later, at the next 16-byte boundary, or after 0x00 / 0xFF padding (at most 4 KiB); with
  another codec its first 4 KiB must not be one byte repeated.
- FSB4: "FSB4", at least one sample, 48 + sample headers + data equal to the file's size, every sample header's own
  size at least 64 and inside the headers, and the samples' compressed lengths adding up to the data size; the data
  checked as FSB5's (MPEG when it starts with an MPEG sync).
Anything else is not audio: zeros, random bytes, 0xFF runs, another kind of game file, a file of another size than
the game's (`size`: a cut-short copy).

What it can't tell: only the start is read (the real files themselves have long stretches that are not audio: one
French line ends in 212 KB of near-zero bytes), so real audio followed by filler passes; and a bank in a non-MPEG codec
(ADPCM) whose real header is followed by random bytes passes too.

Reads 16 KiB from the start of each file, and 16 KiB more where an ID3 tag or a bank's headers end past that.
"""
import struct

MPEG_FRAMES = 4
READ = 16 << 10
ZERO_PAD = 4 << 10
BANK_SLACK = 4  # bytes a bank's next MPEG frame may sit past the previous one's length

# kbit/s by (version is MPEG-1, layer) and index 1-14.
BITRATES = {
    (True, 1): (32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448),
    (True, 2): (32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384),
    (True, 3): (32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320),
    (False, 1): (32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256),
    (False, 2): (8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160),
    (False, 3): (8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160),
}
SAMPLE_RATES = {3: (44100, 48000, 32000), 2: (22050, 24000, 16000), 0: (11025, 12000, 8000)}  # by version bits


def mpeg_frame(data, at):
    """(length, (version, layer, sample rate)) of a valid MPEG audio frame header at `at`, or None."""
    if at + 4 > len(data):
        return None
    b0, b1, b2, b3 = data[at:at + 4]
    if b0 != 0xFF or (b1 & 0xE0) != 0xE0:
        return None
    version, layer_bits = (b1 >> 3) & 3, (b1 >> 1) & 3
    bitrate_index, rate_index, padding = b2 >> 4, (b2 >> 2) & 3, (b2 >> 1) & 1
    if version == 1 or layer_bits == 0 or bitrate_index in (0, 15) or rate_index == 3 or (b3 & 3) == 2:
        return None
    layer = 4 - layer_bits  # 1, 2 or 3
    mpeg1 = version == 3
    bitrate = BITRATES[(mpeg1, layer)][bitrate_index - 1] * 1000
    rate = SAMPLE_RATES[version][rate_index]
    if layer == 1:
        length = (12 * bitrate // rate + padding) * 4
    elif layer == 3 and not mpeg1:
        length = 72 * bitrate // rate + padding
    else:
        length = 144 * bitrate // rate + padding
    return (length, (version, layer, rate)) if length >= 4 else None


def mpeg_chain(data, at, end, frames=MPEG_FRAMES, zero_gaps=False):
    """Whether `frames` valid, consistent MPEG frames follow each other from `at` (data: the bytes read from that part
    of the file; `end`: where the audio ends in those bytes' terms, or None when the file goes on past them). Short
    audio passes when its frames reach `end` exactly (a 128-byte ID3v1 tag may follow) with at least 2 frames."""
    found, kind = 0, None
    while found < frames:
        if zero_gaps and found and not mpeg_frame(data, at):
            # FMOD's banks: a frame may sit a few bytes off the previous one's length, or after 0x00 / 0xFF padding.
            # Some banks align each frame to 16 bytes (stereo pairs, music), whatever lies between.
            aligned = (at + 15) // 16 * 16
            near = next((at + d for d in range(1, BANK_SLACK + 1) if mpeg_frame(data, at + d)), None)
            if near is None and aligned != at and mpeg_frame(data, aligned):
                near = aligned
            if near is not None:
                at = near
            else:
                gap = at
                while at < len(data) and data[at] in (0x00, 0xFF) and at - gap < ZERO_PAD and \
                        not mpeg_frame(data, at):
                    at += 1
        if end is not None and found >= 2 and (at == end or (at + 128 == end and data[at:at + 3] == b'TAG')):
            return True
        frame = mpeg_frame(data, at)
        if not frame or (kind and frame[1] != kind):
            return False
        kind = frame[1]
        at += frame[0]
        found += 1
        if end is not None and at > end:
            return False
    return True


def read_at(file, offset, count):
    file.seek(offset)
    return file.read(count)


def mp3_ok(file, head, size):
    at = 0
    if head[:3] == b'ID3':
        if len(head) < 10 or not 2 <= head[3] <= 4 or head[4] == 0xFF or head[5] & 0x0F or \
                any(b & 0x80 for b in head[6:10]):
            return False
        tag = (head[6] << 21) | (head[7] << 14) | (head[8] << 7) | head[9]
        at = 10 + tag + (10 if head[3] == 4 and head[5] & 0x10 else 0)
        if at >= size:
            return False
    data = head[at:at + READ] if at + READ <= len(head) or len(head) >= size else read_at(file, at, READ)
    skip = 0
    while skip < len(data) and data[skip] == 0 and skip < ZERO_PAD:
        skip += 1
    end = size - at if size - at <= len(data) else None
    return mpeg_chain(data, skip, end)


def fsb5_ok(file, head, size):
    if len(head) < 64:
        return False
    version, samples, headers, names, data_size, mode = struct.unpack_from('<6I', head, 4)
    header = 60 if version == 1 else 64 if version == 0 else None
    if header is None or samples < 1 or header + headers + names + data_size != size or headers < 8 * samples:
        return False
    table = head[header:header + headers] if header + headers <= len(head) else read_at(file, header, headers)
    if len(table) < headers:
        return False
    at, last = 0, -1
    for index in range(samples):
        if at + 8 > headers:
            return False
        word, = struct.unpack_from('<Q', table, at)
        at += 8
        offset, count = ((word >> 7) & 0x7FFFFFF) << 5, word >> 34
        if count == 0 or offset >= data_size or offset < last or (index == 0 and offset != 0):
            return False
        last = offset
        more = word & 1
        while more:
            if at + 4 > headers:
                return False
            chunk, = struct.unpack_from('<I', table, at)
            at += 4 + ((chunk >> 1) & 0xFFFFFF)
            more = chunk & 1
            if at > headers:
                return False
    return bank_data_ok(read_at(file, header + headers + names, READ), mpeg=mode == 11)


def bank_data_ok(data, mpeg):
    """A sound bank's data: MPEG (FSB5 codec 11; FSB4, whose codec isn't read here: data that starts with a valid MPEG
    frame header, mpeg=None) must start with MPEG_FRAMES chained frames (mpeg_chain's bank layout); other codecs
    (ADPCM and the like) can't be told from noise by their bytes, but their first 4 KiB must not be one byte repeated."""
    if mpeg or (mpeg is None and mpeg_frame(data, 0)):
        return mpeg_chain(data, 0, None, zero_gaps=True)
    window = data[:4096]
    return len(window) > 0 and window.count(window[:1]) != len(window)


def fsb4_ok(file, head, size):
    if len(head) < 48:
        return False
    samples, headers, data_size = struct.unpack_from('<3I', head, 4)
    if samples < 1 or 48 + headers + data_size != size:
        return False
    table = head[48:48 + headers] if 48 + headers <= len(head) else read_at(file, 48, headers)
    if len(table) < headers:
        return False
    at = compressed = 0
    for _ in range(samples):
        if at + 40 > headers:
            return False
        length, = struct.unpack_from('<H', table, at)
        if length < 64 or at + length > headers:
            return False
        compressed += struct.unpack_from('<I', table, at + 36)[0]
        at += length
    return compressed == data_size and bank_data_ok(read_at(file, 48 + headers, READ), mpeg=None)


def is_real_audio(path, size=None):
    """True when the file at `path` is real voice audio (see the top), False otherwise, and when it can't be read or
    isn't `size` bytes long (when given: the size the game's file has)."""
    try:
        with open(path, 'rb') as file:
            file.seek(0, 2)
            actual = file.tell()
            if size is not None and actual != size:
                return False
            size = actual
            file.seek(0)
            head = file.read(READ)
            if head[:4] == b'FSB5':
                return fsb5_ok(file, head, size)
            if head[:4] == b'FSB4':
                return fsb4_ok(file, head, size)
            if head[:3] == b'ID3' or head[:1] == b'\xff':
                return mp3_ok(file, head, size)
    except (OSError, struct.error, IndexError):
        return False
    return False
