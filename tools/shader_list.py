"""Make the shader list LBPPC ships (out/lbp3-shaders.bin): the pipelines a recorded play used, so a fresh install
builds them on its first start instead of freezing on them in play.

usage: python tools/shader_list.py <game folder> <cache folder> [<cache folder> ...] [--update <update folder>]
       [-o out/lbp3-shaders.bin]
       python tools/shader_list.py --check <list> [--game <game folder> [--update <update folder>]]
       python tools/shader_list.py --build-of <list>

--update: the 1.28 update in a folder of its own (the game reads its files over the game's, and so does this).

A cache folder is LBPPC's pipeline cache after playing (user/cache/CUSA00473): its .meta (a shader's metadata:
how it was used, its resources; for a vertex shader also its attributes' buffer descriptors, *_vs.meta) and .key
(a pipeline's state) files go in the list. Its .spv files
(translated shader code) do not: for each shader only its place in the game files is recorded (the file, the
SHA-1 of the archive resource, the offset of the shader's footer), and the game translates it from the player's
own copy (vk_pipeline_serialization.cpp, InstallShaderList). Each metadata ends with the SRT info and the SRT
walker, x86 code the recompiler made from the shader's code: the list keeps the info with walker size 0 and no
code, and the player's game makes the walker again when it translates the shader. The list carries no game code.

The list is for the shader build that recorded it (the caches' build.bin, BB_SHADER_BUILD): another build does
not use it ("Shaders: the shader list is for shader build ..."), so it is made again after every change to the
recompiler (the build's fingerprint, gpu/CMakeLists.txt). The packaging scripts check the build too.
Rebuild: play the route on an empty cache with the build being shipped (LBPPC_USER_DIR=<fresh folder>), then
    python tools/shader_list.py <game> <fresh folder>/cache/CUSA00473 -o out/lbp3-shaders.bin
    python tools/shader_list.py --check out/lbp3-shaders.bin --game <game>

--check: what the list holds, section by section, and that no metadata has a walker; with --game also that no
16 bytes of any listed shader's code (as found in the game files) are anywhere in the list.

Several cache folders are merged only if they don't disagree: a permutation name (program hash + index) is per
cache, so a name with different metadata in two caches keeps the first one's and drops the others' pipelines
that use it.
"""
import argparse
import glob
import os
import re
import struct
import sys
import time
import zlib


def unpack(data):
    """LittleBigPlanet resources: every zlib stream, unpacked and joined (as UnpackResource does in the game)."""
    out, i = [], 0
    while True:
        i = data.find(b'\x78\xda', i)
        if i < 0:
            break
        d = zlib.decompressobj()
        try:
            out.append(d.decompress(data[i:]))
        except zlib.error:
            i += 1
            continue
        if not d.eof:
            break  # the data ends inside the stream: what it gave is kept
        i = len(data) - len(d.unused_data)
    return b''.join(out)


def footers(data, wanted):
    """{program hash: footer offset} for the wanted shaders in data."""
    out = {}
    pos = data.find(b'OrbShdr')
    while pos != -1:
        if pos + 24 <= len(data):
            h = struct.unpack_from('<Q', data, pos + 16)[0]
            if h in wanted and h not in out:
                out[h] = pos
        pos = data.find(b'OrbShdr', pos + 7)
    return out


def game_files(game, update, pattern):
    """The files the game reads, by name: the update's copy over the game's (GameFiles::Path in the game)."""
    files = {}
    for folder in ([game] + ([update] if update else [])):
        for path in glob.glob(os.path.join(folder, pattern)):
            files[os.path.basename(path)] = path
    return files


def locate(game, wanted, update=None):
    """{program hash: (file, sha1 bytes or 20 zeros, footer offset)} for the wanted shaders found in the copy."""
    found = {}
    eboot = game_files(game, update, 'eboot.bin').get('eboot.bin')
    if eboot:
        for h, pos in footers(open(eboot, 'rb').read(), wanted).items():
            found[h] = ('eboot.bin', bytes(20), pos)
    farcs = sorted(game_files(game, update, '*.farc').values(),
                   key=lambda p: (not os.path.basename(p).startswith('patch'), os.path.basename(p)))
    for farc in farcs:
        name = os.path.basename(farc)
        with open(farc, 'rb') as f:
            f.seek(-8, 2)
            n, magic = struct.unpack('>I4s', f.read(8))
            if magic != b'FARC':
                continue
            f.seek(-8 - n * 28, 2)
            table = f.read(n * 28)
            for k in range(n):
                if len(found) == len(wanted):
                    return found
                sha1 = table[k * 28:k * 28 + 20]
                off, size = struct.unpack_from('>II', table, k * 28 + 20)
                f.seek(off)
                head = f.read(4)
                if not (head.endswith(b'b') and head[:3].isalpha()):  # binary LBP resources only
                    continue
                f.seek(off)
                data = unpack(f.read(size))
                for h, pos in footers(data, wanted.keys() - found.keys()).items():
                    found[h] = (name, sha1, pos)
        print(f'  {name}: {len(found)} of {len(wanted)} found', file=sys.stderr)
    return found


