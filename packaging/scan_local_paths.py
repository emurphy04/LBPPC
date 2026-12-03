# SPDX-License-Identifier: GPL-2.0-or-later
"""The packages' check that no path of the build PC is left in a release file (packaging/windows/package.sh,
packaging/linux/package.sh). From LittleBigPlanet 3 PC (sethlikepie, Emre_exe; packaging/windows/scan_local_paths.py,
"PT4B-RELEASE"), unchanged but for this text. Files of any kind can be given; text files are searched the same way.
Looks for every --needle (case-insensitive, as ASCII/UTF-8 and as UTF-16LE, the launcher's wide
strings) and for MSYS2 paths of the build drive (/f/<name>, --posix-drive f; case-sensitive and not
inside a longer path, as in a docstring's 'b/d/f/'). A PyInstaller executable (LBPPC.exe) is
also checked unpacked: its embedded files, and the file name and string constants of every module
built in (run.py and scripts/*.py among them). Prints each hit; exit code 1 when there is one.
Run with the packaging Python (PyInstaller installed):
  python scan_local_paths.py --needle F:/ --needle msys64 --posix-drive f file.exe ..."""
import argparse
import re
import sys
from pathlib import Path


def runner_blobs(exe):
    """The embedded files and module strings of a PyInstaller executable (none for another file)."""
    try:
        from PyInstaller.archive.readers import PKG_ITEM_PYZ, CArchiveReader
        archive = CArchiveReader(str(exe))
    except Exception:
        return

    def code_strings(code):
        yield code.co_filename
        for const in code.co_consts:
            if hasattr(const, 'co_filename'):
                yield from code_strings(const)
            elif isinstance(const, str):
                yield const

    for name, entry in archive.toc.items():
        if entry[-1] == PKG_ITEM_PYZ:
            pyz = archive.open_embedded_archive(name)
            for module in pyz.toc:
                code = pyz.extract(module)
                if code is not None:
                    yield f'{exe.name} module {module}', '\n'.join(code_strings(code)).encode('utf-8', 'replace')
        else:
            data = archive.extract(name)
            if isinstance(data, bytes):
                yield f'{exe.name} file {name}', data


def _inside_url(data, start):
    """True when the match at `start` is part of an http(s) URL (ASCII or UTF-16LE): a third-party
    source link (e.g. PyInstaller's loader quoting MetPy's GitHub URL) is not this PC's path, even
    when the checkout sits at a short path such as /src."""
    window = data[max(0, start - 800):start]
    ascii_url = re.search(rb'https?://[^\s\'"<>()]*$', window, re.IGNORECASE)
    if ascii_url:
        return True
    wide_url = re.search(rb'h\x00t\x00t\x00p\x00(?:s\x00)?:\x00/\x00/\x00(?:[^\x00\s]\x00)*$', window,
                         re.IGNORECASE)
    return bool(wide_url)


def scan(label, data, patterns, allow=()):
    hits = {}
    for pattern in patterns:
        for match in pattern.finditer(data):
            # Known third-party build-machine prefixes (e.g. MSYS2's own package builder, D:/W/B/src/
            # in the mingw-w64 CRT that every CLANG64 program links): not this PC's paths.
            if any(data.startswith(prefix, match.start()) for prefix in allow):
                continue
            if _inside_url(data, match.start()):
                continue
            start = max(0, match.start() - 40)
            text = data[start:match.end() + 60]
            text = text.replace(b'\0', b'') if len(match.group(0)) > 1 and match.group(0)[1:2] == b'\0' else text
            snippet = re.sub(rb'[^ -~]', b'.', text).decode('ascii')
            hits.setdefault(snippet, 0)
            hits[snippet] += 1
    return [f'{label}: {count}x ...{snippet}...' for snippet, count in hits.items()]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--needle', action='append', default=[])
    parser.add_argument('--posix-drive', default='')
    parser.add_argument('--allow', action='append', default=[],
                        help='a path prefix that is not this PC (third-party build machines); hits starting with it are ignored')
    parser.add_argument('files', nargs='+', type=Path)
    args = parser.parse_args()
    allow = tuple(a.encode('utf-8') for a in args.allow) + \
        tuple(b''.join(bytes([c]) + b'\0' for c in a.encode('ascii')) for a in args.allow)
    patterns = []
    for needle in args.needle:
        patterns.append(re.compile(re.escape(needle.encode('utf-8')), re.IGNORECASE))
        wide = b''.join(re.escape(bytes([c])) + b'\\x00' for c in needle.encode('ascii'))
        patterns.append(re.compile(wide, re.IGNORECASE))
    if args.posix_drive:
        drive = re.escape(args.posix_drive.lower().encode('ascii'))
        patterns.append(re.compile(rb'(?<![A-Za-z0-9_./\\-])/' + drive + rb'/[A-Za-z0-9_]'))
        patterns.append(re.compile(rb'(?<![A-Za-z0-9_./\\-]\x00)/\x00' + drive + rb'\x00/\x00[A-Za-z0-9_]\x00'))
    found = []
    for path in args.files:
        found += scan(str(path), path.read_bytes(), patterns, allow)
        for label, data in runner_blobs(path):
            found += scan(label, data, patterns, allow)
    for line in found:
        print(line)
    print(f'Local paths: {len(found)} found in {len(args.files)} binaries')
    return 1 if found else 0


if __name__ == '__main__':
    sys.exit(main())
