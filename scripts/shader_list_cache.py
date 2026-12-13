"""A shader list from LBPPC's pipeline cache folders (user/cache/CUSA00473), and where the listed shaders are in the
game files. Standard library only.

Used by tools/shader_list.py (the list shipped in the package) and by the launcher's sharing
(launcher/shader_sharing.py: the player's contribution). The format and its checks are scripts/shader_list_format.py.

From a cache folder the list takes:
- each shader's metadata (<permutation hash>.meta) without the parts that are not settings: the SRT walker (x86 code
  the recompiler made from the shader's code), the writer's zero slack and the code check's trailer. The player's
  game makes the walker again when it translates the shader from its own files;
- each pipeline key (g_/c_<hash>.key), with the unused slots of its vertex input lists zeroed (the cache writes those
  arrays whole, with whatever memory was there);
- each vertex shader's attribute V#s (<permutation hash>_vs.meta);
- where each program is in the game files: the file, the SHA-1 of the archive resource holding it, the offset of the
  shader's footer. Found by reading the game files (locate), once per program.
Never the .spv files (translated code), never anything else in the folder.

A permutation name (program hash + index) is per cache: a name with different metadata (another identity) in two
caches keeps the first one's, and the later caches' pipelines that use it are left out.
"""
import glob
import os
import re
import struct
import zlib

import shader_list_format as F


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
        for path in glob.glob(os.path.join(glob.escape(str(folder)), pattern)):
            files[os.path.basename(path)] = path
    return files


def locate(game, wanted, update=None, progress=None, cancelled=lambda: False):
    """{program hash: (file, sha1 bytes or 20 zeros, footer offset)} for the wanted shaders found in the game files.
    Reads every binary resource of every archive until all are found (tens of seconds for the whole game)."""
    wanted = set(wanted)
    found = {}
    if not wanted:
        return found
    eboot = game_files(game, update, 'eboot.bin').get('eboot.bin')
    if eboot:
        with open(eboot, 'rb') as f:
            for h, pos in footers(f.read(), wanted).items():
                found[h] = ('eboot.bin', bytes(20), pos)
    farcs = sorted(game_files(game, update, '*.farc').values(),
                   key=lambda p: (not os.path.basename(p).startswith('patch'), os.path.basename(p)))
    for farc in farcs:
        name = os.path.basename(farc)
        if not F.FILE_NAME.match(name):
            continue
        with open(farc, 'rb') as f:
            f.seek(0, 2)
            size = f.tell()
            if size < 8:
                continue
            f.seek(-8, 2)
            n, magic = struct.unpack('>I4s', f.read(8))
            if magic != b'FARC' or n * 28 + 8 > size:
                continue
            f.seek(-8 - n * 28, 2)
            table = f.read(n * 28)
            for k in range(n):
                if len(found) == len(wanted) or cancelled():
                    return found
                sha1 = table[k * 28:k * 28 + 20]
                off, length = struct.unpack_from('>II', table, k * 28 + 20)
                f.seek(off)
                head = f.read(4)
                if not (head.endswith(b'b') and head[:3].isalpha()):  # binary LBP resources only
                    continue
                f.seek(off)
                data = unpack(f.read(length))
                for h, pos in footers(data, wanted - found.keys()).items():
                    found[h] = (name, sha1, pos)
        if progress:
            progress(f'{name}: {len(found)} of {len(wanted)} found')
    return found


def shader_build(cache):
    """The shader build that wrote a cache folder (its build.bin, BB_SHADER_BUILD), or '' if none."""
    path = os.path.join(cache, 'build.bin')
    try:
        with open(path, 'rb') as f:
            build = f.read(64)
    except OSError:
        return ''
    return build.decode() if F.BUILD.match(build) else ''


def canonical_key(blob):
    """A cache key blob with the unused slots of its vertex input lists and the key's trailing padding zeroed (the
    cache writes them whole, with whatever memory was there: two sessions' keys differed only in those 4 padding
    bytes, which held "LGVN"; the key's name, its hash, is of the zeroed key)."""
    if len(blob) < 8 + F.L['GraphicsPipelineKey'] or struct.unpack_from('<I', blob, 4)[0] != 0:
        return blob
    out = bytearray(blob)
    out[8 + F.L['GPK.prim_bits'] + 4:8 + F.L['GraphicsPipelineKey']] = bytes(
        F.L['GraphicsPipelineKey'] - F.L['GPK.prim_bits'] - 4)
    at = 8 + F.L['GraphicsPipelineKey']
    for size, elem in ((F.L['SS.vertex_attributes'], 16), (F.L['SS.vertex_bindings'], 12), (F.L['SS.divisors'], 8)):
        if at + size > len(out):
            return blob
        n = struct.unpack_from('<Q', out, at + size - 8)[0]
        if n <= 32:
            out[at + n * elem:at + size - 8] = bytes(size - 8 - n * elem)
        at += size
    return bytes(out)


