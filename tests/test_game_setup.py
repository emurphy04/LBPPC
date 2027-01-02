"""scripts/game_setup.py: Set up's folder messages.
usage: python tests/test_game_setup.py   (run from the repository)"""
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'scripts'))
import game_setup  # noqa: E402

failures = 0


def check(what, ok):
    global failures
    print(('ok   ' if ok else 'FAIL ') + what)
    failures += not ok


# #84: part 1 of a Google Drive download, extracted on its own, has the game's folders but not eboot.bin.
with tempfile.TemporaryDirectory() as tmp:
    part = Path(tmp) / 'LBP3 RIPPED-20261123T223529Z-1-001' / 'LBP3 RIPPED' / 'CUSA00473'
    (part / 'sce_sys').mkdir(parents=True)
    (part / 'sce_sys' / 'param.sfo').write_bytes(b'')
    problem = game_setup.Folder(part).problem('game')
    check('split Drive download named: ' + str(problem), problem and 'LBP3 RIPPED-20261123T223529Z-1-001' in problem
          and 'Google Drive' in problem)

    plain = Path(tmp) / 'LBP3' / 'CUSA00473'
    plain.mkdir(parents=True)
    problem = game_setup.Folder(plain).problem('game')
    check('a plain folder keeps the usual message', problem and 'Google Drive' not in problem
          and 'No eboot.bin' in problem)

check('pattern needs the whole suffix', game_setup.split_download_part(Path('a/LBP3-2026-1-001')) is None)
check('a part found two levels up', game_setup.split_download_part(
    Path('x/Game-20261101T000000Z-3-002/a/b')) == 'Game-20261101T000000Z-3-002')

check('Latin American and Asian games and their DLC are accepted',
      {'CUSA00810', 'CUSA00693'} <= set(game_setup.SUPPORTED_IDS) and
      {'CUSA00810', 'CUSA00693'} <= game_setup.DLC_TITLE_IDS and
      not set(game_setup.SUPPORTED_IDS) & set(game_setup.OTHER_LBP3))
run_py = (ROOT / 'run.py').read_text(encoding='utf-8')
check('run.py starts every edition Set up accepts', all(f"'{i}': '01.28'" in run_py for i in game_setup.SUPPORTED_IDS))

print('all passed' if not failures else f'{failures} FAILED')
sys.exit(1 if failures else 0)
