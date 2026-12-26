"""Synthetic shader cache entries for the Python shader list tests (no game data): metadata and pipeline keys laid
out as this build's cache writes them (scripts/shader_list_format.py LAYOUT; the C++ side builds the same in
tests/test_shader_list.cpp)."""
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'scripts'))
import shader_list_format as F  # noqa: E402

L = F.LAYOUT
VERSIONS = (11, 22, 9)
BUILD = '0123456789abcdef'
FRAGMENT, VERTEX, COMPUTE = (F.SW_FRAGMENT, F.HW_FRAGMENT), (F.SW_VERTEX, F.HW_VERTEX), (F.SW_COMPUTE, F.HW_COMPUTE)
TRAILER = F.TRAILER_MAGIC


def meta(stage, pgm, idx, attributes=0, walker=b'', slack=0, trailer=None, flat=16, address=0):
    """A shader metadata blob; with walker/slack/trailer as a cache file holds it."""
    sw, hw = stage
    perm = F.perm_hash(pgm, idx)
    out = bytearray(struct.pack('<IIQQ', VERSIONS[0], VERSIONS[1], perm, idx))
    out += bytes(L['Bindings'])
    ri = bytearray(L['RuntimeInfo'])
    struct.pack_into('<II', ri, 0, sw, hw)
    h = L['RuntimeInfo.hw']
    if hw == F.HW_FRAGMENT:
        struct.pack_into('<I', ri, h + 140, 1 << 4)  # num_samples 1
    elif hw == F.HW_COMPUTE:
        struct.pack_into('<III', ri, h + 4, 64, 1, 1)
    out += ri
    out += struct.pack('<Q', 128) + bytes(0x31 if i % 3 == 0 else 0x30 for i in range(128))
    if attributes:
        out += struct.pack('<QIbbQ', L['FetchShaderData'], 64, -1, -1, attributes)
        for i in range(attributes):
            out += bytes([4 * i, 4, 2, 4 * i, 0, 0, 0, 0])
    else:
        out += struct.pack('<Q', 0)
    out += struct.pack('<Q', attributes) + bytes(L['VsAttribSpecialization'] * attributes)
    out += struct.pack('<QQQQ', 0, 0, 0, 0)
    info = bytearray(L['InfoPersistent'])
    struct.pack_into('<Q', info, L['InfoPersistent.pgm_hash'], pgm)
    struct.pack_into('<II', info, L['InfoPersistent.hw_stage'], hw, sw)
    out += info
    # The flattened user data: dword 2 a guest address (each session's own), the rest settings.
    out += struct.pack('<Q', flat) + b''.join(struct.pack('<I', 0x10000000 + address if i == 2 else i)
                                              for i in range(flat))
    out += struct.pack('<QQII', 0, len(walker), flat, 0) + walker + bytes(slack)
    if trailer is not None:
        out += TRAILER + struct.pack('<Q', trailer)
    return bytes(out), perm


def graphics_key(fragment, vertex, garbage=False):
    """A graphics pipeline key blob; garbage: the unused vertex input slots and the padding hold old memory, as
    cache files do."""
    key = bytearray(L['GraphicsPipelineKey'])
    struct.pack_into('<6Q', key, 0, fragment, 0, 0, vertex, 0, 0)
    struct.pack_into('<I', key, L['GPK.num_color_attachments'], 1)
    struct.pack_into('<I', key, L['GPK.color_buffers'], 10)
    struct.pack_into('<I', key, L['GPK.write_masks'], 0xf)
    struct.pack_into('<I', key, L['GPK.logic_op'], 0xcc)
    key[L['GPK.num_samples']] = 1
    key[L['GPK.depth_samples']] = 1
    key[L['GPK.depth_bits']] = 3
    key[L['GPK.prim_bits']] = 4 | (2 << 5)
    if garbage:  # the key's trailing padding as a cache file has it (old memory: "LGVN" in a real one)
        key[L['GPK.prim_bits'] + 4:] = b'\xcd' * (len(key) - L['GPK.prim_bits'] - 4)
    attrs = bytearray(b'\xcd' * L['SS.vertex_attributes'] if garbage else L['SS.vertex_attributes'])
    attrs[:16] = struct.pack('<4I', 0, 0, 109, 0)
    struct.pack_into('<Q', attrs, len(attrs) - 8, 1)
    binds = bytearray(L['SS.vertex_bindings'])
    binds[:12] = struct.pack('<3I', 0, 16, 0)
    struct.pack_into('<Q', binds, len(binds) - 8, 1)
    divs = bytearray(L['SS.divisors'])
    ms = struct.pack('<I4xQIIIfQII', F.VK_MULTISAMPLE_STATE, 0, 0, 1, 0, 0.0, 0, 0, 0)
    blob = struct.pack('<II', VERSIONS[2], 0) + bytes(key) + bytes(attrs) + bytes(binds) + bytes(divs) + ms + \
        struct.pack('<QQ', 0, 0)
    name = 'g_0x%016x' % ((fragment * 31 + vertex) & F.MASK64)
    return name, blob


def compute_key(perm):
    return 'c_0x%016x' % perm, struct.pack('<IIQ', VERSIONS[2], 1, perm)


def sharps(count=2, address=0):
    """V#s: base address (dword 0, low bits of dword 1: each session's own), stride, records, format."""
    return struct.pack('<I', count) + b''.join(struct.pack('<I4I', 2 << 8 | 4 * i, 0x20000000 + address + i,
                                                           (16 << 16) | (address >> 32 & 0xfff), 100 + address % 7,
                                                           0x7f) for i in range(count))


PROGRAMS = {'fragment': 0x1111222233334444, 'vertex': 0x5555666677778888, 'compute': 0x9999aaaabbbbcccc}


def sample_list(address=0):
    """A valid list: a fragment, a vertex (two fetch attributes) and a compute shader, a graphics and a compute key,
    two locations, one V# set. address: where this session's memory put things (another player's recording of the
    same shaders has other addresses)."""
    lst = F.ShaderList(VERSIONS, BUILD)
    f, fp = meta(FRAGMENT, PROGRAMS['fragment'], 0, address=address)
    v, vp = meta(VERTEX, PROGRAMS['vertex'], 1, attributes=2, address=address)
    c, cp = meta(COMPUTE, PROGRAMS['compute'], 0, address=address)
    for blob, perm in ((f, fp), (v, vp), (c, cp)):
        lst.metas['0x%016x' % perm] = blob
    name, blob = graphics_key(fp, vp)
    lst.keys[name] = blob
    name, blob = compute_key(cp)
    lst.keys[name] = blob
    lst.locations[PROGRAMS['fragment']] = ('base_001.farc', b'\xab' * 20, 1234)
    lst.locations[PROGRAMS['vertex']] = ('eboot.bin', bytes(20), 99)
    lst.sharps[vp] = sharps(address=address)
    return lst
