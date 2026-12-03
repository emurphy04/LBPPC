"""tools/shader_list.py on synthetic cache folders (no game data): metas a cache wrote with the code check's trailer
(video_core/cache_integrity.h) go in the list without it, and agree with the same metas written without one; the
SRT walker (x86 code made from a shader's code) at the end of each meta is left out of the list; the list carries
the caches' shader build, and caches of two builds are not mixed. run.py uses the list only with LBPPC_SHADER_LIST=1.
usage: python tests/test_shader_list.py   (from anywhere)"""
import struct
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
import shader_list as S  # noqa: E402


def check(condition, message):
    if not condition:
        print('FAIL:', message)
        sys.exit(1)
    print('PASS:', message)


def trailer(h):
    return S.TRAILER_MAGIC + struct.pack('<Q', h)


def srt(walker, flat=20, pointer=0, pad=0):
    """PersistentSrtInfo as the cache writes it, then the walker's code."""
    return struct.pack('<QQII', pointer, len(walker), flat, pad) + walker


def run(argv):
    saved = sys.argv
    sys.argv = ['shader_list.py', *argv]
    try:
        return S.main()
    finally:
        sys.argv = saved


def main():
    program = 0x1122334455667788
    head = struct.pack('<II', 7, 3) + struct.pack('<Q', 0xabc) + bytes(40) + struct.pack('<Q', program)
    walker = bytes([0x49, 0x8b, 0x07, 0x90, 0x90, 0x41, 0x89, 0x06, 0x90, 0x90, 0xc3])
    body = head + srt(walker)       # as the cache holds it (before the trailer)
    listed = head + srt(b'')        # as the list holds it

    # strip_trailer: one trailer off; none, a short blob or a near-miss magic kept.
    check(S.strip_trailer(body + trailer(5)) == body, 'a trailer is stripped')
    check(S.strip_trailer(body) == body, 'a meta without a trailer is kept')
    check(S.strip_trailer(b'BLPSPVH') == b'BLPSPVH', 'a blob shorter than a trailer is kept')
    near = body + b'BLPSPVH2' + bytes(8)
    check(S.strip_trailer(near) == near, 'another magic is not taken for a trailer')

    # strip_walker: the walker's code left out, its size 0, the flat size kept.
    check(S.strip_walker(body) == listed, 'the walker is left out of a meta')
    check(S.strip_walker(listed) == listed, 'a meta without a walker is kept as it is')
    check(S.strip_walker(head + srt(walker, flat=300)) == head + srt(b'', flat=300), 'the flat size is kept')
    check(S.strip_walker(body + bytes(8)) == listed, 'zero bytes the writer left after a walker are left out')
    check(S.strip_walker(listed + bytes(8)) == listed, 'zero bytes the writer left after the SRT info are left out')
    for name, blob in (('a walker address (older build)', head + srt(walker, pointer=0x7ff612340000)),
                       ('padding not zero (older build)', head + srt(walker, pad=0xcdcdcdcd)),
                       ('no SRT info at the end', head)):
        try:
            S.strip_walker(blob)
            check(False, f'refused: {name}')
        except ValueError:
            check(True, f'refused: {name}')

    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        game, a, b, c = tmp / 'game', tmp / 'a', tmp / 'b', tmp / 'c'
        for d in (game, a, b, c):
            d.mkdir()
        for d in (a, b):
            (d / 'build.bin').write_bytes(b'0123456789abcdef')
        (c / 'build.bin').write_bytes(b'fedcba9876543210')
        name = '0x00000000000000aa'
        # Cache a was written by this build (trailer with its code's hash), cache b by an older one.
        (a / f'{name}.meta').write_bytes(body + trailer(0x1234))
        (b / f'{name}.meta').write_bytes(body)
        (b / f'0x{program:016x}_0_v1.spv').write_bytes(b'\x03\x02\x23\x07' + bytes(16))
        key = struct.pack('<II', 9, 1) + struct.pack('<Q', 0xaa)
        (b / 'c_1.key').write_bytes(key)
        out = tmp / 'list.bin'
        run([str(game), str(a), str(b), '-o', str(out)])
        data = out.read_bytes()
        header, _locations, metas, keys, _sharps = S.read_list(data)
        check(header['build'] == '0123456789abcdef', 'the list carries the caches\' shader build')
        check(metas == [(name, listed)], 'the list holds the meta without the trailer and without the walker')
        check(walker not in data, 'the walker\'s code is nowhere in the list')
        check([k for k, _ in keys] == ['c_1'], 'the two caches agree: the pipeline using it is kept')
        try:
            run(['--check', str(out)])
        except SystemExit as status:
            check(status.code == 0, '--check finds nothing wrong')
        try:
            run([str(game), str(a), str(c), '-o', str(tmp / 'mixed.bin')])
            check(False, 'caches of two shader builds are refused')
        except SystemExit as status:
            check('different shader builds' in str(status.code), 'caches of two shader builds are refused')
    switch()
    print('test_shader_list: all checks passed')


def switch():
    """run.py's use_shader_list: off by default, on with LBPPC_SHADER_LIST=1, a tester's BB_SHADER_LIST wins."""
    sys.path.insert(0, str(ROOT))
    import run as R
    with tempfile.TemporaryDirectory() as folder:
        here, out = Path(folder) / 'here', Path(folder) / 'out'
        (here / 'bin').mkdir(parents=True)
        out.mkdir()
        packaged, built = here / 'bin' / 'lbp3-shaders.bin', out / 'lbp3-shaders.bin'

        def used(**env):
            R.use_shader_list(env, here, out)
            return env.get('BB_SHADER_LIST')

        check(used(LBPPC_SHADER_LIST='1') is None, 'switch on, no list file: nothing set')
        built.write_bytes(b'x')
        check(used(LBPPC_SHADER_LIST='1') == str(built), 'switch on: out/ is used without a packaged list')
        packaged.write_bytes(b'x')
        check(used() is None and used(LBPPC_SHADER_LIST='0') is None, 'the list is off by default')
        check(used(LBPPC_SHADER_LIST='1') == str(packaged), 'LBPPC_SHADER_LIST=1 uses the packaged list')
        check(used(BB_SHADER_LIST='mine') == 'mine' and used(BB_SHADER_LIST='mine', LBPPC_SHADER_LIST='1') == 'mine',
              'a BB_SHADER_LIST someone set wins')


if __name__ == '__main__':
    main()
