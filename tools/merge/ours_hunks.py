"""G0 checklist (docs/merge/PLAN.md, step G0): every hunk LBPPC changed since the merge base in the directories their
tree replaces (gpu/shadps4: step G1; gpu/shim: step G2), with what their side did to the same file, the commits that
made each hunk, and the issue numbers, switches and tests that go with it. After G1/G2 each hunk is ticked off:
re-applied, superseded by theirs (say by what), or dropped (say why).

  python -I tools/merge/ours_hunks.py --ours <LBPPC tree> --theirs-repo <research/lbppc-ours> [--out docs/merge/OURS-GPU.md]

--theirs-repo is a clone holding branch theirs-on-base: their tree as a commit on d04c7d9 (PLAN.md section 5).
Ours is the committed HEAD of --ours, not its working tree.
"""
import argparse
import collections
import re
import subprocess
from pathlib import Path

BASE = 'd04c7d9'
PATHS = ('gpu/shadps4', 'gpu/shim')
THEIR_WORD = {'M': 'changed by them: merge', 'D': 'deleted by them: keep ours', 'U': 'unchanged by them: ours carries over',
              'A': 'new on both sides: merge', 'R': 'renamed by them: merge with the new name'}


def git(repo, *args):
    return subprocess.run(['git', '-C', str(repo), *args], capture_output=True, text=True, encoding='utf-8',
                          errors='replace', check=True).stdout


def their_status(repo, rev):
    """path at the base -> (letter, their path)."""
    out = {}
    for line in git(repo, 'diff', '--name-status', '-M', BASE, rev, '--', *PATHS).splitlines():
        parts = line.split('\t')
        letter = parts[0][0]
        if letter == 'R':
            out[parts[1]] = ('R', parts[2])
        else:
            out[parts[1]] = (letter, parts[1])
    return out


def our_hunks(repo):
    """[(path, status, [(old_start, old_count, new_start, new_count, context, added text, removed text)])]."""
    files, current = [], None
    status = {}
    for line in git(repo, 'diff', '--name-status', BASE, 'HEAD', '--', *PATHS).splitlines():
        letter, path = line.split('\t')[0][0], line.split('\t')[-1]
        status[path] = letter
    hunk = None
    for line in git(repo, 'diff', '-U0', '--no-color', BASE, 'HEAD', '--', *PATHS).splitlines():
        if line.startswith('diff --git '):
            path = line.split(' b/', 1)[1]
            current = (path, status.get(path, 'M'), [])
            files.append(current)
            hunk = None
        elif line.startswith('@@ ') and current:
            m = re.match(r'@@ -(\d+)(?:,(\d+))? \+(\d+)(?:,(\d+))? @@ ?(.*)', line)
            o, oc, n, nc, ctx = m.groups()
            hunk = [int(o), int(oc if oc is not None else 1), int(n), int(nc if nc is not None else 1), ctx.strip(), [], []]
            current[2].append(hunk)
        elif hunk is not None and line[:1] == '+' and not line.startswith('+++'):
            hunk[5].append(line[1:])
        elif hunk is not None and line[:1] == '-' and not line.startswith('---'):
            hunk[6].append(line[1:])
    return files


def blame_commits(repo, path, hunks):
    """Commits that last touched each hunk's added lines (one git blame per file); [] for pure deletions."""
    ranges = [(h[2], h[2] + h[3] - 1) for h in hunks if h[3] > 0]
    if not ranges:
        return [[] for _ in hunks]
    args = ['blame', '--porcelain', '-s']
    for a, b in ranges:
        args += ['-L', f'{a},{b}']
    out = git(repo, *args, 'HEAD', '--', path)
    line_commit = {}
    for line in out.splitlines():
        m = re.match(r'^([0-9a-f]{40}) \d+ (\d+)', line)
        if m:
            line_commit[int(m.group(2))] = m.group(1)[:7]
    result = []
    for h in hunks:
        seen = []
        for ln in range(h[2], h[2] + h[3]):
            c = line_commit.get(ln)
            if c and c not in seen:
                seen.append(c)
        result.append(seen)
    return result


