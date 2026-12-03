"""G1: tick docs/merge/OURS-GPU.md. For each of our hunks, how many of its added lines are in the merged
working-tree file (and, for pure deletions, whether the deleted base lines are still gone). Reads C/C++ only;
writes the markdown checklist. Overrides (reasons for hunks that are not kept as they were) come from a TSV:
path<TAB>hunk-label<TAB>status<TAB>note   (hunk-label is the 'L297-311' / 'after L385' text, '*' = whole file).

  python -I tick_hunks.py <repo> <overrides.tsv> [--write]
"""
import re
import subprocess
import sys
from pathlib import Path

repo = Path(sys.argv[1])
overrides_path = Path(sys.argv[2])
write = '--write' in sys.argv
OURS_REV, BASE_REV = '214cb85', 'd04c7d9'
doc = repo / 'docs/merge/OURS-GPU.md'


def show(rev, path):
    r = subprocess.run(['git', '-C', str(repo), 'show', f'{rev}:{path}'], capture_output=True)
    return r.stdout.decode('utf-8', 'replace').replace('\r', '').split('\n') if r.returncode == 0 else None


def norm(line):
    return re.sub(r'\s+', ' ', line.strip())


def meaningful(line):
    s = norm(line)
    return len(s) > 3 and s not in ('{', '}', '};', '});', 'break;', 'return;', '} else {', 'continue;')


overrides = {}
for row in overrides_path.read_text(encoding='utf-8').splitlines():
    if row.strip() and not row.startswith('#'):
        parts = row.split('\t')
        overrides[(parts[0], parts[1])] = (parts[2], parts[3] if len(parts) > 3 else '')

out, path, ours, base, cur, curset = [], None, None, None, None, set()
tally = {}
hunk_re = re.compile(r'^- \[[ x]\] (L(\d+)(?:-(\d+))?|after L\d+ \(deleted base L(\d+)-(\d+)\)) ')
for line in doc.read_text(encoding='utf-8').splitlines():
    m = re.match(r'^## `(.+)`$', line)
    if m:
        path = m.group(1)
        ours, base = show(OURS_REV, path), show(BASE_REV, path)
        f = repo / path
        cur = f.read_text(encoding='utf-8', errors='replace').replace('\r', '').split('\n') if f.exists() else None
        curset = {norm(x) for x in cur} if cur else set()
        out.append(line)
        continue
    if line.startswith('- [') and line[6:].startswith('whole file') and path is not None:
        body = re.sub(r' — G1: .*$', '', line[6:])
        ov = overrides.get((path, '*'))
        exists = cur is not None
        status, note = ov if ov else (('kept', 'our file, unchanged') if exists else ('MISSING', 'file gone'))
        if ours is None and not ov:  # a file we deleted: still deleted?
            status, note = ('kept', 'our deletion holds') if not exists else ('MISSING', 'file is back')
        box = '[ ]' if status in ('MISSING', 'G2') else '[x]'
        tally[status] = tally.get(status, 0) + 1
        out.append(f'- {box} {body} — G1: {status}' + (f' ({note})' if note else ''))
        continue
    hm = hunk_re.match(line)
    if not hm or path is None:
        out.append(line)
        continue
    label = hm.group(1).split(' (')[0]
    body = re.sub(r' — G1: .*$', '', line[6:])
    status, note = None, ''
    ov = overrides.get((path, label)) or overrides.get((path, '*'))
    if hm.group(4):  # pure deletion: base lines gone?
        gone = [b for b in (base or [])[int(hm.group(4)) - 1:int(hm.group(5))] if meaningful(b)]
        still = sum(norm(b) in curset for b in gone)
        measured = 'kept' if cur is not None and still == 0 else ('theirs' if cur is not None else 'missing')
        detail = f'deleted lines still gone' if measured == 'kept' else f'{still}/{len(gone)} deleted lines back'
    else:
        a = int(hm.group(2)); b = int(hm.group(3) or a)
        added = [x for x in (ours or [])[a - 1:b] if meaningful(x)]
        have = sum(norm(x) in curset for x in added)
        ratio = have / len(added) if added else 1.0
        measured = 'kept' if ratio >= 0.8 else ('partial' if ratio >= 0.3 else 'missing')
        detail = f'{have}/{len(added)} lines'
    if ov:
        status, note = ov
    else:
        status = {'kept': 'kept', 'partial': 'adapted', 'missing': 'MISSING'}.get(measured, measured)
    box = '[ ]' if status in ('MISSING', 'G2') else '[x]'
    tally[status] = tally.get(status, 0) + 1
    out.append(f'- {box} {body} — G1: {status}' + (f' ({note})' if note else '') + f' [{detail}]')

text = '\n'.join(out) + '\n'
if write:
    doc.write_text(text, encoding='utf-8')
print(tally)
for l in out:
    if '— G1: MISSING' in l or '— G1: adapted' in l and '[' in l:
        pass
missing = [l for l in out if 'G1: MISSING' in l]
print(len(missing), 'missing')
for l in missing:
    print(l[:230])
