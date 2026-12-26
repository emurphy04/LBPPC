"""Shader lists from and for other players (0.2.1). Standard library only; runs on the launcher's threads.

Fetching (no opt-in needed): the launcher asks the list server for its published list (GET <base>/list.json). When
there is a newer one than the list installed under user/shader-lists/, for this game's shader build, it is
downloaded, checked against the manifest's SHA-256 and size, read through the same checks as every list
(scripts/shader_list_format.py), and put in place atomically (user/shader-lists/current.bin and current.json). run.py
hands the game that list before the one shipped in the package; the game uses the first that is for its build and
passes its own checks (video_core/shader_list.cpp). A list the game refused (user/cache/shader_list_refused.txt) is
deleted and not downloaded again.

Sharing (opt-in, launcher.json diagnostics share_shaders, off by default): after a game session ends, the launcher
makes a contribution from the player's shader cache with the tool's own code (scripts/shader_list_cache.py: which
game shaders this PC used and with which settings, where they are in the game files; no shader code, no file paths,
no names), and uploads only entries it has not uploaded before (user/shader-lists/uploaded.txt: a digest per entry).
Uploads are POST <base>/upload, one list file each (at most 8 MiB unpacked, so a large contribution goes in parts),
sent gzip-compressed (Content-Encoding: gzip, at most 2 MiB), with the launcher's version and the list format in
headers, no cookies, no account. Offline, or the server refusing: nothing
is said and nothing is retried until the next session.

The server: server/linux/shader-lists in the accounts worktree (its README), protocol shaders/v1:
    GET  /list.json -> {"format", "serial", "sha256", "size", "url", "entries", "contributors"[, "build"]} or 404
    POST /upload    (body raw, or Content-Encoding: gzip)
                    -> 200 {"accepted": n, "new": m} | 400 invalid | 413 too large | 415 format | 429 slow down
"""
import gzip
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import threading
import urllib.error
import urllib.parse
import urllib.request
import zlib

import shader_list_cache as C
import shader_list_format as F
import tls_trust

BASE_URL = 'https://play.lbppc.com/shaders/v1'
USER_AGENT = 'LBPPC-launcher'  # nothing about the player
TIMEOUT = 10
SERIAL = re.compile(r'\d{8}-\d{2}\Z')
SHA256 = re.compile(r'[0-9a-f]{64}\Z')
UPLOAD_PART = 7 << 20  # a contribution's parts stay below the server's 8 MiB


class Error(Exception):
    """Why a fetch or an upload did not happen (never shown to the player; the launcher's log at most)."""


def base_url(settings=None):
    """The list server: LBPPC_SHADER_SERVER (tests, a server on this PC), launcher.json shader_server, else LBPPC's."""
    url = os.environ.get('LBPPC_SHADER_SERVER') or (settings or {}).get('shader_server') or BASE_URL
    return url.rstrip('/')


def folder(user):
    return Path(user) / 'shader-lists'


def _open(request, timeout):
    context = tls_trust.context() if request.full_url.startswith('https:') else None
    return urllib.request.urlopen(request, timeout=timeout, context=context)


def _same_site(url, base):
    """Only lists from the list server itself (a manifest naming another site is not followed)."""
    a, b = urllib.parse.urlsplit(url), urllib.parse.urlsplit(base)
    return (a.scheme, a.netloc) == (b.scheme, b.netloc) and a.scheme in ('https', 'http') and \
        (a.scheme == 'https' or a.hostname in ('127.0.0.1', 'localhost'))


def game_build(root, user):
    """This game's shader build: the shipped list's (packaging checks it is the game's), else the cache's build.bin
    (the game writes it at every start). '' when neither is there."""
    for path in (Path(root) / 'bin' / 'lbp3-shaders.bin', Path(root) / 'out' / 'lbp3-shaders.bin'):
        try:
            with open(path, 'rb') as f:
                build = F.header_build(f.read(36))
        except OSError:
            continue
        if build:
            return build
    return C.shader_build(str(Path(user) / 'cache' / 'CUSA00473'))


def fnv(data):
    """ShaderList::Fingerprint: how the game names a list it refused."""
    h = 0xcbf29ce484222325
    for b in data:
        h = ((h ^ b) * 0x100000001b3) & F.MASK64
    return h


def refused_by_game(user):
    try:
        text = (Path(user) / 'cache' / 'shader_list_refused.txt').read_text(encoding='ascii', errors='replace')
    except OSError:
        return set()
    return {int(word, 16) for word in text.split() if re.fullmatch(r'[0-9a-f]{16}', word)}


