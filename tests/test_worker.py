import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'src'))
import worker


class MediaTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def test_page_cache(self):
        from unittest.mock import patch
        book = self.root / 'demo.epub'
        book.write_bytes(b'first')
        with patch.object(worker, 'render_pages', return_value=dict(images=[], chunks=['text'])) as parse:
            for _ in range(2):
                worker.pages(book, 0, self.root)
            self.assertEqual(parse.call_count, 1)
            book.write_bytes(b'revised')
            worker.pages(book, 0, self.root)
            self.assertEqual(parse.call_count, 2)
            (self.root / 'last-epub.json').write_text('{')
            worker.pages(book, 0, self.root)
            self.assertEqual(parse.call_count, 3)

    def test_spine_and_plain_text(self):
        book = self.root / "Ø's.epub"
        with zipfile.ZipFile(book, 'w') as z:
            z.writestr('META-INF/container.xml','<container><rootfile full-path="O/book.opf"/></container>')
            z.writestr('O/book.opf','<package><item id="a" href="a%20b"/><item id="b" href="c"/><itemref idref="b"/><itemref idref="a"/></package>')
            z.writestr('O/a b','<p>Second</p>')
            z.writestr('O/c','<script>do not show</script><p>First<img src="https://example.org"/></p>')
        self.assertEqual(worker.pages(book,0,self.root)['chunks'], ['First','Second'])

    def test_scan_preserves_duplicates_and_natural_order(self):
        for name in ['A','B']:
            folder = self.root / name
            folder.mkdir()
            for i in [10,2]:
                (folder / f'{i}.m4b').touch()
            (folder / 'cover.jpg').write_text('invalid')
        rows = worker.scan(self.root)
        self.assertEqual([r['title'] for r in rows],['2','10','2','10'])
        self.assertEqual(len({r['key'] for r in rows}),4)
        self.assertFalse(any(r['cover'] for r in rows))

    def test_guid_survives_rotating_url(self):
        sample = '<rss><channel><item><title>&lt;img src="x"/&gt;</title><guid>123</guid><enclosure url="https://example.org/{}"/></item></channel></rss>'
        a,b = [worker.feed(sample.format(i),'https://example.org/rss')[0] for i in range(2)]
        self.assertEqual(a['key'],b['key'])
        self.assertNotEqual(a['source'],b['source'])
        self.assertEqual(a['title'],'<img src="x"/>')

    def test_no_local_enclosure(self):
        with self.assertRaises(ValueError):
            worker.feed('<feed><entry><link rel="enclosure" href="file:///etc/passwd"/></entry></feed>', 'https://example.org')

    def test_atom(self):
        self.assertEqual(worker.feed('<feed xmlns="urn:a"><entry><title>Æ</title><link rel="enclosure" href="https://example.org/p.mp3"/></entry></feed>', 'https://example.org')[0]['title'],'Æ')

    def test_long_text_has_no_gaps(self):
        book = self.root / 'long.txt'
        book.write_text("Hello Oslo. " * 4000)
        self.assertEqual(''.join(worker.pages(book,0,self.root)['chunks']), book.read_text())

    def test_windows_text(self):
        book = self.root / 'legacy.txt'
        book.write_bytes(b'\xe6\xf8\xe5')
        self.assertEqual(worker.pages(book,0,self.root)['chunks'],['æøå'])

    def test_android(self):
        import sqlite3
        db=sqlite3.connect(':memory:')
        db.executescript("""
        create table books(id,title,author,file_path,file_uri);
        create table reading_progress(book_id,position_ms,page_index,page_offset);
        create table bookmarks(book_id,title,snippet,page_index,page_offset);
        insert into books values(1,'Book','A','@FILES@/book.txt',NULL);
        insert into books values(2,'Audio','B','@EXT@/one.m4b',NULL);
        insert into reading_progress values(1,NULL,3,0.5);
        insert into reading_progress values(2,67890,NULL,NULL);
        insert into bookmarks values(1,'Here',NULL,2,0.25);
        """)
        path=self.root/'android.zip'
        with zipfile.ZipFile(path,'w') as z:
            z.writestr('manifest.json','{"format":"bookiro.backup","formatVersion":1}')
            z.writestr('db/shelf.db',db.serialize())
            z.writestr('media/@FILES@/book.txt','first')
            z.writestr('media/@EXT@/one.m4b','second')
            z.writestr('media/@RESTORE@/../../book.txt','third')
        db.close()
        rows=worker.restore(path,self.root)
        self.assertEqual([Path(r['key']).read_text() for r in rows],['first','second','third'])
        self.assertFalse((self.root/'book.txt').exists())
        self.assertEqual(rows[0]['restored']['page'],3)
        self.assertEqual(rows[1]['restored']['audio'],67890)
        self.assertEqual(worker.json.loads(rows[0]['restored']['marks'])[0]['label'],'Here')

    def test_roundtrip(self):
        rows=[]
        for folder in ('one','two'):
            directory=self.root/folder
            directory.mkdir()
            (directory/'same.txt').write_text(folder)
            rows.append(worker.scan(directory)[0]|dict(state=dict(page=2)))
        archive=self.root/'backup.zip'
        job=worker.json.dumps(dict(path=str(archive),rows=rows))
        worker.backup(job)
        with self.assertRaises(FileExistsError):
            worker.backup(job)
        result=worker.restore(archive,self.root)
        self.assertEqual([Path(r['key']).read_text() for r in result],['one','two'])
        self.assertEqual(result[0]['restored']['page'],2)


    def test_epub_illustrations_are_archive_only(self):
        book = self.root / "illustrated.epub"
        with zipfile.ZipFile(book, 'w') as z:
            z.writestr('META-INF/container.xml','<container><rootfile full-path="O/book.opf"/></container>')
            z.writestr('O/book.opf','<package><item id="a" href="text/one"/><itemref idref="a"/></package>')
            z.writestr('O/text/one','<p>Test</p><img src="../art/one.png"/><img src="file:///etc/passwd"/><img src="https://example.org/p.png"/><img src="../art/bad.svg"/>')
            z.writestr('O/art/one.png',b'\x89PNG\r\n\x1a\nexample')
            z.writestr('O/art/bad.svg','<svg/>')
        result=worker.pages(book,0,self.root)
        self.assertEqual(len(result['images']),1)
        self.assertTrue(result['images'][0].startswith(self.root.as_uri()))
        self.assertEqual(result['chunks'][0].count(chr(0xe000)),1)

    def device(self, name, rows):
        shared = self.root / 'shared'
        cache = self.root / name
        shared.mkdir(exist_ok=True)
        cache.mkdir(exist_ok=True)
        return worker.sync(dict(folder=str(shared), device=name * 8, rows=rows), cache)

    def copies(self):
        """The same book under different names on two devices."""
        paths = [self.root / 'one.epub', self.root / 'folder' / 'other name.epub']
        paths[1].parent.mkdir()
        for path in paths:
            path.write_bytes(b'book' * 90000)
        return [str(path) for path in paths]

    def test_sync_last_move_wins_in_both_directions(self):
        a, b = self.copies()
        def at(time, share):
            return dict(updated=time, locator=dict(href='O/a.xhtml', locations=dict(progression=share), text={}))
        self.assertEqual(self.device('a', [dict(key=a, kind=0, position=at(100, .5))])['synced'], [])
        # The other device moved back later. Reading further is not what counts.
        self.assertEqual(self.device('b', [dict(key=b, kind=0, position=at(200, .2))])['synced'], [])
        result = self.device('a', [dict(key=a, kind=0, position=at(100, .5))])['synced']
        self.assertEqual(result, [dict(key=a, position=at(200, .2))])
        self.assertEqual(self.device('a', [dict(key=a, kind=0, position=at(200, .2))])['synced'], [])

    def test_sync_marks_merge_and_stay_deleted(self):
        a, b = self.copies()
        def mark(time, label):
            return dict(updated=time, kind='highlight', label=label, locator=dict(href='x', locations={}, text=dict(highlight=label)))
        self.device('a', [dict(key=a, kind=0, marks=dict(one=mark(10, 'A')))])
        result = self.device('b', [dict(key=b, kind=0, marks=dict(two=mark(20, 'B')))])['synced']
        self.assertEqual(set(result[0]['marks']), {'one', 'two'})
        self.device('b', [dict(key=b, kind=0, marks=dict(one=dict(updated=30, deleted=True), two=mark(20, 'B')))])
        result = self.device('a', [dict(key=a, kind=0, marks=dict(one=mark(10, 'A')))])['synced'][0]['marks']
        self.assertEqual(result['one'], dict(updated=30, deleted=True))
        self.assertEqual(result['two']['label'], 'B')

    def test_sync_equal_times_agree(self):
        a, b = self.copies()
        def heard(ms):
            return dict(updated=1, ms=ms, finished=False)
        self.device('a', [dict(key=a, kind=1, position=heard(5000))])
        self.assertEqual(self.device('b', [dict(key=b, kind=1, position=heard(9000))])['synced'], [])
        self.assertEqual(self.device('a', [dict(key=a, kind=1, position=heard(5000))])['synced'][0]['position'], heard(9000))

    def test_sync_survives_bad_files_and_keeps_private_data_out(self):
        a, _ = self.copies()
        shared = self.root / 'shared'
        shared.mkdir()
        (shared / 'bookiro-sync-broken.json').write_text('{')
        future = dict(format='bookiro.sync', version=2, items={})
        (shared / 'bookiro-sync-future.json').write_text(worker.json.dumps(future))
        ident = worker.file_id(Path(a), {})
        bad = dict(position=dict(updated=10**15, ms=1), marks=dict(x=dict(updated=5, kind='nope'), y=[]))
        (shared / 'bookiro-sync-badclock.json').write_text(worker.json.dumps(dict(format='bookiro.sync', version=1, items={ident: bad, '../x': bad})))
        row = dict(key=a, kind=0, title='Secret', position=dict(updated=50, ms=7, finished=False))
        result = self.device('a', [row, dict(key=str(self.root / 'missing.mp3'), kind=1)])
        self.assertEqual((result['synced'], result['skipped']), ([], 2))
        text = (shared / 'bookiro-sync-aaaaaaaa.json').read_text()
        self.assertNotIn('Secret', text)
        self.assertNotIn(str(self.root), text)
        self.assertEqual(list(worker.json.loads(text)['items']), [ident])
        self.assertEqual((shared / 'bookiro-sync-broken.json').read_text(), '{')

    def test_episode_identity_matches_android(self):
        import hashlib
        def expected(text):
            return 'episode:' + hashlib.sha256(text.encode()).hexdigest()
        item = '<item><title>T</title>{}<enclosure url="https://cdn.example.org/{}.mp3"/></item>'
        sample = '<rss><channel>' + item.format('<guid> g1 </guid>', 1) + item.format('<guid>g1</guid>', 2) + item.format('', 3) + '</channel></rss>'
        rows = worker.feed(sample, 'HTTPS://Example.org:443?token=Ab')
        base = 'https://example.org/?token=Ab|'
        self.assertEqual([r['sync'] for r in rows], [expected('guid:' + base + 'g1')] +
                         [expected(f'url:{base}https://cdn.example.org/{i}.mp3') for i in (2, 3)])

    def test_epub_parts_name_their_chapter(self):
        book = self.root / 'parts.epub'
        with zipfile.ZipFile(book, 'w') as z:
            z.writestr('META-INF/container.xml','<container><rootfile full-path="O/book.opf"/></container>')
            z.writestr('O/book.opf','<package><item id="a" href="a%20b"/><item id="b" href="c"/><itemref idref="b"/><itemref idref="a"/></package>')
            z.writestr('O/a b','<p>Second   one\n    here</p>')
            z.writestr('O/c','<p>' + 'word ' * 2000 + '</p>')
        doc = worker.pages(book, 0, self.root)
        self.assertEqual(doc['hrefs'], ['O/c', 'O/c', 'O/a b'])
        self.assertEqual(doc['chunks'][2], 'Second one\nhere')

    def test_contents_from_nav_and_ncx(self):
        book = self.root / 'toc.epub'
        def make(files):
            with zipfile.ZipFile(book, 'w') as z:
                z.writestr('META-INF/container.xml', '<container><rootfile full-path="O/b.opf"/></container>')
                for name, text in files.items():
                    z.writestr(name, text)
        make({'O/b.opf': '<package><item id="n" href="t/nav.xhtml" properties="nav"/></package>',
              'O/t/nav.xhtml': '<html xmlns:e="urn:x"><nav e:type="landmarks"><ol><li><a href="no">No</a></li></ol></nav>'
              '<nav e:type="toc"><ol><li><a href="../one%20a.xhtml#x">One <b>A</b></a><ol><li><a href="two.xhtml">Two</a></li></ol></li></ol></nav></html>'})
        self.assertEqual(worker.contents(book), [dict(title='One A', level=0, href='O/one a.xhtml'), dict(title='Two', level=1, href='O/t/two.xhtml')])
        make({'O/b.opf': '<package><item id="n" href="toc.ncx" media-type="application/x-dtbncx+xml"/></package>',
              'O/toc.ncx': '<ncx><navMap><navPoint><navLabel><text>First</text></navLabel><content src="a.xhtml#1"/></navPoint></navMap></ncx>'})
        self.assertEqual(worker.contents(book), [dict(title='First', level=0, href='O/a.xhtml')])
        make({'O/b.opf': '<broken'})
        self.assertEqual(worker.contents(book), [])


    def epub(self, files, name='book.epub', package=None):
        """Chapters in order, plus any other files. A None value is listed but missing."""
        book = self.root / name
        with zipfile.ZipFile(book, 'w') as z:
            z.writestr('META-INF/container.xml', '<container><rootfile full-path="b.opf"/></container>')
            chapters = [n for n in files if n.endswith('.xhtml')]
            z.writestr('b.opf', package or '<package>' + ''.join(f'<item id="{n}" href="{n}"/>' for n in chapters) +
                       '<spine>' + ''.join(f'<itemref idref="{n}"/>' for n in chapters) + '</spine></package>')
            for n, data in files.items():
                if data is not None:
                    z.writestr(n, data, zipfile.ZIP_DEFLATED)
        return book

    def spoil(self, book, name):
        """Break the compressed bytes of one member."""
        with zipfile.ZipFile(book) as z:
            info = z.getinfo(name)
        data = bytearray(book.read_bytes())
        start = info.header_offset + 30 + len(name)
        data[start:start + 4] = b'\xff' * 4
        book.write_bytes(data)

    def job(self, op, src, **extra):
        """Run the worker as Bookiro does."""
        import subprocess
        code = Path(worker.__file__).read_text()
        for old, new in extra.pop('patch', {}).items():
            self.assertIn(old, code)
            code = code.replace(old, new)
        job = dict(op=op, src=src, page=0, cache=str(self.root / 'cache'), downloads=str(self.root / 'downloads'))
        done = subprocess.run([sys.executable, '-I', '-c', code], input=worker.json.dumps(job).encode(), capture_output=True, timeout=20)
        self.assertEqual(done.stderr, b'')
        return worker.json.loads(done.stdout.splitlines()[-1])

    def serve(self, reply):
        """A loopback server that answers with (status, headers, body)."""
        import threading
        from http.server import BaseHTTPRequestHandler, HTTPServer
        class Handler(BaseHTTPRequestHandler):
            def do_GET(self):
                status, headers, body = reply(self.path)
                self.send_response(status)
                for item in headers.items():
                    self.send_header(*item)
                self.end_headers()
                try:
                    self.wfile.write(body)
                except BrokenPipeError:
                    pass
            def log_message(self, *_):
                pass
        server = HTTPServer(('127.0.0.1', 0), Handler)
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        return f'http://127.0.0.1:{server.server_port}/'

    def test_epub_survives_a_damaged_picture_and_a_missing_chapter(self):
        book = self.epub({'a.xhtml': '<p>One</p><img src="p.png"/>', 'gone.xhtml': None, 'b.xhtml': '<p>Two</p>',
                          'p.png': b'\x89PNG\r\n\x1a\n' + b'x' * 500})
        self.spoil(book, 'p.png')
        self.assertEqual(worker.pages(book, 0, self.root)['chunks'], ['One', 'Two'])

    def test_epub_reports_drm(self):
        book = self.epub({'a.xhtml': b'\x93\x12\xfe' * 50, 'META-INF/encryption.xml':
                          '<encryption><EncryptedData><CipherData><CipherReference URI="a.xhtml"/></CipherData></EncryptedData></encryption>'})
        with self.assertRaisesRegex(ValueError, 'DRM'):
            worker.pages(book, 0, self.root)

    def test_epub_text_never_becomes_a_picture(self):
        book = self.epub({'a.xhtml': '<p>Icon \ue000 here &#xe000;</p><img src="p.png"/>', 'p.png': b'\x89PNG\r\n\x1a\n'})
        self.assertEqual(worker.pages(book, 0, self.root)['chunks'][0].count('\ue000'), 1)

    def test_broken_nav_falls_back_to_ncx(self):
        ncx = '<ncx><navMap><navPoint><navLabel><text>Caf&eacute; & bar</text></navLabel><content src="a.xhtml"/></navPoint></navMap></ncx>'
        package = '<package><item id="n" href="nav" properties="nav"/><item id="x" href="toc" media-type="text/xml"/><spine toc="x"/></package>'
        for nav in ('<html><nav', None):
            book = self.epub({'nav': nav, 'toc': ncx}, package=package)
            self.assertEqual(worker.contents(book), [dict(title='Café & bar', level=0, href='a.xhtml')])

    def test_nav_with_named_entities_and_a_bad_link(self):
        nav = '<!DOCTYPE html><html xmlns:e="u"><nav e:type="toc"><ol><li><a href="http://[x">Bad</a></li><li><a href="a.xhtml">One&nbsp;&mdash; A</a></li></ol></nav></html>'
        book = self.epub({'nav': nav}, package='<package><item id="n" href="nav" properties="nav"/></package>')
        self.assertEqual(worker.contents(book), [dict(title='One — A', level=0, href='a.xhtml')])

    def test_declared_encodings(self):
        text = '<?xml version="1.0" encoding="{}"?><FictionBook><body><title><p>Глава</p></title></body></FictionBook>'
        for name in ('windows-1251', 'utf-16-le'):
            book = self.root / f'{name}.fb2'
            book.write_bytes(text.format(name).encode(name))
            self.assertEqual(worker.pages(book, 0, self.root)['chunks'], ['Глава'])

    def test_entity_expansion_is_refused(self):
        bomb = '<!DOCTYPE x [<!ENTITY a "' + 'a' * 70000 + '">]><rss>' + '&a;' * 90 + '</rss>'
        for raw in (bomb, bomb.encode('utf-16')):
            with self.assertRaisesRegex(ValueError, 'entities'):
                worker.feed(raw, 'https://example.org')

    def test_one_bad_file_does_not_stop_a_scan(self):
        import os
        good = self.epub({'c.jpg': b'\xff\xd8\xff' + b'x' * 500}, 'good.epub', '<package><metadata><title>Named</title></metadata><item id="cover" href="c.jpg"/></package>')
        self.spoil(good, 'c.jpg')
        self.spoil(self.epub({}, 'bad.epub'), 'META-INF/container.xml')
        bad = self.epub({'x': 'x' * 500}, 'worse.epub', '<package>' + ' ' * 500 + '</package>')
        with open(os.fsencode(self.root) + b'/\xe6.mp3', 'wb'):
            pass
        rows = self.job('scan', str(self.root))['rows']
        self.assertEqual(sorted(r['title'] for r in rows), ['Named', 'bad', 'worse'])

    def test_comic_names_with_brackets(self):
        import subprocess
        art = self.root / 'Comic [2020]'
        art.mkdir()
        (art / 'å 1.png').write_bytes(b'\x89PNG one')
        (art / '._1.png').write_bytes(b'junk')
        subprocess.run(['bsdtar', '-cf', 'a.cbr', art.name], cwd=self.root, check=True)
        subprocess.run(['bsdtar', '--format', 'zip', '-cf', 'a.cbz', art.name], cwd=self.root, check=True)
        for name in ('a.cbr', 'a.cbz'):
            doc = worker.pages(self.root / name, 0, self.root)
            self.assertEqual(doc['count'], 1)
            self.assertEqual(Path(worker.unquote(worker.urlsplit(doc['image']).path)).read_bytes(), b'\x89PNG one')

    def test_missing_tools_are_named(self):
        for error, text in [(FileNotFoundError(2, 'No such file', 'ebook-convert'), 'Calibre'),
                            (ModuleNotFoundError("No module named 'libtorrent'", name='libtorrent'), 'libtorrent'),
                            (worker.subprocess.CalledProcessError(1, ['bsdtar', '/private/path']), 'damaged')]:
            self.assertIn(text, worker.explain(error))
            self.assertNotIn('private', worker.explain(error))
        with self.assertRaisesRegex(ValueError, 'python-gobject'):
            from unittest.mock import patch
            with patch.dict(sys.modules, gi=None):
                (self.root / 'a.pdf').touch()
                worker.pages(self.root / 'a.pdf', 0, self.root)

    def test_feed_repairs_and_duplicates(self):
        item = '<item><title>\n A & B&nbsp;\n</title><guid>same</guid><enclosure url="{}"/></item>'
        sample = '<rss><channel>' + ''.join(item.format(u) for u in ('https://x.org/1', 'https://x.org/2', 'https://x.org/2', 'https://[bad')) + '</channel></rss>'
        rows = worker.feed(sample, 'https://x.org/rss')
        self.assertEqual([r['source'][-1] for r in rows], ['1', '2'])
        self.assertEqual(len({r['key'] for r in rows}), 2)
        self.assertEqual(rows[0]['title'], 'A & B')
        rdf = '<r:RDF xmlns:r="r" xmlns="n"><channel><title>T</title></channel><item><enclosure url="https://x.org/1"/></item></r:RDF>'
        self.assertEqual(worker.feed(rdf, 'https://x.org/rss')[0]['title'], 'T')

    def test_a_lost_connection_is_not_a_download(self):
        url = self.serve(lambda path: (200, {'Content-Length': '1000'}, b'half'))
        with self.assertRaises(Exception):
            worker.fetch(url + 'a.mp3', self.root / 'a.mp3')
        self.assertEqual(list(self.root.iterdir()), [])

    def test_addresses_with_spaces_and_letters(self):
        seen = []
        url = self.serve(lambda path: (seen.append(path), (200, {}, b'ok'))[1])
        worker.fetch(url + 'på tur%20 1.mp3?a=b&c=%2F', self.root / 'a.mp3')
        self.assertEqual(seen, ['/p%C3%A5%20tur%20%201.mp3?a=b&c=%2F'])

    def test_redirects_stay_on_the_web(self):
        url = self.serve(lambda path: (302, {'Location': 'file:///etc/passwd'}, b'moved') if path == '/bad.txt' else
                         (302, {'Location': '/real'}, b'moved') if path == '/good.txt' else (200, {}, b'text'))
        with self.assertRaises(worker.HTTPError) as caught:
            worker.fetch(url + 'bad.txt', self.root / 'a.txt')
        caught.exception.close()
        with self.assertRaises(ValueError):
            worker.remote(dict(url=url + 'bad.txt'), self.root, self.root)
        row = worker.remote(dict(url=url + 'good.txt'), self.root, self.root)[0]
        self.assertEqual(Path(row['key']).read_text(), 'text')

    def test_a_slow_job_cleans_up_and_says_so(self):
        import time
        url = self.serve(lambda path: (time.sleep(3), (200, {}, b''))[1])
        entry = worker.json.dumps(dict(key='k', source=url))
        result = self.job('offline', entry, patch={'LONG_LIMIT = 3590': 'LONG_LIMIT = 1'})
        self.assertIn('too long', result['error'])
        self.assertEqual([p for p in (self.root / 'downloads').rglob('*') if p.is_file()], [])

    def test_backup_without_hard_links_and_with_ancient_files(self):
        import os
        from unittest.mock import patch
        (self.root / 'old.txt').write_text('old')
        os.utime(self.root / 'old.txt', (0, 0))
        rows = [worker.scan(self.root / 'old.txt')[0] | dict(state={})]
        job = worker.json.dumps(dict(path=str(self.root / 'b.zip'), rows=rows))
        with patch.object(worker.os, 'link', side_effect=PermissionError(1, 'Operation not permitted')):
            worker.backup(job)
            before = (self.root / 'b.zip').read_bytes()
            with self.assertRaises(FileExistsError):
                worker.backup(job)
        self.assertEqual((self.root / 'b.zip').read_bytes(), before)
        self.assertEqual(Path(worker.restore(self.root / 'b.zip', self.root / 'new')[0]['key']).read_text(), 'old')

    def test_backup_keeps_what_sync_knows_about_marks(self):
        (self.root / 'a.txt').write_text('text')
        locator = dict(locations=dict(progression=.5), text=dict(highlight='text'))
        waiting = dict(id='far', updated=99, page=-1, start=0, end=0, offset=0, label='Far', locator=locator)
        plain = dict(page=2, start=0, end=0, offset=0, label='Old')
        rows = [worker.scan(self.root / 'a.txt')[0] | dict(state=dict(marks=[waiting, plain], cues=[9000, 1500]))]
        worker.backup(worker.json.dumps(dict(path=str(self.root / 'b.zip'), rows=rows)))
        restored = worker.restore(self.root / 'b.zip', self.root / 'new')[0]['restored']
        self.assertEqual(worker.json.loads(restored['marks']), [waiting, plain])
        self.assertEqual(worker.json.loads(restored['cue']), [1500, 9000])

    def test_hostile_backups_leave_nothing_behind(self):
        for number, manifest in enumerate(['{', '[]', '{"format":"bookiro.linux","formatVersion":1}', '[' * 99999,
                         '{"format":"bookiro.linux","formatVersion":1,"index":{"media/0/a.txt":{"state":{"page":"x"}}},"episodes":[]}',
                         '{"format":"bookiro.linux","formatVersion":1,"index":{},"episodes":[{"source":"file:///etc/passwd","feed":"https://x.org","key":""}]}']):
            path = self.root / f'{number}.zip'
            with zipfile.ZipFile(path, 'w') as z:
                z.writestr('manifest.json', manifest)
                z.writestr('media/0/a.txt', 'a')
            error = self.job('restore', str(path))['error']
            self.assertNotIn("'", error)
            self.assertEqual(list((self.root / 'downloads').iterdir()), [])

    def test_restore_ignores_paths_and_links_in_the_archive(self):
        path = self.root / 'evil.zip'
        link = zipfile.ZipInfo('media/1/link.txt')
        link.external_attr = 0o120777 << 16
        with zipfile.ZipFile(path, 'w') as z:
            z.writestr('manifest.json', '{"format":"bookiro.linux","formatVersion":1,"index":{},"episodes":[]}')
            z.writestr('media/../../../out.txt', 'out')
            z.writestr('media//abs/x.txt', 'abs')
            z.writestr(link, '/etc/passwd')
        home = self.root / 'inside'
        rows = worker.restore(path, home)
        self.assertEqual([Path(r['key']).read_text() for r in rows], ['out', 'abs', '/etc/passwd'])
        for row in rows:
            self.assertTrue(Path(row['key']).resolve().is_relative_to(home))
            self.assertFalse(Path(row['key']).is_symlink())
        self.assertFalse((self.root / 'out.txt').exists())

    def test_android_database_in_write_ahead_mode(self):
        import sqlite3
        name = self.root / 'shelf.db'
        db = sqlite3.connect(name)
        db.executescript("""pragma journal_mode=wal;
        create table books(id,title,author,file_path,file_uri);
        create table reading_progress(book_id,position_ms,page_index,page_offset);
        create table bookmarks(book_id,title,snippet,page_index,page_offset);
        insert into books values(1,'Book','A','@FILES@/a.txt',NULL);
        insert into reading_progress values(1,NULL,7,0);""")
        db.close()
        with zipfile.ZipFile(self.root / 'a.zip', 'w') as z:
            z.writestr('manifest.json', '{"format":"bookiro.backup","formatVersion":1}')
            z.write(name, 'db/shelf.db')
            z.writestr('media/@FILES@/a.txt', 'a')
        self.assertEqual(worker.restore(self.root / 'a.zip', self.root / 'new')[0]['restored']['page'], 7)

    def test_sync_survives_hostile_values(self):
        a, _ = self.copies()
        shared = self.root / 'shared'
        shared.mkdir()
        ident = worker.file_id(Path(a), {})
        (shared / 'bookiro-sync-deep.json').write_text('[' * 200000)
        (shared / 'bookiro-sync-half.json').write_text(
            '{"format":"bookiro.sync","version":1,"items":{"%s":{"position":{"updated":9,"ms":1%s},'
            '"marks":{"\\ud83d":{"updated":5,"kind":"bookmark","label":"\\ud83d","ms":1}}}}}' % (ident, '0' * 300))
        (self.root / 'a').mkdir()
        (self.root / 'a' / 'identities.json').write_text('[]')
        row = dict(key=a, kind=0, position=dict(updated=5, ms=7, finished=False))
        result = self.device('a', [row])
        self.assertEqual(result['skipped'], 1)
        self.assertEqual(result['synced'], [dict(key=a, marks={'?': dict(updated=5, kind='bookmark', label='?', ms=1)})])
        own = shared / 'bookiro-sync-aaaaaaaa.json'
        before = own.stat().st_mtime_ns
        self.device('a', [row | dict(marks=result['synced'][0]['marks'])])
        self.assertEqual(own.stat().st_mtime_ns, before)

    def test_sync_reads_conflict_copies_and_heals_its_own_file(self):
        a, _ = self.copies()
        def heard(time, ms):
            return dict(key=a, kind=1, position=dict(updated=time, ms=ms, finished=False))
        self.device('b', [heard(300, 3000)])
        shared = self.root / 'shared'
        (shared / 'bookiro-sync-bbbbbbbb.json').rename(shared / 'bookiro-sync-bbbbbbbb.sync-conflict-20261225-010101-ABCDEFG.json')
        (shared / 'bookiro-sync-bbbbbbbb.json').write_text('')
        self.device('a', [heard(200, 2000)])
        own = shared / 'bookiro-sync-aaaaaaaa.json'
        own.write_text(own.read_text()[:60])
        self.assertEqual(self.device('a', [heard(200, 2000)])['synced'][0]['position']['ms'], 3000)
        self.assertEqual(list(worker.json.loads(own.read_text())['items'].values())[0]['position']['ms'], 3000)

    def test_merge_order_never_matters(self):
        import copy
        import random
        chance = random.Random(1)
        def state():
            def place():
                return dict(updated=chance.randint(1, 3), ms=chance.randint(0, 2), finished=chance.random() < .3)
            marks = {}
            for name in 'xyz':
                if chance.random() < .7:
                    marks[name] = dict(updated=chance.randint(1, 3), deleted=True) if chance.random() < .4 else \
                        dict(updated=chance.randint(1, 3), kind='bookmark', label=chance.choice('AB'), ms=1)
            return dict(marks=marks, **(dict(position=place()) if chance.random() < .8 else {}))
        for _ in range(300):
            states = [state() for _ in range(4)]
            results = []
            for order in (states, states[::-1], states + states):
                total = dict(marks={})
                for item in order:
                    worker.merge(total, copy.deepcopy(item))
                results.append(total)
            left, right = dict(marks={}), dict(marks={})
            for item in states[:2]:
                worker.merge(left, item)
            for item in states[2:]:
                worker.merge(right, item)
            worker.merge(right, left)
            self.assertTrue(all(r == results[0] for r in results + [right]))

    def test_broken_audio_has_no_chapters(self):
        (self.root / 'a.mp3').write_bytes(b'nothing')
        self.assertEqual(self.job('chapters', str(self.root / 'a.mp3')), dict(art='', chapters=[]))


if __name__ == "__main__": unittest.main()
