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

if __name__ == "__main__": unittest.main()
