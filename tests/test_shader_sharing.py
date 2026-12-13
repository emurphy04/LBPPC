# SPDX-License-Identifier: GPL-2.0-or-later
"""launcher/shader_sharing.py against a list server on this PC (no game data, no network):

- fetch: nothing published (404) is nothing; a newer list is downloaded, checked against its manifest's SHA-256 and
  size and the format's checks, and installed atomically; the same list again is "current"; a list that does not
  match its manifest, is not a usable list, is on another site or for another shader build is not installed; a gzip
  reply is unpacked; a list the game refused is deleted and not downloaded again;
- share: a contribution from a cache folder is uploaded with the protocol's headers, and only once; a new pipeline
  goes up with the shaders it names; a contribution larger than a part is split into lists the server can check on
  their own; offline or "slow down" (429): nothing is remembered and nothing raised.
usage: python tests/test_shader_sharing.py"""
import gzip
import hashlib
import http.server
import json
import struct
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tests'))
sys.path.insert(0, str(ROOT / 'scripts'))
sys.path.insert(0, str(ROOT / 'launcher'))
import shader_list_fixture as X  # noqa: E402
import shader_list_format as F  # noqa: E402
import shader_sharing as SH  # noqa: E402


class Server:
    """GET /list.json and the list, POST /upload: what the tests set, and every upload kept."""

    def __init__(self):
        self.manifest, self.files, self.uploads, self.status, self.gzip = None, {}, [], 200, False
        owner = self

        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def do_GET(self):
                path = self.path.split('?')[0]
                if path.endswith('/list.json') and owner.manifest is not None:
                    self.reply(200, json.dumps(owner.manifest).encode(), 'application/json')
                elif path in owner.files:
                    body = owner.files[path]
                    if owner.gzip:
                        self.send_response(200)
                        body = gzip.compress(body)
                        self.send_header('Content-Encoding', 'gzip')
                        self.send_header('Content-Length', str(len(body)))
                        self.end_headers()
                        self.wfile.write(body)
                        return
                    self.reply(200, body, 'application/octet-stream')
                else:
                    self.reply(404, b'{}', 'application/json')

            def do_POST(self):
                body = self.rfile.read(int(self.headers.get('Content-Length', 0)))
                owner.uploads.append((self.headers, body))
                if owner.status != 200:
                    self.reply(owner.status, b'{}', 'application/json')
                    return
                if (self.headers.get('Content-Encoding') or '') == 'gzip':
                    body = F.gunzip_limited(body)
                    owner.uploads[-1] = (self.headers, body)
                lst, _ = F.read(body, max_bytes=F.MAX_UPLOAD_BYTES)
                n = sum(lst.counts().values())
                self.reply(200, json.dumps({'accepted': n, 'new': n}).encode(), 'application/json')

            def reply(self, code, body, kind):
                self.send_response(code)
                self.send_header('Content-Type', kind)
                self.send_header('Content-Length', str(len(body)))
                self.end_headers()
                self.wfile.write(body)

        self.httpd = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
        self.base = f'http://127.0.0.1:{self.httpd.server_address[1]}/shaders/v1'
        threading.Thread(target=self.httpd.serve_forever, daemon=True).start()

    def publish(self, data, serial='20261213-01', build=None, **changes):
        self.files['/shaders/v1/lbp3-shaders-%s.bin' % serial] = data
        self.manifest = {'format': F.FORMAT, 'serial': serial, 'sha256': hashlib.sha256(data).hexdigest(),
                         'size': len(data), 'url': 'lbp3-shaders-%s.bin' % serial, 'entries': 7, 'contributors': 2}
        if build:
            self.manifest['build'] = build
        self.manifest.update(changes)

    def close(self):
        self.httpd.shutdown()
        self.httpd.server_close()


def write_cache(user, extra=0, address=0):
    """A cache folder as the game leaves it, with `extra` more fragment shaders each in a pipeline of its own."""
    cache = Path(user) / 'cache' / 'CUSA00473'
    cache.mkdir(parents=True, exist_ok=True)
    (cache / 'build.bin').write_bytes(X.BUILD.encode())
    v, vp = X.meta(X.VERTEX, X.PROGRAMS['vertex'], 1, attributes=2, walker=b'\x90\xc3', trailer=1, address=address)
    (cache / f'0x{vp:016x}.meta').write_bytes(v)
    (cache / f'0x{vp:016x}_vs.meta').write_bytes(X.sharps(address=address))
    for k in range(1 + extra):
        f, fp = X.meta(X.FRAGMENT, X.PROGRAMS['fragment'] + k, 0, walker=b'\x90\xc3', trailer=2, address=address)
        (cache / f'0x{fp:016x}.meta').write_bytes(f)
        name, key = X.graphics_key(fp, vp, garbage=True)
        (cache / f'{name}.key').write_bytes(key)
    return cache


