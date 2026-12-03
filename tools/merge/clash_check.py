"""Address clash check for the LittleBigPlanet 3 PC merge (docs/merge/PLAN.md, step M1).

Every image address their code hooks, rewrites or byte-checks is compared with every range LBPPC changes:
  - link time: patches/redzone.json (each site's run), and any other byte the linked image changes
    (out/boot-linked.bin against the decrypted eboot, the FS-load prefixes left out: both sides make them);
  - run time: src/exact_math_sites.inc (each site's moved bytes) and each *_install in src/probe.c (table OURS_RUNTIME
    below; every address in it is checked to still be written in probe.c, so the table cannot go stale silently).
Their side: every hex literal in image range in their src/ and gpu/shim/ (code and comments told apart), the call
sites their scan loops would retarget (found on the eboot here), and patches/LittleBigPlanet3.xml.

Prints addresses, counts and hashes only, never game bytes or instructions: the eboot never leaves this PC.

  python -I tools/merge/clash_check.py --ours <LBPPC tree> --theirs <their tree> --eboot <out/eboot.elf>
         [--linked <out/boot-linked.bin>] [--tsv <out file>]
"""
import argparse
import hashlib
import json
import re
import struct
import sys
from pathlib import Path

EBOOT_END = 0x1420000  # first linked module (libc.prx) in both trees' link order
FS_LOAD = bytes.fromhex('64488b042500000000')  # mov rax, fs:[0]; both link scripts turn the 0x64 into 0x65
# How far around one of their addresses their code reads or writes: a call is 5 bytes, a displacement rewrite writes
# [a+3, a+8), byte checks look up to 3 bytes before a call site (memcmp(g + X - 3)).
THEIR_BEFORE, THEIR_AFTER = 4, 9

# LBPPC's run-time patches (src/probe.c), as (address, length, installer, when). Lengths are the bytes written.
OURS_RUNTIME = [
    (0x15180, 4, 'render_res_install: target region size', 'LBPPC_RENDER_RES'),
    (0x5bf85, 4, 'render_res_install: display width', 'LBPPC_RENDER_RES'),
    (0x5bf93, 4, 'render_res_install: display height', 'LBPPC_RENDER_RES'),
    (0x5bfa0, 4, 'render_res_install: display pitch', 'LBPPC_RENDER_RES'),
    (0x424c8c, 4, 'render_res_install: texture pitch', 'LBPPC_RENDER_RES'),
    (0x4271cb, 4, 'render_res_install: texture pitch', 'LBPPC_RENDER_RES'),
    (0x424bf1, 4, 'render_res_install: texture height', 'LBPPC_RENDER_RES'),
    (0x3fdbc3, 4, 'render_res_install: camera aspect', 'LBPPC_RENDER_RES, not 16:9'),
    (0x3fe17f, 9, 'render_res_install: projection aspect call', 'LBPPC_RENDER_RES, wider than 16:9, online'),
    (0x1060a04, 4, 'render_res_install: 2D canvas width', 'LBPPC_RENDER_RES, wider than 16:9'),
    (0xe675c0, 4, 'render_res_install: UI centre', 'LBPPC_RENDER_RES, wider than 16:9'),
    (0xe8f668, 4, 'render_res_install: UI centre', 'LBPPC_RENDER_RES, wider than 16:9'),
    (0xe90394, 4, 'render_res_install: UI centre', 'LBPPC_RENDER_RES, wider than 16:9'),
    (0xe903b8, 4, 'render_res_install: UI right edge', 'LBPPC_RENDER_RES, wider than 16:9'),
    (0xe90448, 4, 'render_res_install: UI centre', 'LBPPC_RENDER_RES, wider than 16:9'),
    (0xe9046c, 4, 'render_res_install: UI centre', 'LBPPC_RENDER_RES, wider than 16:9'),
    (0x4026ff, 9, 'render_res_install: photo canvas read', 'LBPPC_RENDER_RES, wider than 16:9'),
    (0x402ea8, 9, 'render_res_install: photo canvas read', 'LBPPC_RENDER_RES, wider than 16:9'),
    (0x4045dc, 9, 'render_res_install: photo canvas read', 'LBPPC_RENDER_RES, wider than 16:9'),
    (0x4046e1, 9, 'render_res_install: photo canvas read', 'LBPPC_RENDER_RES, wider than 16:9'),
    (0x1edb9, 8, 'custom_server_install: request key', 'LBPPC_SERVER'),
    (0x1eda8, 8, 'custom_server_install: request key', 'LBPPC_SERVER'),
    (0x1edd6, 2, 'custom_server_install: request key', 'LBPPC_SERVER'),
    (0xe4aff1, 18, 'custom_server_install: reply key', 'LBPPC_SERVER'),
    (0x2a0706, 7, 'language_install: edition check', 'always'),
    (0x17081fc, 10, 'spu_nan_guard_install (spu.prx)', 'LBPPC_SPU_NAN_GUARD=1 or LBPPC_SIM_DIVIDE'),
    # anim_step_install (0xe7d3cc, 0x3e19d2, 0x3e2a8f) was removed with LBPPC_SIM_DIVIDE in merge step X1.
    (0xb2aa, 5, 'sim_divide_install: world update call', 'LBPPC_SIM_DIVIDE'),
    (0x839ac3, 5, 'quit_menu_install: menu text lookup call', 'always'),
    # pc_settings_checked_install (0x82304b, PR #31's check boxes) was removed in M-R13: one PC settings button now.
    (0x822bcb, 5, 'lbp2_log_install: HasLBP2 call', 'always'),
    (0x3add96, 5, 'net_log_install: message check call', 'online + LBPPC_POS_LOG=1'),
    (0x3addec, 5, 'net_log_install: message header call', 'online + LBPPC_POS_LOG=1'),
    (0x16c9475, 9, 'hooks_install: sort keys (spu.prx)', 'LBPPC_SORT_KEYS_FIX=1 or LBPPC_SIM_DIVIDE'),
    (0x16ca145, 5, 'hooks_install: shape bounds (spu.prx)', 'LBPPC_SHAPE_FIX=1 or LBPPC_SIM_DIVIDE'),
    (0x254450, 6, 'hooks_install: world update entry', 'LBPPC_POS_LOG=1'),
    (0x256d9a, 7, 'hooks_install: sync send', 'online'),
    (0x269ed6, 6, 'hooks_install: sync receive', 'online'),
]