TRAILER_MAGIC = b'BLPSPVH1'  # video_core/cache_integrity.h: 8 bytes magic + u64 hash of the code
TRAILER_SIZE = 16


def strip_trailer(blob):
    """A meta without the code check's trailer the collecting build's cache added: the list holds
    the metadata only (the player's code is translated from their own files, so the collector's
    code hash would refuse it), and two caches' metas compare by their fields, not their code."""
    if len(blob) >= TRAILER_SIZE and blob[-TRAILER_SIZE:-TRAILER_SIZE + 8] == TRAILER_MAGIC:
        return blob[:-TRAILER_SIZE]
    return blob


MAGIC = b'LBPSLST3'
SRT_SIZE = 24  # shader_recompiler/ir/passes/srt.h PersistentSrtInfo: walker pointer, walker size, u32 flat size, pad


def strip_walker(blob):
    """The metadata without its SRT walker: the SRT info at the end with walker pointer and size 0 and its padding
    zero, the walker's code (x86 made from the shader's code) left out. The walker's length is the size field of
    the SRT info before it; exactly one length must fit, else the metadata is refused (ValueError). Zero bytes the
    writer left unused after it (serdes.h Grow: a vertex shader's fetch data) are left out too."""
    fits = []
    end = len(blob)
    for slack in range(0, 257):
        if slack and (end - slack < 0 or blob[end - slack] != 0):
            break  # slack is zeros only
        for w in range(0, end - slack - SRT_SIZE - 24 + 1):
            at = end - slack - w - SRT_SIZE
            pointer, size, flat, pad = struct.unpack_from('<QQII', blob, at)
            if size != w or not 16 <= flat < (1 << 16):
                continue
            if pointer or pad:
                continue  # written by a build that kept the walker's address or the padding (before 0.2.0-beta3)
            if w and blob[end - slack - 1] != 0xC3:  # a walker ends with ret
                continue
            fits.append((at, flat))
        if fits:
            break  # the least slack: more reads the info a byte or more off (its flat size 16 as 4096)
    if len(fits) != 1:
        raise ValueError(f'{len(fits)} places fit the SRT info')
    at, flat = fits[0]
    return blob[:at] + struct.pack('<QQII', 0, 0, flat, 0)


def shader_build(cache):
    """The shader build that wrote a cache folder (its build.bin, BB_SHADER_BUILD)."""
    path = os.path.join(cache, 'build.bin')
    build = open(path, 'rb').read() if os.path.isfile(path) else b''
    if not re.fullmatch(rb'[0-9a-f]{16}', build):
        sys.exit(f'{cache}: no shader build (build.bin): not a cache this game wrote')
    return build


def read_list(data):
    """The list's sections: (header dict, locations, metas, keys, sharps) as (name, blob) lists."""
    if data[:8] != MAGIC:
        raise ValueError(f'not a shader list ({data[:8]!r})')
    pos = 8

    def take(fmt):
        nonlocal pos
        values = struct.unpack_from(fmt, data, pos)
        pos += struct.calcsize(fmt)
        return values

    def string():
        (n,) = take('<H')
        return take(f'<{n}s')[0].decode()

    def blob():
        (n,) = take('<I')
        return take(f'<{n}s')[0]

    meta_version, binary_version, key_version = take('<III')
    (build,) = take('<16s')
    header = {'meta': meta_version, 'binary': binary_version, 'key': key_version, 'build': build.decode()}
    (n,) = take('<I')
    locations = []
    for _ in range(n):
        (h,) = take('<Q')
        f = string()
        sha1, footer = take('<20sI')
        locations.append((h, f, sha1, footer))
    metas = []
    for _ in range(take('<I')[0]):
        metas.append((string(), blob()))
    keys = []
    for _ in range(take('<I')[0]):
        keys.append((string(), blob()))
    sharps = []
    for _ in range(take('<I')[0]):
        sharps.append((f'{take("<Q")[0]:#018x}', blob()))
    if pos != len(data):
        raise ValueError(f'{len(data) - pos} bytes after the last section')
    return header, locations, metas, keys, sharps


