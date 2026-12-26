"""The shader list's file format (LBPSLST3): read, check, write. Standard library only.

A shader list holds which game shaders a PC used, with which settings, and which pipelines it built from them: the
identifiers and settings the game's pipeline cache keeps, never shader code (no SPIR-V, no game code, no SRT walker).
The player's own game translates every listed shader from their own game files (vk_pipeline_serialization.cpp,
InstallShaderList).

Lists now also come from other players (the launcher's opt-in sharing, server/linux/shader-lists on the server), so
everything here treats a list as hostile bytes: every count, length and offset is checked against what is left and
against a cap, every blob is parsed field by field with this shader build's layout (LAYOUT), and anything that does
not fit is refused (ListError for the file, EntryError for one entry). The game checks the same things again in C++
(video_core/shader_list.cpp) and more: it is the last word, this is the first filter.

Used by tools/shader_list.py (making the shipped list), launcher/shader_sharing.py (checking a downloaded list and
making the player's contribution) and the server kit, which keeps a byte-identical copy of this file
(server/linux/shader-lists/shader_list_format.py in the accounts worktree; its test checks the two are the same).

File layout (little-endian):
    "LBPSLST3", u32 meta version, u32 binary version, u32 pipeline key version, char[16] shader build,
    u32 n, n x location: u64 program hash, str file, u8[20] resource SHA-1 (zeros: the file itself), u32 footer offset
    u32 n, n x shader metadata: str name, blob
    u32 n, n x pipeline key: str name, blob
    u32 n, n x vertex attribute V# set: u64 permutation hash, blob
(str: u16 length + bytes; blob: u32 length + bytes.)
"""
import hashlib
import re
import struct
import zlib

FORMAT = 3  # the 3 of LBPSLST3; list.json's "format"
MAGIC = b'LBPSLST%d' % FORMAT

# Caps. A whole game's list is expected well under them (0.2.0-beta3's recorded route: 8.5 MB, 797 metadata, 857
# pipelines; a long session's cache about 1,200 / 1,300).
MAX_LIST_BYTES = 128 << 20   # a published list
MAX_UPLOAD_BYTES = 8 << 20   # one contribution (the upload protocol's cap), as a list file
MAX_GZIP_UPLOAD_BYTES = 2 << 20  # one contribution sent gzip-compressed (lists compress 20-40x)
MAX_LOCATIONS = 16384
MAX_METAS = 32768
MAX_KEYS = 65536
MAX_SHARPS = 32768
MAX_META_BYTES = 512 << 10   # the flattened user data is below 64 Ki dwords
MAX_SPIRV_WORDS = 16384      # the generated tessellation helpers of rect/quad lists (a few hundred words)
MAX_PERM_INDEX = 4096