def read_cache(cache, max_files=200000):
    """One cache folder: ({name: list-form meta}, {name: key}, {perm hash: V# set}, versions, left out count)."""
    metas, keys, sharps, versions, refused = {}, {}, {}, set(), 0
    names = os.listdir(cache)[:max_files]
    for entry in names:
        path = os.path.join(cache, entry)
        if entry.endswith('_vs.meta') and F.META_NAME.match(entry[:-8]):
            with open(path, 'rb') as f:
                sharps[int(entry[:-8], 16)] = f.read(4 + 20 * 32 + 1)
        elif entry.endswith('.meta') and F.META_NAME.match(entry[:-5]):
            with open(path, 'rb') as f:
                blob = f.read(F.MAX_META_BYTES + (1 << 20) + 1)
            try:
                info = F.parse_meta(blob, entry[:-5], cache=True)
            except (F.EntryError, struct.error):
                refused += 1
                continue
            versions.add(('meta',) + struct.unpack_from('<II', blob, 0))
            metas[entry[:-5]] = info.canonical
        elif entry.endswith('.key') and F.KEY_NAME.match(entry[:-4]):
            with open(path, 'rb') as f:
                blob = f.read(1 << 20)
            if len(blob) >= 8:
                versions.add(('key', struct.unpack_from('<I', blob, 0)[0]))
                keys[entry[:-4]] = canonical_key(blob)
    return metas, keys, sharps, versions, refused


class CacheError(ValueError):
    pass


def from_caches(caches, game=None, update=None, *, locations=None, progress=None, cancelled=lambda: False):
    """A checked ShaderList from cache folders (all written by the same shader build). locations: {program hash:
    (file, sha1, footer)} already known (a list the player has); the rest are looked for in the game files when game
    is given. Returns (ShaderList, report dict)."""
    builds = {shader_build(cache) for cache in caches}
    if '' in builds:
        raise CacheError('a cache folder without a shader build (build.bin): not one this game wrote')
    if len(builds) > 1:
        raise CacheError(f'the caches were written by different shader builds: {sorted(builds)}')
    (build,) = builds
    metas, keys, sharps, versions, dropped, refused = {}, {}, {}, set(), set(), 0
    for cache in caches:
        theirs_metas, theirs_keys, theirs_sharps, theirs_versions, theirs_refused = read_cache(cache)
        refused += theirs_refused
        versions |= theirs_versions
        for name, blob in theirs_metas.items():
            # The same entry is the same identity (shader_list_format.identity: two sessions' recordings of one
            # shader differ in their memory's addresses); the first cache's bytes are kept.
            if name in metas and F.identity('meta', name, metas[name]) != F.identity('meta', name, blob):
                dropped.add((cache, name))
                continue
            metas.setdefault(name, blob)
        for name, blob in theirs_keys.items():
            keys.setdefault(name, (cache, blob))
        for perm, blob in theirs_sharps.items():
            sharps.setdefault(perm, blob)
    meta_versions = {v[1:] for v in versions if v[0] == 'meta'}
    key_versions = {v[1] for v in versions if v[0] == 'key'}
    if len(meta_versions) > 1 or len(key_versions) > 1:
        raise CacheError(f'the caches hold entries of different cache versions: {sorted(versions)}')
    if not meta_versions or not key_versions:
        raise CacheError('the caches hold no shaders')
    (meta_version, binary_version), = meta_versions
    (key_version,) = key_versions
    # A pipeline whose stage name lost to another cache's metadata is left out (its stages differ).
    keys = {name: blob for name, (cache, blob) in keys.items()
            if not any(c == cache and struct.pack('<Q', int(m, 16)) in blob[8:56] for c, m in dropped)}

    lst = F.ShaderList((meta_version, binary_version, key_version), build)
    lst.metas = metas
    lst.keys = keys
    lst.sharps = sharps
    programs = {F.parse_meta(blob).pgm_hash for blob in metas.values()}
    known = {h: where for h, where in (locations or {}).items() if h in programs}
    if game:
        known.update(locate(game, programs - known.keys(), update, progress, cancelled))
    lst.locations = known
    # Through the same checks as any list: what a reader would refuse is not written.
    checked, left_out = F.read(F.write(lst))
    report = {'build': build, 'programs': len(programs), 'located': len(checked.locations), 'refused': refused,
              'left_out': len(left_out), 'disagreeing': len(dropped)}
    return checked, report


def located_in(data):
    """{program hash: (file, sha1, footer)} of a list's bytes (an installed list), {} if it is not usable."""
    try:
        lst, _ = F.read(data)
    except F.ListError:
        return {}
    return dict(lst.locations)


def shader_code(data, footer, h):
    """A shader's code before its footer, as ShaderCode in vk_pipeline_serialization.cpp takes it (b'' if not)."""
    def ok(at):
        return at + 24 <= len(data) and data[at:at + 7] == b'OrbShdr' and struct.unpack_from('<Q', data, at + 16)[0] == h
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


def spv_programs(cache):
    """Program hashes with translated code in a cache folder (0x<hash>_<permutation>_v<version>.spv names)."""
    out = set()
    for entry in os.listdir(cache):
        m = re.match(r'(0x[0-9a-f]{16})_\d+_v\d+\.spv$', entry)
        if m:
            out.add(int(m.group(1), 16))
    return out
