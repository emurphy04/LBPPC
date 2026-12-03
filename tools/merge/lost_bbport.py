"""Files of gpu/shadps4 where the merged working tree lost base 'bbport:' comment blocks (base fixes their tree
reverted). A base comment line mentioning bbport counts as lost when neither it nor its lbp3-renamed form is in
the working-tree file. Reads only. python -I lost_bbport.py <repo>"""
import re
import subprocess
import sys
from pathlib import Path

repo = Path(sys.argv[1])
BASE = 'd04c7d9'


def show(rev, path):
    r = subprocess.run(['git', '-C', str(repo), 'show', f'{rev}:{path}'], capture_output=True)
    return r.stdout.decode('utf-8', 'replace').replace('\r', '') if r.returncode == 0 else None


def norm(s):
    s = re.sub(r'\s+', ' ', s.strip())
    for a, b in (('bbport', 'lbp3'), ('BB_', 'LBP3_'), ('BbToggle', 'Lbp3Toggle'), ('BbStats', 'Lbp3Stats'),
                 ('Bloodborne', 'LittleBigPlanet 3')):
        s = s.replace(a, b)
    return s


files = subprocess.run(['git', '-C', str(repo), 'ls-tree', '-r', '--name-only', BASE, 'gpu/shadps4'],
                       capture_output=True, text=True).stdout.split()
rows = []
for path in files:
    if not path.endswith(('.cpp', '.h', '.inc')):
        continue
    base = show(BASE, path)
    f = repo / path
    if base is None or 'bbport' not in base or not f.exists():
        continue
    cur = f.read_text(encoding='utf-8', errors='replace').replace('\r', '')
    curset = {norm(l) for l in cur.split('\n')}
    lost = [l.strip() for l in base.split('\n') if 'bbport' in l and norm(l) not in curset]
    if lost:
        rows.append((len(lost), path, lost[0][:150]))
for n, path, first in sorted(rows, reverse=True):
    print(f'{n:3d} {path}  | {first}')