# This shader build's cache blob layout (sizes and offsets of the C++ types, Windows x64 / Clang). The C++ test
# tests/test_shader_list.cpp checks every LAYOUT line against the real types; tests/test_shader_list_format.py checks
# that its numbers are these.
LAYOUT = {
    'Bindings': 8,
    'RuntimeInfo': 184,
    'RuntimeInfo.sw': 12,
    'RuntimeInfo.hw': 40,
    'FetchShaderData': 104,
    'VertexAttribute': 8,
    'VsAttribSpecialization': 12,
    'BufferSpecialization': 12,
    'ImageSpecialization': 24,
    'FMaskSpecialization': 8,
    'SamplerSpecialization': 1,
    'InfoPersistent': 7544,
    'InfoPersistent.images': 2472,
    'InfoPersistent.samplers': 6832,
    'InfoPersistent.fmasks': 7480,
    'InfoPersistent.pgm_hash': 7512,
    'InfoPersistent.hw_stage': 7528,
    'InfoPersistent.sw_stage': 7532,
    'buffers.size_at': 2464,
    'images.size_at': 6824,
    'samplers.size_at': 7472,
    'fmasks.size_at': 7496,
    'BufferResource': 44,
    'ImageResource': 68,
    'SamplerResource': 40,
    'FMaskResource': 2,
    'NUM_BUFFERS': 56,
    'NUM_IMAGES': 64,
    'NUM_SAMPLERS': 16,
    'NUM_FMASKS': 8,
    'PersistentSrtInfo': 24,
    'GraphicsPipelineKey': 352,
    'GPK.vertex_buffer_formats': 48,
    'GPK.patch_control_points': 176,
    'GPK.num_color_attachments': 180,
    'GPK.color_buffers': 184,
    'GPK.blend_controls': 248,
    'GPK.write_masks': 280,
    'GPK.logic_op': 316,
    'GPK.num_samples': 320,
    'GPK.depth_samples': 321,
    'GPK.color_samples': 322,
    'GPK.motion_vectors': 336,
    'GPK.depth_bits': 340,
    'GPK.prim_bits': 344,
    'SS.vertex_attributes': 520,
    'SS.vertex_bindings': 392,
    'SS.divisors': 264,
    'SS.multisampling': 48,
    'MaxShaderStages': 6,
    'NumScalarRegs': 104,
    'NumShaderUserData': 16,
}
L = LAYOUT

HW_FRAGMENT, HW_VERTEX, HW_COMPUTE = 0, 1, 6
SW_FRAGMENT, SW_VERTEX, SW_COMPUTE = 0, 3, 5
# The stages a list may hold: the ones the game translates from the files alone (TranslateRecorded). A geometry
# stage's runtime info even holds a pointer (its copy shader).
STAGES = {(SW_FRAGMENT, HW_FRAGMENT), (SW_VERTEX, HW_VERTEX), (SW_COMPUTE, HW_COMPUTE)}
PRIM_TYPES = {1, 2, 3, 4, 5, 6, 9, 10, 11, 12, 13, 17, 18, 19, 20, 21}
RECT_QUAD = {17, 19}
BLEND_FACTORS = set(range(0, 11)) | set(range(13, 21))
LOGIC_OPS = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x5a, 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff}
SAMPLES = {1, 2, 4, 8, 16}
DEPTH = {(0, 0), (0, 1), (1, 0), (1, 1), (3, 0), (3, 1)}  # (z format, stencil format) the game has a format for
VK_MULTISAMPLE_STATE = 24  # VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO
VK_LAST_CORE_FORMAT = 184  # VK_FORMAT_ASTC_12x12_SRGB_BLOCK
META_NAME = re.compile(r'0x[0-9a-f]{16}\Z')
KEY_NAME = re.compile(r'[gc]_0x[0-9a-f]{16}\Z')
FILE_NAME = re.compile(r'(?:eboot\.bin|[A-Za-z0-9_]{1,48}\.farc)\Z')
BUILD = re.compile(rb'[0-9a-f]{16}\Z')
TRAILER_MAGIC = b'BLPSPVH1'  # video_core/cache_integrity.h: the code check's trailer on cache metas
MASK64 = (1 << 64) - 1


class ListError(ValueError):
    """The file is not a shader list this build can use (its structure, version, build or size)."""


class EntryError(ValueError):
    """One entry of a list is not acceptable (the rest of the list may be)."""


def perm_hash(pgm_hash, index):
    """CachePairing::PermHash: common/hash.h HashCombine(program, index), 64-bit."""
    return pgm_hash ^ ((index + 0x9e3779b9 + ((pgm_hash << 12) & MASK64) + (pgm_hash >> 4)) & MASK64)


class Reader:
    def __init__(self, data, pos=0, end=None):
        self.data, self.pos, self.end = data, pos, len(data) if end is None else end

    def left(self):
        return self.end - self.pos

    def take(self, n):
        if n < 0 or n > self.left():
            raise EntryError(f'{n} bytes wanted at {self.pos}, {self.left()} left')
        chunk = self.data[self.pos:self.pos + n]
        self.pos += n
        return chunk

    def u(self, fmt):
        return struct.unpack(fmt, self.take(struct.calcsize(fmt)))


