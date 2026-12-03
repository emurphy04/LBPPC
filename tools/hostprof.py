#!/usr/bin/env python3
"""Ranks host functions from a LBP3_PROFILE_HOST sample file (src/runtime_sampler.c).

usage: hostprof.py <samples.bin> <lbp3-probe.exe> [--thread WORD] [--from S] [--to S] [--top N]
       [--focus FUNC]   (callees of FUNC, inclusive share)
Self = leaf function share of the thread's samples; incl = share of samples with the function
anywhere on the unwound stack. Addresses outside the exe are grouped per module.
"""
import argparse, collections, os, struct, subprocess, sys

def load(path):
    data = open(path, 'rb').read()
    i, base, names, mods, samples = 0, 0, {}, [], []
    while i + 4 <= len(data):
        tag, = struct.unpack_from('<I', data, i); i += 4
        if tag == 0xfffe0000:
            base, = struct.unpack_from('<Q', data, i); i += 8
        elif tag == 0xfffd0000:
            b, s = struct.unpack_from('<QQ', data, i); i += 16
            mods.append((b, b + s, data[i:i + 64].split(b'\0')[0].decode(errors='replace'))); i += 64
        elif tag & 0xffff0000 == 0xffff0000:
            names[tag & 0xffff] = data[i:i + 64].split(b'\0')[0].decode(errors='replace'); i += 64
        else:
            if i + 8 > len(data): break
            ms, depth = struct.unpack_from('<II', data, i); i += 8
            if i + 8 * depth > len(data): break
            frames = struct.unpack_from('<%dQ' % depth, data, i); i += 8 * depth
            samples.append((tag, ms, frames))
    return base, names, mods, samples

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('samples'); ap.add_argument('exe')
    ap.add_argument('--thread', default='GpuCommand'); ap.add_argument('--from', dest='t0', type=float, default=0)
    ap.add_argument('--to', dest='t1', type=float, default=1e9); ap.add_argument('--top', type=int, default=40)
    ap.add_argument('--focus', default='')
    ap.add_argument('--stacks', type=int, default=0, help='print the N most common collapsed stacks')
    a = ap.parse_args()
    base, names, mods, samples = load(a.samples)
    slots = {s for s, n in names.items() if a.thread in n}
    sel = [f for s, ms, f in samples if s in slots and a.t0 * 1000 <= ms < a.t1 * 1000]
    exe_mod = next(((lo, hi) for lo, hi, n in mods if n.lower().endswith('.exe')), (base, base + (1 << 31)))
    addrs = sorted({x for f in sel for x in f if exe_mod[0] <= x < exe_mod[1]})
    sym = {}
    if addrs:
        tool = r'C:\msys64\clang64\bin\llvm-symbolizer.exe'
        inp = '\n'.join(hex(x - base + 0x140000000) for x in addrs) + '\n'
        out = subprocess.run([tool, '--obj=' + a.exe, '--functions=linkage', '--demangle', '--no-inlines'],
                             input=inp, capture_output=True, text=True).stdout.split('\n\n')
        for x, block in zip(addrs, out):
            lines = block.strip().split('\n')
            n = lines[0] if lines and lines[0] else hex(x)
            sym[x] = n.split('(')[0] if '(' in n else n
    def name(x):
        if x in sym: return sym[x]
        for lo, hi, n in mods:
            if lo <= x < hi: return '[' + n + ']'
        return '[?]'
    total = len(sel)
    print('threads:', ', '.join(names[s] for s in sorted(slots)), '| samples', total)
    if not total: return
    self_c, incl_c = collections.Counter(), collections.Counter()
    focus_c = collections.Counter(); focus_n = 0
    for f in sel:
        ns = [name(x) for x in f]
        self_c[ns[0]] += 1
        for n in set(ns): incl_c[n] += 1
        if a.focus:
            for k, n in enumerate(ns):
                if a.focus in n:
                    focus_n += 1
                    focus_c[ns[k - 1] if k else '(self)'] += 1
                    break
    print('\n== self ==')
    for n, c in self_c.most_common(a.top): print('%6.2f%%  %s' % (100 * c / total, n[:150]))
    print('\n== inclusive ==')
    for n, c in incl_c.most_common(a.top): print('%6.2f%%  %s' % (100 * c / total, n[:150]))
    if a.stacks:
        st = collections.Counter()
        for f in sel:
            ns = [name(x) for x in f]
            ns = [n for k, n in enumerate(ns) if not k or n != ns[k - 1]]
            st[' < '.join(ns[:12])] += 1
        print('\n== stacks ==')
        for n, c in st.most_common(a.stacks): print('%6.2f%%  %s' % (100 * c / total, n[:400]))
    if a.focus:
        print('\n== direct callees of %s (%.2f%% of samples) ==' % (a.focus, 100 * focus_n / total))
        for n, c in focus_c.most_common(a.top): print('%6.2f%%  %s' % (100 * c / total, n[:150]))

def _unused(): pass

if __name__ == '__main__':
    main()
