"""Folders on a server: what they answer, where files go, and what is fetched again."""
import contextlib
import json
import os
import subprocess
import sys
import tempfile
import threading
import unittest
from datetime import datetime
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from unittest.mock import patch
from urllib.parse import unquote
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'src'))
import worker

SOURCE = Path(worker.__file__)
worker.servers()


class Shelf(BaseHTTPRequestHandler):
    """A web server with folders. dav, secret, cut and asked belong to the server object."""
    protocol_version = 'HTTP/1.1'

    def answer(self, status, body=b'', **headers):
        self.send_response(status)
        for name, value in headers.items():
            self.send_header(name.replace('_', '-'), value)
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def let_in(self):
        self.server.asked.append((self.command, self.path, self.headers.get('Range')))
        self.server.logins.add(self.headers.get('Authorization'))
        if self.server.secret and self.headers.get('Authorization') != self.server.secret:
            self.answer(401, WWW_Authenticate='Basic realm="x"')
            return False
        return True

    def do_PROPFIND(self):
        self.rfile.read(int(self.headers.get('Content-Length', 0)))
        if not self.let_in():
            return
        if not self.server.dav:
            self.answer(405)
            return
        rows = ''
        folder = self.server.root / unquote(self.path).strip('/')
        if not folder.is_dir():
            self.answer(404)
            return
        for item in [folder, *folder.iterdir()]:
            name = self.path if item == folder else self.path + worker.quote(item.name, safe='') + ('/' if item.is_dir() else '')
            kind = '<D:collection/>' if item.is_dir() else ''
            when = worker.time.strftime('%a, %d %b %Y %H:%M:%S GMT', worker.time.gmtime(item.stat().st_mtime))
            rows += f'<D:response><D:href>{name}</D:href><D:propstat><D:prop><D:resourcetype>{kind}</D:resourcetype>' \
                    f'<D:getcontentlength>{item.stat().st_size}</D:getcontentlength><D:getlastmodified>{when}</D:getlastmodified></D:prop></D:propstat></D:response>'
        self.answer(207, f'<D:multistatus xmlns:D="DAV:">{rows}</D:multistatus>'.encode(), Content_Type='application/xml')

    def do_GET(self):
        if not self.let_in():
            return
        item = self.server.root / unquote(self.path).strip('/')
        if item.name in self.server.endless:
            # It never says how much there is, and sends until it is hung up on.
            self.send_response(200)
            self.send_header('Connection', 'close')
            self.end_headers()
            self.close_connection = True
            with contextlib.suppress(OSError):
                for _ in range(600):
                    self.wfile.write(bytes(worker.MB))
                    self.server.sent += worker.MB
            return
        if item.is_dir():
            self.answer(200, ''.join(f'<a href="{worker.quote(x.name)}{"/" * x.is_dir()}">x</a>' for x in item.iterdir()).encode())
            return
        if not item.exists():
            self.answer(404)
            return
        data, start = item.read_bytes(), int((self.headers.get('Range') or 'bytes=0-')[6:-1])
        if self.server.cut and not start:
            # The line goes dead halfway.
            self.server.cut = False
            self.send_response(200)
            self.send_header('Content-Length', str(len(data)))
            self.end_headers()
            self.wfile.write(data[:len(data) // 2])
            self.wfile.flush()
            self.close_connection = True
            return
        self.answer(206 if start else 200, data[start:], **({'Content_Range': f'bytes {start}-{len(data) - 1}/{len(data)}'} if start else {}))

    def do_PUT(self):
        data = self.rfile.read(int(self.headers['Content-Length']))
        if self.let_in():
            (self.server.root / unquote(self.path).strip('/')).write_bytes(data)
            self.answer(201)

    def log_message(self, *_):
        pass


class ServerTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.there = self.root / 'there'
        self.there.mkdir()
        # No keyring but this one, and it holds nothing.
        self.tools = self.root / 'bin'
        self.tools.mkdir()
        self.tool('secret-tool', 'exit 1')
        self.last = 0

    def tool(self, name, script):
        file = self.tools / name
        file.write_text('#!/bin/sh\n' + script + '\n')
        file.chmod(0o755)

    def put(self, name, text='text'):
        file = self.there / name
        file.parent.mkdir(parents=True, exist_ok=True)
        file.write_text(text)

    def serve(self, dav=True, secret=None):
        server = ThreadingHTTPServer(('127.0.0.1', 0), Shelf)
        server.root, server.dav, server.secret, server.cut, server.asked, server.logins = self.there, dav, secret, False, [], set()
        server.endless, server.sent = (), 0
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        self.http = server
        return f'http://127.0.0.1:{server.server_port}/'

    def job(self, op, url, home='home', user='', secret='', **more):
        """One job, run as Bookiro runs it. All it says."""
        self.last += 1
        server = more.pop('server', None) or dict(url=url, user=user, secret=secret)
        if 'folder' in more:
            more['url'] = more.pop('folder')
        src = dict(id=self.last, server=server, **more)
        job = dict(op=op, src=json.dumps(src), page=0, cache=str(self.root / home / 'cache'), downloads=str(self.root / home / 'dl'))
        done = subprocess.run([sys.executable, '-I', '-c', SOURCE.read_text(), SOURCE.with_name('servers.py').read_text()],
                              input=json.dumps(job).encode(), capture_output=True, timeout=60, env=os.environ | dict(PATH=f'{self.tools}:/usr/bin:/bin'))
        self.assertEqual(done.stderr, b'')
        said = [json.loads(line) for line in done.stdout.splitlines()]
        if op != 'sync':
            self.assertTrue(all(row['id'] == self.last for row in said))
        if secret:
            self.assertNotIn(secret.encode(), done.stdout)
        return said

    def files(self, home='home'):
        base = self.root / home / 'dl' / 'Servers'
        return sorted('/'.join(file.relative_to(base).parts[1:]) for file in base.rglob('*') if file.is_file() and not file.name.startswith('.'))

    def books(self, said):
        return [row['title'] for data in said for row in data.get('rows', [])]

    # What servers answer

    def test_the_newer_ftp_list(self):
        rows = worker.machine(b'type=cdir;; .\r\ntype=dir;modify=20260102030405; Lyd og s\xc3\xa5nn\r\nType=file;Size=12;Modify=20260102030405.123; a;b c.epub\r\nsize=x;type=file; odd\r\n')
        self.assertEqual([(row[0].decode(), row[1], row[2]) for row in rows], [('Lyd og sånn', True, -1), ('a;b c.epub', False, 12), ('odd', False, -1)])
        self.assertEqual(rows[1][3], 1767323045000)
        self.assertEqual(rows[2][3:5], (0, False))

    def test_the_older_ftp_lists(self):
        now = datetime(2026, 1, 10)
        rows = worker.printed_list(b'total 8\n'
                                   b'drwxr-xr-x   2 ole  users     4096 Jan  2  2025 My books\r\n'
                                   b'-rw-r--r--+  1 1000 1000 123456789 Dec 31 23:59  two spaces.mp3\r\n'
                                   b'lrwxrwxrwx   1 ole  users       10 Jan  1 10:00 new.epub -> /a/b.epub\n'
                                   b'lrwxrwxrwx   1 ole  users       10 Jan  1 10:00 all -> /a\n'
                                   b'garbage\n', now)
        self.assertEqual([(row[0], row[1], row[2], row[5]) for row in rows],
                         [(b'My books', True, -1, False), (b' two spaces.mp3', False, 123456789, False), (b'new.epub', False, -1, True), (b'all', True, -1, True)])
        # December, seen in January, was last year.
        self.assertEqual(datetime.fromtimestamp(rows[1][3] / 1000).year, 2025)
        rows = worker.printed_list(b'01-02-26  03:04PM       <DIR>          Lyd\r\n12-31-2025  11:59AM            1,234 a b.epub\r\n')
        self.assertEqual([row[:3] for row in rows], [(b'Lyd', True, -1), (b'a b.epub', False, 1234)])

    def test_the_list_of_a_windows_share(self):
        text = '  .                                   D        0  Thu Dec 31 12:00:00 2026\n' \
               '  My  books                           D        0  Thu Dec 31 12:00:00 2026\n' \
               '  A Book N.epub                      AN     1234  Fri Jan  2 03:04:05 2026\n' \
               '\n\t\t1000 blocks of size 1024. 500 blocks available\n'
        rows = worker.windows(text, 'smb://nas/Media/')
        self.assertEqual([(row['name'], row['folder'], row['size'], row['url']) for row in rows],
                         [('My  books', True, -1, 'smb://nas/Media/My%20%20books/'), ('A Book N.epub', False, 1234, 'smb://nas/Media/A%20Book%20N.epub')])

    def test_a_page_leads_only_down(self):
        page = b'<a href="?C=N;O=D">Name</a><a href="../">up</a><a href="/">top</a><a href="sub/">s</a><a href="a%20b.epub">a</a>' \
               b'<a href="a%20b.epub">again</a><a href="sub/deeper.epub">d</a><a href="//evil.example/x/y.epub">e</a><a href="..%2F..%2Fpasswd.txt">p</a><a>none</a>'
        rows = worker.webpage(page, 'http://nas/x/')
        self.assertEqual([(row['name'], row['folder']) for row in rows], [('sub', True), ('a b.epub', False)])

    def test_webdav_behind_another_name(self):
        data = '<d:multistatus xmlns:d="DAV:">' + ''.join(
            f'<d:response><d:href>{href}</d:href><d:propstat><d:prop><d:resourcetype>{kind}</d:resourcetype></d:prop></d:propstat></d:response>'
            for href, kind in (('http://inside:81/x/', '<d:collection/>'), ('http://inside:81/x/B%C3%B8ker', '<d:collection/>'), ('/x/a.epub', ''), ('/y/b.epub', ''))) + '</d:multistatus>'
        rows = worker.webdav(data.encode(), 'https://nas/x/')
        self.assertEqual([row['url'] for row in rows], ['https://nas/x/B%C3%B8ker/', 'https://nas/x/a.epub'])
        with self.assertRaises(ValueError):
            worker.webdav(b'<html/>', 'https://nas/x/')

    # What is let through

    def test_only_addresses_on_the_server(self):
        server = worker.Server(dict(url='ftp://nas/books/'))
        for url in ('ftp://nas/', 'ftp://nas/a%20b/c.epub', 'ftp://nas/a..b/'):
            self.assertTrue(server.owns(url), url)
        for url in ('ftp://nas.evil/', 'ftp://nas', 'http://nas/', 'file:///etc/passwd', 'ftp://nas/../x', 'ftp://nas/a/%2e%2e/x', 'ftp://nas/a%0d%0aDELE%20x', 'ftp://nas/a b', 'ftp://nas/a"', 'ftp://nas/a?b'):
            self.assertFalse(server.owns(url), url)
        # A link to one book on the web may carry a key.
        web = worker.Server(dict(url='https://shop/'))
        self.assertTrue(web.owns('https://shop/a.epub?key=1/../2'))
        self.assertFalse(web.owns('https://shop/a.epub?key=1"'))
        self.assertFalse(web.owns('https://shop/../a.epub?key=1'))
        for url in ('file:///etc/', 'gopher://nas/', 'ftp://ole:secret@nas/', 'ftp://', 'ftp://nas/\nurl = x'):
            with self.assertRaises(ValueError, msg=url):
                worker.Server(dict(url=url))
        with self.assertRaises(ValueError):
            worker.Server(dict(url='ftp://nas/', user='a\nb'))

    def test_files_stay_in_the_folder_of_the_server(self):
        shelves = worker.Shelves(worker.Server(dict(url='sftp://nas/')), self.root)
        self.assertEqual(shelves.place('sftp://nas/~/Lyd/a%20b.mp3'), self.root / 'Servers/nas/Lyd/a b.mp3')
        for url in ('sftp://nas/%2e%2e/x.epub', 'sftp://nas/a%2F..%2F..%2Fb.epub', 'sftp://nas/.ssh/x.txt', 'sftp://nas/.bookiro.json', 'sftp://nas/' + 'å' * 300 + '.epub'):
            place = shelves.place(url)
            self.assertEqual(os.path.normpath(place), str(place))
            self.assertTrue(place.is_relative_to(shelves.folder), place)
            self.assertFalse(any(part.startswith('.') for part in place.relative_to(shelves.folder).parts), place)
            self.assertLess(len(place.name.encode()), 256)
        # Two names that would become the same stay two.
        self.assertNotEqual(shelves.place('sftp://nas/a%01.epub'), shelves.place('sftp://nas/a_.epub'))
        self.assertEqual(worker.Shelves(worker.Server(dict(url='ftp://../')), self.root).folder.parent, self.root / 'Servers')

    def test_passwords_are_no_arguments(self):
        self.tool('curl', f'echo "$@" > {self.root}/args; cat > {self.root}/config; echo "type=dir; Lyd"')
        said = self.job('browse', 'ftp://127.0.0.1/', user='ole', secret='hem"me\\lig')[-1]
        self.assertEqual([row['name'] for row in said['entries']], ['Lyd'])
        self.assertEqual((self.root / 'args').read_text().split(), ['-q', '-K', '-'])
        self.assertIn('user = "ole:hem\\"me\\\\lig"', (self.root / 'config').read_text())
        self.tool('smbclient', f'echo "$@" > {self.root}/args; cat > {self.root}/config; echo "Disk|Media|"; echo "Disk|C$|"; echo "IPC|IPC$|"')
        said = self.job('browse', 'smb://127.0.0.1/', user='ole', secret='hemmelig')[-1]
        self.assertEqual([row['name'] for row in said['entries']], ['Media'])
        self.assertNotIn('hemmelig', (self.root / 'args').read_text())

    def test_a_password_is_not_sent_in_the_open_unasked(self):
        self.tool('curl', f'cat >> {self.root}/config; echo "curl: (64) no" >&2; exit 64')
        with patch.object(worker, 'near', return_value=False), patch.dict('os.environ', PATH=f'{self.tools}:/usr/bin:/bin'):
            with self.assertRaises(worker.Ask) as caught:
                worker.Server(dict(url='ftp://203.0.113.1/', user='ole', secret='x')).open('ftp://203.0.113.1/')
            self.assertEqual(caught.exception.kind, 'plain')
            self.assertEqual((self.root / 'config').read_text().count('ssl-reqd'), 1)
            (self.root / 'config').unlink()
            with self.assertRaises(worker.Ask):
                worker.Server(dict(url='http://203.0.113.1/', user='ole', secret='x')).open('http://203.0.113.1/')
            self.assertFalse((self.root / 'config').exists())

    def test_the_keyring(self):
        self.tool('secret-tool', f'case $1 in store) cat > {self.root}/kept;; lookup) cat {self.root}/kept;; clear) rm {self.root}/kept;; esac')
        import base64
        url = self.serve(secret='Basic ' + base64.b64encode(b'ole:hemmelig').decode())
        self.assertEqual(self.job('browse', url)[-1]['ask'], 'login')
        said = self.job('browse', url, user='ole', secret='feil', remember=True)[-1]
        self.assertEqual((said['ask'], said['detail']), ('login', 'wrong'))
        self.assertFalse((self.root / 'kept').exists())
        self.assertTrue(self.job('browse', url, user='ole', secret='hemmelig', remember=True)[-1]['remembered'])
        self.assertIn('entries', self.job('browse', url, user='ole')[-1])
        self.job('forget', url, user='ole')
        self.assertFalse((self.root / 'kept').exists())

    # Fetching

    def test_a_folder_is_browsed_and_fetched(self):
        for dav in (True, False):
            with self.subTest(dav=dav):
                home = f'home{dav}'
                for name in ('Lyd/Hamsun/Del 10.mp3', 'Lyd/Hamsun/Del 2.mp3', 'Lyd/Hamsun/folder.jpg', 'Lyd/notes.xyz', 'Sult #1.txt', '.hidden/x.txt'):
                    self.put(name)
                url = self.serve(dav)
                said = self.job('browse', url, home)[-1]
                self.assertEqual([(row['name'], row.get('state')) for row in said['entries']], [('Lyd', None), ('Sult #1.txt', 'new')])
                self.assertEqual(self.job('survey', url, home, folder=url)[-1]['files'], [])
                there = self.job('survey', url, home, folder=url, files=True)[-1]
                self.assertEqual((there['surveyed'], len(there['files'])), (3, 3))
                got = self.job('grab', url, home, entries=there['files'], server=said['server'])
                self.assertEqual(got[-1], dict(id=self.last, finished=True))
                # Each file is told about for itself, also what the cover beside it is not.
                ended = [data for data in got if 'ended' in data]
                self.assertEqual([data['ended'] for data in ended], [row['url'] for row in there['files']])
                self.assertTrue(all(Path(data['key']).is_file() for data in ended))
                self.assertEqual(self.files(home), ['Lyd/Hamsun/Del 10.mp3', 'Lyd/Hamsun/Del 2.mp3', 'Lyd/Hamsun/cover.jpg', 'Sult #1.txt'])
                self.assertEqual(sorted(self.books(got)), ['Del 10', 'Del 2', 'Sult #1'])
                again = self.job('browse', url, home, server=said['server'])[-1]
                self.assertEqual(again['entries'][1]['state'], 'here')
                self.assertTrue(Path(again['entries'][1]['key']).is_file())

    def test_the_address_of_a_book_leads_to_its_folder(self):
        self.put('Lyd/a.txt')
        self.put('Lyd/b c.txt')
        url = self.serve()
        said = self.job('browse', url + 'Lyd/b c.txt')[-1]
        self.assertEqual((said['url'], said['picked'], len(said['entries'])), (url + 'Lyd/', 'b c.txt', 2))
        self.assertRegex(self.job('browse', url + 'gone/')[-1]['trouble'], '^HTTP Error 404')

    def test_a_broken_transfer_goes_on_where_it_ended(self):
        self.put('a.txt', 'x' * 100000)
        url = self.serve()
        said = self.job('browse', url)[-1]
        self.http.cut = True
        got = self.job('grab', url, entries=said['entries'], server=said['server'])
        self.assertTrue(got[-1]['finished'])
        self.assertTrue(any(data.get('bytes', 0) >= 50000 for data in got))
        # Also when the list doesn't tell how large it is.
        lone = [dict(said['entries'][0], size=-1)]
        next((self.root / 'home/dl/Servers').rglob('a.txt')).unlink()
        self.http.cut = True
        sizes = {data['size'] for data in self.job('grab', url, entries=lone, server=said['server']) if 'bytes' in data}
        self.assertLessEqual(sizes, {-1, 100000})
        self.assertIn(('GET', '/a.txt', 'bytes=50000-'), self.http.asked)
        file = next((self.root / 'home/dl/Servers').rglob('a.txt'))
        self.assertEqual(file.read_text(), 'x' * 100000)
        self.assertFalse((file.parent / '.partial').exists())

    def test_a_file_that_is_gone_does_not_stop_the_rest(self):
        for name in ('a.txt', 'b.txt'):
            self.put(name)
        url = self.serve()
        said = self.job('browse', url)[-1]
        (self.there / 'a.txt').unlink()
        got = self.job('grab', url, entries=said['entries'], server=said['server'])
        ended = {data['ended'].rpartition('/')[2]: data for data in got if 'ended' in data}
        self.assertEqual((ended['a.txt']['key'], self.files()), ('', ['b.txt']))
        self.assertRegex(ended['a.txt']['why'], '^HTTP Error 404')
        self.assertTrue(ended['b.txt']['key'] and got[-1]['finished'])

    def test_a_cover_without_end_is_left_out(self):
        self.put('Lyd/a.txt')
        self.put('Lyd/b.txt')
        self.put('Lyd/cover.jpg')
        for dav in (True, False):
            with self.subTest(dav=dav):
                url = self.serve(dav)
                self.http.endless = ('cover.jpg',)
                home = f'home{dav}'
                files = self.job('survey', url, home, folder=url, files=True)[-1]['files']
                self.assertTrue(all(row['cover'] for row in files))
                said = self.job('grab', url, home, entries=files)
                self.assertTrue(said[-1]['finished'])
                # The books come all the same. Of the cover nothing is left.
                self.assertEqual(self.files(home), ['Lyd/a.txt', 'Lyd/b.txt'])
                self.assertFalse(list((self.root / home).rglob('.partial')))
                self.assertLess(self.http.sent, 40 * worker.MB)
                self.assertEqual([path for _, path, _ in self.http.asked].count('/Lyd/cover.jpg'), 1)

    def test_the_kernel_stops_what_gets_too_large(self):
        # Neither curl nor smbclient is trusted to keep to it. These two write on, and tell nothing.
        for name, url in (('curl', 'sftp://nas/Lyd/a.mp3'), ('smbclient', 'smb://nas/Lyd/a.mp3')):
            with self.subTest(name=name):
                file = self.root / name
                self.tool(name, f'cat >/dev/null; exec /usr/bin/head -c 50000000 /dev/zero > "{file}"')
                server = worker.Server(dict(url=url, user='ole', secret='x'))
                with patch.dict(os.environ, PATH=f'{self.tools}:/usr/bin:/bin'), self.assertRaisesRegex(ValueError, 'File too large'):
                    server.fetch(dict(url=url, size=-1), file, lambda: None, 3 * worker.MB)
                self.assertEqual(file.stat().st_size, 3 * worker.MB)

    def test_the_disk_is_not_filled(self):
        self.put('a.txt', 'x' * 1000)
        url = self.serve()
        file, usage = self.root / 'a', worker.shutil.disk_usage(self.root)
        server = worker.Server(dict(url=url))
        row = dict(url=url + 'a.txt', size=-1)
        for left, size in ((worker.ROOM // 2, -1), (worker.ROOM // 2 + 999, 1000), (worker.ROOM // 2 + 100, -1)):
            with self.subTest(left=left), patch('shutil.disk_usage', return_value=usage._replace(free=left)):
                with self.assertRaisesRegex(ValueError, 'Not enough room'):
                    server.fetch(row | dict(size=size), file, lambda: None)
        # Just enough is enough.
        with patch('shutil.disk_usage', return_value=usage._replace(free=worker.ROOM // 2 + 1000)):
            server.fetch(row | dict(size=1000), self.root / 'b', lambda: None)
        self.assertEqual((self.root / 'b').stat().st_size, 1000)
        # A book or an episode from the web is under the same rule.
        with patch('shutil.disk_usage', return_value=usage._replace(free=worker.ROOM // 2)), self.assertRaisesRegex(ValueError, 'Not enough room'):
            worker.fetch(url + 'a.txt', self.root / 'c' / 'a.txt')
        self.assertEqual(list((self.root / 'c').iterdir()), [])

    def test_two_jobs_fetch_into_one_folder(self):
        names = [f'Lyd/{n}.txt' for n in range(12)]
        for name in names:
            self.put(name, name * 2000)
        self.put('Lyd/cover.jpg')
        url = self.serve()
        files = self.job('survey', url, folder=url, files=True)[-1]['files']
        server = self.job('browse', url)[-1]['server']
        said = [None, None]
        # The last number is shared, so each asks for itself.
        def fetch(at):
            said[at] = self.job('grab', url, entries=files[at::2], server=server)
        with unittest.mock.patch.object(self, 'assertTrue'):
            both = [threading.Thread(target=fetch, args=(at,)) for at in (0, 1)]
            for one in both: one.start()
            for one in both: one.join()
        self.assertEqual([one[-1].get('finished') for one in said], [True, True])
        self.assertEqual(self.files(), sorted(names + ['Lyd/cover.jpg']))
        # What each of them learned is there after the other.
        again = self.job('browse', url, server=server, folder=url + 'Lyd/')[-1]['entries']
        self.assertEqual({row['state'] for row in again}, {'here'})
        self.assertFalse(list((self.root / 'home').rglob('.partial')))

    def test_a_followed_folder(self):
        self.put('Lyd/old.txt')
        url = self.serve()
        server = self.job('browse', url)[-1]['server']
        def look(**more):
            said = self.job('follow', url, server=server, folders=[url + 'Lyd/'], **more)
            if not said[-1]['files']:
                return said
            return self.job('grab', url, server=server, entries=said[-1]['files'])
        # What is there already was not asked for.
        look(mark=True)
        self.assertEqual(look()[-1], dict(id=self.last, checked=True, files=[], missed=0))
        self.put('Lyd/new.txt')
        self.assertEqual(self.books(look()), ['new'])
        self.assertEqual(self.files(), ['Lyd/new.txt'])
        # One that is deleted here is not fetched again, unless the server has another.
        next((self.root / 'home').rglob('new.txt')).unlink()
        self.assertEqual(self.books(look()), [])
        self.put('Lyd/new.txt', 'a longer one')
        self.assertEqual(self.books(look()), ['new'])
        # And one that is deleted there stays here.
        (self.there / 'Lyd/new.txt').unlink()
        look()
        self.assertEqual(self.files(), ['Lyd/new.txt'])
        # What someone wrote in here is not lost to a newer one.
        next((self.root / 'home').rglob('new.txt')).write_text('mine')
        self.put('Lyd/new.txt', 'the newest of them')
        look()
        self.assertEqual(next((self.root / 'home').rglob('new.txt')).read_text(), 'mine')

    def test_positions_meet_on_a_server(self):
        url = self.serve()
        def sync(home, share, moved):
            device = home * 4
            row = dict(key=str(self.root / 'book.txt'), kind=0, position=dict(updated=moved, locator=dict(href='', locations=dict(progression=share), text={})))
            src = dict(folder=url, device=device, rows=[row], server=dict(url=url))
            job = dict(op='sync', src=json.dumps(src), page=0, cache=str(self.root / home / 'cache'), downloads=str(self.root / home / 'dl'))
            done = subprocess.run([sys.executable, '-I', '-c', SOURCE.read_text(), SOURCE.with_name('servers.py').read_text()],
                                  input=json.dumps(job).encode(), capture_output=True, timeout=60)
            self.assertEqual(done.stderr, b'')
            return json.loads(done.stdout.splitlines()[-1])
        (self.root / 'book.txt').write_text('text')
        self.assertEqual(sync('one1', 0.5, 2000)['synced'], [])
        self.assertEqual(sync('two2', 0.1, 1000)['synced'][0]['position']['locator']['locations']['progression'], 0.5)
        self.assertEqual(sorted(file.name for file in self.there.iterdir()), ['bookiro-sync-one1one1one1one1.json', 'bookiro-sync-two2two2two2two2.json'])
        # Nothing new is nothing sent.
        self.http.asked.clear()
        sync('one1', 0.5, 2000)
        self.assertNotIn('PUT', [row[0] for row in self.http.asked])
        self.http.shutdown()
        self.http.server_close()
        self.assertEqual(sync('one1', 0.5, 2000)['problem'], 'Connection refused')


if __name__ == '__main__':
    unittest.main()