class MetaInfo:
    """What the checks found in one shader metadata blob."""
    __slots__ = ('perm_hash', 'perm_idx', 'pgm_hash', 'sw', 'hw', 'attributes', 'flat_dw', 'canonical')


def _zeros(blob):
    return not blob.strip(b'\0')


def _check_runtime_info(ri):
    """RuntimeInfo (184 bytes): the stage pair, and the stage's own fields where the game indexes or switches on
    them. Returns (sw, hw)."""
    sw, hw = struct.unpack_from('<II', ri, 0)
    if (sw, hw) not in STAGES:
        raise EntryError(f'stage {sw}/{hw} is not one a list may hold')
    s, h = L['RuntimeInfo.sw'], L['RuntimeInfo.hw']
    props = struct.unpack_from('<I', ri, 8)[0]
    if (props >> 16) & 31 > L['NumShaderUserData']:
        raise EntryError('user data count')
    if hw == HW_VERTEX:
        _step0, _step1, vsgpr, isgpr = struct.unpack_from('<IIHH', ri, s)
        if vsgpr > L['NumScalarRegs'] or isgpr > L['NumScalarRegs'] or ri[s + 12] > 1:
            raise EntryError('vertex runtime info out of range')
        num_outputs = struct.unpack_from('<I', ri, h)[0]
        outputs = ri[h + 4:h + 16]
        if num_outputs > 3 or max(outputs) > 22 or ri[h + 16] > 1 or ri[h + 17] > 1 or ri[h + 24] != 0:
            raise EntryError('vertex outputs out of range (or motion vectors)')
    elif hw == HW_FRAGMENT:
        num_inputs = struct.unpack_from('<I', ri, h + 8)[0]
        bits = struct.unpack_from('<I', ri, h + 140)[0]
        if num_inputs > 32 or (bits >> 4) & 0xff not in SAMPLES or bits & 0xf > 9:
            raise EntryError('fragment runtime info out of range')
        for k in range(8):
            cb = struct.unpack_from('<I', ri, h + 76 + 8 * k)[0]
            if (cb >> 13) & 0xf > 9 or max(ri[h + 80 + 8 * k:h + 84 + 8 * k]) > 7:
                raise EntryError('fragment color buffer out of range')
    else:
        shared, x, y, z = struct.unpack_from('<IIII', ri, h)
        if not (1 <= x <= 1024 and 1 <= y <= 1024 and 1 <= z <= 64 and x * y * z <= 1024) or shared > 65536 or \
                max(ri[h + 16:h + 19]) > 1:
            raise EntryError('compute workgroup out of range')
    return sw, hw


def _vector(r, elem, cap, what):
    (n,) = r.u('<Q')
    if n > cap or n * elem > r.left():
        raise EntryError(f'{what}: {n} entries')
    return n, r.take(n * elem)