class FetchTest(unittest.TestCase):
    def setUp(self):
        self.server = Server()
        self.temp = tempfile.TemporaryDirectory()
        self.user = Path(self.temp.name) / 'user'
        self.data = F.write(X.sample_list())

    def tearDown(self):
        self.server.close()
        self.temp.cleanup()

    def fetch(self, build=X.BUILD):
        return SH.fetch(self.user, build, self.server.base)

    def test_nothing_published(self):
        self.assertEqual(self.fetch(), 'none')
        self.assertFalse((self.user / 'shader-lists' / 'current.bin').exists())

    def test_installed_then_current(self):
        self.server.publish(self.data, build=X.BUILD)
        self.assertEqual(self.fetch(), 'installed 20261213-01')
        self.assertEqual((self.user / 'shader-lists' / 'current.bin').read_bytes(), self.data)
        manifest = json.loads((self.user / 'shader-lists' / 'current.json').read_text())
        self.assertEqual((manifest['serial'], manifest['build']), ('20261213-01', X.BUILD))
        self.assertEqual(self.fetch(), 'current')
        self.assertFalse(list((self.user / 'shader-lists').glob('*.part')))

    def test_not_installed(self):
        self.server.publish(self.data)
        self.assertEqual(self.fetch(), 'installed 20261213-01')
        bad = [('another SHA-256', dict(sha256='0' * 64)), ('another size', dict(size=len(self.data) + 1)),
               ('another site', dict(url='https://example.invalid/x.bin')), ('a bad serial', dict(serial='latest'))]
        other = X.sample_list()
        other.keys.pop(next(n for n in other.keys if n.startswith('c_')))
        other = F.write(other)
        for what, changes in bad:
            self.server.publish(other, **{'serial': '20261214-01', **changes})
            with self.assertRaises(SH.Error, msg=what):
                self.fetch()
            self.assertEqual((self.user / 'shader-lists' / 'current.bin').read_bytes(), self.data, what)
        self.server.publish(b'LBPSLST3' + b'\0' * 100, serial='20261214-02')
        with self.assertRaises(SH.Error):
            self.fetch()
        self.server.publish(self.data, serial='20261214-03', build='fedcba9876543210')
        self.assertEqual(self.fetch(), 'none')
        self.server.publish(self.data, serial='20261214-04', format=F.FORMAT + 1)
        self.assertEqual(self.fetch(), 'none')

    def test_gzip(self):
        self.server.gzip = True
        self.server.publish(self.data)
        self.assertEqual(self.fetch(), 'installed 20261213-01')
        self.assertEqual((self.user / 'shader-lists' / 'current.bin').read_bytes(), self.data)

    def test_refused_by_the_game(self):
        self.server.publish(self.data)
        self.fetch()
        cache = self.user / 'cache'
        cache.mkdir(parents=True)
        (cache / 'shader_list_refused.txt').write_text('%016x\n' % SH.fnv(self.data))
        self.assertEqual(self.fetch(), 'current')  # deleted, and the same list is not taken again
        self.assertFalse((self.user / 'shader-lists' / 'current.bin').exists())

    def test_offline(self):
        start = time.time()
        with self.assertRaises(SH.Error):
            SH.fetch(self.user, X.BUILD, 'http://127.0.0.1:9/shaders/v1', timeout=2)
        self.assertLess(time.time() - start, 5)


class ShareTest(unittest.TestCase):
    def setUp(self):
        self.server = Server()
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name) / 'root'
        self.user = Path(self.temp.name) / 'user'
        self.root.mkdir()

    def tearDown(self):
        self.server.close()
        self.temp.cleanup()

    def share(self):
        return SH.share(self.root, self.user, None, None, '0.2.1', self.server.base)

    def test_once_and_new_only(self):
        write_cache(self.user)
        self.assertIn('1 of 1 parts', self.share())
        headers, body = self.server.uploads[0]
        self.assertEqual((headers['Content-Type'], headers['Content-Encoding']), ('application/octet-stream', 'gzip'))
        self.assertEqual((headers['X-LBPPC-Version'], headers['X-LBPPC-List-Format']), ('0.2.1', str(F.FORMAT)))
        self.assertNotIn('Cookie', headers)
        lst, left_out = F.read(body)
        self.assertEqual((len(lst.metas), len(lst.keys), len(lst.sharps), left_out), (2, 1, 1, []))
        self.assertNotIn(b'\x90\xc3', body)
        self.assertIsNone(self.share())  # nothing new
        write_cache(self.user, address=0x5550)  # the cache rebuilt: the same shaders at other addresses
        self.assertIsNone(self.share(), 'moved addresses are not new entries')
        self.assertEqual(len(self.server.uploads), 1)
        write_cache(self.user, extra=1)
        self.assertIn('1 of 1 parts', self.share())
        lst, _ = F.read(self.server.uploads[1][1])
        # The new pipeline with both its shaders (the vertex one uploaded before).
        self.assertEqual((len(lst.metas), len(lst.keys)), (2, 1))

    def test_parts(self):
        write_cache(self.user, extra=5)
        saved = SH.UPLOAD_PART
        SH.UPLOAD_PART = 30000
        try:
            self.assertIn('parts', self.share())
        finally:
            SH.UPLOAD_PART = saved
        self.assertGreater(len(self.server.uploads), 1)
        keys, metas = set(), set()
        for _headers, body in self.server.uploads:
            lst, left_out = F.read(body)
            self.assertEqual(left_out, [])
            keys |= set(lst.keys)
            metas |= set(lst.metas)
        self.assertEqual((len(keys), len(metas)), (6, 7))

    def test_offline_and_slow_down(self):
        write_cache(self.user)
        self.assertIsNone(SH.share(self.root, self.user, None, None, '0.2.1', 'http://127.0.0.1:9/shaders/v1'))
        self.server.status = 429
        self.assertIsNone(self.share())
        self.assertFalse((self.user / 'shader-lists' / 'uploaded.txt').exists())
        self.server.status = 200
        self.assertIn('1 of 1 parts', self.share())

    def test_refused_as_it_is_not_sent_again(self):
        write_cache(self.user)
        self.server.status = 400
        self.assertIn('0 of 1 parts', self.share())
        self.server.status = 200
        self.assertIsNone(self.share())

    def test_background_cancel(self):
        work = SH.Background()
        seen = []

        def slow(cancelled):
            while not cancelled():
                time.sleep(0.01)
            seen.append('stopped')
            return 'done'
        work.start(slow)
        work.cancel()
        work.thread.join(2)
        self.assertEqual((seen, work.result), (['stopped'], 'done'))


if __name__ == '__main__':
    unittest.main(verbosity=1)