def probe_tables(probe):
    """Run-time ranges read from probe.c's own tables (render targets, texture sizes, voice list)."""
    out = []
    m = re.search(r'targets\[\]=\{(.*?)\};', probe, re.S)
    for w_at, h_at in re.findall(r'\{(0x[0-9a-f]+),(0x[0-9a-f]+),\d+,\d+\}', m.group(1)):
        out += [(int(w_at, 16), 4, 'render_res_install: target width', 'LBPPC_RENDER_RES'),
                (int(h_at, 16), 4, 'render_res_install: target height', 'LBPPC_RENDER_RES')]
    m = re.search(r'texture16\[\]=\{(.*?)\};', probe, re.S)
    for at in re.findall(r'\{(0x[0-9a-f]+), *\d+\}', m.group(1)):
        out.append((int(at, 16), 2, 'render_res_install: texture size', 'LBPPC_RENDER_RES'))
    m = re.search(r'static void voice_fallback_install.*?list\[\]=\{(.*?)\};', probe, re.S)
    for at in re.findall(r'\{(0x[0-9a-f]+), *\d+, *"', m.group(1)):
        out.append((int(at, 16), 4, 'voice_fallback_install: voice list GUID', 'a language whose voices the copy lacks'))
    return out


def elf_image(path):
    """The eboot's loadable segments placed at their addresses (the image as linked, before any change)."""
    b = Path(path).read_bytes()
    if b[:4] != b'\x7fELF':
        sys.exit('--eboot: not an ELF file (give out/eboot.elf)')
    phoff, = struct.unpack_from('<Q', b, 0x20)
    phentsize, phnum = struct.unpack_from('<HH', b, 0x36)
    loads = []
    for i in range(phnum):
        p_type, p_flags, p_offset, p_vaddr, _, p_filesz, p_memsz, _ = struct.unpack_from('<IIQQQQQQ', b, phoff + i * phentsize)
        if p_type == 1 or p_type == 0x61000010:  # PT_LOAD, PT_SCE_RELRO
            loads.append((p_vaddr, p_offset, p_filesz, p_memsz, p_flags))
    size = max(v + m for v, _, _, m, _ in loads)
    image = bytearray(size)
    for v, o, f, _, _ in loads:
        image[v:v + f] = b[o:o + f]
    code = [(v, v + f) for v, _, f, _, fl in loads if fl & 1]
    return image, code, hashlib.sha256(b).hexdigest()