def parse_meta(blob, name=None, *, cache=False):
    """A shader metadata blob, field by field (LoadShaderMeta's order). In a list (cache=False) it must end with a
    walker-free SRT info and nothing after it. From a cache folder (cache=True) the walker, the writer's zero slack
    and the code check's trailer may follow; parse_meta then returns the list form in .canonical."""
    if len(blob) > MAX_META_BYTES + (1 << 20 if cache else 0):
        raise EntryError(f'{len(blob)} bytes')
    r = Reader(blob)
    out = MetaInfo()
    _meta_version, _binary_version, out.perm_hash, out.perm_idx = r.u('<IIQQ')
    if out.perm_idx >= MAX_PERM_INDEX:
        raise EntryError(f'permutation index {out.perm_idx}')
    if name is not None and name != f'0x{out.perm_hash:016x}':
        raise EntryError('its name is not its permutation hash')
    unified, buffers = r.u('<II')
    if unified > 256 or buffers > 256:
        raise EntryError('binding start out of range')
    ri = r.take(L['RuntimeInfo'])
    out.sw, out.hw = _check_runtime_info(ri)
    (n,) = r.u('<Q')
    if n != 128 or r.take(128).strip(b'01'):
        raise EntryError('resource bitset is not 128 binary digits')
    (fetch,) = r.u('<Q')
    out.attributes = 0
    if fetch:
        if fetch != L['FetchShaderData'] or out.sw != SW_VERTEX:
            raise EntryError('fetch shader data where none can be')
        size, vo, io = r.u('<Ibb')
        out.attributes, attrs = _vector(r, L['VertexAttribute'], 32, 'fetch attributes')
        if not size or not -1 <= vo < L['NumScalarRegs'] or not -1 <= io < L['NumScalarRegs']:
            raise EntryError('fetch shader data out of range')
        for k in range(out.attributes):
            dest, count, sgpr, _dword, inst = attrs[8 * k:8 * k + 5]
            # sgpr_base indexes the stage's user data when a draw reads the attribute's V#.
            if not 1 <= count <= 4 or dest + count > 256 or sgpr >= L['NumShaderUserData'] or inst > 3:
                raise EntryError('fetch attribute out of range')
    vs_attribs, specs = _vector(r, L['VsAttribSpecialization'], 32, 'vertex attribute specializations')
    if vs_attribs not in (0, out.attributes):
        raise EntryError('vertex attribute specializations do not match the attributes')
    if any(specs[12 * k + 4] > 2 for k in range(vs_attribs)):
        raise EntryError('vertex attribute number class')
    counts = []
    for what, cap in (('BufferSpecialization', 'NUM_BUFFERS'), ('ImageSpecialization', 'NUM_IMAGES'),
                      ('FMaskSpecialization', 'NUM_FMASKS'), ('SamplerSpecialization', 'NUM_SAMPLERS')):
        counts.append(_vector(r, L[what], L[cap], what)[0])
    info = r.take(L['InfoPersistent'])
    lists = (('buffers', 0, 'BufferResource', 'NUM_BUFFERS'),
             ('images', L['InfoPersistent.images'], 'ImageResource', 'NUM_IMAGES'),
             ('fmasks', L['InfoPersistent.fmasks'], 'FMaskResource', 'NUM_FMASKS'),
             ('samplers', L['InfoPersistent.samplers'], 'SamplerResource', 'NUM_SAMPLERS'))
    for (what, at, elem, cap), spec_count in zip(lists, counts):
        n = struct.unpack_from('<Q', info, L[f'{what}.size_at'])[0]
        if n > L[cap] or n != spec_count:
            raise EntryError(f'{what}: {n} resources, {spec_count} specializations')
        # The writer copies the resources into zeroed memory (Info::Serialize): slots past the count are zero.
        if not _zeros(info[at + n * L[elem]:at + L[cap] * L[elem]]):
            raise EntryError(f'{what}: data in unused slots')
    out.pgm_hash = struct.unpack_from('<Q', info, L['InfoPersistent.pgm_hash'])[0]
    if struct.unpack_from('<II', info, L['InfoPersistent.hw_stage']) != (out.hw, out.sw):
        raise EntryError('stages of the info and the runtime info differ')
    if perm_hash(out.pgm_hash, out.perm_idx) != out.perm_hash:
        raise EntryError('permutation hash is not its program and index')
    out.flat_dw, _flat = _vector(r, 4, 0xffff, 'flattened user data')
    srt_at = r.pos
    walker, walker_size, flat, pad = r.u('<QQII')
    if not 16 <= flat < (1 << 16) or flat != out.flat_dw:
        raise EntryError('flattened user data size')
    if cache:
        r.take(walker_size)
        rest = blob[r.pos:]
        if len(rest) >= 16 and rest[-16:-8] == TRAILER_MAGIC:
            rest = rest[:-16]
        if not _zeros(rest):
            raise EntryError('bytes after the walker')
        out.canonical = blob[:srt_at] + struct.pack('<QQII', 0, 0, flat, 0)
    else:
        if walker or walker_size or pad:
            raise EntryError('holds an SRT walker (code)')
        if r.left():
            raise EntryError(f'{r.left()} bytes after its end')
        out.canonical = blob
    return out


