"""Make the shader list LBPPC ships (out/lbp3-shaders.bin): the pipelines a recorded play used, so a fresh install
builds them on its first start instead of freezing on them in play.

usage: python tools/shader_list.py <game folder> <cache folder> [<cache folder> ...] [--update <update folder>]
       [-o out/lbp3-shaders.bin]
       python tools/shader_list.py --check <list> [--game <game folder> [--update <update folder>]]
       python tools/shader_list.py --build-of <list>

--update: the 1.28 update in a folder of its own (the game reads its files over the game's, and so does this).

A cache folder is LBPPC's pipeline cache after playing (user/cache/CUSA00473). What the list takes from it, and what
it never takes (the translated code, the SRT walkers made from the shaders' code), is in scripts/shader_list_cache.py;
the format and its checks (the same ones the server and the launcher use on lists from other players) are in
scripts/shader_list_format.py. The game translates every listed shader from the player's own copy
(vk_pipeline_serialization.cpp, InstallShaderList) and checks the list again (video_core/shader_list.cpp).

The list is for the shader build that recorded it (the caches' build.bin, BB_SHADER_BUILD): another build does not use
it ("Shaders: the shader list is for shader build ..."), so it is made again after every change to the recompiler
(the build's fingerprint, gpu/CMakeLists.txt). The packaging scripts check the build too.
Rebuild: play the route on an empty cache with the build being shipped (LBPPC_USER_DIR=<fresh folder>), then
    python tools/shader_list.py <game> <fresh folder>/cache/CUSA00473 -o out/lbp3-shaders.bin
    python tools/shader_list.py --check out/lbp3-shaders.bin --game <game>

--check: what the list holds, section by section, every entry through the format's checks (no metadata may hold a
walker); with --game also that no 16 bytes of any listed shader's code (as found in the game files) are anywhere in
the list.
"""
import argparse
import os
from pathlib import Path
import struct
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / 'scripts'))
import shader_list_cache as C  # noqa: E402
import shader_list_format as F  # noqa: E402


def check(args):
    """What the list holds, and that it holds no walker and (with --game) no run of the listed shaders' code."""
    data = open(args.check, 'rb').read()
    lst, left_out = F.read(data)
    size = lambda items: sum(len(b) for b in items)
    print(f'{args.check}: {len(data)} bytes, format {F.FORMAT}, shader build {lst.build}, meta/binary/key versions '
          f'{"/".join(map(str, lst.versions))}')
    print(f'  {len(lst.locations)} shader locations (program hash, file name, resource SHA-1, footer offset)')
    print(f'  {len(lst.metas)} shader metadata, {size(lst.metas.values())} bytes')
    print(f'  {len(lst.keys)} pipeline keys ({sum(1 for n in lst.keys if n.startswith("g_"))} graphics, '
          f'{sum(1 for n in lst.keys if n.startswith("c_"))} compute), {size(lst.keys.values())} bytes')
    print(f'  {len(lst.sharps)} vertex attribute V# sets, {size(lst.sharps.values())} bytes')
    for kind, name, why in left_out[:20]:
        print(f'  PROBLEM: {kind} {name}: {why}')
    problems = len(left_out)
    print(f'  every entry passes the format\'s checks (walker-free metadata included): {"yes" if not problems else "NO"}')
    if args.game:
        windows, codes, missing = set(), 0, 0
        files, tables, source = C.game_files(args.game, args.update, '*'), {}, (None, b'')
        for h, (f, sha1, pos) in sorted(lst.locations.items(), key=lambda kv: kv[1]):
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
                        source = (key, C.unpack(handle.read(n)) if n else b'')
            code = C.shader_code(source[1], pos, h)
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
        with open(sys.argv[sys.argv.index('--build-of') + 1], 'rb') as f:
            build = F.header_build(f.read(36))
        if not build:
            sys.exit('not a shader list of this format')
        print(build)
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
    try:
        lst, report = C.from_caches(args.caches, args.game, args.update,
                                    progress=lambda text: print('  ' + text, file=sys.stderr))
    except C.CacheError as error:
        sys.exit(str(error))
    data = F.write(lst)
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, 'wb') as f:
        f.write(data)
    print(f'{report["located"]} of {report["programs"]} programs found in the game files (the others are made in '
          f'play and prepared when the game first uses them)', file=sys.stderr)
    print(f'{args.out}: {len(data) / 1024:.0f} KiB, shader build {lst.build}, {len(lst.metas)} metadata '
          f'({report["refused"]} not readable, {report["left_out"]} refused by the checks, {report["disagreeing"]} '
          f'disagreeing between caches), {len(lst.keys)} pipelines, {time.time() - start:.0f} s', file=sys.stderr)


if __name__ == '__main__':
    main()