def _read_json(path):
    try:
        value = json.loads(Path(path).read_text(encoding='utf-8'))
    except (OSError, ValueError):
        return {}
    return value if isinstance(value, dict) else {}


def _write_atomic(path, data):
    path = Path(path)
    part = path.with_name(path.name + '.part')
    with open(part, 'wb') as f:
        f.write(data)
        f.flush()
        os.fsync(f.fileno())
    os.replace(part, path)


def installed(user):
    """(path, manifest) of the downloaded list, or (None, {})."""
    lists = folder(user)
    path, manifest = lists / 'current.bin', _read_json(lists / 'current.json')
    return (path, manifest) if path.is_file() and manifest else (None, {})


def forget_refused(user):
    """A downloaded list the game refused (it ended the game twice while preparing it) is deleted, and its SHA-256
    remembered so the same list is not downloaded again."""
    path, manifest = installed(user)
    if not path:
        return False
    try:
        data = path.read_bytes()
    except OSError:
        return False
    if fnv(data) not in refused_by_game(user):
        return False
    state = _read_json(folder(user) / 'state.json')
    state['refused'] = sorted(set(state.get('refused', [])) | {manifest.get('sha256', '')})[-64:]
    _write_atomic(folder(user) / 'state.json', json.dumps(state, indent=1).encode())
    for name in ('current.bin', 'current.json'):
        (folder(user) / name).unlink(missing_ok=True)
    return True


def fetch(user, build, base=BASE_URL, timeout=TIMEOUT, cancelled=lambda: False):
    """Installs the published list when it is newer than the one installed and for `build` ('' = any). Returns
    'installed <serial>', 'current', 'none' (nothing published, or not for this build); raises Error otherwise."""
    forget_refused(user)
    request = urllib.request.Request(f'{base}/list.json', headers={'User-Agent': USER_AGENT,
                                                                   'Accept': 'application/json'})
    try:
        with _open(request, timeout) as reply:
            manifest = json.loads(reply.read(64 << 10))
    except urllib.error.HTTPError as error:
        if error.code == 404:
            return 'none'
        raise Error(f'list.json: HTTP {error.code}') from None
    except (OSError, ValueError) as error:
        raise Error(f'list.json: {error}') from None
    if not isinstance(manifest, dict):
        raise Error('list.json: not an object')
    serial, sha256, size, url = (manifest.get(k) for k in ('serial', 'sha256', 'size', 'url'))
    if manifest.get('format') != F.FORMAT:
        return 'none'  # a list format this launcher does not read
    if not (isinstance(serial, str) and SERIAL.match(serial) and isinstance(sha256, str) and SHA256.match(sha256)
            and isinstance(size, int) and 36 <= size <= F.MAX_LIST_BYTES and isinstance(url, str) and url):
        raise Error('list.json: fields missing or out of range')
    if build and isinstance(manifest.get('build'), str) and manifest['build'] != build:
        return 'none'
    _path, current = installed(user)
    if current.get('sha256') == sha256 or (current.get('serial', '') >= serial and current.get('build') == build):
        return 'current'
    if sha256 in _read_json(folder(user) / 'state.json').get('refused', []):
        return 'current'
    source = urllib.parse.urljoin(f'{base}/', url)
    if not _same_site(source, base):
        raise Error('list.json: the list is on another site')
    request = urllib.request.Request(source, headers={'User-Agent': USER_AGENT, 'Accept-Encoding': 'gzip',
                                                      'Accept': 'application/octet-stream'})
    digest, chunks, got = hashlib.sha256(), [], 0
    try:
        with _open(request, 30) as reply:
            gzipped = (reply.headers.get('Content-Encoding') or '').lower() == 'gzip'
            inflate = zlib.decompressobj(16 + zlib.MAX_WBITS) if gzipped else None
            while True:
                if cancelled():
                    return 'cancelled'
                block = reply.read(1 << 20)
                if not block:
                    break
                if inflate:
                    block = inflate.decompress(block, size + 1 - got)
                got += len(block)
                if got > size:
                    raise Error('the list is larger than its manifest says')
                digest.update(block)
                chunks.append(block)
    except (OSError, zlib.error) as error:
        raise Error(f'download: {error}') from None
    data = b''.join(chunks)
    if len(data) != size or digest.hexdigest() != sha256:
        raise Error('the list does not match its manifest (size or SHA-256)')
    try:
        lst, _left_out = F.read(data, build=build or None)
    except F.ListError as error:
        raise Error(f'the list is not usable: {error}') from None
    if not lst.metas:
        raise Error('the list holds no shaders')
    lists = folder(user)
    lists.mkdir(parents=True, exist_ok=True)
    _write_atomic(lists / 'current.bin', data)
    _write_atomic(lists / 'current.json', json.dumps(
        {'serial': serial, 'sha256': sha256, 'size': size, 'build': lst.build, 'format': F.FORMAT,
         'entries': sum(lst.counts().values())}, indent=1).encode())
    return f'installed {serial}'