def parse_key(name, blob, metas):
    """A pipeline key blob (RegisterPipelineData's layout). metas: {permutation hash: MetaInfo} of the list; every
    stage it names must be there, at its stage. The game checks more (formats, and the key's hash is its name)."""
    r = Reader(blob)
    _version, compute = r.u('<II')
    if compute not in (0, 1) or name[0] != 'gc'[compute]:
        raise EntryError('kind')
    if compute:
        (value,) = r.u('<Q')
        meta = metas.get(value)
        if r.left() or name != f'c_0x{value:016x}' or not meta or meta.sw != SW_COMPUTE:
            raise EntryError('compute key does not name a listed compute shader')
        return [value]
    key = r.take(L['GraphicsPipelineKey'])
    stages = struct.unpack_from('<6Q', key, 0)
    used = [h for h in stages if h]
    for stage, h in enumerate(stages):
        if h and (h not in metas or metas[h].sw != stage):
            raise EntryError(f'stage {stage} is not a listed shader of that stage')
    if not used or any(stages[s] for s in (1, 2, 4, 5)):
        raise EntryError('stages a list may not hold')
    patch, colors = struct.unpack_from('<II', key, L['GPK.patch_control_points'])
    motion = struct.unpack_from('<I', key, L['GPK.motion_vectors'])[0]
    logic = struct.unpack_from('<I', key, L['GPK.logic_op'])[0]
    depth = key[L['GPK.depth_bits']]
    prim = key[L['GPK.prim_bits']]
    if patch or colors > 8 or motion or logic not in LOGIC_OPS:
        raise EntryError('key out of range (tessellation, attachments, motion vectors or logic op)')
    if max(struct.unpack_from('<32I', key, L['GPK.vertex_buffer_formats'])) > VK_LAST_CORE_FORMAT:
        raise EntryError('vertex buffer format')
    if (depth & 3, (depth >> 2) & 1) not in DEPTH or prim & 0x1f not in PRIM_TYPES or (prim >> 5) & 3 > 2:
        raise EntryError('key depth format or primitive out of range')
    if not _zeros(key[L['GPK.prim_bits'] + 4:]):
        raise EntryError('data in the key\'s padding')
    if key[L['GPK.num_samples']] not in SAMPLES or key[L['GPK.depth_samples']] not in SAMPLES or \
            any(s not in SAMPLES | {0} for s in key[L['GPK.color_samples']:L['GPK.color_samples'] + 8]):
        raise EntryError('sample counts')
    for k in range(colors):
        blend = struct.unpack_from('<I', key, L['GPK.blend_controls'] + 4 * k)[0]
        factors = (blend & 31, (blend >> 8) & 31, (blend >> 16) & 31, (blend >> 24) & 31)
        if any(f not in BLEND_FACTORS for f in factors) or (blend >> 5) & 7 > 4 or (blend >> 21) & 7 > 4:
            raise EntryError('blend state out of range')
        if struct.unpack_from('<I', key, L['GPK.write_masks'] + 4 * k)[0] > 15:
            raise EntryError('write mask')
    for kind, size, elem in (('attributes', L['SS.vertex_attributes'], 16),
                             ('bindings', L['SS.vertex_bindings'], 12), ('divisors', L['SS.divisors'], 8)):
        part = r.take(size)
        n = struct.unpack_from('<Q', part, size - 8)[0]
        if n > 32 or not _zeros(part[n * elem:size - 8]):
            raise EntryError('vertex input description')
        for k in range(n):
            if kind == 'attributes':
                location, binding, fmt, _offset = struct.unpack_from('<4I', part, 16 * k)
                bad = location >= 32 or binding >= 32 or fmt > VK_LAST_CORE_FORMAT
            elif kind == 'bindings':
                binding, stride, rate = struct.unpack_from('<3I', part, 12 * k)
                bad = binding >= 32 or stride > 4096 or rate > 1
            else:
                bad = struct.unpack_from('<I', part, 8 * k)[0] >= 32
            if bad:
                raise EntryError(f'vertex input {kind} out of range')
    ms = r.take(L['SS.multisampling'])
    stype, pnext, flags, samples, shading, min_shading, mask, a2c, a2o = struct.unpack('<I4xQIIIfQII', ms)
    if stype != VK_MULTISAMPLE_STATE or pnext or flags or mask or samples not in SAMPLES or shading > 1 or \
            a2c > 1 or a2o > 1 or not 0.0 <= min_shading <= 1.0:
        raise EntryError('multisample state (pointers, or out of range)')
    for _ in ('tcs', 'tes'):
        n, code = _vector(r, 4, MAX_SPIRV_WORDS, 'tessellation helper')
        if n and (prim & 0x1f not in RECT_QUAD or code[:4] != b'\x03\x02\x23\x07'):
            raise EntryError('tessellation helper code where none can be')
    if r.left():
        raise EntryError(f'{r.left()} bytes after its end')
    return used


