"""tools/shader_list.py and scripts/shader_list_cache.py on synthetic cache folders (no game data): metas a cache wrote
(with the SRT walker, the writer's zero slack and the code check's trailer) go in the list without them; keys go in
with the unused slots of their vertex input lists zeroed; the list carries the caches' shader build, and caches of
two builds are not mixed; --check passes. run.py hands the game every list there is, the downloaded one first; on by
default, LBPPC_SHADER_LIST=0 turns it off, a BB_SHADER_LIST someone set wins.
usage: python tests/test_shader_list.py   (from anywhere)"""
import os
import struct
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tests'))
sys.path.insert(0, str(ROOT / 'tools'))
import shader_list as S  # noqa: E402
import shader_list_cache as C  # noqa: E402
import shader_list_fixture as X  # noqa: E402
import shader_list_format as F  # noqa: E402


def check(condition, message):
    if not condition:
        print('FAIL:', message)
        sys.exit(1)
    print('PASS:', message)


def run(argv):
    saved = sys.argv
    sys.argv = ['shader_list.py', *argv]
    try:
        return S.main()
    finally:
        sys.argv = saved


def write_cache(folder, build=X.BUILD, walker=b'\x49\x8b\x07\x90\x41\x89\x06\xc3'):
    """A cache folder as the game leaves it: metas with walker, slack and trailer; keys with old memory in unused
    slots; a vertex shader's V#s; translated code (.spv), which never goes in a list."""
    folder.mkdir(parents=True, exist_ok=True)
    (folder / 'build.bin').write_bytes(build.encode())
    f, fp = X.meta(X.FRAGMENT, X.PROGRAMS['fragment'], 0, walker=walker, slack=24, trailer=0x1234)
    v, vp = X.meta(X.VERTEX, X.PROGRAMS['vertex'], 1, attributes=2, walker=walker, trailer=0x5678)
    (folder / f'0x{fp:016x}.meta').write_bytes(f)
    (folder / f'0x{vp:016x}.meta').write_bytes(v)
    (folder / f'0x{vp:016x}_vs.meta').write_bytes(X.sharps())
    name, key = X.graphics_key(fp, vp, garbage=True)
    (folder / f'{name}.key').write_bytes(key)
    (folder / f'0x{X.PROGRAMS["fragment"]:016x}_0_v22.spv').write_bytes(b'\x03\x02\x23\x07' + b'SPIRVCODE' * 4)
    return fp, vp, name


def main():
    walker = b'\x49\x8b\x07\x90\x41\x89\x06\xc3'
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        game, a, b, c = tmp / 'game', tmp / 'a', tmp / 'b', tmp / 'c'
        game.mkdir()
        # The game's eboot holds the vertex program's footer ("OrbShdr", the hash at +16).
        footer = b'OrbShdr\0' + bytes(8) + struct.pack('<Q', X.PROGRAMS['vertex'])
        (game / 'eboot.bin').write_bytes(bytes(100) + footer + bytes(16))
        fp, vp, key_name = write_cache(a, walker=walker)
        write_cache(b, walker=walker)
        write_cache(c, build='fedcba9876543210')
        out = tmp / 'list.bin'
        run([str(game), str(a), str(b), '-o', str(out)])
        data = out.read_bytes()
        lst, left_out = F.read(data)
        check(lst.build == X.BUILD and not left_out, 'the list carries the caches\' shader build, every entry passes')
        listed_f, _ = X.meta(X.FRAGMENT, X.PROGRAMS['fragment'], 0)
        check(lst.metas[f'0x{fp:016x}'] == listed_f, 'a meta goes in without walker, slack and trailer')
        check(walker not in data and b'SPIRVCODE' not in data, 'no walker code and no translated code in the list')
        check(b'\xcd' * 8 not in data and key_name in lst.keys, 'a key goes in with its unused slots zeroed')
        check(lst.locations == {X.PROGRAMS['vertex']: ('eboot.bin', bytes(20), 100)},
              'the program found in the game files is located')
        check(lst.sharps.get(vp) == X.sharps(), 'the vertex shader\'s attribute V#s go in')
        check(F.write(F.read(data)[0]) == data, 'the list is written in its fixed order')
        try:
            run(['--check', str(out)])
        except SystemExit as status:
            check(status.code == 0, '--check finds nothing wrong')
        try:
            run([str(game), str(a), str(c), '-o', str(tmp / 'mixed.bin')])
            check(False, 'caches of two shader builds are refused')
        except SystemExit as status:
            check('different shader builds' in str(status.code), 'caches of two shader builds are refused')
        # Two caches that disagree on a permutation: the first one's kept, the second's pipelines using it dropped.
        d = tmp / 'd'
        write_cache(d, walker=walker)
        other, _ = X.meta(X.FRAGMENT, X.PROGRAMS['fragment'], 0, flat=20)
        (d / f'0x{fp:016x}.meta').write_bytes(other)
        (a / f'{key_name}.key').unlink()
        lst, report = C.from_caches([str(a), str(d)])
        check(report['disagreeing'] == 1 and lst.metas[f'0x{fp:016x}'] == listed_f and not lst.keys,
              'a permutation two caches disagree on: the first kept, the other cache\'s pipeline left out')
    switch()
    print('test_shader_list: all checks passed')


def switch():
    """run.py's use_shader_list: every list there is, downloaded first; LBPPC_SHADER_LIST=0 off; BB_SHADER_LIST wins."""
    sys.path.insert(0, str(ROOT))
    import run as R
    with tempfile.TemporaryDirectory() as folder:
        here, data = Path(folder) / 'here', Path(folder) / 'data'
        out = data / 'out'
        for path in (here / 'bin', out, data / 'user' / 'shader-lists'):
            path.mkdir(parents=True)
        packaged, built = here / 'bin' / 'lbp3-shaders.bin', out / 'lbp3-shaders.bin'
        downloaded = data / 'user' / 'shader-lists' / 'current.bin'

        def used(**env):
            R.use_shader_list(env, here, out, data)
            return env.get('BB_SHADER_LIST')

        check(used() is None, 'no list file: nothing set')
        built.write_bytes(b'x')
        check(used() == str(built), 'a developer\'s list in out/ is used')
        packaged.write_bytes(b'x')
        check(used() == os.pathsep.join([str(packaged), str(built)]), 'the packaged list before out/\'s')
        downloaded.write_bytes(b'x')
        check(used() == os.pathsep.join([str(downloaded), str(packaged), str(built)]),
              'the downloaded list first (the game takes the first for its build)')
        check(used(LBPPC_SHADER_LIST='0') is None, 'LBPPC_SHADER_LIST=0 turns it off')
        check(used(BB_SHADER_LIST='mine') == 'mine', 'a BB_SHADER_LIST someone set wins')


if __name__ == '__main__':
    main()