# ---------------------------------------------------------------- contributions

def digest(kind, name, data):
    """An entry as the server counts it (shader_list_format.identity: a recording's memory values left out), so a
    rebuilt cache's entries are not sent again only because their addresses moved."""
    return F.identity(kind, name, data)[:32]


def uploaded(user):
    try:
        text = (folder(user) / 'uploaded.txt').read_text(encoding='ascii', errors='replace')
    except OSError:
        return set()
    return set(text.split())


def remember_uploaded(user, digests):
    lists = folder(user)
    lists.mkdir(parents=True, exist_ok=True)
    with open(lists / 'uploaded.txt', 'a', encoding='ascii') as f:
        f.write(''.join(d + '\n' for d in sorted(digests)))


def known_locations(root, user):
    """Where programs are in the game files, as far as this PC knows: the installed lists' and its own earlier
    searches (user/shader-lists/locations.json; also the programs searched for and not found)."""
    known = {}
    for path in (Path(root) / 'bin' / 'lbp3-shaders.bin', Path(root) / 'out' / 'lbp3-shaders.bin',
                 folder(user) / 'current.bin'):
        try:
            known.update(C.located_in(path.read_bytes()))
        except OSError:
            pass
    saved = _read_json(folder(user) / 'locations.json')
    for h, value in (saved.get('found') or {}).items():
        try:
            f, sha1, footer = value
            known.setdefault(int(h, 16), (f, bytes.fromhex(sha1), int(footer)))
        except (TypeError, ValueError):
            continue
    missing = set()
    for h in saved.get('missing') or []:
        try:
            missing.add(int(h, 16))
        except (TypeError, ValueError):
            pass
    return known, missing


def contribution(root, user, game, update=None, cancelled=lambda: False):
    """The player's contribution: (parts, digests) where parts are list files (bytes) of at most UPLOAD_PART each,
    holding every entry not uploaded before (with the shaders its pipelines name), and digests the new entries'.
    ([], set()) when there is nothing new. Reads the game files only for programs this PC has not located yet."""
    cache = Path(user) / 'cache' / 'CUSA00473'
    if not (cache / 'build.bin').is_file():
        return [], set()
    known, missing = known_locations(root, user)
    lst, _report = C.from_caches([str(cache)], None, locations=known)
    programs = {F.parse_meta(blob).pgm_hash for blob in lst.metas.values()}
    wanted = programs - set(lst.locations) - missing
    if game and wanted:
        found = C.locate(game, wanted, update, cancelled=cancelled)
        if cancelled():
            return [], set()
        lists = folder(user)
        lists.mkdir(parents=True, exist_ok=True)
        saved = _read_json(lists / 'locations.json')
        saved.setdefault('found', {}).update(
            {f'{h:016x}': [f, sha1.hex(), footer] for h, (f, sha1, footer) in found.items()})
        saved['missing'] = sorted({f'{h:016x}' for h in (missing | (wanted - found.keys()))})
        _write_atomic(lists / 'locations.json', json.dumps(saved).encode())
        lst.locations.update(found)
        lst, _ = F.read(F.write(lst))
    done = uploaded(user)
    entries = {(kind, name): data for kind, name, data in lst.entries()}
    new = {key for key, data in entries.items() if digest(*key, data) not in done}
    if not new:
        return [], set()
    return split(lst, new), {digest(*key, entries[key]) for key in new}