def parse_sharps(perm, blob, metas):
    """A vertex shader's attribute V#s: u32 count, count x (u32 key, 16 bytes)."""
    meta = metas.get(perm)
    if not meta or meta.sw != SW_VERTEX:
        raise EntryError('not a listed vertex shader')
    if len(blob) < 4:
        raise EntryError('short')
    (count,) = struct.unpack_from('<I', blob, 0)
    if count > 32 or len(blob) != 4 + 20 * count:
        raise EntryError('not count + 20-byte entries')
    return count


class ShaderList:
    """A parsed, checked list: header, {program hash: (file, sha1, footer)}, {name: blob} metas and keys,
    {permutation hash: blob} attribute V# sets."""

    def __init__(self, versions=(0, 0, 0), build=''):
        self.versions, self.build = tuple(versions), build
        self.locations, self.metas, self.keys, self.sharps = {}, {}, {}, {}

    def counts(self):
        return {'locations': len(self.locations), 'metas': len(self.metas), 'keys': len(self.keys),
                'sharps': len(self.sharps)}

    def entries(self):
        """Every entry as (kind, name, bytes): what an upload record and the server count by."""
        for h, (f, sha1, footer) in self.locations.items():
            yield 'location', f'0x{h:016x}', f.encode() + b'\0' + sha1 + struct.pack('<I', footer)
        for kind, items in (('meta', self.metas), ('key', self.keys)):
            for name, blob in items.items():
                yield kind, name, blob
        for perm, blob in self.sharps.items():
            yield 'sharps', f'0x{perm:016x}', blob