def shader_code(data, footer, h):
    """A shader's code before its footer, as ShaderCode in vk_pipeline_serialization.cpp takes it (b'' if not)."""
    ok = lambda at: at + 24 <= len(data) and data[at:at + 7] == b'OrbShdr' and \
        struct.unpack_from('<Q', data, at + 16)[0] == h
    if not ok(footer):
        return b''
    length = 8
    while length <= footer and length <= (4 << 20):
        head0, head1 = struct.unpack_from('<II', data, footer - length)
        if head0 == 0xBEEB03FF and (head1 + 1) * 8 == length:
            code_bytes = struct.unpack_from('<I', data, footer + 8)[0] >> 8
            if code_bytes == 0 or code_bytes > length or code_bytes % 4:
                return b''
            return data[footer - length:footer - length + code_bytes]
        length += 8
    return b''


def check(args):
    """What the list holds, and that it holds no walker and (with --game) no run of the listed shaders' code."""
    data = open(args.check, 'rb').read()
    header, locations, metas, keys, sharps = read_list(data)
    size = lambda items: sum(len(b) for _, b in items)
    print(f'{args.check}: {len(data)} bytes, shader build {header["build"]}, meta/binary/key versions '
          f'{header["meta"]}/{header["binary"]}/{header["key"]}')
    print(f'  {len(locations)} shader locations (program hash, file name, resource SHA-1, footer offset)')
    print(f'  {len(metas)} shader metadata, {size(metas)} bytes')
    print(f'  {len(keys)} pipeline keys ({sum(1 for n, _ in keys if n.startswith("g_"))} graphics, '
          f'{sum(1 for n, _ in keys if n.startswith("c_"))} compute), {size(keys)} bytes')
    print(f'  {len(sharps)} vertex attribute V# sets, {size(sharps)} bytes')
    problems = 0
    for name, blob in metas:
        if blob[-SRT_SIZE:] != struct.pack('<QQII', 0, 0, struct.unpack_from('<I', blob, len(blob) - 8)[0], 0):
            print(f'  PROBLEM: {name}: its SRT info is not walker-free')
            problems += 1
    for name, blob in sharps:
        if len(blob) < 4 or len(blob) != 4 + struct.unpack_from('<I', blob)[0] * 20:
            print(f'  PROBLEM: {name}_vs: not count + 20-byte entries')
            problems += 1
    print(f'  every metadata ends with a walker-free SRT info: {"yes" if not problems else "NO"}')
    if args.game:
        found = {h: (f, sha1, pos) for h, f, sha1, pos in locations}  # grouped by file and resource
        windows, codes, missing = set(), 0, 0
        files, tables, source = game_files(args.game, args.update, '*'), {}, (None, b'')
        for h, (f, sha1, pos) in found.items():
            key = (f, sha1)
            if source[0] != key:  # the bytes holding it, as GameFiles::Source reads them
                with open(files[f], 'rb') as handle:
                    if sha1 == bytes(20):
                        source = (key, handle.read())
                    else:
                        if f not in tables:
                            handle.seek(-8, 2)
                            n = struct.unpack('>I', handle.read(4))[0]
                            handle.seek(-8 - n * 28, 2)
                            raw = handle.read(n * 28)
                            tables[f] = {raw[k * 28:k * 28 + 20]: struct.unpack_from('>II', raw, k * 28 + 20)
                                         for k in range(n)}
                        off, n = tables[f].get(sha1, (0, 0))
                        handle.seek(off)
                        source = (key, unpack(handle.read(n)) if n else b'')
            code = shader_code(source[1], pos, h)
            if not code:
                missing += 1
                continue
            codes += 1
            for i in range(0, len(code) - 15, 4):
                chunk = code[i:i + 16]
                if len(set(chunk)) >= 6:  # not runs of zeros or one repeated word
                    windows.add(chunk)
        hits = [i for i in range(len(data) - 15) if data[i:i + 16] in windows]
        print(f'  code check: {codes} listed shaders read from the game files ({missing} not readable), '
              f'{len(windows)} distinct 16-byte runs of their code; found in the list: {len(hits)}')
        problems += len(hits)
        for i in hits[:10]:
            print(f'  PROBLEM: code bytes at list offset {i}')
    return 1 if problems else 0


