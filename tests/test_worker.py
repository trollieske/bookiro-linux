import resource
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'src'))
import worker

# Some tests feed the worker without end. Should a limit be missing, the test fails and not the machine.
resource.setrlimit(resource.RLIMIT_AS, (2 << 30, resource.getrlimit(resource.RLIMIT_AS)[1]))


class MediaTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def test_opening_a_book_loads_no_network_code(self):
        # Every job is a new process, so this is waited for on each book.
        import subprocess
        code = 'import sys; sys.path.insert(0, sys.argv[1]); import worker; print("urllib.request" in sys.modules)'
        out = subprocess.check_output([sys.executable, '-B', '-c', code, str(Path(worker.__file__).parent)], text=True)
        self.assertEqual(out.strip(), 'False')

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
        # A line feed in the file isn't one on the page.
        self.assertEqual(doc['chunks'][2], 'Second one here')

    def test_book_keeps_headings_and_emphasis(self):
        book = self.root / 'styled.epub'
        with zipfile.ZipFile(book, 'w') as z:
            z.writestr('META-INF/container.xml','<container><rootfile full-path="b.opf"/></container>')
            z.writestr('b.opf','<package><item id="a" href="a"/><item id="b" href="b"/><itemref idref="a"/><itemref idref="b"/></package>')
            z.writestr('a','<h1>  First \n <i>light</i></h1><p>\U0001f600 so   <em>very</em>\n<b>  cold</b>, a<br/>b</p><pre>x\n  y</pre>')
            z.writestr('b','<h2>Two</h2><p>' + 'word ' * 1150 + '<i>' + 'lean ' * 200 + '</i></p>')
        doc = worker.pages(book, 0, self.root)
        self.assertEqual(doc['chunks'][0], 'First light\n\n\U0001f600 so very cold, a\nb\n\nx\ny')
        self.assertEqual(doc['files'], [0, 1, 1])
        def shown(part, start, end, kind):
            return part, doc['chunks'][part].encode('utf-16-le')[2 * start:2 * end].decode('utf-16-le').strip(), kind
        found = [shown(*style) for style in doc['styles']]
        self.assertEqual(found[:5], [(0, 'First light', 1), (0, 'light', 7), (0, 'very', 7), (0, 'cold', 8), (1, 'Two', 2)])
        self.assertEqual([(part, kind) for part, _, kind in found[5:]], [(1, 7), (2, 7)])
        self.assertEqual(sum(text.count('lean') for _, text, _ in found[5:]), 200)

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
        self.assertEqual(worker.contents(book), [dict(title='One A', level=0, href='O/one a.xhtml', anchor='x'), dict(title='Two', level=1, href='O/t/two.xhtml')])
        make({'O/b.opf': '<package><item id="n" href="toc.ncx" media-type="application/x-dtbncx+xml"/></package>',
              'O/toc.ncx': '<ncx><navMap><navPoint><navLabel><text>First</text></navLabel><content src="a.xhtml#1"/></navPoint></navMap></ncx>'})
        self.assertEqual(worker.contents(book), [dict(title='First', level=0, href='O/a.xhtml', anchor='1')])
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

    def words(self, doc, row, size=12):
        """What the reader meets where an entry in the contents leads."""
        text = doc['chunks'][row['page']].encode('utf-16-le')[2 * row['start']:].decode('utf-16-le')
        return text[:size]

    def test_contents_lead_to_their_own_heading(self):
        # Many poems in one file, named otherwise in the contents than on the page.
        nav = '<html xmlns:e="u"><nav e:type="toc"><ol>' + ''.join(
            f'<li><a href="a.xhtml#p{i}">Poem: {i}</a></li>' for i in range(9)) + '<li><a href="a.xhtml#gone">Lost</a></li><li><a href="a.xhtml#end">End</a></li></ol></nav></html>'
        text = '<p>Poem: 3 is a favourite</p>' + ''.join(
            f'<section id="p{i}"><h2>\U0001f600 No <a name="n{i}"/>{i}</h2><p>' + 'la la ' * 400 + '</p></section>' for i in range(9)) + '<p id="end"/>'
        package = '<package><item id="n" href="nav" properties="nav"/><item id="a" href="a.xhtml"/><spine><itemref idref="a"/></spine></package>'
        doc = worker.pages(self.epub({'nav': nav, 'a.xhtml': text}, package=package), 0, self.root)
        self.assertGreater(doc['count'], 3)
        self.assertEqual([self.words(doc, row, 6) for row in doc['toc'][:9]], [f'\U0001f600 No {i}' for i in range(9)])
        self.assertEqual((doc['toc'][9]['page'], doc['toc'][9]['start']), (0, 0))
        self.assertEqual(doc['toc'][10]['page'], doc['count'] - 1)
        self.assertNotIn('anchor', doc['toc'][0])

    def test_headings_are_the_contents_when_there_are_none(self):
        book = self.root / 'plain.html'
        book.write_text('<h1>Tale</h1><p>x</p><h2>One</h2><p>' + 'word ' * 2000 + '</p><h2>Two <i>b</i></h2><p>y</p>')
        doc = worker.pages(book, 0, self.root)
        self.assertEqual([(row['title'], row['level']) for row in doc['toc']], [('Tale', 0), ('One', 1), ('Two b', 1)])
        self.assertEqual(self.words(doc, doc['toc'][2], 5), 'Two b')
        doc = worker.pages(self.epub({'a.xhtml': '<h1>First</h1>', 'b.xhtml': '<h1>Second</h1>'}), 0, self.root)
        self.assertEqual([(row['title'], row['page']) for row in doc['toc']], [('First', 0), ('Second', 1)])

    def test_tables_and_lists_keep_their_words_apart(self):
        book = self.root / 'table.html'
        book.write_text('<table><tr><td>I.</td><td>Down</td></tr><tr><th>II.</th><td>Pool</td></tr></table><dl><dt>Term</dt><dd>What</dd></dl>Last<blockquote>said</blockquote>after')
        self.assertEqual(worker.pages(book, 0, self.root)['chunks'], ['I. Down\nII. Pool\n\nTerm\nWhat\nLast\nsaid\nafter'])

    def test_fb2_is_read_as_a_book(self):
        import base64
        png = b'\x89PNG\r\n\x1a\n' + b'x' * 30
        book = self.root / 'b.fb2'
        book.write_text('<FictionBook xmlns:l="u"><description><title-info><genre>prose</genre><author><id>77</id></author><annotation><p>About</p></annotation>'
                        '<coverpage><image l:href="#c.png"/></coverpage></title-info><document-info><id>ABC</id></document-info></description>'
                        '<body><title><p>Book</p></title><section><title><p>One</p></title><p>Text</p><poem><stanza><v>First line</v><v>Second line</v></stanza>'
                        '<stanza><v>Third</v></stanza><text-author>Me</text-author></poem></section>'
                        '<section><title><p>Two</p><p>of two</p></title><section><title><p>Deep</p></title><p>End</p></section></section></body>'
                        '<binary id="c.png" content-type="image/png">' + base64.encodebytes(png).decode() + '</binary></FictionBook>')
        doc = worker.pages(book, 0, self.root)
        self.assertEqual(len(doc['images']), 1)
        self.assertEqual(doc['chunks'][0], 'About\n\ue000\n\nBook\n\nOne\n\nText\n\nFirst line\nSecond line\n\nThird\nMe\n\nTwo\n\nof two\n\nDeep\n\nEnd')
        self.assertEqual([(row['title'], row['level']) for row in doc['toc']], [('Book', 0), ('One', 1), ('Two of two', 1), ('Deep', 2)])

    def test_html_shows_the_pictures_beside_it(self):
        (self.root / 'a b').mkdir()
        (self.root / 'a b' / 'p.gif').write_bytes(b'GIF89a' + b'x' * 20)
        (self.root.parent / 'outside.png').write_bytes(b'\x89PNG\r\n\x1a\n')
        self.addCleanup((self.root.parent / 'outside.png').unlink)
        book = self.root / 'page.html'
        book.write_text('<img src="a%20b/p.gif"/><img src="../outside.png"/><img src="https://example.org/x.png"/><img src="/etc/hostname"/><p>x</p>')
        self.assertEqual(len(worker.pages(book, 0, self.root)['images']), 1)

    def test_text_in_older_encodings(self):
        def read(data):
            (self.root / 'old.txt').write_bytes(data)
            return worker.pages(self.root / 'old.txt', 0, self.root)['chunks'][0]
        russian, japanese = 'Все счастливые семьи похожи друг на друга', '吾輩は猫である。名前はまだ無い。'
        self.assertEqual(read(russian.encode('cp1251')), russian)
        self.assertEqual(read(russian.encode('koi8-r')), russian)
        self.assertEqual(read(japanese.encode('cp932')), japanese)
        chinese = '此開卷第一回也。作者自云：因曾歷過一番夢幻之後，故將真事隱去，而借通靈之說，撰此石頭記一書也。他的書。' * 20
        self.assertEqual(read(chinese.encode('gb18030')), chinese)
        self.assertEqual(read(chinese.encode('big5')), chinese)
        self.assertEqual(read('Blåbær og brød'.encode('utf-16-le')), 'Blåbær og brød')
        # One spoiled letter doesn't spoil all the others.
        self.assertEqual(read('Blåbær og brød på ett bord '.encode() * 9 + b'\xe6'), 'Blåbær og brød på ett bord ' * 9 + '\ufffd')
        self.assertEqual(read(b'One\rTwo\r\nThree'), 'One\nTwo\r\nThree')

    def test_a_very_long_book_is_opened(self):
        book = self.epub({f'{i}.xhtml': '<p>' + '<!-- padding -->' * 370000 + f'{i}</p>' for i in range(6)})
        self.assertEqual(worker.pages(book, 0, self.root)['count'], 6)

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

    def test_an_endless_list_of_files_is_not_read(self):
        # The limit comes before ZipFile makes an object of each entry.
        import struct
        from unittest.mock import patch
        entry = b'PK\x01\x02' + struct.pack('<4B4H3L5H2L', 20, 0, 20, 0, 0, 0, 0, 33, 0, 0, 0, 5, 0, 0, 0, 0, 0, 0) + b'a.png'
        count = worker.LISTING // len(entry) + 1
        bomb = self.root / 'bomb.cbz'
        bomb.write_bytes(entry * count + b'PK\x05\x06' + struct.pack('<4H2LH', 0, 0, count & 0xffff, count & 0xffff, len(entry) * count, 0, 0))
        self.assertGreater(len(zipfile.ZipFile(bomb).namelist()), 80000)
        made = []
        real = zipfile.ZipInfo
        with patch.object(worker.zipfile, 'ZipInfo', side_effect=lambda *a, **k: made.append(1) or real(*a, **k)):
            with self.assertRaisesRegex(ValueError, 'exceeds reader limit'):
                worker.pages(bomb, 0, self.root)
        self.assertEqual(made, [])
        # The same for a book and a backup.
        for name in ('bomb.epub', 'bomb.zip'):
            (self.root / name).write_bytes(entry * (4 * count) + b'PK\x05\x06' + struct.pack('<4H2LH', 0, 0, 4, 4, len(entry) * 4 * count, 0, 0))
        with self.assertRaisesRegex(ValueError, 'exceeds reader limit'):
            worker.pages(self.root / 'bomb.epub', 0, self.root)
        with self.assertRaisesRegex(ValueError, 'exceeds reader limit'):
            worker.restore(self.root / 'bomb.zip', self.root / 'out')

    def test_a_comic_has_a_sensible_number_of_pages(self):
        from unittest.mock import patch
        book = self.root / 'thick.cbz'
        with zipfile.ZipFile(book, 'w') as z:
            for i in range(12):
                z.writestr(f'{i}.png', b'\x89PNG')
        self.assertEqual(worker.comic(book, 0)[0], 12)
        for limit in ('PAGES', 'FILES'):
            with patch.object(worker, limit, 11), self.assertRaisesRegex(ValueError, 'exceeds reader limit'):
                worker.comic(book, 0)

    def test_a_tool_that_never_stops_talking_is_ended(self):
        import subprocess
        import time
        from unittest.mock import patch
        tools = self.root / 'bin'
        tools.mkdir()
        tool = tools / 'bsdtar'
        book = self.root / 'a.cbr'
        book.write_bytes(b'Rar!')
        pid = self.root / 'pid'
        tool.write_text(f'#!/bin/sh\necho $$ > {pid}\nexec yes some-very-long-page-name.png\n')
        tool.chmod(0o755)
        with patch.dict('os.environ', PATH=f'{tools}:/usr/bin:/bin'):
            with self.assertRaisesRegex(ValueError, 'exceeds reader limit'):
                worker.comic(book, 0)
            self.assertFalse(Path('/proc', pid.read_text().strip()).exists())
            begun = time.monotonic()
            with self.assertRaises(subprocess.TimeoutExpired):
                worker.listing(['sleep', '30'], limit=.2)
            self.assertLess(time.monotonic() - begun, 5)
        with self.assertRaises(subprocess.CalledProcessError):
            worker.listing(['false'])

    def fake_torrent(self, states, size=1000, files=1, free=10**12):
        """Runs torrent() with a stand-in for libtorrent and a clock of its own. Gives what it did."""
        import types
        from unittest.mock import patch
        did = types.SimpleNamespace(chosen=None, flags=0, told=[], clock=0.0, error=None)
        info = types.SimpleNamespace(total_size=lambda: size, num_files=lambda: files)
        kinds = types.SimpleNamespace(checking_files=1, checking_resume_data=7)
        states = iter(states)

        class Handle:
            def status(self):
                now = dict(errc=types.SimpleNamespace(value=lambda: 0), has_metadata=True, progress=0, download_rate=1,
                           is_seeding=False, state=3, total_done=0) | next(states)
                return types.SimpleNamespace(**now)
            torrent_file = staticmethod(lambda: info)
            pause = staticmethod(lambda: None)

            def prioritize_files(self, wanted):
                did.chosen = wanted

        def add(params):
            did.flags = params.flags
            return Handle()
        lt = types.SimpleNamespace(
            parse_magnet_uri=lambda uri: types.SimpleNamespace(flags=0), torrent_status=kinds,
            torrent_flags=types.SimpleNamespace(default_dont_download=64), session=lambda settings: types.SimpleNamespace(add_torrent=add))

        def sleep(seconds):
            did.clock += 60
        with patch.dict(sys.modules, libtorrent=lt), patch.object(worker, 'emit', lambda **data: did.told.append(data)), \
                patch.object(worker.time, 'sleep', sleep), patch.object(worker.time, 'monotonic', lambda: did.clock), \
                patch('shutil.disk_usage', lambda path: types.SimpleNamespace(free=free() if callable(free) else free)):
            try:
                worker.torrent('magnet:?xt=urn:btih:' + '0' * 40, self.root / 'torrent')
            except ValueError as error:
                did.error = str(error)
        return did

    def test_a_torrent_has_a_budget(self):
        from itertools import repeat
        # Nothing is asked for before the size is known, nor when it is too much.
        waiting = [dict(has_metadata=False)] * 3
        for more, reason in [(dict(size=worker.TORRENT_SIZE + 1), 'too large'), (dict(files=worker.FILES + 1), 'too large'),
                             (dict(size=5 * 10**9, free=5 * 10**9), 'room')]:
            did = self.fake_torrent(waiting + [{}] * 9, **more)
            self.assertIn(reason, did.error)
            self.assertEqual((did.chosen, did.flags), (None, 64))
        did = self.fake_torrent(waiting + [{}, {}, dict(is_seeding=True, progress=1)])
        self.assertEqual((did.error, did.chosen), (None, [4]))
        # The disk is filled by something else on the way.
        room = iter([10**12, 10**12, 10**12, 10**6])
        self.assertIn('room', self.fake_torrent(repeat({}), free=lambda: next(room)).error)

    def test_a_torrent_ends_when_it_stands_still(self):
        from itertools import count, repeat
        for still in (dict(has_metadata=False), dict(total_done=5)):
            did = self.fake_torrent(repeat(still))
            self.assertEqual(did.error, 'No one is sharing this now')
            self.assertLess(did.clock, worker.TORRENT_IDLE + 200)
        # A trickle and an endless check end too, after a day.
        for busy in ((dict(total_done=i) for i in count()), repeat(dict(state=1))):
            did = self.fake_torrent(busy)
            self.assertEqual(did.error, 'This took too long and was stopped')
            self.assertLess(did.clock, worker.TORRENT_LIMIT + 200)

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

    def test_episodes_know_their_day_and_length(self):
        def one(inside):
            return worker.feed('<rss xmlns:i="i"><channel><item><enclosure url="https://x.org/1"/>' + inside + '</item></channel></rss>', 'https://x.org/rss')[0]
        day = 1735725600000  # 1 January 2025, 10:00 UTC
        self.assertEqual(one('<pubDate>Wed, 01 Jan 2025 11:00:00 +0100</pubDate>')['date'], day)
        self.assertEqual(one('<updated>2025-01-01T10:00:00Z</updated>')['date'], day)
        for text, seconds in (('2880', 2880), ('48:00', 2880), ('1:02:03', 3723), ('90.5', 90)):
            self.assertEqual(one(f'<i:duration>{text}</i:duration>')['length'], seconds * 1000)
        for bad in ('<pubDate>soon</pubDate><i:duration>long</i:duration>', '<pubDate/>', '<i:duration>-5</i:duration>', '<i:duration>999999</i:duration>'):
            self.assertFalse({'date', 'length'} & set(one(bad)))
        # And still do after a backup.
        archive = self.root / 'backup.zip'
        rows = [one('<updated>2025-01-01T10:00:00Z</updated><i:duration>90</i:duration>') | dict(state={})]
        worker.backup(worker.json.dumps(dict(path=str(archive), rows=rows)))
        back = worker.restore(archive, self.root)[0]
        self.assertEqual((back['date'], back['length']), (day, 90000))

    def test_a_show_with_thousands_of_episodes_can_be_followed(self):
        # The oldest first, as in shows that are heard from the start, and with long notes.
        notes = '<description>' + 'x' * 1700 + '</description>'
        items = ''.join(f'<item><title>{i}</title><enclosure url="https://x.org/{i}"/><pubDate>{day}</pubDate>{notes}</item>'
                        for i, day in ((i, f'{1 + i % 28:02} {"Jan Feb Mar Apr May Jun".split()[i // 28 % 6]} {1990 + i // 168} 10:00:00 GMT') for i in range(5200)))
        url = self.serve(lambda path: (200, {}, ('<rss><channel><title>T</title>' + items + '</channel></rss>').encode()))
        rows = self.job('feed', url + 'rss')['rows']
        self.assertEqual(len(rows), 5000)
        self.assertEqual({rows[0]['title'], rows[-1]['title']}, {'200', '5199'})

    def test_a_feed_in_pages_is_read_to_its_end(self):
        asked = []
        def reply(path):
            asked.append(path)
            page = int(path.split('=')[1]) if '=' in path else 1
            if page == 4:
                return 500, {}, b''
            more = f'<a:link href="{url}rss?a&amp;page={page + 1}" rel="next"/>'
            return 200, {}, f'<rss xmlns:a="http://www.w3.org/2005/Atom"><channel><title>T</title>{more}<item><guid>{page}</guid><enclosure url="https://x.org/{page}"/></item><item><guid>same</guid><enclosure url="https://x.org/same"/></item></channel></rss>'.encode()
        url = self.serve(reply)
        rows = self.job('feed', url + 'rss')['rows']
        # What was read before a page failed is kept, and nothing comes twice.
        self.assertEqual([row['source'][14:] for row in rows], ['1', 'same', '2', '3'])
        self.assertEqual(asked, ['/rss', '/rss?a&page=2', '/rss?a&page=3', '/rss?a&page=4'])
        self.assertEqual({row['feed'] for row in rows}, {url + 'rss'})

    def test_hidden_files_are_not_books(self):
        # A Mac leaves ._ files on every stick and share, and a trash can be large.
        for name in ('Book.txt', '._Book.txt', '.Trash-1000/files/Old.txt', 'Series/One.txt'):
            (self.root / name).parent.mkdir(parents=True, exist_ok=True)
            (self.root / name).write_text('x')
        self.assertEqual([row['title'] for row in worker.scan(self.root)], ['Book', 'One'])
        # One that was asked for by name is wanted.
        self.assertEqual(len(worker.scan(self.root / '._Book.txt')), 1)
        self.assertEqual(len(worker.scan(self.root / '.Trash-1000')), 1)

    def test_a_link_to_a_book_opens_the_book(self):
        book, link = self.root / 'Book.txt', self.root / 'desktop.txt'
        book.write_text('x')
        link.symlink_to(book)
        self.assertEqual(self.job('scan', str(link))['rows'][0]['key'], str(book))

    def test_what_is_downloaded_has_a_name_and_no_number_for_an_author(self):
        entry = '<entry><title>Hunger: A Novel</title><author><name>Ann Berg</name></author>' + ''.join(
            f'<link rel="http://opds-spec.org/acquisition" type="{mime}" href="/{i}"{more}/>' for i, (mime, more) in enumerate(
                (('application/epub+zip', ' title="EPUB (no images)"'), ('application/epub+zip', ' title="EPUB3"'), ('application/pdf', '')))) + '</entry>'
        def reply(path):
            if path == '/opds':
                return 200, {}, ('<feed xmlns="http://www.w3.org/2005/Atom">' + entry + '</feed>').encode()
            return 200, {}, b'Plain'
        url = self.serve(reply)
        choices = self.job('catalog', url + 'opds')['choices']
        self.assertEqual([choice['title'] for choice in choices],
                         ['Hunger: A Novel · EPUB (no images)', 'Hunger: A Novel · EPUB3', 'Hunger: A Novel · PDF'])
        row = self.job('acquire', worker.json.dumps(choices[2]))['rows'][0]
        self.assertEqual((row['title'], row['author']), ('Hunger: A Novel', 'Ann Berg'))
        row = self.job('remote', worker.json.dumps(dict(url=url + 'Sult.txt')))['rows'][0]
        self.assertEqual((row['title'], row['author']), ('Sult', ''))

    def test_a_large_file_from_a_slow_server_is_waited_for(self):
        import subprocess
        from unittest import mock
        with mock.patch.object(worker.subprocess, 'run', return_value=subprocess.CompletedProcess([], 0, b'', b'')) as run:
            worker.remote(dict(url='https://x.org/a.mp3'), self.root, None)
        args = run.call_args.args[0]
        # Only a connection that stands still is given up.
        self.assertNotIn('--max-time', args)
        self.assertIn('--speed-time', args)
        self.assertGreater(run.call_args.kwargs['timeout'], 3000)
        self.assertIn('remote', worker.LONG_JOBS)

    def test_a_failed_transfer_says_why_in_known_words(self):
        url = self.serve(lambda path: (404, {}, b''))
        def why(address):
            return self.job('remote', worker.json.dumps(dict(url=address)))['error']
        self.assertRegex(why(url + 'gone.epub'), '^HTTP Error 404: ')
        self.assertEqual(why('http://127.0.0.1:1/a.epub'), 'Connection refused')
        self.assertEqual(why('http://nowhere.invalid/a.epub'), 'Name or service not known')

    def test_a_feed_brings_its_picture_once(self):
        import json
        import subprocess
        asked = []
        picture = b'\x89PNG\r\n\x1a\nnot really'
        def reply(path):
            asked.append(path)
            if path == '/rss':
                return 200, {}, f'<rss xmlns:i="i"><channel><title>T</title><i:image href="{url}art"/><item><enclosure url="https://x.org/1"/></item></channel></rss>'.encode()
            if path == '/bare':
                return 200, {}, f'<rss><channel><image><url>{url}gone</url></image><item><enclosure url="https://x.org/1"/></item></channel></rss>'.encode()
            return (200, {}, picture) if path == '/art' else (404, {}, b'')
        url = self.serve(reply)
        def rows(name):
            job = dict(op='feed', src=url + name, page=0, cache=str(self.root / 'cache'), downloads=str(self.root), home=str(self.root))
            out = subprocess.run([sys.executable, '-B', worker.__file__], input=json.dumps(job), capture_output=True, text=True).stdout
            return json.loads(out.splitlines()[-1])['rows']
        cover = rows('rss')[0]['cover']
        self.assertTrue(cover.startswith((self.root / 'cache').as_uri() + '/show-'))
        self.assertEqual(rows('rss')[0]['cover'], cover)
        self.assertEqual(asked.count('/art'), 1)
        # A missing picture costs nothing but the picture.
        self.assertFalse(rows('bare')[0].get('cover'))

    @staticmethod
    def sound(path, minutes, genre=b''):
        """Silence of a given length, 100 bytes a second."""
        import wave
        with wave.open(str(path), 'wb') as out:
            out.setparams((1, 1, 100, 0, 'NONE', ''))
            out.writeframes(bytes(6000 * minutes))
        if genre:
            data = b'INFOIGNR' + (len(genre) + 1).to_bytes(4, 'little') + genre + b'\0' * (2 - len(genre) % 2)
            data = path.read_bytes() + b'LIST' + len(data).to_bytes(4, 'little') + data
            path.write_bytes(data[:4] + (len(data) - 8).to_bytes(4, 'little') + data[8:])

    def test_a_record_is_not_taken_for_a_book(self):
        def certain(name, minutes, files=1, genre=b'', title='Part {}'):
            folder = self.root / name
            folder.mkdir()
            for i in range(files):
                self.sound(folder / f'{title.format(i + 1, chr(97 + i))}.mp3', minutes, genre)
            return worker.spoken(dict(key=str(sorted(folder.iterdir())[0]), kind=1, shared=files > 1))
        self.assertFalse(certain('Born to Run', 5, 8))
        self.assertFalse(certain('Live, both discs', 7, 18))
        self.assertFalse(certain('Six long pieces', 13, 6))
        self.assertFalse(certain('Pieces without numbers', 15, 6, title='Piece {1}'))
        self.assertFalse(certain('One song', 5))
        self.assertTrue(certain('Long', 30, 6))
        self.assertTrue(certain('One long file', 200))
        self.assertTrue(certain('Novella', 15, 6))
        self.assertTrue(certain('Told', 5, 2, b'Audiobook'))
        self.assertFalse(certain('Rock', 5, 2, b'Rock'))
        self.assertTrue(certain('Hunger (Unabridged)', 5, 2))
        self.assertTrue(certain('Chapters', 5, 2, title='Chapter {}'))
        self.assertFalse(worker.spoken(dict(key='/nowhere/a.mp3', kind=1)))
        # A person still gets to choose it.
        url, asked, patch = self.shop({})
        row = dict(key=str(self.root / 'One song' / 'Part 1.mp3'), title='Hunger', author='Ann Berg', kind=1)
        answers = self.job('lookup', worker.json.dumps(dict(row=row, country='NO')), patch=patch)['answers']
        self.assertEqual(answers[0]['title'], 'Hunger')
        self.assertFalse(any(answer['sure'] for answer in answers))

    def test_a_page_at_apple_podcasts_leads_to_the_feed(self):
        asked = []
        def reply(path):
            asked.append(path)
            if path.startswith('/apple/lookup'):
                item = dict(feedUrl=url + 'rss') if 'id=42&' in path else dict(collectionName='Closed')
                return 200, {}, worker.json.dumps(dict(results=[] if 'id=9&' in path else [item])).encode()
            return 200, {}, b'<rss><channel><title>T</title><item><enclosure url="https://x.org/1"/></item></channel></rss>'
        url = self.serve(reply)
        patch = {"APPLE = 'https://itunes.apple.com/'": f"APPLE = '{url}apple/'"}
        for address in ('https://podcasts.apple.com/no/podcast/et-navn-p%C3%A5-norsk/id42?i=1000', 'https://podcasts.apple.com/no/podcast/id42'):
            rows = self.job('feed', address, patch=patch)['rows']
            self.assertEqual(rows[0]['feed'], url + 'rss')
        self.assertEqual(asked[0], '/apple/lookup?id=42&entity=podcast&country=no')
        self.assertEqual(self.job('feed', 'https://podcasts.apple.com/us/podcast/x/id7', patch=patch)['error'], 'This show has no open feed')
        self.assertEqual(self.job('feed', 'https://podcasts.apple.com/us/podcast/x/id9', patch=patch)['error'], 'Nothing at this address')
        # The name of the shop somewhere in an address is not the shop.
        self.assertEqual(worker.show_address('https://x.org/podcasts.apple.com/id42'), 'https://x.org/podcasts.apple.com/id42')

    @staticmethod
    def picture(width, height):
        """The start of a JPEG, which is where it tells its size."""
        return b'\xff\xd8\xff\xe0\0\x04ab\xff\xc0\0\x0b\x08' + height.to_bytes(2) + width.to_bytes(2) + b'\x01\x01\x11\0' + b'x' * 40

    def test_what_is_asked_about_a_book(self):
        def asked(title, author='Someone', folder='Books', **more):
            known = worker.clue(dict(key=f'/x/{folder}/{title}.epub', title=title, author=author) | more)
            return known['title'], known['author']
        self.assertEqual(asked('Jo Nesbø - Snømannen (2007) [epub]'), ('Jo Nesbø - Snømannen', 'Someone'))
        self.assertEqual(asked('The_Hobbit.retail'), ('The Hobbit', 'Someone'))
        self.assertEqual(asked('The.Hobbit.epub'), ('The Hobbit', 'Someone'))
        # What a folder is called stays here, unless it is what names an audiobook.
        self.assertEqual(asked('Sult', 'Private', 'Private'), ('Sult', ''))
        self.assertEqual(asked('01', 'Sult', 'Sult', shared=True), ('Sult', ''))
        self.assertEqual(asked('1984', 'George Orwell'), ('1984', 'George Orwell'))
        # The series says where a book belongs, not what it is called. Which volume it is does.
        self.assertEqual(asked('Nesbø Jo - Harry Hole 03 - Rødstrupe')[0], 'Nesbø Jo - Rødstrupe')
        self.assertEqual(asked('A Clash of Kings (A Song of Ice and Fire, #2)')[0], 'A Clash of Kings')
        self.assertEqual(asked('Karl Ove Knausgård - Min kamp 2')[0], 'Karl Ove Knausgård - Min kamp 2')
        for volume in ('Knausgård - Min kamp - Bok 3', 'Min kamp (Del 2)', 'Min kamp [Del 2]', 'Min kamp (2)', 'Sherlock Holmes - The Complete Stories Vol 1 - Doyle'):
            self.assertRegex(asked(volume)[0], r'\d')
        self.assertEqual(worker.isbn('x 978-82-03-19665-2 y'), '9788203196652')
        self.assertEqual(worker.isbn('9788203196653'), '')

    def test_only_a_certain_match_is_used_unseen(self):
        def sure(title, author, found, wrote, number='', isbn=''):
            row = dict(key=f'/x/Downloads/{title}.epub', title=title, author=author)
            return worker.judged(dict(title=found, author=wrote, isbn=isbn), worker.clue(row), number)[1]
        self.assertTrue(sure('Jo Nesbo - Snomannen', 'Downloads', 'Snømannen', 'Jo Nesbø'))
        self.assertTrue(sure('The Hobbit', 'J. R. R. Tolkien', 'The Hobbit: Or There and Back Again', 'J.R.R. Tolkien'))
        self.assertTrue(sure('9788203196652', 'Downloads', 'Snømannen', 'Jo Nesbø', '9788203196652', '9788203196652'))
        self.assertFalse(sure('Doppler', 'Downloads', 'Doppler', 'Erlend Loe'))
        self.assertTrue(sure('Snømannen', 'Jo Nesbø', 'Snømannen', 'Jo Nesbø'))
        self.assertFalse(sure('Snømannen', 'Jo Nesbø', 'Snömannen', 'Jo Nesbø'))
        self.assertFalse(sure('Harry Potter and the Chamber of Secrets', 'J.K. Rowling', 'Harry Potter', 'J.K. Rowling'))
        self.assertFalse(sure('Saga 2', 'Ann Berg', 'Saga', 'Ann Berg'))
        self.assertFalse(sure('Saga', 'Ann Berg', 'Saga 1', 'Ann Berg'))
        self.assertFalse(sure('Sult', 'Knut Hamsun', 'Sult', 'Someone Else'))
        self.assertTrue(sure('JRR Tolkien - The Return of the King', 'Downloads', 'The Return of the King', 'J. R. R. Tolkien'))
        self.assertTrue(sure('Pride and Prejudice and Zombies - Seth Grahame-Smith', 'Downloads', 'Pride and Prejudice and Zombies', 'Jane Austen & Seth Grahame-Smith'))
        # A first name is shared by many.
        self.assertFalse(sure('Hjem', 'Anne Berg', 'Hjem', 'Anne Holt'))
        self.assertFalse(sure('Min kamp [Del 2]', 'Karl Ove Knausgård', 'Min kamp', 'Karl Ove Knausgård'))
        # The year in a file name is when it came, unless the title has another.
        year = lambda name, came: worker.judged(dict(title='Gjenferd', author='Jo Nesbø', year=came), worker.clue(dict(key=f'/x/{name}.epub', title=name, author='x')))[1]
        self.assertTrue(year('jo.nesbo.gjenferd.2011', '2011'))
        self.assertFalse(year('jo.nesbo.gjenferd.2011', '2015'))

    def shop(self, pictures):
        """Both catalogs on loopback. Returns what the worker needs, and what it was asked."""
        from urllib.parse import parse_qs
        asked = []
        def reply(path):
            asked.append(path)
            name, _, query = path.partition('?')
            term = parse_qs(query).get('term', [''])[0]
            if name == '/apple/search':
                known = 'Hunger' in term
                item = dict(trackName='Hunger', artistName='Ann Berg', releaseDate='2011-01-01', artworkUrl100=url + 'art/100x100bb.jpg')
                return 200, {}, worker.json.dumps(dict(results=[item] if known else [])).encode()
            if name == '/library/search.json':
                doc = dict(title='Hunger', author_name=['Ann Berg'], cover_i=7, first_publish_year=1999)
                return 200, {}, worker.json.dumps(dict(docs=[doc] if 'Hunger' in unquoted(query) else [])).encode()
            if name == '/national':
                told = dict(titleInfos=[dict(title='Vinter')], people=[dict(name='Berg, Ann')], originInfo=dict(issued='1950'))
                return 200, {}, worker.json.dumps(dict(_embedded=dict(items=[dict(metadata=told)] if 'vinter' in query else []))).encode()
            return (200, {}, pictures[name]) if name in pictures else (404, {}, b'')
        from urllib.parse import unquote_plus as unquoted
        url = self.serve(reply)
        return url, asked, {"APPLE = 'https://itunes.apple.com/'": f"APPLE = '{url}apple/'",
                            "LIBRARY = 'https://openlibrary.org/'": f"LIBRARY = '{url}library/'",
                            "COVERS = 'https://covers.openlibrary.org/b/id/'": f"COVERS = '{url}covers/'",
                            "NATIONAL = 'https://api.nb.no/catalog/v1/items'": f"NATIONAL = '{url}national'"}

    def test_a_cover_comes_as_large_as_there_is(self):
        url, asked, patch = self.shop({'/art/1000x1000bb.jpg': self.picture(620, 1000), '/covers/7.jpg': self.picture(1, 1)})
        row = dict(key='/x/Private/Hunger.epub', title='Hunger', author='Private', kind=0)
        found = self.job('lookup', worker.json.dumps(dict(row=row, country='NO')), patch=patch)
        self.assertEqual([(a['title'], a['author'], a['year'], a['origin']) for a in found['answers']],
                         [('Hunger', 'Ann Berg', '2011', 'Apple Books'), ('Hunger', 'Ann Berg', '1999', 'Open Library')])
        self.assertRegex(asked[0], 'country=[a-z]{2}&')
        self.assertFalse(any('Private' in path or 'epub' in path for path in asked))
        # The largest is missing here, so the next is used.
        cover = self.job('cover', worker.json.dumps(dict(pictures=found['answers'][0]['pictures'])))['cover']
        from urllib.request import url2pathname
        self.assertEqual(worker.measure(Path(url2pathname(cover[7:])).read_bytes()), (620, 1000))
        # A dot is no cover.
        self.assertIn('error', self.job('cover', worker.json.dumps(dict(pictures=found['answers'][1]['pictures']))))

    def test_a_hyphen_is_not_a_command_to_the_library(self):
        """To Open Library "Berg - Sea" is Berg without Sea."""
        import re
        from unittest import mock
        def ask(url):
            term = worker.unquote(url).replace('+', ' ')
            if 'library' not in url or re.search(r'title=|q=[^&]*(?: - |! |!&)', term):
                return {}
            return dict(docs=[dict(title='Kon-Tiki', author_name=['Ann Berg'], cover_i=1), dict(title='Look!', author_name=['Ann Berg'], cover_i=2)])
        def found(name, **more):
            with mock.patch.object(worker, 'ask', ask), mock.patch.object(worker, 'nearby', lambda country: 'us'):
                return [a['title'] for a in worker.lookup(dict(key=f'/x/{name}.epub', title=name, author='x', kind=0)) if a['sure']]
        self.assertEqual(found('Ann Berg - Look!'), ['Look!'])
        # A word left over may be another edition.
        self.assertEqual(found('Ann Berg - Kon-Tiki ekspedisjonen'), [])

    def test_norwegian_books_are_asked_about_in_norway(self):
        from unittest import mock
        def book(title, writer='Berg, Ann (Ann Marie)', role='aut', year='1999', **more):
            return dict(metadata=dict(titleInfos=[dict(title=title) | more], people=[dict(name=writer, roles=[dict(name=role)])] if writer else [], originInfo=dict(issued=year)))
        shelf = [book('Dinas bok', subTitle='roman', year='20020101'), book('Dinas bok', year='1989'), book('Dinas bok ; Lykkens sønn'),
                 book('Dinas bok', 'Moe, Per'), book('Dinas bok', role='trl'), {}, dict(metadata=dict(titleInfos=None, people=None, originInfo=None)),
                 book('Fjellet', partNumber='Bind 2', partName='Dalen'), book('Hjem', 'Hansen, Per')]
        asked = []
        def ask(url):
            asked.append(url)
            return dict(_embedded=dict(items=shelf)) if url.startswith(worker.NATIONAL) else {}
        def found(name, here='no', country='', kind=0, **more):
            asked.clear()
            with mock.patch.object(worker, 'ask', ask), mock.patch.object(worker, 'nearby', lambda country: here):
                return worker.lookup(dict(key=f'/x/{name}.epub', title=name, author='x', kind=kind) | more, country)
        best = found('Ann Berg - Dinas bok')
        self.assertEqual([(a['title'], a['author'], a['year'], a['pictures']) for a in best if a['sure']], [('Dinas bok', 'Ann Berg', '1989', [])])
        self.assertIn('q=ann+berg+dinas+bok&', asked[-1])
        self.assertEqual([a['title'] for a in found('Ann Berg - Dalen') if a['sure']], ['Dalen'])
        self.assertEqual([a['title'] for a in found('Ann Berg - Fjellet 2 - Dalen') if a['sure']][:1], ['Dalen'])
        # A volume, a name shared by many or a word too much is only a suggestion.
        for name in ('Ann Berg - Fjellet', 'Ann Berg - Fjellet 2', 'Ola Hansen - Hjem', 'Hansen - Hjem', 'Ann Berg - Dinas bok analyse', 'Dinas bok'):
            self.assertFalse(any(a['sure'] for a in found(name)), name)
        # Elsewhere only when the book itself is Norwegian.
        national = lambda: any(url.startswith(worker.NATIONAL) for url in asked)
        for more, norwegian in (({}, False), (dict(country='NO'), True), (dict(key='/x/Bøker/a.epub'), True), (dict(key='/x/9788203196652.epub'), True), (dict(key='/x/Bøger/a.epub'), False)):
            found('Ann Berg - Dinas bok', 'us', **more)
            self.assertEqual(national(), norwegian, more)
        # A folder of files only takes a cover, and there is none here.
        found('01', shared=True)
        self.assertFalse(national())
        # Nor when another is certain.
        real = ask
        def ask(url):
            return real(url) | (dict(docs=[dict(title='Dinas bok', author_name=['Ann Berg'], cover_i=3)]) if 'openlibrary' in url else {})
        self.assertEqual([a['origin'] for a in found('Ann Berg - Dinas bok')], ['Open Library'])
        self.assertFalse(national())
        # The others are enough when it is closed.
        def ask(url):
            if url.startswith(worker.NATIONAL):
                raise OSError('closed')
            return real(url)
        self.assertEqual(found('Ann Berg - Dinas bok'), [])

    def test_all_are_looked_up_and_only_what_is_missing_changes(self):
        import subprocess
        url, asked, patch = self.shop({'/art/1800x1800bb.jpg': self.picture(1100, 1800)})
        sharp, small = self.root / 'sharp.jpg', self.root / 'small.jpg'
        sharp.write_bytes(self.picture(900, 1400))
        small.write_bytes(self.picture(180, 290))
        def row(name, **more):
            return dict(key=f'/x/Ann Berg/{name}.epub', title=name, author='Ann Berg', kind=0, cover='') | more
        rows = [row('Hunger'), row('named', title='Hunger', cover=small.as_uri()), row('done', title='Hunger', cover=sharp.as_uri()),
                row('mine', title='Hunger', cover=small.as_uri(), picked=True), row('unknown'), row('Vinter'), row('winter', title='Vinter')]
        for name, minutes in (('Ann Berg - Hunger', 80), ('Records/Ann Berg - Hunger', 4)):
            (self.root / name).mkdir(parents=True)
            for i in (1, 2):
                self.sound(self.root / name / f'{i:02}.mp3', minutes)
        # A record can have the name of a book by the same person, and is not asked about.
        records = [dict(key=str(self.root / f'Records/Ann Berg - Hunger/{i:02}.mp3'), title=f'{i:02}', author='Ann Berg - Hunger', kind=1, cover='', shared=True) for i in (1, 2)]
        rows += [dict(key=str(self.root / f'Ann Berg - Hunger/{i:02}.mp3'), title=f'{i:02}', author='Ann Berg - Hunger', kind=1, cover='', shared=True) for i in (1, 2)] + records
        code = Path(worker.__file__).read_text()
        for old, new in patch.items():
            code = code.replace(old, new)
        job = dict(op='lookups', src=worker.json.dumps(dict(country='NO', rows=rows)), page=0, cache=str(self.root / 'cache'), downloads=str(self.root))
        out = subprocess.run([sys.executable, '-I', '-c', code], input=worker.json.dumps(job).encode(), capture_output=True, timeout=20)
        self.assertEqual(out.stderr, b'')
        lines = [worker.json.loads(line) for line in out.stdout.splitlines()]
        self.assertTrue(lines[-1]['finished'])
        self.assertEqual([line['details'] for line in lines if line.get('looked') in [row['key'] for row in records]], [[], []])
        changes = {change['key'].split('/')[-1]: change for line in lines for change in line.get('details', [])}
        self.assertEqual(set(changes), {'Hunger.epub', 'named.epub', '01.mp3', '02.mp3', 'Vinter.epub'})
        self.assertEqual(changes['Hunger.epub']['author'], 'Ann Berg')
        self.assertNotIn('title', changes['named.epub'])
        # Names without a picture leave the cover, and are not asked for when only a cover is missing.
        self.assertEqual((changes['Vinter.epub']['author'], 'cover' in changes['Vinter.epub'], 'picked' in changes['Vinter.epub']), ('Ann Berg', False, False))
        self.assertEqual(sum('/national' in path and 'vinter' in path for path in asked), 1)
        self.assertNotIn('title', changes['01.mp3'])
        self.assertTrue(changes['01.mp3']['cover'].endswith('.jpg'))
        # One audiobook is one question, and one picture is fetched once.
        self.assertEqual(sum('/art/' in path for path in asked), 1)

    def test_looking_up_all_has_no_end_time(self):
        import subprocess
        url, asked, patch = self.shop({})
        patch |= {'LONG_LIMIT = 3590': 'LONG_LIMIT = 1', 'LIMIT = 140': 'LIMIT = 1', 'found=count + 1, ': 'found=time.sleep(.4) or count + 1, '}
        code = Path(worker.__file__).read_text()
        for old, new in patch.items():
            self.assertIn(old, code)
            code = code.replace(old, new)
        rows = [dict(key=f'/x/{i}.epub', title=str(i), author='x', kind=0, cover='') for i in range(5)]
        job = dict(op='lookups', src=worker.json.dumps(dict(rows=rows)), cache=str(self.root / 'cache'), downloads=str(self.root))
        out = subprocess.run([sys.executable, '-I', '-c', code], input=worker.json.dumps(job).encode(), capture_output=True, timeout=30).stdout
        self.assertEqual(worker.json.loads(out.splitlines()[-1]), dict(finished=True))

    def test_a_name_with_raised_digits_can_be_sorted(self):
        for name in ('1²2.txt', 'x² 10.txt', '٣.txt', '9.txt'):
            (self.root / name).write_text('x')
        self.assertEqual(len(worker.scan(self.root)), 4)

    def test_a_long_scan_tells_how_far_it_is(self):
        from unittest import mock
        for i in range(5):
            (self.root / f'{i}.txt').write_text('x')
        told = []
        with mock.patch.object(worker.time, 'monotonic', side_effect=range(100)):
            worker.scan(self.root, None, told.append)
        self.assertEqual(told, sorted(told))
        self.assertGreater(told[-1], 0)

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

    def test_a_title_repeated_as_the_author_confirms_nothing(self):
        known = worker.clue(dict(key='/x/Pride and Prejudice.epub', title='Pride and Prejudice', author='x', kind=0))
        echo, real = (dict(title='Pride and Prejudice', author=name, year='1813') for name in ('Pride and Prejudice', 'Jane Austen'))
        self.assertFalse(worker.judged(echo, known)[1])
        self.assertLessEqual(worker.judged(echo, known)[0], worker.judged(real, known)[0])

    def test_many_files_are_one_job(self):
        from unittest.mock import patch
        for name in ('a.txt', 'b.txt', 'c.docx'):
            (self.root / name).write_text('x')
        (self.root / 'in').mkdir()
        (self.root / 'in' / 'd.txt').write_text('x')
        told = []
        paths = [str(self.root / name) for name in ('a.txt', 'b.txt', 'c.docx', 'in')]
        with patch.object(worker, 'emit', lambda **data: told.append(data)), self.assertRaisesRegex(ValueError, 'No supported files'):
            worker.main(dict(op='scan', src=worker.json.dumps(paths), cache=str(self.root / 'cache')))
        self.assertEqual([[row['title'] for row in data['rows']] for data in told if 'rows' in data], [['a', 'b', 'd']])

    def test_one_bad_path_does_not_lose_the_others(self):
        from unittest.mock import patch
        for name in ('a.txt', 'b.txt', 'c.txt'):
            (self.root / name).write_text('x')
        scan = worker.scan
        def broken(path, *more):
            if path.name == 'b.txt':
                raise PermissionError(13, 'Permission denied', str(path))
            return scan(path, *more)
        for names, reason, kept in ((('a.txt', 'gone.txt', 'c.txt'), 'No such file or directory: gone.txt', ['a', 'c']),
                                    (('a.txt', 'b.txt', 'c.txt'), 'Permission denied: b.txt', ['a', 'c'])):
            told = []
            with patch.object(worker, 'emit', lambda **data: told.append(data)), patch.object(worker, 'scan', broken), self.assertRaises(OSError) as seen:
                worker.main(dict(op='scan', src=worker.json.dumps([str(self.root / name) for name in names]), cache=str(self.root / 'cache')))
            self.assertEqual([[row['title'] for row in data['rows']] for data in told if 'rows' in data], [kept])
            self.assertEqual(worker.explain(seen.exception), reason)

    def test_an_import_says_when_it_stops(self):
        folder = self.root / 'many'
        folder.mkdir()
        for i in range(7):
            (folder / f'{i}.txt').write_text('x')
        def count(limit, src):
            job = dict(op='scan', src=src, cache=str(self.root / 'cache'))
            told = []
            from unittest.mock import patch
            with patch.object(worker, 'emit', lambda **data: told.append(data)), patch.object(worker, 'FILES', limit):
                try:
                    worker.main(job)
                except ValueError as error:
                    told.append(str(error))
            return len(told[0]['rows']), told[1:]
        self.assertEqual(count(5, str(folder)), (5, ['Only the first 5 files were added']))
        self.assertEqual(count(7, str(folder)), (7, []))
        self.assertEqual(count(3, worker.json.dumps([str(folder / f'{i}.txt') for i in range(5)])), (3, ['Only the first 3 files were added']))

    def test_a_missing_file_does_not_stop_a_backup(self):
        import io
        from unittest.mock import patch
        for name in ('a.txt', 'gone.txt', 'torn.txt', 'z.txt'):
            (self.root / name).write_text(name)
        rows = [worker.scan(self.root / name)[0] | dict(state=dict(page=3)) for name in ('a.txt', 'gone.txt', 'torn.txt', 'z.txt')]
        (self.root / 'gone.txt').unlink()
        class Torn(io.BytesIO):
            def read(self, size=-1):
                if self.tell():
                    raise OSError(5, 'Input/output error')
                return super().read(4)
        real = Path.open
        with patch.object(Path, 'open', lambda path, *more, **named: Torn(b'torn.txt') if path.name == 'torn.txt' else real(path, *more, **named)):
            told = []
            with patch.object(worker, 'emit', lambda **data: told.append(data)):
                worker.main(dict(op='backup', src=worker.json.dumps(dict(path=str(self.root / 'b.zip'), rows=rows)), cache=str(self.root / 'cache')))
        self.assertEqual(told, [dict(saved=True, left=['gone.txt', 'torn.txt'])])
        with zipfile.ZipFile(self.root / 'b.zip') as z:
            self.assertIsNone(z.testzip())
        back = worker.restore(self.root / 'b.zip', self.root / 'new')
        self.assertEqual([Path(row['key']).read_text() for row in back], ['a.txt', 'z.txt'])
        self.assertEqual([row['restored']['page'] for row in back], [3, 3])
        # With nothing to save there is no backup, and it says so.
        with self.assertRaisesRegex(ValueError, 'gone.txt'):
            worker.backup(worker.json.dumps(dict(path=str(self.root / 'none.zip'), rows=[rows[1] | dict(state={})])))
        self.assertFalse((self.root / 'none.zip').exists())

    def test_backup_keeps_what_is_finished_and_the_covers(self):
        art = self.root / 'gone' / 'cover-1.jpg'
        art.parent.mkdir()
        art.write_bytes(b'\xff\xd8\xff picture')
        (self.root / 'a.txt').write_text('text')
        heard = dict(updated=99, ms=0, duration=60000, finished=True)
        book = worker.scan(self.root / 'a.txt')[0] | dict(cover=art.as_uri(), picked=True, state=dict(progress='✓'))
        episode = dict(key='a' * 64, kind=2, title='E', author='Show', source='https://a.no/1', feed='https://a.no/', cover=art.as_uri(),
                       state=dict(progress='✓', pos=heard))
        odd = episode | dict(key='b' * 64, cover='file:///etc/passwd', state=dict(progress='<b>x</b>', pos=dict(updated=-4, ms='x')))
        worker.backup(worker.json.dumps(dict(path=str(self.root / 'b.zip'), rows=[book, episode, odd])))
        art.unlink()
        (self.root / 'cache').mkdir()
        rows = worker.restore(self.root / 'b.zip', self.root / 'new', self.root / 'cache')
        for row in rows[:2]:
            self.assertEqual(row['restored']['progress'], '✓')
            self.assertEqual(Path(worker.unquote(worker.urlsplit(row['cover']).path)).read_bytes(), b'\xff\xd8\xff picture')
        self.assertIs(rows[0]['picked'], True)
        self.assertEqual(worker.json.loads(rows[1]['restored']['pos']), heard)
        self.assertNotIn('progress', rows[2]['restored'])
        self.assertNotIn('pos', rows[2]['restored'])
        self.assertNotIn('cover', rows[2])
        with zipfile.ZipFile(self.root / 'b.zip') as z:
            self.assertEqual(len(z.namelist()), 3)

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

    def test_backup_keeps_that_a_name_was_written_by_hand(self):
        for name in ('a.txt', 'b.txt'):
            (self.root / name).write_text(name)
        mine, plain = [worker.scan(self.root / name)[0] | dict(state={}) for name in ('a.txt', 'b.txt')]
        mine |= dict(title='Mine', author='Me', edited=True, surprise='x')
        worker.backup(worker.json.dumps(dict(path=str(self.root / 'b.zip'), rows=[mine, plain])))
        rows = worker.restore(self.root / 'b.zip', self.root / 'new')
        self.assertEqual([(r['title'], r.get('edited')) for r in rows], [('Mine', True), ('b', None)])
        self.assertNotIn('surprise', rows[0])
        # Only a plain yes counts, and nothing else comes along.
        for number, edited in enumerate(['"yes"', '1', 'false', '{}']):
            path = self.root / f'odd{number}.zip'
            with zipfile.ZipFile(path, 'w') as z:
                z.writestr('manifest.json', '{"format":"bookiro.linux","formatVersion":1,"episodes":[],"index":'
                           '{"media/0/a.txt":{"title":"T","surprise":"x","cover":"/etc/passwd","edited":%s}}}' % edited)
                z.writestr('media/0/a.txt', 'a')
            row = worker.restore(path, self.root / 'odd')[0]
            self.assertFalse({'edited', 'surprise'} & set(row))
            self.assertNotEqual(row.get('cover'), '/etc/passwd')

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