def linked_image(path):
    b = Path(path).read_bytes()
    if b[:8] != b'BBPROBE5':
        sys.exit('--linked: not a BBPROBE5 file')
    size, = struct.unpack_from('<Q', b, 8)
    return b[len(b) - size:]


def strip_comments(text):
    """Per line: (code part, comment part), block comments followed across lines."""
    lines, in_block = [], False
    for line in text.splitlines():
        code, note, i = [], [], 0
        while i < len(line):
            if in_block:
                j = line.find('*/', i)
                if j < 0:
                    note.append(line[i:]); i = len(line)
                else:
                    note.append(line[i:j]); i = j + 2; in_block = False
            elif line.startswith('/*', i):
                in_block = True; i += 2
            elif line.startswith('//', i):
                note.append(line[i:]); i = len(line)
            elif line[i] == '"':
                j = i + 1
                while j < len(line) and line[j] != '"':
                    j += 2 if line[j] == '\\' else 1
                code.append(line[i:j + 1]); i = j + 1
            else:
                code.append(line[i]); i += 1
        lines.append((''.join(code), ''.join(note)))
    return lines


HEX = re.compile(r'(?<![\w.])0x([0-9a-fA-F]{4,8})(?![\w.])')
NAMED = re.compile(r'\b([A-Z][A-Z0-9_]+)\s*=\s*0x([0-9a-fA-F]+)\b')


def their_literals(root):
    """Hex literals of image range in their C sources: (address, file, line, code or comment, name)."""
    found = []
    files = sorted((root / 'src').glob('*.c')) + sorted((root / 'src').glob('*.inc')) + sorted((root / 'gpu/shim').glob('*.cpp'))
    for f in files:
        for n, (code, note) in enumerate(strip_comments(f.read_text(encoding='utf-8', errors='replace')), 1):
            names = {int(v, 16): k for k, v in NAMED.findall(code)}
            for kind, part in (('code', code), ('comment', note)):
                for h in HEX.findall(part):
                    a = int(h, 16)
                    if 0x1000 <= a < 0x1800000:
                        found.append((a, f.relative_to(root).as_posix(), n, kind, names.get(a, '')))
    return found


THEIR_ORDER = ('libc.prx', 'libSceFios2.prx', 'gamedata_orbis/spu/spu.prx', 'gamedata_orbis/spu/fmodextinput.prx',
               'gamedata_orbis/spu/fmodsmsreverb.prx', 'gamedata_orbis/spu/fmodsmswavehammer.prx',
               'gamedata_orbis/spu/fmodvoipmixer.prx')  # their scripts/link_modules.py: DEFAULT_MODULES + APP_MODULES


def module_maps(link_json, eboot_size):
    """(our bases, their bases) by module file. Their bases follow their link order with our module sizes (same files),
    placed as both link scripts place them: each module at the next 64 KiB boundary."""
    mods = json.loads(Path(link_json).read_text())['modules']
    ours = {m['file']: (int(m['base'], 16), m['size']) for m in mods}
    theirs, base = {}, (eboot_size + 65535) & ~65535
    for f in THEIR_ORDER:
        if f in ours:
            theirs[f] = (base, ours[f][1])
            base = (base + ours[f][1] + 65535) & ~65535
    return ours, theirs


def rebase(addr, ours, theirs):
    """Their address past the eboot as (our address, module file), or (None, None) outside any module."""
    for f, (b, n) in theirs.items():
        if b <= addr < b + n:
            return ours[f][0] + addr - b, f
    return None, None