def read(data, *, max_bytes=MAX_LIST_BYTES, build=None, strict=False):
    """The list in `data`. Raises ListError when the file as a whole is unusable. An entry that fails its checks is
    left out (strict=True: ListError instead); returns (ShaderList, [(kind, name, reason) left out])."""
    if len(data) > max_bytes:
        raise ListError(f'{len(data)} bytes, more than {max_bytes}')
    if len(data) < 36 or data[:8] != MAGIC:
        raise ListError('not a shader list of format %d' % FORMAT)
    r = Reader(data, 8)
    versions = r.u('<III')
    list_build = r.take(16)
    if not BUILD.match(list_build):
        raise ListError('no shader build in the header')
    if build is not None and list_build.decode() != build:
        raise ListError(f'for shader build {list_build.decode()}, not {build}')
    out = ShaderList(versions, list_build.decode())
    left_out = []

    def count(cap, smallest):
        try:
            (n,) = r.u('<I')
        except EntryError as error:
            raise ListError(str(error)) from None
        if n > cap or n * smallest > r.left():
            raise ListError(f'a section of {n} entries')
        return n

    def drop(kind, name, why):
        if strict:
            raise ListError(f'{kind} {name}: {why}')
        left_out.append((kind, name, why))

    try:
        raw_locations = []
        for _ in range(count(MAX_LOCATIONS, 8 + 2 + 20 + 4)):
            (h,) = r.u('<Q')
            (n,) = r.u('<H')
            f = r.take(n)
            sha1, footer = r.u('<20sI')
            raw_locations.append((h, f, sha1, footer))
        sections = []
        for cap in (MAX_METAS, MAX_KEYS):
            items = []
            for _ in range(count(cap, 2 + 4)):
                (n,) = r.u('<H')
                name = r.take(n)
                (n,) = r.u('<I')
                items.append((name, r.take(n)))
            sections.append(items)
        raw_sharps = []
        for _ in range(count(MAX_SHARPS, 8 + 4)):
            (perm,) = r.u('<Q')
            (n,) = r.u('<I')
            raw_sharps.append((perm, r.take(n)))
    except EntryError as error:
        raise ListError(f'damaged: {error}') from None
    if r.left():
        raise ListError(f'{r.left()} bytes after the last section')

    infos = {}
    for raw_name, blob in sections[0]:
        name = raw_name.decode('ascii', 'replace')
        try:
            if not META_NAME.match(name) or name in out.metas:
                raise EntryError('name')
            if struct.unpack_from('<II', blob, 0) != versions[:2]:
                raise EntryError('versions differ from the header')
            info = parse_meta(blob, name)
        except (EntryError, struct.error) as error:
            drop('meta', name, str(error))
            continue
        out.metas[name] = blob
        infos[info.perm_hash] = info
    programs = {info.pgm_hash for info in infos.values()}
    for h, f, sha1, footer in raw_locations:
        name = f.decode('ascii', 'replace')
        if not FILE_NAME.match(name) or h in out.locations or (name == 'eboot.bin') != (sha1 == bytes(20)):
            drop('location', f'0x{h:016x}', 'file name')
        elif h not in programs:
            drop('location', f'0x{h:016x}', 'no listed shader of this program')
        else:
            out.locations[h] = (name, sha1, footer)
    for raw_name, blob in sections[1]:
        name = raw_name.decode('ascii', 'replace')
        try:
            if not KEY_NAME.match(name) or name in out.keys:
                raise EntryError('name')
            if len(blob) < 8 or struct.unpack_from('<I', blob, 0)[0] != versions[2]:
                raise EntryError('version differs from the header')
            parse_key(name, blob, infos)
        except (EntryError, struct.error) as error:
            drop('key', name, str(error))
            continue
        out.keys[name] = blob
    for perm, blob in raw_sharps:
        try:
            if perm in out.sharps:
                raise EntryError('twice')
            parse_sharps(perm, blob, infos)
        except EntryError as error:
            drop('sharps', f'0x{perm:016x}', str(error))
            continue
        out.sharps[perm] = blob
    return out, left_out


def meta_program(blob):
    """The program hash of a metadata blob (None if it does not pass the checks)."""
    try:
        return parse_meta(blob).pgm_hash
    except (EntryError, struct.error):
        return None


