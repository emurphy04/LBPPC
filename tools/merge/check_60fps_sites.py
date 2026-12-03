"""Byte checks of LittleBigPlanet 3 PC's 60 fps / free camera install (src/runtime_lbp3_60fps.c, merge steps S1 and X1)
against this PC's prepared image (out/boot-linked.bin, after our link-time rewrites), without starting the game.

It repeats the checks runtime_lbp3_60fps_install and fc_install_standalone make before they patch anything (code bytes
and call targets), plus the spu.prx sites their code names, rebased to our link order (out/link.json, SPUADDR). Each line
is an address and PASS or FAIL: no game bytes are printed or written anywhere, nothing leaves the PC.

usage: python -I tools/merge/check_60fps_sites.py [out folder]   (default: out)
"""
import json
import struct
import sys
from pathlib import Path

THEIR_SPU_BASE = 0x1680000
CALLS = {  # call site -> expected target (rel32 call)
    'RENDER_PREP_CALL 0xb89c -> G_RENDER_PREP': (0xb89c, 0x2514d0),
    'MAIN_FLIP_CALL 0xbb09 -> G_FLIP': (0xbb09, 0x5caf0),
    'FC_SIM_STEP_CALL 0xb2aa -> G_SIM_STEP (the CLASH.md site)': (0xb2aa, 0x254450),
    'AFTER_FRONTEND_CALL 0xb8ca -> G_PLAYER_COLOURS': (0xb8ca, 0x548dd0),
    'END_STAGE_CALL 0xbc16 -> G_END_RENDER_STAGE': (0xbc16, 0x24aef0),
    'SCENE_CALL 0xba2f -> G_SCENE': (0xba2f, 0x43a0),
}
BYTES = {  # address -> expected bytes
    'FLIP_RATE_SITE 0x5d2d3 (mov esi, 1)': (0x5d2d3, bytes([0xbe, 0x01, 0x00, 0x00, 0x00])),
    '0xb898 (mov rdi, [r13])': (0xb898, bytes([0x49, 0x8b, 0x7d, 0x00])),
    'G_SET_CAMERA 0x963d10 first byte': (0x963d10, bytes([0x48])),
    'G_RENDER_PREP 0x2514d0 first byte': (0x2514d0, bytes([0x55])),
}


def read_image(boot):
    data = boot.read_bytes()
    magic, size, entry, ns, nr, ni, flags = struct.unpack_from('<8s6Q', data, 0)
    if magic != b'BBPROBE5':
        raise SystemExit(f'{boot}: not a BBPROBE5 boot file')
    pos = 8 + 6 * 8 + 8 + 4 * 8
    (modules,) = struct.unpack_from('<Q', data, pos)
    pos += 8 + modules * 7 * 8
    (bindings,) = struct.unpack_from('<Q', data, pos)
    pos += 8 + bindings * 3 * 8 + ns * 3 * 8 + ni * 128 + nr * 4 * 8
    image = data[pos:pos + size]
    if len(image) != size:
        raise SystemExit(f'{boot}: truncated')
    return image


def main(out):
    image = read_image(out / 'boot-linked.bin')
    spu = None
    try:
        for m in json.loads((out / 'link.json').read_text(encoding='utf-8')).get('modules', []):
            if str(m.get('file', '')).endswith('/spu.prx'):
                spu = int(str(m['base']), 0)
    except (OSError, ValueError):
        pass
    failed = 0
    for name, (site, target) in CALLS.items():
        ok = image[site] == 0xe8 and site + 5 + struct.unpack_from('<i', image, site + 1)[0] == target
        failed += not ok
        print(f'{"PASS" if ok else "FAIL"} {name}')
    for name, (at, want) in BYTES.items():
        ok = image[at:at + len(want)] == want
        failed += not ok
        print(f'{"PASS" if ok else "FAIL"} {name}')
    if spu is None:
        print('INFO spu.prx not found in out/link.json: spu.prx sites not checked')
    else:
        print(f'INFO spu.prx at {spu:#x} (theirs {THEIR_SPU_BASE:#x})')
        # F107 wind noise: their prologue check compares the function's first bytes with a copy they keep; here only
        # that the rebased address lies inside spu.prx's code and is not padding.
        for their in (0x16cb720, 0x1680410, 0x1684440, 0x1681ec0, 0x16c7960):
            at = spu + their - THEIR_SPU_BASE
            ok = at + 16 <= len(image) and image[at:at + 16] != bytes(16) and image[at:at + 4] != b'\xcc\xcc\xcc\xcc'
            failed += not ok
            print(f'{"PASS" if ok else "FAIL"} spu.prx {their:#x} -> {at:#x} holds code')
    print(f'{failed} failed')
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main(Path(sys.argv[1]) if len(sys.argv) > 1 else Path('out')))