def split(lst, new):
    """The new entries of a list as list files of at most UPLOAD_PART each. A pipeline goes with the shaders it
    names, a shader with its location and attribute V#s (each part is a list the server can check on its own)."""
    infos = {F.parse_meta(blob).perm_hash: (name, F.parse_meta(blob)) for name, blob in lst.metas.items()}
    groups = []
    grouped = set()
    for kind, name in sorted(new):
        if kind != 'key':
            continue
        blob = lst.keys[name]
        stages = struct.unpack_from('<6Q', blob, 8)[:6] if blob[4] == 0 else struct.unpack_from('<Q', blob, 8)
        metas = [infos[h][0] for h in stages if h and h in infos]
        groups.append(({name}, set(metas)))
        grouped.update(metas)
    for kind, name in sorted(new):
        if kind == 'meta' and name not in grouped:
            groups.append((set(), {name}))
    new_programs = {int(name, 16) for kind, name in new if kind == 'location'}
    new_sharps = {int(name, 16) for kind, name in new if kind == 'sharps'}
    for kind, name in sorted(new):  # a new location or V# set of a shader uploaded before: with that shader
        if kind in ('location', 'sharps'):
            h = int(name, 16)
            owner = next((n for perm, (n, info) in sorted(infos.items())
                          if (info.pgm_hash == h if kind == 'location' else perm == h)), None)
            if owner and owner not in grouped:
                groups.append((set(), {owner}))
                grouped.add(owner)

    def make(keys, metas):
        part = F.ShaderList(lst.versions, lst.build)
        part.metas = {n: lst.metas[n] for n in sorted(metas)}
        part.keys = {n: lst.keys[n] for n in sorted(keys)}
        perms = {F.parse_meta(lst.metas[n]).perm_hash for n in metas}
        programs = {F.parse_meta(lst.metas[n]).pgm_hash for n in metas}
        part.locations = {h: w for h, w in lst.locations.items() if h in programs and
                          (h in new_programs or any(('meta', n) in new for n in metas))}
        part.sharps = {p: b for p, b in lst.sharps.items() if p in perms}
        return part

    parts, keys, metas, size = [], set(), set(), 0
    for group_keys, group_metas in groups:
        added = sum(len(lst.metas[n]) + 32 for n in group_metas - metas) + \
            sum(len(lst.keys[n]) + 32 for n in group_keys)
        if keys | metas and size + added > UPLOAD_PART:
            parts.append(make(keys, metas))
            keys, metas, size = set(), set(), 0
            added = sum(len(lst.metas[n]) + 32 for n in group_metas) + sum(len(lst.keys[n]) + 32 for n in group_keys)
        keys |= group_keys
        metas |= group_metas
        size += added
    if keys or metas:
        parts.append(make(keys, metas))
    return [F.write(part) for part in parts]


def upload(parts, version, base=BASE_URL, timeout=TIMEOUT):
    """Uploads each part; returns [(status, accepted, new)] for the parts sent. Stops at the first part the server
    asks to wait for (429) or cannot be reached for (Error)."""
    results = []
    for data in parts:
        body = gzip.compress(data, 6, mtime=0)  # (Content-Encoding: gzip; the server caps the unpacked size)
        if len(data) > F.MAX_UPLOAD_BYTES or len(body) > F.MAX_GZIP_UPLOAD_BYTES:
            results.append((413, 0, 0))
            continue
        request = urllib.request.Request(f'{base}/upload', data=body, method='POST', headers={
            'User-Agent': USER_AGENT, 'Content-Type': 'application/octet-stream', 'Content-Encoding': 'gzip',
            'X-LBPPC-Version': version, 'X-LBPPC-List-Format': str(F.FORMAT)})
        try:
            with _open(request, timeout) as reply:
                answer = json.loads(reply.read(4096) or b'{}')
            results.append((200, int(answer.get('accepted', 0)), int(answer.get('new', 0))))
        except urllib.error.HTTPError as error:
            if error.code == 429 or error.code >= 500:
                raise Error(f'upload: HTTP {error.code}') from None
            results.append((error.code, 0, 0))  # refused as it is: not sent again
        except (OSError, ValueError) as error:
            raise Error(f'upload: {error}') from None
    return results


def share(root, user, game, update, version, base=BASE_URL, cancelled=lambda: False):
    """After a session, with sharing on: the contribution, uploaded. Returns a line for the launcher's log or None."""
    parts, digests = contribution(root, user, game, update, cancelled)
    if not parts or cancelled():
        return None
    sent = []
    try:
        results = upload(parts, version, base)
    except Error:
        return None
    # Every part the server answered (accepted, or refused as it is) is not sent again; the digests are per entry, so
    # a part that was not answered is made again next time.
    if len(results) == len(parts):
        remember_uploaded(user, digests)
    accepted = sum(r[1] for r in results)
    sent = [r for r in results if r[0] == 200]
    return f'Launcher: shader list shared ({len(sent)} of {len(parts)} parts, {accepted} entries accepted)'


class Background:
    """The launcher's sharing work on a thread of its own: started after a session, cancelled when Play is pressed
    (the game gets the disk to itself)."""

    def __init__(self):
        self.thread = None
        self.stop = threading.Event()
        self.result = None

    def start(self, work):
        if self.thread and self.thread.is_alive():
            return
        self.stop.clear()

        def run():
            try:
                self.result = work(self.stop.is_set)
            except Exception as error:  # noqa: BLE001 - never more than a line in the log
                self.result = f'Launcher: shader list sharing stopped: {type(error).__name__}'
        self.thread = threading.Thread(target=run, daemon=True)
        self.thread.start()

    def cancel(self):
        self.stop.set()