ISSUE = re.compile(r'(?<![\w&])#(\d{1,3})\b')
SWITCH = re.compile(r'\b((?:LBPPC|BB)_[A-Z0-9_]*[A-Z0-9])\b')
TOGGLE = re.compile(r'BbToggle::(\w+)')
NOTE = re.compile(r'(?://|/\*|\*)\s*lbppc\b[^:]*:?\s*(.*)', re.I)


def describe(added, removed):
    text = '\n'.join(added + removed)
    issues = sorted({int(i) for i in ISSUE.findall(text)})
    switches = sorted(set(SWITCH.findall(text)))
    toggles = sorted(set(TOGGLE.findall(text)))
    note = ''
    for line in added:
        m = NOTE.search(line)
        if m:
            note = m.group(1).strip().rstrip('*/').strip()
            break
    return issues, switches, toggles, note


def tests_by_stem(repo):
    """file stem -> tests naming it (an include or the file's name)."""
    out = collections.defaultdict(set)
    for line in git(repo, 'grep', '-o', '-E', r'[A-Za-z0-9_]+\.(h|cpp|c|inc)\b', 'HEAD', '--', 'tests').splitlines():
        parts = line.split(':')
        if len(parts) >= 3:
            out[Path(parts[-1]).stem].add(Path(parts[1]).name)
    return out