def main():
    if '--build-of' in sys.argv:
        data = open(sys.argv[sys.argv.index('--build-of') + 1], 'rb').read(36)
        if data[:8] != MAGIC:
            sys.exit('not a shader list of this format')
        print(data[20:36].decode())
        return
    if '--check' in sys.argv:
        parser = argparse.ArgumentParser()
        parser.add_argument('--check', required=True)
        parser.add_argument('--game')
        parser.add_argument('--update')
        sys.exit(check(parser.parse_args()))
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('game')
    parser.add_argument('caches', nargs='+')
    parser.add_argument('--update', help='the 1.28 update in a folder of its own')
    parser.add_argument('-o', '--out', default=os.path.join('out', 'lbp3-shaders.bin'))
    args = parser.parse_args()
    start = time.time()

    builds = {shader_build(cache) for cache in args.caches}
    if len(builds) > 1:
        sys.exit(f'The caches were written by different shader builds: {sorted(b.decode() for b in builds)}')
    (build,) = builds
    metas, keys, versions, sharps = {}, {}, set(), {}
    dropped = set()
    refused = 0
    for cache in args.caches:
        theirs = {}
        for path in glob.glob(os.path.join(cache, '*.meta')):
            blob = open(path, 'rb').read()
            name = os.path.basename(path)[:-5]
            if name.endswith('_vs'):  # a vertex shader's attribute V#s (RegisterAttribSharps)
                sharps.setdefault(name[:-3], blob)
                continue
            blob = strip_trailer(blob)
            try:
                blob = strip_walker(blob)
            except ValueError as error:
                print(f'  {name}: left out ({error})', file=sys.stderr)
                refused += 1
                continue
            versions.add(('meta',) + struct.unpack_from('<II', blob, 0))
            if name in metas and metas[name] != blob:
                dropped.add((cache, name))
                continue
            theirs[name] = blob
        for path in glob.glob(os.path.join(cache, '*.key')):
            blob = open(path, 'rb').read()
            versions.add(('key', struct.unpack_from('<I', blob, 0)[0]))
            keys.setdefault(os.path.basename(path)[:-4], (cache, blob))
        metas.update(theirs)
    if len({v for v in versions if v[0] == 'meta'}) > 1 or len({v for v in versions if v[0] == 'key'}) > 1:
        sys.exit(f'The caches were written by builds with different cache versions: {sorted(versions)}')
    (_, meta_version, binary_version), = [v for v in versions if v[0] == 'meta']
    (_, key_version), = [v for v in versions if v[0] == 'key']
    # A pipeline whose stage name lost to another cache's metadata is left out (its stages differ).
    keys = {name: blob for name, (cache, blob) in keys.items()
            if not any(c == cache and struct.pack('<Q', int(m, 16)) in blob for c, m in dropped)}

    # The program hash of each metadata's shader: in the .spv names (0x<hash>_<permutation>_v<version>.spv).
    programs = set()
    for cache in args.caches:
        for path in os.listdir(cache):
            m = re.match(r'(0x[0-9a-f]{16})_\d+_v\d+\.spv$', path)
            if m:
                programs.add(int(m.group(1), 16))
    print(f'{len(metas)} shader metadata, {len(keys)} pipelines, {len(programs)} programs; finding them in the game files',
          file=sys.stderr)
    found = locate(args.game, {h: None for h in programs}, args.update)
    print(f'{len(found)} of {len(programs)} programs found in the game files '
          f'({len(programs) - len(found)} are made in play and stay compiled in play)', file=sys.stderr)

    def s(text):
        raw = text.encode()
        return struct.pack('<H', len(raw)) + raw

    def b(blob):
        return struct.pack('<I', len(blob)) + blob

    # Metadata grouped by where its shader is (the game reads each resource once).
    order = {h: (f, sha1) for h, (f, sha1, _pos) in found.items()}

    def meta_program(blob):
        """The program hash in a metadata blob's Info: found by matching the known program hashes."""
        for h in programs:
            if struct.pack('<Q', h) in blob:
                return h
        return None

    meta_items = sorted(metas.items(), key=lambda kv: order.get(meta_program(kv[1]), ('~', b'')))
    out = bytearray(MAGIC)
    out += struct.pack('<III', meta_version, binary_version, key_version) + build
    out += struct.pack('<I', len(found))
    for h, (f, sha1, pos) in sorted(found.items(), key=lambda kv: (kv[1][0], kv[1][1], kv[1][2])):
        out += struct.pack('<Q', h) + s(f) + sha1 + struct.pack('<I', pos)
    out += struct.pack('<I', len(meta_items))
    for name, blob in meta_items:
        out += s(name) + b(blob)
    out += struct.pack('<I', len(keys))
    for name, blob in sorted(keys.items()):
        out += s(name) + b(blob)
    sharps = {name: blob for name, blob in sharps.items() if name in metas}
    out += struct.pack('<I', len(sharps))
    for name, blob in sorted(sharps.items()):
        out += struct.pack('<Q', int(name, 16)) + b(blob)
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    open(args.out, 'wb').write(out)
    print(f'{args.out}: {len(out) / 1024:.0f} KiB, shader build {build.decode()}, {len(meta_items)} metadata '
          f'({refused} left out), {len(keys)} pipelines, {time.time() - start:.0f} s', file=sys.stderr)


if __name__ == '__main__':
    main()