def call_sites(image, code, target):
    """Every rel32 call (e8) in the eboot's code whose target is `target`: their scan loops retarget these."""
    sites = []
    for lo, hi in code:
        at = image.find(b'\xe8', max(lo, 0x1000), min(hi, 0xe00000))
        while at >= 0 and at < min(hi, 0xe00000):
            rel, = struct.unpack_from('<i', image, at + 1)
            if at + 5 + rel == target:
                sites.append(at)
            at = image.find(b'\xe8', at + 1, min(hi, 0xe00000))
    return sites


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--ours', type=Path, required=True)
    ap.add_argument('--theirs', type=Path, required=True)
    ap.add_argument('--eboot', type=Path, required=True, help='decrypted eboot (out/eboot.elf)')
    ap.add_argument('--linked', type=Path, help='out/boot-linked.bin of the same copy')
    ap.add_argument('--link-json', type=Path, help='out/link.json of the same build: rebases their module addresses')
    ap.add_argument('--tsv', type=Path, help='write every hit here (addresses only)')
    a = ap.parse_args()

    image, code, sha = elf_image(a.eboot)
    print(f'eboot sha256 {sha[:16]}..., image 0x{len(image):x} bytes, {len(code)} code segment(s)')

    # ---- our ranges ----
    ours = []
    rz = json.loads((a.ours / 'patches/redzone.json').read_text())
    for off, original, _ in rz['sites']:
        ours.append((off, len(original) // 2, 'redzone.json site', 'link time, Windows'))
    for off, length, moved, _, _ in (tuple(int(x, 0) for x in m) for m in
                                     re.findall(r'\{(0x[0-9a-f]+),(\d+),(\d+),(\d+),(\d+)\}',
                                                (a.ours / 'src/exact_math_sites.inc').read_text())):
        ours.append((off, max(length, moved), 'exact_math_sites.inc site', 'online (or LBPPC_EXACT_MATH=1)'))
    probe = (a.ours / 'src/probe.c').read_text(encoding='utf-8', errors='replace')
    stale = [hex(at) for at, *_ in OURS_RUNTIME if not re.search(rf'\b0x{at:x}\b', probe)]
    if stale:
        sys.exit(f'OURS_RUNTIME is stale (not in probe.c any more): {stale}')
    ours += OURS_RUNTIME + probe_tables(probe)
    rz_eboot = sum(1 for o, *_ in ours if _[1] == 'redzone.json site' and o < EBOOT_END)
    print(f'ours: {len(rz["sites"])} red-zone sites ({rz_eboot} in the eboot), '
          f'{sum(1 for r in ours if r[2].startswith("exact_math"))} exact-math sites, '
          f'{len(OURS_RUNTIME) + len(probe_tables(probe))} run-time patch ranges')

    if a.linked:
        linked = linked_image(a.linked)
        covered = bytearray(EBOOT_END)
        for off, length, *_ in ours:
            if off < EBOOT_END:
                covered[off:off + length] = b'\1' * length
        fs = other = rz_applied = 0
        runs, at = [], 0
        end = min(len(image), EBOOT_END)
        while at < end:
            if image[at] != linked[at]:
                if image[at:at + 9] == FS_LOAD and linked[at] == 0x65:
                    fs += 1; at += 9; continue
                start = at
                while at < end and image[at] != linked[at]:
                    at += 1
                if not all(covered[start:at]):
                    runs.append((start, at - start)); other += 1
                continue
            at += 1
        for off, original, _ in rz['sites']:
            if off < EBOOT_END and linked[off] == 0xe9 and image[off] != 0xe9:
                rz_applied += 1
        print(f'linked image: {fs} FS-load prefixes (both sides), {rz_applied} red-zone sites applied, '
              f'{other} other changed runs' + (': ' + ' '.join(f'0x{o:x}+{n}' for o, n in runs[:20]) if runs else ''))
        for o, n in runs:
            ours.append((o, n, 'link-time change (not red zone)', 'link time'))
    ours.sort()

    # ---- their addresses ----
    theirs = their_literals(a.theirs)
    in_eboot = [t for t in theirs if t[0] < EBOOT_END]
    in_prx = [t for t in theirs if t[0] >= EBOOT_END and t[3] == 'code']
    print(f'theirs: {len(theirs)} image-range literals ({sum(1 for t in theirs if t[3] == "code")} in code), '
          f'{len(in_prx)} code literals past the eboot (module offsets differ between the trees)')
    if a.link_json:
        our_mods, their_mods = module_maps(a.link_json, len(image))
        moved = {f: our_mods[f][0] - b for f, (b, _) in their_mods.items() if our_mods[f][0] != b}
        print('module bases that differ (ours - theirs): ' +
              (', '.join(f'{Path(f).name} {d:+#x}' for f, d in moved.items()) or 'none'))
        rebased = []
        for t in theirs:
            if t[0] >= EBOOT_END:
                ours_at, f = rebase(t[0], our_mods, their_mods)
                if ours_at is not None:
                    rebased.append((ours_at, t[1], t[2], t[3], (t[4] + ' ' if t[4] else '') + f'(theirs 0x{t[0]:x} in {Path(f).name})'))
            else:
                rebased.append(t)
        theirs = rebased
        for at in sorted({(t[0], t[4]) for t in theirs if t[0] >= EBOOT_END and t[3] == 'code'}):
            print(f'  past the eboot, at our address: 0x{at[0]:x} {at[1]}')
    calls = sorted({t[0] for t in theirs if t[3] == 'code' and re.search(r'_CALL\d*$', t[4]) and t[0] < EBOOT_END})
    ok = sum(1 for c in calls if image[c] == 0xe8)
    print(f'their named call sites (*_CALL): {len(calls)}, {ok} are rel32 calls in this eboot'
          + (f', {sum(1 for c in calls if linked[c] == 0xe8)} still are after our link' if a.linked else ''))
    scans = {0x101340: 'scan: every call of 0x101340 (LBP3_TELEPORT_DEBUG=2)'}
    for target, why in scans.items():
        for s in call_sites(image, code, target):
            theirs.append((s, 'src/runtime_lbp3_60fps.c', 0, 'scan', why))
    xml = (a.theirs / 'patches/LittleBigPlanet3.xml').read_text(encoding='utf-8')
    for typ, addr in re.findall(r'<Line Type="bytes(\d+)" Address="0x([0-9a-fA-F]+)"', xml):
        theirs.append((int(addr, 16) - 0x400000, 'patches/LittleBigPlanet3.xml', 0, 'xml', f'bytes{typ}'))

    # ---- compare ----
    hits = []
    for t in theirs:
        lo, hi = (t[0], t[0] + 4) if t[3] == 'xml' else (t[0] - THEIR_BEFORE, t[0] + THEIR_AFTER)
        for o in ours:
            if o[0] < hi and lo < o[0] + o[1]:
                hits.append((t, o))
    code_hits = [h for h in hits if h[0][3] in ('code', 'scan')]
    print(f'hits: {len(hits)} ({len(code_hits)} code/scan, '
          f'{sum(1 for h in hits if h[0][3] == "xml")} XML, {sum(1 for h in hits if h[0][3] == "comment")} comment only)')
    seen = set()
    for t, o in sorted(code_hits, key=lambda h: h[0][0]):
        key = (t[0], o[0], o[2])
        if key in seen:
            continue
        seen.add(key)
        print(f'  0x{t[0]:x} {t[1]}:{t[2]} {t[4] or "-"} | ours 0x{o[0]:x}+{o[1]} {o[2]} ({o[3]})')
    if a.tsv:
        with open(a.tsv, 'w', encoding='utf-8', newline='\n') as f:
            f.write('their_addr\tfile\tline\tkind\tname\tour_addr\tour_len\tour_change\twhen\n')
            for t, o in sorted(hits, key=lambda h: (h[0][0], h[1][0])):
                f.write(f'0x{t[0]:x}\t{t[1]}\t{t[2]}\t{t[3]}\t{t[4]}\t0x{o[0]:x}\t{o[1]}\t{o[2]}\t{o[3]}\n')
        print(f'all hits: {a.tsv}')


if __name__ == '__main__':
    main()