def write(lst):
    """The list as bytes, in a fixed order (the same list always gives the same bytes): locations by place in the
    game files, metadata grouped by where their program is (the game reads each archive resource once), keys and
    V# sets by name."""
    def s(text):
        raw = text.encode()
        return struct.pack('<H', len(raw)) + raw

    def b(blob):
        return struct.pack('<I', len(blob)) + blob

    out = bytearray(MAGIC)
    out += struct.pack('<III', *lst.versions) + lst.build.encode()
    out += struct.pack('<I', len(lst.locations))
    for h, (f, sha1, footer) in sorted(lst.locations.items(), key=lambda kv: (kv[1], kv[0])):
        out += struct.pack('<Q', h) + s(f) + sha1 + struct.pack('<I', footer)
    order = {h: where for h, where in lst.locations.items()}
    last = ('~', b'\xff' * 20, 0xffffffff)
    metas = sorted(lst.metas.items(), key=lambda kv: (order.get(meta_program(kv[1]), last), kv[0]))
    out += struct.pack('<I', len(metas))
    for name, blob in metas:
        out += s(name) + b(blob)
    out += struct.pack('<I', len(lst.keys))
    for name, blob in sorted(lst.keys.items()):
        out += s(name) + b(blob)
    out += struct.pack('<I', len(lst.sharps))
    for perm, blob in sorted(lst.sharps.items()):
        out += struct.pack('<Q', perm) + b(blob)
    return bytes(out)


def identity(kind, name, data):
    """What makes two players' entries the same entry (hex SHA-256), for the server's contributor count and the
    launcher's record of what it uploaded. Entries are compared byte for byte except where a recording holds that
    session's memory: two cold caches of the same route (0.2.1 test) agreed on 404 specializations, but only 9 of
    their metadata blobs and 8 of 51 attribute V# sets were byte-identical. What differed was only
    - the flattened user data's values (1-11 dwords each: guest addresses of buffers and tables, sizes), and
    - the V#s' base addresses (dword 0, the low 12 bits of dword 1) and record counts (dword 2).
    Neither decides the code: the game reuses one translation for every draw whose specialization (in the metadata,
    compared here) is the same, whatever those values, and it checks a listed shader's specialization against the
    one its own translation gives. So the values are left out of the identity (their count stays in), and the
    server publishes one contributor's values (shader_lists_store.py)."""
    if kind == 'meta' and len(data) >= 24 + 8:
        flat = struct.unpack_from('<I', data, len(data) - 8)[0]
        at = len(data) - 24 - 4 * flat
        if flat <= 0xffff and at >= 8 and struct.unpack_from('<Q', data, at - 8)[0] == flat:
            data = data[:at] + bytes(4 * flat) + data[len(data) - 24:]
    elif kind == 'sharps' and len(data) >= 4:
        count = struct.unpack_from('<I', data, 0)[0]
        if len(data) == 4 + 20 * count:
            out = bytearray(data)
            for k in range(count):
                key, _base, dword1, _records, dword3 = struct.unpack_from('<5I', data, 4 + 20 * k)
                struct.pack_into('<5I', out, 4 + 20 * k, key, 0, dword1 & 0xfffff000, 0, dword3)
            data = bytes(out)
    return hashlib.sha256(kind.encode() + b'\0' + name.encode() + b'\0' + data).hexdigest()


def gunzip_limited(data, limit=MAX_UPLOAD_BYTES):
    """A gzip body (one member) unpacked to at most `limit` bytes, never more in memory than that: a body that would
    unpack larger (a zip bomb), is damaged or has bytes after its end raises ListError."""
    inflate = zlib.decompressobj(16 + zlib.MAX_WBITS)
    try:
        out = inflate.decompress(data, limit + 1)
    except zlib.error as error:
        raise ListError(f'not gzip: {error}') from None
    if len(out) > limit or inflate.unconsumed_tail:
        raise ListError(f'unpacks to more than {limit} bytes')
    if not inflate.eof or inflate.unused_data:
        raise ListError('the gzip data is cut short or has bytes after its end')
    return out


def header_build(data):
    """The shader build a list's header names ('' if it is not a list of this format)."""
    if len(data) >= 36 and data[:8] == MAGIC and BUILD.match(data[20:36]):
        return data[20:36].decode()
    return ''
