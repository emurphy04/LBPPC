"""scripts/lbp3_compat.py: LittleBigPlanet 3 PC's LBP3_* variables become LBPPC's names (inherited BB_X, new LBPPC_X,
a few not mapped), a name already set wins, and the LBP3_ variable is gone afterwards. Also: the Python table and the
C table (src/lbp3_env_aliases.inc, src/runtime_env_compat.c) say the same.
usage: python tests/test_lbp3_compat.py   (from anywhere)"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'scripts'))
import lbp3_compat as C  # noqa: E402
from lbp3_env_aliases import ALIASES  # noqa: E402


def check(condition, message):
    if not condition:
        print('FAIL:', message)
        sys.exit(1)
    print('PASS:', message)


check(C.lbppc_name('FPS_LIMIT')[0] == 'BB_FPS_LIMIT', 'an inherited name maps to BB_')
check(C.lbppc_name('60FPS')[0] == 'LBPPC_60FPS', 'a new name maps to LBPPC_')
check(C.lbppc_name('render_res')[0] == 'LBPPC_RENDER_RES', 'RENDER_RES is the render size (any case)')
check(C.lbppc_name('PROFILE')[0] == 'LBPPC_SAMPLER_PROFILE', 'their sampler does not take our profiler\'s name')
for x in ('DATA_DIR', 'USER_DIR', 'POKE', 'ONLINE'):
    check(C.lbppc_name(x)[0] is None and C.lbppc_name(x)[1], f'{x} is not mapped, with a reason')

env = {'LBP3_FPS_LIMIT': '60', 'LBP3_60FPS': '2', 'LBP3_ONLINE': '1', 'LBP3_READBACKS': '0', 'BB_READBACKS': '1',
       'LBP3_DATA_DIR': 'C:/elsewhere', 'PATH': 'x'}
mapped, ignored = C.map_lbp3_environment(env)
check(env == {'BB_FPS_LIMIT': '60', 'LBPPC_60FPS': '2', 'BB_READBACKS': '1', 'PATH': 'x'},
      'mapped, the set name kept, the unmapped dropped, no LBP3_ left')
check(len(mapped) == 2 and len(ignored) == 3, 'every variable is in the log lines')
check(C.map_lbp3_environment(env) == ([], []), 'a second pass finds nothing')

inc = (ROOT / 'src/lbp3_env_aliases.inc').read_text(encoding='utf-8')
rows = re.findall(r'^\{"([A-Z0-9_]+)",(NULL|"[A-Z0-9_]+"),"', inc, re.M)
c_table = {x: (None if t == 'NULL' else t.strip('"')) for x, t in rows}
check(c_table == {x: t for x, (t, _) in ALIASES.items()}, f'the C and Python tables agree ({len(c_table)} entries)')
check(list(c_table) == sorted(c_table), 'the C table is sorted')
print('All LBP3 compat checks passed.')