def md_cell(s, limit=110):
    s = s.replace('|', '/').replace('`', "'")
    return s if len(s) <= limit else s[:limit - 1] + '...'


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--ours', type=Path, required=True)
    ap.add_argument('--theirs-repo', type=Path, required=True)
    ap.add_argument('--theirs-rev', default='theirs-on-base')
    ap.add_argument('--out', type=Path)
    a = ap.parse_args()
    out_path = a.out or a.ours / 'docs/merge/OURS-GPU.md'
    theirs = their_status(a.theirs_repo, a.theirs_rev)
    files = our_hunks(a.ours)
    subjects = dict(line.split(' ', 1) for line in
                    git(a.ours, 'log', '--format=%h %s', '--abbrev=7', f'{BASE}..HEAD', '--', *PATHS).splitlines())
    head = git(a.ours, 'rev-parse', '--short=7', 'HEAD').strip()
    their_head = git(a.theirs_repo, 'rev-parse', '--short=7', a.theirs_rev).strip()
    tests = tests_by_stem(a.ours)

    rows, totals = [], collections.Counter()
    for path, status, hunks in files:
        letter, their_path = theirs.get(path, ('U', path)) if status != 'A' else theirs.get(path, ('U', path))
        if status == 'A' and path not in theirs:
            letter = 'U'  # only ours has it: nothing of theirs to merge
        commits = blame_commits(a.ours, path, hunks) if status != 'D' else [[] for _ in hunks]
        rows.append((path, status, letter, their_path, hunks, commits))
        totals[letter] += len(hunks)
        totals['hunks'] += len(hunks)
        totals['added'] += sum(h[3] for h in hunks)
        totals['removed'] += sum(h[1] for h in hunks)

    lines = [
        '# Our gpu/shadps4 and gpu/shim hunks: the G1 / G2 checklist (step G0)',
        '',
        f'Made by `tools/merge/ours_hunks.py` from ours `{head}` against the merge base `{BASE}`, with their side from '
        f'`{their_head}` (their 0.1.1 tree `07cc7e7` as a local commit on `{BASE}`). Do not edit by hand except to tick '
        'boxes and add notes after the box; re-run the script to refresh (ticks are lost: copy them over).',
        '',
        f'**{totals["hunks"]} hunks in {len(rows)} files** (+{totals["added"]} / -{totals["removed"]} lines). '
        f'In files their tree changed: {totals["M"] + totals["A"] + totals["R"]} hunks (merge by hand on their '
        f'version); in files their tree deleted: {totals["D"]} (never accept the deletion unless PLAN.md says so); in '
        f'files their tree left alone: {totals["U"]} (ours carries over, check it still builds).',
        '',
        'Per hunk: our new line range, lines added/removed, the function, our `lbppc:` note, issues, switches and '
        'toggles named, and the commits that made it. Tick a box when the hunk is re-applied on their tree, or write '
        '"superseded: <their change>" or "dropped: <why>" after it. Tests are the ones naming the file.',
        '',
        '| Their side | Files | Hunks |',
        '|---|---|---|',
    ]
    by_letter = collections.Counter(r[2] for r in rows)
    for letter in ('M', 'R', 'A', 'D', 'U'):
        if by_letter[letter]:
            lines.append(f'| {THEIR_WORD[letter]} | {by_letter[letter]} | {totals[letter]} |')
    lines.append('')
    order = {'M': 0, 'R': 1, 'A': 2, 'D': 3, 'U': 4}
    for path, status, letter, their_path, hunks, commits in sorted(rows, key=lambda r: (order[r[2]], r[0])):
        ours_word = {'A': 'added by us', 'D': 'deleted by us', 'M': 'changed by us'}.get(status, status)
        named = sorted(tests.get(Path(path).stem, ()))
        lines.append(f'## `{path}`')
        lines.append('')
        extra = f' as `{their_path}`' if their_path != path else ''
        lines.append(f'{ours_word}; {THEIR_WORD[letter]}{extra}. ' +
                     (f'Tests naming it: {", ".join(named)}.' if named else 'No test names it.'))
        lines.append('')
        if status in ('A', 'D'):
            h = hunks[0] if hunks else None
            n = (h[3] if status == 'A' else h[1]) if h else 0
            issues, switches, toggles, note = describe(h[5], h[6]) if h else ([], [], [], '')
            facts = [f'whole file ({n} lines)']
            if note: facts.append(f'"{md_cell(note)}"')
            if issues: facts.append(' '.join(f'#{i}' for i in issues))
            if switches: facts.append(', '.join(switches[:8]) + (' ...' if len(switches) > 8 else ''))
            cs = commits[0] if commits else []
            if cs: facts.append('commits ' + ', '.join(f'{c} ({md_cell(subjects.get(c, ""), 60)})' for c in cs[:3]))
            lines.append(f'- [ ] {"; ".join(facts)}')
            lines.append('')
            continue
        for h, cs in zip(hunks, commits):
            o, oc, n, nc, ctx, added, removed = h
            issues, switches, toggles, note = describe(added, removed)
            where = f'L{n}' + (f'-{n + nc - 1}' if nc > 1 else '') if nc else f'after L{n} (deleted base L{o}-{o + oc - 1})'
            facts = [f'{where} (+{nc} -{oc})']
            if ctx: facts.append(f'in `{md_cell(ctx, 70)}`')
            if note: facts.append(f'"{md_cell(note)}"')
            if issues: facts.append(' '.join(f'#{i}' for i in issues))
            if switches: facts.append(', '.join(switches[:6]) + (' ...' if len(switches) > 6 else ''))
            if toggles: facts.append('toggles ' + ', '.join(toggles))
            if cs: facts.append('commits ' + ', '.join(f'{c} ({md_cell(subjects.get(c, ""), 60)})' for c in cs[:3]) +
                                (f' +{len(cs) - 3}' if len(cs) > 3 else ''))
            lines.append(f'- [ ] {"; ".join(facts)}')
        lines.append('')
    out_path.write_text('\n'.join(lines) + '\n', encoding='utf-8', newline='\r\n')
    print(f'{totals["hunks"]} hunks in {len(rows)} files; their side: ' +
          ', '.join(f'{THEIR_WORD[k].split(":")[0]} {totals[k]}' for k in ('M', 'R', 'A', 'D', 'U') if totals[k]) +
          f'; written {out_path}')


if __name__ == '__main__':
    main()
