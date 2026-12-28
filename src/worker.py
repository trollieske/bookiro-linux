"""Short-lived, isolated media jobs. Only plain text and local image paths reach Qt."""
import binascii
import hashlib
import io
import json
import os
import posixpath
import re
import signal
import string
import subprocess
import sys
import tempfile
import time
import zipfile
import zlib
from contextlib import contextmanager
from html.entities import html5
from html.parser import HTMLParser
from pathlib import Path
from urllib.parse import quote, unquote, urlsplit
from urllib.error import HTTPError, URLError
from xml.etree import ElementTree as ET

BOOKS = 'epub pdf txt md markdown html htm fb2 cbz cbr mobi azw azw3'.split()
AUDIO = 'mp3 m4b m4a aac opus flac ogg wav'.split()
MB = 1024 ** 2
# Seconds. Bookiro kills the process a little later, which would leave partial files.
LIMIT = 140
LONG_LIMIT = 3590
LONG_JOBS = 'scan backup restore offline acquire remote'.split()
# These last as long as they move on, which Bookiro sees to.
ENDLESS = 'torrent lookups'.split()
APPLE = 'https://itunes.apple.com/'
LIBRARY = 'https://openlibrary.org/'
FEEDS = 'application/rss+xml, application/atom+xml, application/xml, text/xml, */*;q=0.2'
# As many as a show can have here. Daily news has thousands.
EPISODES = 5000
# As many files as one import brings.
FILES = 20000
# What a torrent may take: bytes in all, bytes left free on the disk, seconds
# without a new piece, and seconds in all. Bookiro kills it a little after that.
TORRENT_SIZE = 20 * 1024 * MB
TORRENT_ROOM = 1024 * MB
TORRENT_IDLE = 30 * 60
TORRENT_LIMIT = 24 * 3600
# The list of what an archive holds is read whole, so its size is limited first.
# A comic of a thousand pages needs a tenth of a megabyte.
LISTING = 4 * MB
PAGES = 10000
COVERS = 'https://covers.openlibrary.org/b/id/'
NATIONAL = 'https://api.nb.no/catalog/v1/items'
DAMAGED = (KeyError, IndexError, TypeError, AttributeError, OverflowError, RecursionError, EOFError,
           ET.ParseError, zipfile.BadZipFile, zlib.error)


def urlopen(url, headers=None, **options):
    """Loaded when asked for, as opening a book needs no network and would wait for it."""
    from urllib.request import Request, urlopen
    return urlopen(Request(url, headers=headers or {}), **options)


def emit(**data):
    print(clean(json.dumps(data, ensure_ascii=False)), flush=True)


def bounded(stream, size=16 * MB):
    data = stream.read(size + 1)
    if len(data) > size:
        raise ValueError("File exceeds reader limit")
    return data


class Shelf(io.BufferedReader):
    """A ZIP file that gives up its list of files only if that is of a sensible size."""
    listed = False
    most = LISTING

    def read(self, size=-1):
        if not self.listed:
            left = os.fstat(self.fileno()).st_size - self.tell()
            if (left if size is None or size < 0 else min(size, left)) > self.most:
                raise ValueError('File exceeds reader limit')
        return super().read(size)


@contextmanager
def unzip(path, most=LISTING):
    """Opens a ZIP someone else has made. ZipFile keeps an object for each entry, before any other limit."""
    with Shelf(io.FileIO(path)) as raw:
        raw.most = most
        with zipfile.ZipFile(raw) as archive:
            raw.listed = True
            yield archive


def listing(command, env=None, size=MB, limit=15):
    """The words of a tool that may never stop talking. It is ended at either limit."""
    from threading import Event, Timer
    late = Event()
    with subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, env=env) as proc:
        clock = Timer(limit, lambda: (late.set(), proc.kill()))
        clock.daemon = True
        clock.start()
        try:
            data = bounded(proc.stdout, size)
            proc.wait()
        finally:
            clock.cancel()
            proc.kill()
    if late.is_set():
        raise subprocess.TimeoutExpired(command, limit)
    if proc.returncode:
        raise subprocess.CalledProcessError(proc.returncode, command)
    return data


def store(target, data):
    """A job can be killed at any time. Never leave half a picture in the cache."""
    with tempfile.NamedTemporaryFile(dir=target.parent, delete=False) as tmp:
        try:
            tmp.write(data)
            tmp.close()
            os.replace(tmp.name, target)
        finally:
            Path(tmp.name).unlink(missing_ok=True)


def xml(raw):
    """Strict first, then with the usual mistakes repaired: named entities, bare & and wrong encoding."""
    data = raw.encode('utf8', 'replace') if isinstance(raw, str) else raw
    # The parser allows a hundredfold expansion. That is harmless only for small files.
    if len(data) > 64 * 1024 and b'<!ENTITY' in data.replace(b'\0', b''):
        raise ValueError('Oversized XML entities')
    try:
        return ET.fromstring(raw)
    except (ET.ParseError, ValueError, LookupError):
        text = re.sub('[\x00-\x08\x0b\x0c\x0e-\x1f\ufffe\uffff]', '', decode(data)).strip()
        own = '<!ENTITY' in text

        def repair(match):
            name = match[1]
            if name is None or name in ('amp;', 'lt;', 'gt;', 'quot;', 'apos;'):
                return match[0]
            return html5.get(name) or (match[0] if own and name else '&amp;' + name)
        return ET.fromstring(re.sub(r'<!\[CDATA\[.*?\]\]>|&#\w+;|&(\w+;|)', repair, text, flags=re.S))


def natural(name):
    return [int(x) if x.isdecimal() else x.lower() for x in re.split(r'(\d+)', str(name))]


def valid_cover(path):
    try:
        if path.is_file() and not path.is_symlink() and path.stat().st_size < 12 * MB:
            with path.open("rb") as file:
                return file.read(3) == b"\xff\xd8\xff"
    except OSError:
        pass
    return False


def scan(path, cache=None, report=None, room=FILES, full=lambda: None):
    # Of what is hidden, nothing is meant to be read: ._ files from a Mac, trash, caches.
    files = (file for file in path.rglob('*') if not any(part.startswith('.') for part in file.relative_to(path).parts)) if path.is_dir() else [path]
    rows = []
    told = time.monotonic()
    for file in files:
        if report and time.monotonic() - told > .4:
            told = time.monotonic()
            report(len(rows))
        ext = file.suffix[1:].lower()
        if ext not in BOOKS + AUDIO or file.is_symlink() or not file.is_file():
            continue
        try:
            str(file).encode()
        except UnicodeEncodeError:
            continue  # Qt can't open a name that isn't UTF-8.
        if len(rows) >= room:
            full()
            break
        cover = file.parent / 'cover.jpg'
        rows.append(dict(key=str(file), title=file.stem, author=file.parent.name,
                         kind=1 if ext in AUDIO else 0, ext=ext.upper(),
                         cover=cover.as_uri() if valid_cover(cover) else ''))
        if ext == 'epub' and cache:
            try:
                rows[-1].update(artwork(file,cache))
            except (*DAMAGED, ValueError, OSError, RuntimeError):
                pass
    return sorted(rows, key=lambda row: natural(row['key']))


def received(path, cache, title='', author=''):
    """A file from elsewhere. Its folder has a number for a name, which tells nothing of who wrote it."""
    rows = scan(path, cache)
    folder = path if path.is_dir() else path.parent
    for row in rows:
        if row['author'] == folder.name:
            row['author'] = author
        if title and row['title'] == path.stem:
            row['title'] = title
    return rows


class Text(HTMLParser):
    # FB2 has markup inside its titles.
    RCDATA_CONTENT_ELEMENTS = ()
    # What the pages of a book show in another way: headings, italic and bold.
    STYLES = dict(h1=1, h2=2, h3=3, h4=4, h5=5, h6=6, title=1, i=7, em=7, cite=7, emphasis=7, b=8, strong=8, subtitle=8)
    # What begins on a line of its own. The last four are the verses of FB2 and what is around them.
    LINES = ('p br li div h1 h2 h3 h4 h5 h6 title section tr dt dd table dl ul ol blockquote figure figcaption caption hr '
             'header footer article aside address center pre v stanza subtitle text-author').split()
    ENDS = 'p li h1 h2 h3 h4 h5 h6 blockquote dl table subtitle'.split()

    def __init__(self, illustration=None):
        self.illustration = illustration
        self.anchors = {}
        self.depth = 0
        super().__init__()
        self.blocks = []
        self.skip = 0
        self.preformatted = 0
        self.open = []
        self.styles = []

    def handle_starttag(self, tag, attrs):
        for name, value in attrs:
            if value and (name == 'id' or name == 'name' and tag == 'a'):
                self.anchors.setdefault(value, len(self.blocks))
        if not self.skip and tag in self.STYLES:
            # The title of a section is as deep as the section.
            kind = min(6, 1 + self.depth) if tag == 'title' else self.STYLES[tag]
            self.open.append((tag, len(self.blocks), kind))
        self.depth += tag == 'section'
        self.preformatted += tag == 'pre'
        if tag in ('script', 'style', 'head', 'binary'):
            self.skip += 1
        if not self.skip and self.illustration and tag.split(':')[-1] in ('img','image'):
            attrs = dict(attrs)
            href = attrs.get('src') or next((v for k, v in attrs.items() if k.split(':')[-1] == 'href'), '')
            if href:
                token = self.illustration(href)
                if token:
                    self.blocks.append(token)
        if tag in self.LINES:
            self.blocks.append('\n')
        elif tag in ('td', 'th'):
            self.blocks.append(' ')

    def handle_endtag(self, tag):
        if tag in ('script', 'style', 'head', 'binary'):
            self.skip = max(0, self.skip - 1)
        if tag in self.ENDS:
            self.blocks.append('\n')
        self.depth = max(0, self.depth - (tag == 'section'))
        if tag == 'pre':
            self.preformatted = max(0, self.preformatted - 1)
        for i in range(len(self.open) - 1, max(-1, len(self.open) - 9), -1):
            if self.open[i][0] == tag:
                _, begin, kind = self.open.pop(i)
                if len(self.blocks) > begin and len(self.styles) < 50000:
                    self.styles.append((begin, len(self.blocks), kind))
                break

    def handle_data(self, text):
        if not self.skip:
            # A line feed in the file is only a space, <br> is the one that shows.
            if not self.preformatted:
                text = text.replace('\r', ' ').replace('\n', ' ')
            # These characters stand for illustrations.
            self.blocks.append(re.sub('[\ue000-\ue1ff]', ' ', text) if self.illustration else text)


def decode(raw):
    if raw.startswith((b'\xff\xfe', b'\xfe\xff')):
        return raw.decode('utf-16', 'replace')
    if raw.startswith((b'<\0', b'\0<')):
        return raw.decode('utf-16-le' if raw[0] else 'utf-16-be', 'replace')
    if raw and raw.count(0) * 3 > len(raw):
        return raw.decode('utf-16-le' if raw[1::2].count(0) > raw[::2].count(0) else 'utf-16-be', 'replace')
    try:
        return raw.decode('utf-8-sig')
    except UnicodeError:
        # A few spoiled letters in a long text shouldn't spoil the others.
        text = raw.decode('utf-8-sig', 'replace')
        if text.count('\ufffd') * 8 < sum(c > '\x7f' for c in text):
            return text
        named = re.search(rb'(?:encoding|charset)\s*=\s*["\']?([\w.:-]+)', raw[:1024])
        name = named[1].decode('ascii', 'replace').lower() if named else ''
        if name not in ('', 'utf-8', 'utf8', 'ascii', 'us-ascii', 'iso-8859-1', 'latin1'):
            try:
                return raw.decode(name, 'replace')
            except (LookupError, ValueError):
                pass
        if not name:
            # In the languages of Western Europe most letters are plain ones.
            try:
                text = raw.decode('cp932')
                if sum('\u3040' < c < '\u30ff' for c in text) * 5 > len(text):
                    return text
            except UnicodeError:
                pass
            # Chinese is told by its commas, full stops and commonest word.
            for name in ('gb18030', 'big5'):
                text = raw.decode(name, 'replace')
                if sum(c in '，。的' for c in text) * 50 > len(text):
                    return text
            if sum(c >= 0xc0 for c in raw) > 20 + sum(chr(c).isalpha() for c in raw if c < 0x80):
                # Small letters are the most common, and are in different halves.
                return raw.decode('cp1251' if sum(c >= 0xe0 for c in raw) * 2 > sum(c >= 0xc0 for c in raw) else 'koi8-r', 'replace')
        return raw.decode('cp1252', 'replace')


def plain(raw, illustration=None, wanted=()):
    """The text, its styles, and where the wanted anchors are."""
    parser = Text(illustration)
    parser.feed(raw if isinstance(raw, str) else decode(raw))
    parser.close()
    anchors = {name: parser.anchors[name] for name in wanted if name in parser.anchors}
    # Counted in characters that aren't blank, since the blanks are tidied later.
    count = last = 0
    letters = {}
    for block in sorted({at for begin, end, _ in parser.styles for at in (begin, end)} | {*anchors.values(), len(parser.blocks)}):
        count += len(''.join(''.join(parser.blocks[last:block]).split()))
        last = block
        letters[block] = count
    styles = [(letters[begin], letters[end], kind) for begin, end, kind in parser.styles if letters[end] > letters[begin]]
    # As the letter after it, or the last one.
    anchors = {name: min(letters[at], count - 1) for name, at in anchors.items() if count}
    return re.sub(r'\n\s*\n+', '\n\n', ''.join(parser.blocks)).strip(), styles, anchors


def placed(styles, chunks, first):
    """The styles of one chapter as [part, from, to, kind] in its finished parts."""
    wanted = sorted({n for begin, end, _ in styles for n in (begin, end - 1)})
    found = {}
    count = at = 0
    for part in range(first, len(chunks)):
        chunk = chunks[part]
        wide = max(chunk, default='') > '\uffff'
        begin = 0
        for line in chunk.split('\n'):
            if at == len(wanted):
                break
            size = len(''.join(line.split()))
            if wanted[at] < count + size:
                for word in re.finditer(r'\S+', line):
                    while at < len(wanted) and wanted[at] < count + len(word[0]):
                        i = begin + word.start() + wanted[at] - count
                        # The page counts as UTF-16 does.
                        found[wanted[at]] = (part, len(chunk[:i].encode('utf-16-le')) // 2 if wide else i, 2 if chunk[i] > '\uffff' else 1)
                        at += 1
                    count += len(word[0])
            else:
                count += size
            begin += len(line) + 1
    out = []
    for begin, end, kind in sorted(styles, key=lambda style: (style[0], style[1], str(style[2]))):
        if begin not in found or end - 1 not in found:
            continue
        a, start, _ = found[begin]
        b, stop, size = found[end - 1]
        for part in range(a, b + 1):
            out.append([part, start if part == a else 0,
                        stop + size if part == b else len(chunks[part].encode('utf-16-le')) // 2, kind])
    return out


def tidy(part):
    """Collapse blanks as the rich text view does, so a character index means the same in both."""
    return re.sub(r' *\n *', '\n', re.sub(r'[ \t\r\f\v]+', ' ', part)).strip(' ')


def keep(data, cache, images):
    """Puts a picture in the cache. Returns the letter that stands for it, or nothing."""
    if data.startswith(b'\x89PNG\r\n\x1a\n'):
        suffix = '.png'
    elif data.startswith(b'\xff\xd8\xff'):
        suffix = '.jpg'
    elif data.startswith(b'RIFF') and data[8:12] == b'WEBP':
        suffix = '.webp'
    elif data.startswith((b'GIF87a', b'GIF89a')):
        suffix = '.gif'
    else:
        return ''
    target = cache / (hashlib.sha256(data).hexdigest() + suffix)
    if not target.exists():
        store(target, data)
    images.append(target.as_uri())
    return chr(0xe000 + len(images) - 1)


def fb2(raw, cache, images):
    text = decode(raw)
    pictures = {}
    for found in re.finditer(r'<binary\b([^>]*)>([^<]*)', text):
        name = re.search(r'\bid\s*=\s*["\']([^"\']+)', found[1])
        if name:
            pictures[name[1]] = found[2]
    # Of the description only what a reader is meant to see.
    about = lambda found: ''.join(part[0] for tag in ('annotation', 'coverpage') for part in [re.search(rf'<{tag}\b.*?</{tag}>', found[0], re.S)] if part)
    text = re.sub(r'<binary\b.*?</binary>', '', text, flags=re.S)
    text = re.sub(r'<description\b.*?</description>', about, text, count=1, flags=re.S)
    resolved = {}

    def illustration(href):
        name = href.lstrip('#')
        if name not in resolved and name in pictures and len(images) < 512:
            try:
                resolved[name] = keep(binascii.a2b_base64(pictures[name]), cache, images)
            except ValueError:
                pass
        return resolved.get(name, '')
    return plain(text, illustration)


def page_of_html(path, raw, cache, images):
    """With the pictures that lie beside the file, and none from anywhere else."""
    folder = path.parent.resolve()
    resolved = {}
    size = 0

    def illustration(href):
        nonlocal size
        try:
            link = urlsplit(href)
            if link.scheme or link.netloc or not link.path or link.path.startswith('/'):
                return ''
            file = (folder / unquote(link.path)).resolve()
            if file not in resolved and len(images) < 512 and size < 48 * MB and file.is_relative_to(folder) and file.is_file():
                with file.open('rb') as stream:
                    data = bounded(stream, 6 * MB)
                size += len(data)
                resolved[file] = keep(data, cache, images)
            return resolved.get(file, '')
        except (ValueError, OSError):
            return ''
    return plain(raw, illustration)


def epub(path, cache, images, wanted={}):
    with unzip(path) as archive:
        def get(name):
            with archive.open(posixpath.normpath(name)) as stream:
                return bounded(stream, 6 * MB)
        container = xml(get('META-INF/container.xml'))
        package = container.find('.//{*}rootfile').attrib['full-path']
        root = xml(get(package))
        try:
            locked = {unquote(node.get('URI', '')) for node in xml(get('META-INF/encryption.xml')).findall('.//{*}CipherReference')}
        except (*DAMAGED, ValueError):
            locked = set()
        manifest = {node.get('id'): node.get('href') for node in root.findall('.//{*}item')}
        image_bytes = 0
        resolved = {}
        def illustration(href):
            nonlocal image_bytes
            try:
                link = urlsplit(href)
                if link.scheme or link.netloc or not link.path or link.path.startswith('/'):
                    return ''
                name = posixpath.normpath(posixpath.join(posixpath.dirname(chapter),unquote(link.path)))
                if name in resolved:
                    return resolved[name]
                if len(images)>=512 or name.startswith(('../','/')) or image_bytes>=48*MB:
                    return ''
                data = get(name)
                image_bytes += len(data)
                resolved[name]=keep(data, cache, images)
                return resolved[name]
            except (*DAMAGED, ValueError, RuntimeError, OSError):
                return ''

        size = 0
        for ref in root.findall('.//{*}itemref'):
            href = manifest.get(ref.get('idref'))
            if not href:
                continue
            chapter=posixpath.join(posixpath.dirname(package), unquote(urlsplit(href).path))
            if posixpath.normpath(chapter) in locked:
                raise ValueError('This book is protected by DRM')
            try:
                raw = get(chapter)
            except (KeyError, zipfile.BadZipFile, zlib.error, EOFError):
                continue  # One lost chapter should not hide the others.
            size += len(raw)
            if size > 128 * MB:
                raise ValueError('EPUB exceeds reader limit')
            yield (chapter, *plain(raw, illustration, wanted.get(posixpath.normpath(chapter), ())))


def contents(path):
    """The author's table of contents. EPUB 3 has a nav page, older books an NCX."""
    try:
        with unzip(path) as archive:
            def get(name):
                with archive.open(posixpath.normpath(name)) as stream:
                    return xml(bounded(stream, 4 * MB))
            package = get('META-INF/container.xml').find('.//{*}rootfile').attrib['full-path']
            files = {}
            root = get(package)
            spine = root.find('{*}spine')
            old = spine.get('toc') if spine is not None else None
            for node in root.findall('.//{*}item'):
                kind = 'nav' if 'nav' in node.get('properties', '').split() else 'ncx' if node.get('id') == old else node.get('media-type')
                files.setdefault(kind, posixpath.join(posixpath.dirname(package), unquote(node.get('href', ''))))
            rows = []

            def add(title, href, level, base):
                title = ' '.join((title or '').split())
                try:
                    link = urlsplit(href or '')
                except ValueError:
                    return
                if title and link.path and not link.scheme and len(rows) < 5000:
                    target = posixpath.normpath(posixpath.join(posixpath.dirname(base), unquote(link.path)))
                    rows.append(dict(title=title[:200], level=min(level, 4), href=target))
                    if link.fragment:
                        rows[-1]['anchor'] = unquote(link.fragment)

            def nav(entries, level, base):
                for entry in entries.findall('{*}li'):
                    link = entry.find('{*}a')
                    if link is not None:
                        add(''.join(link.itertext()), link.get('href'), level, base)
                    for inner in entry.findall('{*}ol'):
                        nav(inner, level + 1, base)

            def ncx(node, level, base):
                for point in node.findall('{*}navPoint'):
                    target = point.find('{*}content')
                    add(point.findtext('{*}navLabel/{*}text'), target.get('src') if target is not None else '', level, base)
                    ncx(point, level + 1, base)

            try:
                page = get(files['nav']).iter() if 'nav' in files else []
            except (*DAMAGED, ValueError):
                page = []  # The older table may still be good.
            if page:
                for node in page:
                    kind = next((v for k, v in node.attrib.items() if k.endswith('}type') or k == 'type'), '')
                    if str(node.tag).endswith('nav') and 'toc' in kind.split():
                        for entries in node.findall('{*}ol'):
                            nav(entries, 0, files['nav'])
                        break
            base = files.get('ncx') or files.get('application/x-dtbncx+xml')
            if not rows and base:
                for node in get(base).findall('{*}navMap'):
                    ncx(node, 0, base)
            return rows
    except (*DAMAGED, OSError, ValueError, RuntimeError):
        return []


def pages(path, page, cache):
    if path.suffix.lower() != '.epub':
        return render_pages(path, page, cache)
    # Keep only the last parsed book. Replace atomically across concurrent readers.
    stat = path.stat()
    key = digest(f'v6:{path.resolve()}:{stat.st_size}:{stat.st_mtime_ns}:{stat.st_ctime_ns}')
    target = cache / 'last-epub.json'
    try:
        with target.open('rb') as f:
            saved = json.loads(bounded(f, 48 * MB))
        if saved['key'] == key:
            doc = saved['doc']
            if all(Path(unquote(urlsplit(uri).path)).is_file() for uri in doc['images']):
                return doc
    except (OSError, ValueError, KeyError, TypeError):
        pass
    doc = render_pages(path, page, cache)
    try:
        with tempfile.TemporaryDirectory(dir=cache) as tmp:
            stage = Path(tmp) / 'book.json'
            with stage.open('w', encoding='utf8') as f:
                os.chmod(stage, 0o600)
                json.dump(dict(key=key, doc=doc), f, ensure_ascii=False)
            os.replace(stage, target)
    except OSError:
        pass
    return doc


def comic(path, page):
    """The number of pages and a function that reads the wanted one."""
    def pick(names):
        if len(names) > FILES:
            raise ValueError('File exceeds reader limit')
        images = sorted((n for n in names if n.lower().endswith(('.png', '.jpg', '.jpeg', '.webp'))
                         and not n.startswith('__MACOSX/') and not posixpath.basename(n).startswith('.')), key=natural)
        if not images:
            raise ValueError('No pictures in this comic')
        if len(images) > PAGES:
            raise ValueError('File exceeds reader limit')
        return len(images), images[min(page, len(images) - 1)]

    if zipfile.is_zipfile(path):
        with unzip(path) as archive:
            count, member = pick(archive.namelist())

        def read():
            with unzip(path) as archive, archive.open(member) as stream:
                return bounded(stream, 32 * MB)
        return count, read
    env = os.environ | dict(LC_ALL='C.UTF-8')
    names = listing(['bsdtar', '-tf', path], env)
    count, member = pick(names.decode(errors='replace').splitlines())

    def read():
        # bsdtar takes a pattern, and brackets are common in comic names.
        pattern = re.sub(r'([\\*?\[\]])', r'\\\1', member)
        with subprocess.Popen(['bsdtar', '-xOf', path, '--', pattern], stdout=subprocess.PIPE, env=env) as proc:
            try:
                data = bounded(proc.stdout, 32 * MB)
            finally:
                proc.stdout.close()
        return b'' if proc.returncode else data
    return count, read


def render_pages(path, page, cache):
    ext = path.suffix.lower()
    if ext in ('.pdf', '.cbz', '.cbr'):
        stat = path.stat()
        target = cache / (hashlib.sha256(f'{path}:{stat.st_mtime_ns}:{page}'.encode()).hexdigest() + '.png')
        if ext == '.pdf':
            try:
                import gi
                gi.require_version('Poppler', '0.18')
                from gi.repository import Poppler
                import cairo
            except (ImportError, ValueError):
                raise ValueError('PDF needs python-gobject, python-cairo and poppler-glib') from None
            try:
                doc = Poppler.Document.new_from_file(path.as_uri(), None)
            except gi.repository.GLib.Error:
                raise ValueError('The PDF is damaged or password protected') from None
            count = doc.get_n_pages()
            item = doc.get_page(min(count - 1, page))
            if not target.exists():
                w, h = item.get_size()
                scale = min(2000 / max(1, w), 3000 / max(1, h))
                surface = cairo.ImageSurface(cairo.FORMAT_RGB24, max(1, int(w * scale)), max(1, int(h * scale)))
                ctx = cairo.Context(surface)
                ctx.set_source_rgb(1, 1, 1)
                ctx.paint()
                ctx.scale(scale, scale)
                item.render(ctx)
                png = io.BytesIO()
                surface.write_to_png(png)
                store(target, png.getvalue())
        else:
            count, read = comic(path, page)
            if not target.exists():
                data = read()
                if not data.startswith((b'\x89PNG', b'\xff\xd8', b'RIFF')):
                    raise ValueError('Invalid comic image')
                store(target, data)
        return dict(image=target.as_uri(), count=count)
    images=[]
    names=None
    styles=None
    chapters=[]
    toc=[]
    places={}
    if ext in ('.mobi', '.azw', '.azw3'):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / 'book.epub'
            subprocess.run(['ebook-convert', path, out], stdout=subprocess.DEVNULL, check=True, timeout=120)
            toc = contents(out)
            chapters = list(epub(out, cache, images, targets(toc)))
    elif ext == '.epub':
        toc = contents(path)
        chapters = list(epub(path, cache, images, targets(toc)))
        names = [name for name, *_ in chapters]
    else:
        with path.open('rb') as file:
            raw = bounded(file, (64 if ext == '.fb2' else 16) * MB)
        if ext == '.fb2':
            chapters = [('', *fb2(raw, cache, images))]
        elif ext in ('.htm', '.html'):
            chapters = [('', *page_of_html(path, raw, cache, images))]
        else:
            # A lone carriage return is a line feed from an old Mac.
            sections = [re.sub('\r(?!\n)', '\n', decode(raw))]
    if chapters:
        sections = [text for _, text, _, _ in chapters]
        # An anchor is found again as a style on the letter after it.
        styles = [found + [(at, at + 1, name) for name, at in anchors.items()] for _, _, found, anchors in chapters]
    chunks = []
    hrefs = []
    files = []
    shown = []
    markup = ext not in ('.txt', '.md', '.markdown')
    for i, section in enumerate(sections):
        begin = len(chunks)
        while len(section) > 6000:
            end = max(section.rfind('\n', 3500, 6000), section.rfind(' ', 3500, 6000))
            end = end + 1 if end >= 0 else 6000
            chunks.append(section[:end])
            section = section[end:]
        if section.strip():
            chunks.append(section)
        if markup:
            chunks[begin:] = [tidy(part) for part in chunks[begin:]]
        if names:
            hrefs += [names[i]] * (len(chunks) - begin)
        files += [i] * (len(chunks) - begin)
        if styles:
            for part, start, end, kind in placed(styles[i], chunks, begin):
                if isinstance(kind, str):
                    places.setdefault((posixpath.normpath(chapters[i][0]), kind), (part, start))
                else:
                    shown.append([part, start, end, kind])
    if not chunks:
        raise ValueError('No readable text')
    doc = dict(chunks=chunks, count=len(chunks),images=images,files=files)
    if styles is not None:
        doc['styles'] = shown
        doc['toc'] = arranged(toc, places, files, chapters) or headings(chunks, shown, 6 if ext == '.fb2' else 3)
    return doc | dict(hrefs=hrefs) if names else doc


def targets(toc):
    """The anchors the contents lead to, by file."""
    found = {}
    for row in toc:
        if 'anchor' in row:
            found.setdefault(row['href'], set()).add(row['anchor'])
    return found


def arranged(toc, places, files, chapters):
    """The contents with the part and letter each entry leads to."""
    first = {}
    for part, file in enumerate(files):
        first.setdefault(posixpath.normpath(chapters[file][0]), (part, 0))
    rows = []
    for row in toc:
        place = places.get((row['href'], row.pop('anchor', None))) or first.get(row['href'])
        rows.append(row | dict(page=place[0], start=place[1]) if place else row)
    return rows


def headings(chunks, styles, deepest):
    """Contents for a book that has none of its own."""
    rows = []
    for part, start, end, kind in styles:
        if kind <= deepest and len(rows) < 5000:
            title = chunks[part].encode('utf-16-le')[2 * start:2 * end].decode('utf-16-le', 'ignore')
            title = ' '.join(re.sub('[\ue000-\ue1ff]', ' ', title).split())
            if title:
                rows.append(dict(title=title[:200], level=kind, page=part, start=start))
    top = min((row['level'] for row in rows), default=0)
    return [row | dict(level=min(row['level'] - top, 4)) for row in rows]


def web(url):
    try:
        parts = urlsplit(url)
        return parts.scheme in ('http', 'https') and parts.hostname and not parts.username and parts.port != 0
    except ValueError:
        return False


def download(url, timeout, accept='*/*'):
    """Open a web address, also with spaces or letters like å in it. Redirects must stay on the web."""
    if not web(url):
        raise ValueError('Expected HTTP or HTTPS')
    parts = urlsplit(url)
    safe = {name: quote(getattr(parts, name), safe=string.punctuation) for name in ('path', 'query')}
    response = urlopen(parts._replace(fragment='', **safe).geturl(), headers={
        'User-Agent': 'Bookiro/0.1 (Linux; Podcast Reader)', 'Accept': accept}, timeout=timeout)
    if not web(response.url):
        response.close()
        raise ValueError('Invalid redirect')
    return response


def feed_url(raw):
    """The Android app's PodcastUrls.normalize."""
    parts = urlsplit(raw.strip())
    scheme = parts.scheme.lower()
    port = '' if parts.port in (None, dict(http=80, https=443).get(scheme)) else f':{parts.port}'
    return f'{scheme}://{(parts.hostname or "").lower()}{port}{parts.path or "/"}' + ('?' + parts.query if parts.query else '')


def episode_id(url, guid, source, seen):
    """Hash of the Android app's PodcastIdentity. Feed addresses may hold private tokens."""
    guid = (guid or '').strip()
    if guid and guid not in seen:
        seen.add(guid)
        name = f'guid:{feed_url(url)}|{guid}'
    else:
        name = f'url:{feed_url(url)}|{source.strip()}'
    return 'episode:' + digest(name)


def published(item):
    """When an episode came, in milliseconds. 0 when the feed doesn't say."""
    from datetime import datetime, timezone  # Later, as a book needs neither.
    from email.utils import parsedate_to_datetime
    for tag in ('pubDate', 'published', 'date', 'updated'):
        text = (item.findtext('{*}' + tag) or '').strip()
        for read in (parsedate_to_datetime, datetime.fromisoformat):
            try:
                moment = read(text)
                if not moment.tzinfo:
                    moment = moment.replace(tzinfo=timezone.utc)
                return max(0, int(moment.timestamp() * 1000))
            except (ValueError, TypeError, OverflowError):
                pass
    return 0


def length(item):
    """How long an episode lasts, in milliseconds. Feeds write 2880, 48:00 or 0:48:00."""
    text = (item.findtext('{*}duration') or '').strip()
    if not re.fullmatch(r'\d{1,6}(:\d{1,2}){0,2}(\.\d+)?', text, re.ASCII):
        return 0
    seconds = 0
    for part in text.split('.')[0].split(':'):
        seconds = seconds * 60 + int(part)
    return seconds * 1000 if seconds < 360000 else 0


PICTURES = (b'\xff\xd8', b'\x89PNG', b'RIFF')


def shrink(data, width):
    """The same picture as a JPEG no wider than this, or as it was without ffmpeg."""
    try:
        small = subprocess.run(['ffmpeg', '-nostdin', '-v', 'error', '-protocol_whitelist', 'pipe', '-i', 'pipe:0',
                                '-frames:v', '1', '-vf', f"scale='min({width},iw)':-2:flags=lanczos", '-q:v', '2',
                                '-f', 'image2pipe', '-vcodec', 'mjpeg', 'pipe:1'],
                               input=data, capture_output=True, timeout=8).stdout
    except (OSError, subprocess.SubprocessError):
        small = b''
    return small if small.startswith(b'\xff\xd8') else data


def measure(data):
    """Width and height as a JPEG, PNG or WebP tells them itself, or (0, 0)."""
    try:
        if data.startswith(b'\x89PNG'):
            return int.from_bytes(data[16:20]), int.from_bytes(data[20:24])
        if data.startswith(b'RIFF'):
            kind = data[12:16]
            if kind == b'VP8X':
                return int.from_bytes(data[24:27], 'little') + 1, int.from_bytes(data[27:30], 'little') + 1
            if kind == b'VP8L':
                bits = int.from_bytes(data[21:25], 'little')
                return (bits & 0x3fff) + 1, (bits >> 14 & 0x3fff) + 1
            return int.from_bytes(data[26:28], 'little') & 0x3fff, int.from_bytes(data[28:30], 'little') & 0x3fff
        at = 2
        while data.startswith(b'\xff\xd8') and data[at] == 0xff:
            mark = data[at + 1]
            if 0xc0 <= mark <= 0xcf and mark not in (0xc4, 0xc8, 0xcc):
                return int.from_bytes(data[at + 7:at + 9]), int.from_bytes(data[at + 5:at + 7])
            at += 1 if mark == 0xff else 2 + int.from_bytes(data[at + 2:at + 4])
    except IndexError:
        pass
    return 0, 0


def emblem(raw, cache):
    """The picture of a show, fetched once. A feed is fine without one."""
    from http.client import HTTPException
    try:
        root = xml(raw)
        channel = root.find('{*}channel')
        if channel is None:
            channel = root
        found = [(node.get('href') or node.findtext('{*}url') or '').strip() for node in channel.findall('{*}image')]
        found.append((channel.findtext('{*}logo') or '').strip())
        link = next(link for link in found if link)
        target = cache / ('show-' + digest(link) + '-1200.jpg')
        if not target.exists():
            with download(link, 6, 'image/*') as response:
                data = bounded(response, 8 * MB)
            if not data.startswith(PICTURES):
                return ''
            # Shows send posters of 3000 pixels.
            store(target, shrink(data, 1200))
        return target.as_uri()
    except (*DAMAGED, StopIteration, ValueError, OSError, HTTPException):
        return ''


def feed(raw, url):
    root = xml(raw)
    channel = root.find('{*}channel')
    if channel is None:
        channel = root
    title = ' '.join((channel.findtext('{*}title') or '').split()) or url
    rows = []
    seen = set()
    keys = set()
    # RSS 1.0 keeps its items beside the channel.
    outside = root.findall('{*}item') if channel is not root else []
    for item in channel.findall('{*}item') + channel.findall('{*}entry') + outside:
        for link in item:
            if link.tag.split('}')[-1] != 'enclosure' and link.get('rel') != 'enclosure':
                continue
            src = (link.get('url') or link.get('href') or '').strip()
            if web(src) and len(src) <= 4096:
                uid = item.findtext('{*}guid') or item.findtext('{*}id') or src
                key = digest(url + '\0' + uid)
                if key in keys:
                    key = digest(url + '\0' + src)  # A repeated GUID must not hide an episode.
                if key in keys:
                    break
                keys.add(key)
                name = ' '.join((item.findtext('{*}title') or '').split()) or title
                rows.append(dict(key=key, source=src, title=name[:500],
                                 author=title[:300], kind=2, ext='RSS', feed=url,
                                 sync=episode_id(url, item.findtext('{*}guid') or item.findtext('{*}id'), src, seen)))
                rows[-1] |= {name: value for name, value in (('date', published(item)), ('length', length(item))) if value}
                break
    if not rows:
        raise ValueError('No audio enclosures')
    if len(rows) > EPISODES:
        # Some shows have their oldest first, and what is new matters most.
        oldest = sorted((row.get('date', 0) for row in rows), reverse=True)[EPISODES - 1]
        rows = [row for row in rows if row.get('date', 0) >= oldest][:EPISODES]
    return rows


def follow(raw, url):
    """The episodes of a show, also when its feed comes in pages."""
    from html import unescape
    from http.client import HTTPException
    from urllib.parse import urljoin
    rows = feed(raw, url)
    known, read, begun = {row['key'] for row in rows}, {url}, time.monotonic()
    while len(rows) < EPISODES and len(read) < 40 and time.monotonic() - begun < 60:
        head = re.split(rb'<(?:item|entry)\b', raw, maxsplit=1)[0].decode(errors='replace')
        link = next((tag for tag in re.findall(r'<(?:\w+:)?link\b[^>]*>', head) if re.search(r'\brel=["\']next["\']', tag)), '')
        href = re.search(r'\bhref=["\']([^"\']+)', link)
        try:
            page = urljoin(url, unescape(href[1])) if href else ''
            if not web(page) or page in read:
                break
            read.add(page)
            with download(page, 15, FEEDS) as response:
                raw = bounded(response, 64 * MB)
            more = [row for row in feed(raw, url) if row['key'] not in known]
        except (OSError, ValueError, HTTPException, *DAMAGED):
            break
        if not more:
            break
        known.update(row['key'] for row in more)
        rows += more
    return rows[:EPISODES]


def fits(size, files, folder):
    """Whether a torrent may be fetched. What an earlier try left there is counted as had."""
    import shutil
    if size > TORRENT_SIZE or files > FILES:
        raise ValueError('This transfer is too large')
    had = sum(file.lstat().st_blocks * 512 for file in folder.rglob('*') if not file.is_symlink() and file.is_file())
    if max(0, size - had) > shutil.disk_usage(folder).free - TORRENT_ROOM:
        raise ValueError('Not enough room for this transfer')


def torrent(source, folder, settings=None, peer=None, cache=None):
    import shutil
    import libtorrent as lt
    params = lt.parse_magnet_uri(source) if source.startswith('magnet:') else lt.load_torrent_file(source)
    folder.mkdir(parents=True, exist_ok=True)
    params.save_path = str(folder)
    # A magnet doesn't say how large it is. No file is fetched before that is known.
    params.flags |= lt.torrent_flags.default_dont_download
    session = lt.session(settings or {})
    handle = session.add_torrent(params)
    if peer:
        handle.connect_peer(peer)
    begun = moved = time.monotonic()
    done, chosen = -1, False
    while True:
        status = handle.status()
        if status.errc.value():
            raise ValueError(status.errc.message())
        if not chosen and status.has_metadata:
            info = handle.torrent_file()
            fits(info.total_size(), info.num_files(), folder)
            handle.prioritize_files([4] * info.num_files())
            chosen = True
            continue
        emit(progress=status.progress if chosen else 0, rate=status.download_rate)
        if chosen and status.is_seeding:
            handle.pause()
            return received(folder, cache)
        now = time.monotonic()
        # Only whole, checked pieces count, as anyone can send a byte now and then.
        checking = status.state in (lt.torrent_status.checking_files, lt.torrent_status.checking_resume_data)
        if checking or status.total_done > done:
            moved = now
            done = status.total_done
        if now - begun > TORRENT_LIMIT:
            raise ValueError('This took too long and was stopped')
        if now - moved > TORRENT_IDLE:
            raise ValueError('No one is sharing this now')
        # Others use the disk too.
        if chosen and not status.is_seeding and shutil.disk_usage(folder).free < TORRENT_ROOM // 2:
            raise ValueError('Not enough room for this transfer')
        time.sleep(1)


def digest(value):
    return hashlib.sha256(value.encode()).hexdigest()


def artwork(file, cache):
    """Read only EPUB metadata, never extract paths from the archive."""
    with unzip(file) as z:
        def read(name, limit=MB):
            with z.open(posixpath.normpath(name)) as part:
                return bounded(part, limit)
        root = xml(read('META-INF/container.xml'))
        opf = root.find('.//{*}rootfile').attrib['full-path']
        package = xml(read(opf))
        meta = package.find('{*}metadata')
        if meta is None:
            return {}
        info = {}
        for field, tag in [('author','creator'),('title','title')]:
            value = meta.findtext('{*}'+tag)
            if value and value.strip():
                info[field] = value.strip()[:300]
        cover_id = next((m.get('content') for m in meta.findall('{*}meta') if m.get('name') == 'cover'), 'cover')
        for item in package.findall('.//{*}item'):
            if item.get('id') != cover_id and 'cover-image' not in item.get('properties','').split():
                continue
            target = cache / (digest(str(file)+str(file.stat().st_mtime_ns))+'.jpg')
            if not target.exists():
                try:
                    data = read(posixpath.join(posixpath.dirname(opf),unquote(item.get('href'))), 8*MB)
                except (*DAMAGED, ValueError, RuntimeError):
                    continue  # Keep the title and author.
                if not data.startswith((b'\xff\xd8',b'\x89PNG',b'RIFF')):
                    continue
                store(target, data)
            info['cover'] = target.as_uri()
            break
        return info


def words(text):
    """What a title and a file name have in common: å and a, dots and spaces are alike."""
    import unicodedata
    text = unicodedata.normalize('NFKD', text.casefold().translate(str.maketrans(dict(ø='o', æ='ae', ß='ss', đ='d', ł='l'))))
    text = ''.join(c for c in text.replace('_', ' ').replace("'", '').replace('’', '') if not unicodedata.combining(c))
    # J. R. R. is JRR.
    return re.findall(r'\w+', re.sub(r'\b([^\W\d])[. ]+(?=[^\W\d]\b)', r'\1', text))


def isbn(text):
    """The first ISBN-13 in a text whose check digit is right."""
    for found in re.findall(r'(?<!\d)97[89](?:[- ]?\d){10}(?!\d)', text):
        number = re.sub(r'\D', '', found)
        if sum(int(c) * (3 if i % 2 else 1) for i, c in enumerate(number)) % 10 == 0:
            return number
    return ''


def printed(path):
    """The ISBN and the language, from the book itself or the name of its file."""
    number = language = ''
    if path.suffix.lower() == '.epub':
        try:
            with unzip(path) as z:
                def read(name):
                    with z.open(posixpath.normpath(name)) as part:
                        return bounded(part, MB)
                package = xml(read(xml(read('META-INF/container.xml')).find('.//{*}rootfile').attrib['full-path']))
            language = (package.findtext('.//{*}language') or '').strip().lower()
            number = next(filter(None, (isbn(node.text or '') for node in package.findall('.//{*}identifier'))), '')
        except (*DAMAGED, ValueError, OSError, RuntimeError):
            pass
    return number or isbn(path.stem), language


WHICH = '(?:bok|book|del|part|vol|volume|bind|band|nr|no|number|disc|cd)'


def clue(row):
    """What to ask for, and what is known here to judge the answers by."""
    path = Path(row['key'])
    title, author = str(row.get('title') or ''), str(row.get('author') or '')
    # A folder's name is not sent, as it may be anything. It only helps to judge.
    folder = author == path.parent.name
    if row.get('shared'):
        title, author, folder = path.parent.name, '', False
    noise = r'\b(?:epub|mobi|azw3?|pdf|m4b|mp3|retail|e-?bok|e-?book|audiobook|lydbok|unabridged|uforkortet|z-?lib(?:rary)?(?:\.org)?)\b'
    # Bok 3 tells which book it is, Harry Hole 3 only where it belongs.
    volume = r'\W*(?:' + WHICH + r'\W*)?\d{1,3}\W*'
    kept = lambda match: match[0] if re.fullmatch(volume, match[0], re.I) else ' '
    asked = re.sub(r'\[[^]]*\]|\{[^}]*\}|\([^()]*[^\W\d][^()]*\d\s*\)', kept, title)
    asked = re.sub(r'\((?:19|20)\d\d\)|(?<!\d)97[89][\d -]{10,14}(?!\d)', ' ', asked)
    asked = re.sub(noise, ' ', asked, flags=re.I).replace('_', ' ')
    if ' ' not in asked.strip():
        asked = re.sub(r'[.+]', ' ', asked)
    asked = re.sub(r'\s+', ' ', re.sub(r'^\s*\d{1,3}\s*[-.]\s+', '', asked)).strip(' -–,.')
    parts = re.split(r' [-–] ', asked)
    if len(parts) > 2:
        named = [part for part in parts if re.fullmatch(volume, part, re.I) or not re.search(r'[^\W\d]\W+\d{1,3}$', part)
                 or re.search(r'\b' + WHICH + r'\W*\d+$', part, re.I)]
        asked = ' - '.join(named if len(named) > 1 else parts)
    return dict(title=asked or title, author='' if folder else author, near=author + ' ' + path.parent.parent.name)


def judged(found, known, number=''):
    """How well an answer fits, from 0 to 1, and whether it can be used unseen."""
    have = set(words(known['title'] + ' ' + known['author']))
    near = have | set(words(known['near']))
    full = words(found['title'])
    # A subtitle is often missing on one side.
    short = words(re.split(r'[:(–]| - ', found['title'])[0]) or full
    best = max((len(have.intersection(part)) / len(set(part)) for part in (full, short) if part), default=0)
    wrote = 0
    for writer in filter(None, map(words, re.split(r'[,&]', found['author']))):
        # Many share a first name.
        wrote = max(wrote, len(near.intersection(writer)) / len(set(writer)) * (1 if writer[-1] in near else .5))
    # Some hand in the title once more where the author belongs.
    if words(found['author']) == full:
        wrote = -.1
    asked = set(words(known['title']))
    # The year it came may be in the name of the file.
    if len(asked) > 1 and found.get('year') not in full:
        asked.discard(found.get('year'))
    told = len(asked & (set(full) | set(words(found['author'])))) / len(asked) if asked else 0
    sure = best == 1 and told >= .8 and wrote >= .5
    if number and found.get('isbn') == number:
        sure = sure or best >= .5 or asked == {number}
        best = max(best, .9)
    # Volume 2 is not volume 1.
    if {w for w in asked if w.isdigit() and w != number} != {w for w in full if w.isdigit()}:
        sure = False
    # Snomannen may be Snømannen, but Snømannen is not Snömannen.
    exact = lambda text: set(re.findall(r'\w+', text.casefold()))
    mine, theirs = exact(known['title']), exact(found['title'])
    alike = .01 if theirs <= mine else 0
    if any(not a.isascii() and not b.isascii() and words(a) == words(b) for a in mine - theirs for b in theirs - mine):
        sure = False
    return round((best * 3 + told * 2 + wrote * 2) / 7 + alike, 3), sure


def ask(url):
    from http.client import HTTPException
    try:
        with download(url, 12, 'application/json') as response:
            return json.loads(bounded(response, 4 * MB))
    except HTTPException:
        raise ValueError('The connection was lost') from None


def shops(known, kind, country, number='', turn=lambda: None):
    """Books and audiobooks in Apple's shop, with pictures as large as they were handed in."""
    from urllib.parse import urlencode
    answers = []
    if number:
        turn()
        answers.append(ask(APPLE + 'lookup?' + urlencode(dict(isbn=number, country=country))))
    if not (answers and answers[0].get('results')):
        for media in ('audiobook', 'ebook') if kind == 1 else ('ebook',):
            turn()
            answers.append(ask(APPLE + 'search?' + urlencode(dict(term=(known['title'] + ' ' + known['author']).strip()[:180],
                                                                 media=media, country=country, limit=12))))
            if answers[-1].get('results'):
                break
    for answer in answers:
        for item in answer.get('results') or []:
            title, art = item.get('trackName') or item.get('collectionName'), str(item.get('artworkUrl100') or '')
            if not title or not web(art) or not re.search(r'/\d+x\d+bb\.\w+$', art):
                continue
            size = lambda edge: re.sub(r'/\d+x\d+bb\.\w+$', f'/{edge}x{edge}bb.jpg', art)
            yield dict(title=title[:300], author=str(item.get('artistName') or '')[:300], year=str(item.get('releaseDate') or '')[:4],
                       isbn=isbn(art), origin='Apple Books', thumb=size(400), pictures=[size(1800), size(1000)])


def shelves(known, number=''):
    """The same from Open Library, which also has books no shop sells."""
    from urllib.parse import urlencode
    query = dict(q='isbn:' + number) if number else dict(title=known['title'][:220]) | (dict(author=known['author'][:120]) if known['author'] else {})
    fields = dict(fields='title,author_name,cover_i,first_publish_year', limit=8)
    found = ask(LIBRARY + 'search.json?' + urlencode(query | fields)).get('docs')
    term, strict = (known['title'] + ' ' + known['author']).strip()[:220], False
    if not found:  # The words may be in another order, as in a file name.
        # A lone hyphen or an exclamation mark means "not" there.
        plain = bare(term)
        strict = plain != term
        found = ask(LIBRARY + 'search.json?' + urlencode(dict(q=plain) | fields)).get('docs')
    for item in found or []:
        cover = item.get('cover_i')
        if not item.get('title') or not isinstance(cover, int) or cover <= 0:
            continue
        yield dict(title=item['title'][:300], author=', '.join(item.get('author_name') or [])[:300], year=str(item.get('first_publish_year') or ''),
                   isbn=number, strict=strict, origin='Open Library', thumb=f'{COVERS}{cover}-M.jpg', pictures=[f'{COVERS}{cover}.jpg', f'{COVERS}{cover}-L.jpg'])


def bare(text):
    """Only the words, as signs between them are commands to a search engine."""
    return re.sub(r"\s+", ' ', re.sub(r"(?<!\w)[^\w\s]+|[^\w\s]+(?!\w)|[^\w\s'’.-]", ' ', text)).strip()


def national(known, number=''):
    """Norwegian books from the National Library of Norway. No pictures, as what is free is mostly blank bindings."""
    from urllib.parse import urlencode
    query = [('filter', 'mediatype:bøker'), ('filter', 'languages:(nob OR nno OR nor)'), ('expand', 'metadata'),
             ('searchType', 'FIELD_RESTRICTED_SEARCH'), ('size', 20)]
    items = []
    for term in filter(None, ('isbn:' + number if number else '', bare(known['title'] + ' ' + known['author']).lower()[:220])):
        items = ask(NATIONAL + '?' + urlencode([('q', term)] + query)).get('_embedded', {}).get('items') or []
        if items:
            break
    have, books = set(words(known['title'])), {}
    for item in items:
        told = item.get('metadata') or {}
        names = told.get('titleInfos') or []
        main = names[0] if names else {}
        title = str(main.get('title') or '').strip()
        # Two books in one volume are neither of them.
        if not title or ' ; ' in title:
            continue
        # Written 3 in one place and Tredje bok in another.
        part = next((found[0] for name in names if (found := re.search(r'\d+', str(name.get('partNumber') or '')))), '')
        named, below = str(main.get('partName') or ''), str(main.get('subTitle') or '')
        if not named and below and have.issuperset(words(below)):
            named = below
        # Surname first, and at times another name in brackets.
        writers = [' '.join(reversed(re.sub(r'\(.*?\)', '', str(person.get('name') or '')).strip().split(', ', 1)))
                   for person in told.get('people') or [] if not person.get('roles') or {'aut', 'cre'} & {role.get('name') for role in person['roles']}]
        year = re.search(r'\d{4}', str((told.get('originInfo') or {}).get('issued') or ''))
        for full in {' '.join(filter(None, (title, part))) + (': ' + named if named else ''), named or title if not part or named else ''} - {''}:
            book = dict(title=full[:300], author=', '.join(writers)[:300], year=year[0] if year else '', isbn=number if term.startswith('isbn:') else '',
                        strict=True, origin='Nasjonalbiblioteket', thumb='', pictures=[])
            same = books.setdefault((*words(full), '/', *words(book['author'])), book)
            same['year'] = min(filter(None, (same['year'], book['year'])), default='')
    yield from books.values()


def norwegian(row, country, number, language):
    """Whether the book, its name or this machine points to Norway."""
    return ('no' in (nearby(country), country.lower()) or number.startswith('97882') or language[:2] in ('no', 'nb', 'nn')
            or bool(re.search(r'\b(?:lydbok|lydbøker|bøker|kapittel|uforkortet|norsk)\b', ' '.join(Path(row['key']).parts[-3:]).replace('_', ' '), re.I)))


def covered(found, known):
    """Whether nothing is left over on either side, and more than a surname fits. Large catalogs have many of the same name."""
    near = set(words(known['title'] + ' ' + known['author'] + ' ' + known['near']))
    told = set(words(found['title'] + ' ' + found['author'] + ' ' + found['year']))
    # An edition of the film names others first.
    writer = words(re.split('[,&]', found['author'])[0])
    return (told.issuperset(words(known['title'])) and near.issuperset(words(found['title']))
            and bool(writer) and len(near.intersection(writer)) >= min(2, len(set(writer))))


def nearby(country):
    """Which shop to ask: where the clock says we are, as many use English settings elsewhere."""
    try:
        zone = os.path.realpath('/etc/localtime').split('/zoneinfo/')[1]
        for line in Path('/usr/share/zoneinfo/zone.tab').read_text().splitlines():
            part = line.split('\t')
            if len(part) > 2 and part[2] == zone:
                return part[0].lower()
    except (OSError, IndexError, ValueError):
        pass
    return country.lower() if re.fullmatch('[A-Za-z]{2}', country) else 'us'


def spoken(row):
    """Whether a sound file is surely read aloud. A record may share its name with a book by the same person."""
    path = Path(row['key'])
    if path.suffix.lower() == '.m4b' or re.search(r'\b(?:lydbok|lydbog|ljudbok|audio ?book|unabridged|uforkortet|(?:chapter|kapittel|kapitel)\W*\d+)\b',
                                                  (path.parent.name + ' ' + path.stem).replace('_', ' '), re.I):
        return True
    try:
        files = sorted(file for file in path.parent.iterdir() if file.suffix.lower()[1:] in AUDIO) if row.get('shared') else [path]
        length, begun = 0, time.monotonic()
        for file in files:
            told = json.loads(subprocess.check_output(['ffprobe', '-v', 'error', '-protocol_whitelist', 'file', '-show_entries',
                'format=duration:format_tags=genre', '-of', 'json', str(file)], timeout=12, stderr=subprocess.DEVNULL)).get('format', {})
            genre = ' '.join(str(value) for value in told.get('tags', {}).values())
            length += float(told.get('duration', 0))
            # Longer than any ordinary record.
            if length > 9000 or re.search('audio ?book|spoken|speech|lydbo|ljudbok|h(?:ö|oe)rbuch', genre, re.I):
                return True
            if time.monotonic() - begun > 30:
                return False
        # Records have numbers too, but songs are shorter than chapters, and a disc holds 80 minutes.
        return len(files) > 4 and length > 4800 and length / len(files) > 720 and all(re.search(r'\d', file.stem) for file in files)
    except (OSError, ValueError, subprocess.SubprocessError):
        return False


def lookup(row, country='', typed='', turn=lambda: None, thorough=True, names=True):
    """Books this may be, the best first. Whoever only needs a cover has no use for names."""
    certain = row.get('kind') != 1 or spoken(row)
    if not certain and not thorough:
        return []  # Nothing could be used unseen, so nobody is asked.
    known = clue(row)
    number, language = ('', '') if typed or row.get('shared') else printed(Path(row['key']))
    if typed:
        known = dict(title=typed, author='', near='')
    norway = names and not row.get('shared') and norwegian(row, country, number, language)
    country = nearby(country)
    answers, trouble = [], None
    asks = [lambda: shops(known, row.get('kind'), country, number, turn)]
    # Few countries have audiobooks there, and most have books in English too.
    if country != 'us' and row.get('kind') == 1:
        asks.append(lambda: shops(known, 1, 'us', '', turn))
    asks.append(lambda: shelves(known, number))
    if norway:
        asks.append(lambda: national(known, number))
    for each in asks:
        if norway and each is asks[-1] and any(found['sure'] for found in answers):
            break
        try:
            for found in each():
                found['score'], found['sure'] = judged(found, known, number)
                # An ISBN needs no more.
                exact = not found.pop('strict', False) or number and found['isbn'] == number or covered(found, known)
                found['sure'] = bool(found['sure'] and certain and exact)
                if not found['pictures'] or found['pictures'] not in [other['pictures'] for other in answers]:
                    answers.append(found)
        except (OSError, ValueError, *DAMAGED) as error:
            # The others are enough when the last one is closed.
            trouble = trouble or (None if norway and each is asks[-1] else error)
        if not thorough and any(found['sure'] for found in answers):
            break
    if not answers and trouble:
        raise trouble
    return sorted((found for found in answers if found['score'] >= .3), key=lambda found: -found['score'])[:16]


def portrait(found, cache):
    """The largest picture there is of a book, kept in the cache."""
    from http.client import HTTPException
    trouble = ValueError('No cover found')
    for link in found['pictures'][:4]:
        target = cache / ('cover-' + digest(link) + '.jpg')
        if target.exists():
            return target.as_uri()
        try:
            with download(link, 25, 'image/*') as response:
                data = bounded(response, 16 * MB)
                if response.length:
                    continue  # Cut off on the way.
        except (OSError, ValueError, HTTPException, *DAMAGED) as error:
            trouble = error
            continue
        # Open Library answers with a dot when it has nothing.
        if data.startswith(PICTURES) and min(measure(data)) >= 120:
            store(target, shrink(data, 1400))
            return target.as_uri()
    raise ValueError('The connection was lost') if isinstance(trouble, HTTPException) else trouble


def dull(address):
    """Whether a cover is missing, or too small to be sharp on a good screen."""
    try:
        path = Path(unquote(urlsplit(address).path)) if address else None
        if not path or urlsplit(address).scheme != 'file':
            return True
        with path.open('rb') as file:
            width, height = measure(file.read(2 * MB))
        return 0 < height < 700 and width < 700
    except (OSError, ValueError):
        return True


def lookups(job, cache):
    """All at once, using only what is certain. Tells of each as it comes."""
    asked = []

    def turn():
        # Apple takes about 20 questions a minute.
        while len(asked) >= 18 and time.monotonic() - asked[-18] < 62:
            time.sleep(1)
        asked.append(time.monotonic())
    met, stopped = {}, 0
    for count, row in enumerate(job['rows']):
        emit(found=count + 1, total=len(job['rows']))
        path = Path(row['key'])
        nameless = not row.get('edited') and not row.get('shared') and row['title'] == path.stem
        blank = not row.get('picked') and dull(row.get('cover'))
        if not nameless and not blank:
            continue
        # The files of one audiobook are one question.
        group = str(path.parent) if row.get('shared') else row['key']
        try:
            if group not in met:
                met[group] = None
                best = next((found for found in lookup(row, job.get('country', ''), '', turn, False, nameless) if found['sure']), None)
                if best:
                    met[group] = best | dict(cover=portrait(best, cache) if blank and best['pictures'] else '')
            stopped = 0
        except HTTPError as error:
            stopped += 1
            if stopped == 3:
                raise
            if error.code in (403, 429):
                time.sleep(20)
            continue
        except (OSError, ValueError, *DAMAGED) as error:
            stopped += 1
            if stopped == 3:  # No connection, most likely.
                raise
            continue
        best = met[group]
        change = dict(key=row['key'])
        if best and nameless:
            change |= dict(title=best['title'], author=best['author'] or row['author'], edited=True)
        if best and blank and best['cover']:
            change |= dict(cover=best['cover'], picked=True)
        emit(looked=row['key'], details=[change] if len(change) > 1 else [])


def show_address(url):
    """The feed behind a page at Apple Podcasts. Any other address is itself."""
    parts = urlsplit(url)
    number = re.search(r'/id(\d{1,20})(?:/|$)', parts.path)
    if parts.hostname not in ('podcasts.apple.com', 'itunes.apple.com') or not number:
        return url
    # Some shows are only in the shop of their own country.
    shop = re.match('/([a-z]{2})/', parts.path)
    answer = ask(APPLE + 'lookup?id=' + number[1] + '&entity=podcast' + ('&country=' + shop[1] if shop else ''))
    if not answer.get('results'):
        raise ValueError('Nothing at this address')
    found = next((item['feedUrl'] for item in answer['results'] if web(item.get('feedUrl') or '')), '')
    if not found:
        raise ValueError('This show has no open feed')
    return found


def discover(term):
    from urllib.parse import urlencode
    url = APPLE + 'search?' + urlencode(dict(term=term[:180],media='podcast',limit=35))
    with urlopen(url,timeout=12) as response:
        items = json.loads(bounded(response, 3*MB))['results']
    return [dict(title=item['collectionName'][:200],link=item['feedUrl'])
            for item in items[:35] if web(item.get('feedUrl','')) and item.get('collectionName')]


def fetch(url, target):
    target.parent.mkdir(parents=True, exist_ok=True)
    with download(url, 20) as response, tempfile.NamedTemporaryFile(dir=target.parent,delete=False) as tmp:
        try:
            while part := response.read(256*1024):
                if tmp.tell()+len(part)>2*1024*MB:
                    raise ValueError('File too large')
                tmp.write(part)
            if response.length:
                raise ValueError('The connection was lost')
            tmp.flush()
            os.replace(tmp.name,target)
        finally:
            Path(tmp.name).unlink(missing_ok=True)


def catalog(url):
    from urllib.parse import urljoin
    with download(url, 15) as response:
        root = xml(bounded(response, 5*MB))
        base = response.url
    links = []
    for entry in root.findall('{*}entry')[:500] + [root]:
        title = ' '.join((entry.findtext('{*}title') or '').split()) or 'Book'
        writer = ' '.join((entry.findtext('{*}author/{*}name') or '').split())
        nodes = entry.findall('{*}link')
        types = [node.get('type', '').split(';')[0] for node in nodes if 'acquisition' in node.get('rel', '')]
        for node in nodes:
            try:
                href = urljoin(base,node.get('href','').strip())
            except ValueError:
                continue
            rel = node.get('rel','')
            mime = node.get('type','').split(';')[0]
            ext = {'application/epub+zip':'epub','application/pdf':'pdf','application/x-mobipocket-ebook':'mobi'}.get(mime)
            if not web(href) or urlsplit(href).netloc!=urlsplit(base).netloc:
                continue
            if ext and 'acquisition' in rel:
                # Some have several of a kind, and only their own words tell them apart.
                own = ' '.join(node.get('title', '').split())[:80] if types.count(mime) > 1 else ''
                links.append(dict(title=title[:240] + ' · ' + (own if ext in own.lower() else (ext.upper() + ' ' + own).strip()), name=title[:240], author=writer[:300], link=href, ext=ext))
            elif mime=='application/atom+xml' and rel in ('','subsection','next','http://opds-spec.org/sort/new'):
                links.append(dict(title='→ '+('Next' if rel=='next' else title[:240]),link=href))
    if not links:
        raise ValueError('No compatible OPDS entries')
    return links[:500]


def remote(entry, root, cache):
    """Use curl's protocol handlers. Credentials are passed only over stdin."""
    url = entry['url']
    parts = urlsplit(url)
    if parts.scheme not in ('ftp','ftps','sftp','smb','https','http') or not parts.hostname or parts.username:
        raise ValueError('Enter a server URL without credentials')
    name = Path(unquote(parts.path)).name
    if Path(name).suffix.lower()[1:] not in BOOKS+AUDIO or '\\' in name or any(ord(c)<32 for c in name):
        raise ValueError('Enter a direct book or audio file URL')
    folder = root / 'Sources' / digest(url)[:16]
    folder.mkdir(parents=True,exist_ok=True)
    # An unfollowed redirect would be saved as if it were the book.
    args = ['curl','-q','--fail','--location','--max-redirs','5','--proto-redir','=https' if parts.scheme=='https' else '=http,https','--silent','--show-error','--globoff','--speed-limit','1','--speed-time','60','--connect-timeout','15','--max-filesize',str(4*1024*MB)]
    config = b''
    if entry.get('user'):
        if parts.scheme in ('http','ftp'):
            raise ValueError('Use HTTPS or FTPS for authentication')
        credential = entry['user']+':'+entry.get('secret','')
        if any(ord(c)<32 for c in credential):
            raise ValueError('Invalid credentials')
        config = ('user = '+json.dumps(credential,ensure_ascii=False)+'\n').encode()
        args.extend(['--config','-'])
    with tempfile.NamedTemporaryFile(dir=folder,delete=False) as tmp:
        try:
            proc = subprocess.run(args+['--url',url],input=config,stdout=tmp,stderr=subprocess.PIPE,timeout=3580)
            if proc.returncode:
                told = proc.stderr.decode(errors='replace')
                status = re.search(r'returned error: (\d{3})', told)
                known = {6: 'Name or service not known', 7: 'Connection refused', 18: 'The connection was lost', 28: 'timed out',
                         56: 'The connection was lost', 63: 'File too large', 67: 'HTTP Error 401: Unauthorized', 78: 'HTTP Error 404: Not Found'}
                raise ValueError(f'HTTP Error {status[1]}: refused' if status else known.get(proc.returncode, told[:200]))
            os.replace(tmp.name, folder/name)
        finally:
            Path(tmp.name).unlink(missing_ok=True)
    return received(folder/name,cache)


def services():
    result = subprocess.run(['avahi-browse','-arpt'],stdout=subprocess.PIPE,timeout=10)
    found = []
    for line in result.stdout.decode(errors='replace').splitlines():
        fields = line.split(';')
        if len(fields)<9 or fields[0]!='=' or fields[2]!='IPv4':
            continue
        scheme = {'_smb._tcp':'smb','_sftp-ssh._tcp':'sftp','_ftp._tcp':'ftp','_webdav._tcp':'http','_webdavs._tcp':'https','_calibre._tcp':'http'}.get(fields[4])
        if scheme:
            url = f'{scheme}://{fields[7]}:{fields[8]}/'
            name = re.sub(r'\\(\d{3}|.)', lambda m: chr(int(m[1])) if len(m[1]) == 3 else m[1], fields[3])
            found.append(dict(title=name+' · '+url, link=url))
    return found[:100]


def android_index(z):
    import sqlite3
    with z.open('db/shelf.db') as stream:
        data = bounded(stream, 128*MB)
    if data[18:20] == b'\2\2':
        # Android leaves the write-ahead mark, which an in-memory database can't open.
        data = data[:18] + b'\1\1' + data[20:]
    db = sqlite3.connect(':memory:')
    try:
        db.deserialize(data)
        db.execute('pragma trusted_schema=off')
        db.execute('pragma query_only=on')
        db.setlimit(sqlite3.SQLITE_LIMIT_LENGTH,4*MB)
        deadline = time.monotonic()+8
        db.set_progress_handler(lambda: time.monotonic()>deadline,10000)
        index = {}
        by_id = {}
        for row in db.execute('''select b.id,b.title,b.author,b.file_path,b.file_uri,
                                p.position_ms,p.page_index,p.page_offset
                                from books b left join reading_progress p on b.id=p.book_id limit 20000'''):
            ident,title,author,path,uri,ms,page,offset = row
            for token in (path,uri):
                if token and token.removeprefix('file://').startswith(('@FILES@/','@EXT@/','@RESTORE@/')):
                    name='media/'+token.removeprefix('file://')
                    index[name]=dict(title=title,author=author,state=dict(audio=ms or 0,page=page or 0,offset=offset or 0,marks=[]))
                    by_id[ident]=index[name]['state']
                    break
        for ident,title,snippet,page,offset in db.execute('select book_id,title,snippet,page_index,page_offset from bookmarks limit 50000'):
            if ident in by_id and page is not None:
                by_id[ident]['marks'].append(dict(page=page,offset=offset or 0,label=title or snippet or '★',start=0,end=0))
        return index
    finally:
        db.close()


def picture(uri):
    """What a cover on this machine holds. None if there is nothing to keep."""
    parts = urlsplit(uri if isinstance(uri, str) else '')
    path = Path(unquote(parts.path))
    try:
        if parts.scheme == 'file' and path.is_file() and path.stat().st_size < 12 * MB:
            data = path.read_bytes()
            return data if data.startswith(PICTURES) else None
    except (OSError, ValueError):
        pass


def pack(z, path, name):
    """A file into a backup. False, and no trace of it, when it can't be read to its end."""
    try:
        if not path.is_file() or path.is_symlink():
            return False
        source = path.open('rb')
        info = zipfile.ZipInfo.from_file(path, name, strict_timestamps=False)
    except (OSError, ValueError):
        return False
    whole = True
    with source, z.open(info, 'w', force_zip64=True) as target:
        while True:
            try:
                part = source.read(MB)
            except OSError:
                whole = False
                break
            if not part:
                break
            target.write(part)
    if not whole:
        z.filelist.remove(info)
        del z.NameToInfo[info.filename]
    return whole


def backup(src):
    """Saves what there is, and gives the names of the files that were not to be had."""
    job = json.loads(src)
    target = Path(job['path'])
    left = []
    with tempfile.NamedTemporaryFile(dir=target.parent,delete=False) as tmp:
        try:
            with zipfile.ZipFile(tmp,'w',allowZip64=True) as z:
                index = {}
                episodes = []
                covers = {}
                for i,row in enumerate(job['rows']):
                    art = row.pop('cover', '')
                    path = Path(row['key'])
                    name = f'media/{i}/{path.name}'
                    if row['kind']!=2 and not pack(z,path,name):
                        left.append(path.name)
                        continue
                    # A show has one picture and a thousand episodes.
                    if art not in covers:
                        data = picture(art)
                        covers[art] = f'covers/{len(covers)}' if data else ''
                        if data:
                            z.writestr(covers[art],data)
                    row['art'] = covers[art]
                    if row['kind']==2:
                        episodes.append(row)
                        continue
                    index[name]=dict(title=row['title'],author=row['author'],state=row['state'],art=row['art'])|{k:True for k in ('edited','picked') if row.get(k) is True}
                if left and not index and not episodes:
                    raise ValueError('Unavailable file: '+left[0])
                z.writestr('manifest.json',json.dumps(dict(format='bookiro.linux',formatVersion=1,index=index,episodes=episodes)))
            tmp.flush()
            try:
                os.link(tmp.name,target)
            except FileExistsError:
                raise
            except OSError:
                # USB sticks and many network folders have no hard links.
                target.open('xb').close()
                os.replace(tmp.name,target)
        finally:
            Path(tmp.name).unlink(missing_ok=True)
    return left


def restore(path,root,cache=None):
    import shutil
    root.mkdir(parents=True,exist_ok=True)
    with unzip(path, 16 * MB) as z, tempfile.TemporaryDirectory(dir=root) as temp:
        with z.open('manifest.json') as stream:
            manifest=json.loads(bounded(stream,64*MB))
        if manifest.get('formatVersion')!=1 or manifest.get('format') not in ('bookiro.backup','bookiro.linux'):
            raise ValueError('Unsupported backup')
        android=manifest['format']=='bookiro.backup'
        index=android_index(z) if android else manifest['index']
        files=[f for f in z.infolist() if f.filename.startswith('media/') and Path(f.filename).suffix.lower()[1:] in BOOKS+AUDIO]
        if len(files)>20000 or sum(f.file_size for f in files)>shutil.disk_usage(root).free-256*MB:
            raise ValueError('Backup exceeds storage limits')
        dest=Path(temp)/'items'
        dest.mkdir()
        final=root/('Restore-'+os.urandom(6).hex())
        result=[]
        held={}
        def dress(item,meta):
            art=meta.get('art')
            if cache and isinstance(art,str) and art.startswith('covers/') and art not in held:
                try:
                    with z.open(art) as stream:
                        data=bounded(stream,12*MB)
                    target=cache/('cover-'+hashlib.sha256(data).hexdigest()+'.jpg')
                    if data.startswith(PICTURES):
                        store(target,data)
                        held[art]=target.as_uri()
                except (KeyError,ValueError,*DAMAGED):
                    pass
            if held.get(art if isinstance(art,str) else '') and (meta.get('picked') is True or not item.get('cover')):
                item['cover']=held[art]
                if meta.get('picked') is True:
                    item['picked']=True
        for i,f in enumerate(files):
            name=Path(f.filename).name
            folder=dest/str(i)
            folder.mkdir()
            with z.open(f) as stream,(folder/name).open('xb') as out:
                shutil.copyfileobj(stream,out,MB)
            item=scan(folder/name,cache)[0]
            item['key']=str(final/str(i)/name)
            meta=index.get(f.filename,{})
            item.update(title=meta.get('title') or item['title'],author=meta.get('author') or '',state=meta.get('state',{}))
            if meta.get('edited') is True:
                item['edited']=True
            dress(item,meta)
            result.append(item)
        if not android:
            for entry in manifest['episodes']:
                if not web(entry['source']) or not web(entry['feed']) or not re.fullmatch('[a-f0-9]{64}',entry['key']):
                    raise ValueError('Invalid episode')
                result.append({k:entry[k] for k in ('key','source','feed','title','author','state','sync') if k in entry}|dict(kind=2,ext='RSS'))
                if not named(entry.get('sync')):
                    result[-1].pop('sync',None)
                for name in ('date','length'):
                    if isinstance(entry.get(name),int) and 0<entry[name]<10**14:
                        result[-1][name]=entry[name]
                dress(result[-1],entry)
        if not result:
            raise ValueError('No supported media in backup')
        for item in result:
            state=item.pop('state')
            marks=[]
            for m in state.get('marks',[])[:10000]:
                extra=anchored(m)
                marks.append(extra|dict(page=max(-1 if extra else 0,int(m['page'])),offset=max(0,min(1,float(m['offset']))),start=max(0,int(m['start'])),end=max(0,int(m['end'])),label=str(m['label'])[:240]))
            item['restored']=dict(page=max(0,int(state.get('page',0))),audio=max(0,int(state.get('audio',0))),offset=max(0,min(1,float(state.get('offset',0)))),marks=json.dumps(marks))
            cues=sorted({max(0,int(ms)) for ms in state.get('cues',[])[:10000]})
            if cues:
                item['restored']['cue']=json.dumps(cues)
            if re.fullmatch(r'✓|\d{1,3}%|[\d:]{1,12}',str(state.get('progress',''))):
                item['restored']['progress']=str(state['progress'])
            try:
                item['restored']['pos']=json.dumps(checked_place(state['pos'],int(time.time()*1000)))
            except (KeyError,TypeError,ValueError,AttributeError,OverflowError):
                pass
        dest.rename(final)
        return result


def named(name):
    return isinstance(name, str) and re.fullmatch('(file|episode):[a-f0-9]{64}', name)


def anchored(mark):
    """What sync knows a mark by. A mark on page -1 waits for its book to be opened and has only this."""
    try:
        return dict(id=clean(mark['id'])[:200], updated=checked_time(mark['updated'], int(time.time() * 1000)),
                    locator=checked_locator(mark['locator']))
    except (KeyError, TypeError, ValueError, AttributeError, OverflowError):
        return {}


def file_id(path, known):
    """Name a file by its size and both ends, so renames and other folders don't matter."""
    stat = path.stat()
    stamp = f'{stat.st_size}:{stat.st_mtime_ns}'
    if known.get(str(path), ['', ''])[0] != stamp:
        with path.open('rb') as file:
            data = file.read(128 * 1024)
            if stat.st_size > 128 * 1024:
                data = data[:64 * 1024]
                file.seek(-64 * 1024, os.SEEK_END)
                data += file.read(64 * 1024)
        known[str(path)] = [stamp, 'file:' + hashlib.sha256(f'{stat.st_size}\n'.encode() + data).hexdigest()]
    return known[str(path)][1]


def clean(value):
    # Half an emoji is valid JSON but can't be written as UTF-8.
    return str(value).encode('utf8', 'replace').decode()


def whole(value):
    value = max(0, int(value))
    if value > 2 ** 53:
        raise ValueError('Invalid number')
    return value


def fraction(value):
    value = float(value)
    if not 0 <= value <= 1:
        raise ValueError('Invalid fraction')
    return value


def checked_time(value, now):
    # A clock far ahead would otherwise win every later comparison.
    if isinstance(value, bool) or not isinstance(value, int) or not 0 < value < now + 24 * 3600 * 1000:
        raise ValueError('Invalid time')
    return value


def checked_locator(value):
    result = {}
    for name in ('href', 'type', 'title'):
        if value.get(name):
            result[name] = clean(value[name])[:2048]
    places = value.get('locations') or {}
    result['locations'] = {k: fraction(places[k]) for k in ('progression', 'totalProgression') if places.get(k) is not None}
    if places.get('position') is not None:
        result['locations']['position'] = max(1, whole(places['position']))
    words = value.get('text') or {}
    result['text'] = {k: clean(words[k])[:4000] for k in ('before', 'highlight', 'after') if words.get(k)}
    if not result['locations'] and not result.get('href'):
        raise ValueError('Empty locator')
    return result


def checked_place(value, now):
    result = dict(updated=checked_time(value['updated'], now))
    if value.get('locator'):
        result['locator'] = checked_locator(value['locator'])
    else:
        result.update(ms=whole(value['ms']), finished=value.get('finished') is True)
        if value.get('duration'):
            result['duration'] = whole(value['duration'])
    return result


def checked_mark(value, now):
    if value.get('deleted') is True:
        return dict(updated=checked_time(value['updated'], now), deleted=True)
    kind = value['kind']
    if kind not in ('bookmark', 'highlight'):
        raise ValueError('Invalid mark')
    result = checked_place(value, now)
    result.pop('finished', None)
    return result | dict(kind=kind, label=clean(value.get('label') or '')[:240])


def checked_state(value, now):
    """Keep what is valid. One bad entry never discards the rest of the file."""
    state = dict(marks={})
    try:
        state['position'] = checked_place(value['position'], now)
    except (KeyError, TypeError, ValueError, AttributeError, OverflowError):
        pass
    marks = value.get('marks') if isinstance(value, dict) else None
    for name, mark in list(marks.items())[:10000] if isinstance(marks, dict) else []:
        try:
            state['marks'][clean(name)[:200]] = checked_mark(mark, now)
        except (KeyError, TypeError, ValueError, AttributeError, OverflowError):
            pass
    return state


def latest(a, b):
    """The last change wins. Equal times pick the same side on every device."""
    def rank(value):
        places = value.get('locator', {}).get('locations', {})
        return (value['updated'], value.get('deleted', False), value.get('finished', False),
                value.get('ms', 0), places.get('totalProgression', 0), json.dumps(value, sort_keys=True))
    return a if rank(a) >= rank(b) else b


def merge(into, state):
    if 'position' in state:
        into['position'] = latest(into['position'], state['position']) if 'position' in into else state['position']
    for name, mark in state['marks'].items():
        into['marks'][name] = latest(into['marks'][name], mark) if name in into['marks'] else mark


def replace(target, data):
    with tempfile.NamedTemporaryFile('w', encoding='utf8', dir=target.parent, prefix='.bookiro-', delete=False) as tmp:
        try:
            json.dump(data, tmp, ensure_ascii=False, sort_keys=True)
            tmp.flush()
            os.fsync(tmp.fileno())
            tmp.close()
            os.replace(tmp.name, target)
        finally:
            Path(tmp.name).unlink(missing_ok=True)


def sync(job, cache):
    """Merge every device's file in the folder with this library. Write only our own. See SYNC.md."""
    folder = Path(job['folder'])
    if not folder.is_dir():
        raise ValueError('Sync folder is unavailable')
    if not re.fullmatch('[a-z0-9]{8,40}', job['device']):
        raise ValueError('Invalid device')
    now = int(time.time() * 1000)
    own = folder / f'bookiro-sync-{job["device"]}.json'
    merged = {}
    previous = None
    files = sorted(folder.glob('bookiro-sync-*.json'), key=lambda file: (file != own, file.name))
    skipped = max(0, len(files) - 200)
    for file in files[:200]:
        try:
            if file.is_symlink():
                raise ValueError('Not a regular file')
            with file.open('rb') as stream:
                data = json.loads(bounded(stream, 32 * MB))
            if data['format'] != 'bookiro.sync' or data['version'] != 1:
                raise ValueError('Unsupported sync file')
            items = data['items'].items()
        except (OSError, ValueError, KeyError, TypeError, AttributeError, RecursionError):
            skipped += 1
            continue
        if file == own:
            previous = data
        for name, value in items:
            if named(name):
                merge(merged.setdefault(name, dict(marks={})), checked_state(value, now))
    names = cache / 'identities.json'
    try:
        known = {k: v for k, v in json.loads(names.read_text()).items() if len(v) == 2 and named(v[1])}
    except (OSError, ValueError, TypeError, AttributeError, KeyError, RecursionError):
        known = {}
    before = json.dumps(known)
    local = []
    for row in job['rows']:
        try:
            name = row.get('sync') if row['kind'] == 2 else file_id(Path(row['key']), known)
        except OSError:
            continue
        if named(name):
            state = checked_state(row, now)
            local.append((row['key'], name, state))
            merge(merged.setdefault(name, dict(marks={})), state)
    if json.dumps(known) != before:
        replace(names, known)
    changes = []
    for key, name, state in local:
        result = merged[name]
        change = {part: result[part] for part in ('position', 'marks') if part in result and result[part] != state.get(part)}
        if change:
            changes.append(dict(key=key, **change))
    data = dict(format='bookiro.sync', version=1, device=job['device'],
                items={k: v for k, v in merged.items() if v['marks'] or 'position' in v})
    if data != previous:
        replace(own, data)
    return dict(synced=changes, skipped=skipped)


def main(job):
    op, src = job['op'], job['src']
    path = Path(src)
    cache = Path(job['cache'])
    cache.mkdir(parents=True, exist_ok=True)
    if op == 'scan':
        # A path begins with a slash, so this is a list of them.
        wanted = [Path(name) for name in json.loads(src)] if src.startswith('[') else [path]
        result, trouble, more = [], None, []
        for path in wanted:
            before = len(result)
            try:
                if path.is_symlink() and path.is_file():
                    path = path.resolve()
                result += scan(path, cache, lambda count: emit(found=before + count), FILES - before, lambda: more.append(path))
                if more:
                    break
                if len(result) == before:
                    path.stat()  # Gone is one thing, and nothing to read another.
                    raise ValueError('No supported files')
            except (OSError, ValueError, RuntimeError) as error:
                trouble = trouble or error  # The others are still wanted.
        if result:
            emit(rows=result)
        if more:
            raise ValueError(f'Only the first {FILES} files were added')
        if trouble:
            raise trouble
    elif op == 'sync':
        # Background work, so a missing folder is a status and not an alert.
        try:
            emit(**sync(json.loads(src), cache))
        except (OSError, ValueError) as error:
            emit(synced=[], problem=explain(error))
    elif op == 'backup':
        emit(saved=True, left=backup(src))
    elif op == 'restore':
        try:
            rows = restore(path,Path(job['downloads']),cache)
        except ValueError as error:
            if 'invalid literal' in str(error) or 'could not convert' in str(error):
                raise ValueError('The backup is damaged') from None
            raise
        emit(rows=rows)
    elif op == 'remote':
        emit(rows=remote(json.loads(src),Path(job['downloads']),cache))
    elif op == 'services':
        emit(choices=services())
    elif op == 'discover':
        emit(choices=discover(src))
    elif op == 'catalog':
        emit(choices=catalog(src))
    elif op == 'acquire':
        entry = json.loads(src)
        if entry['ext'] not in BOOKS:
            raise ValueError('Invalid format')
        # A file name holds 255 bytes, and one letter can take four.
        name = re.sub(r'[^\w -]','_',entry.get('name') or entry['title'])[:90].encode()[:200].decode(errors='ignore')
        target = Path(job['downloads']) / 'Calibre' / digest(entry['link'])[:16] / (name+'.'+entry['ext'])
        fetch(entry['link'],target)
        emit(rows=received(target, cache, entry.get('name', ''), entry.get('author', '')))
    elif op == 'offline':
        entry = json.loads(src)
        target = Path(job['downloads']) / 'Podcasts' / (digest(entry['key'])+'.audio')
        fetch(entry['source'],target)
        emit(offline=target.as_uri(),key=entry['key'])
    elif op == 'lookup':
        entry = json.loads(src)
        emit(answers=lookup(entry['row'], entry.get('country', ''), entry.get('typed', '').strip()[:200]), asked=clue(entry['row']))
    elif op == 'lookups':
        lookups(json.loads(src), cache)
        emit(finished=True)
    elif op == 'cover':
        emit(cover=portrait(json.loads(src), cache))
    elif op == 'read':
        emit(**pages(path, job['page'], cache))
    elif op == 'feed' and web(src):
        src = show_address(src)
        with download(src, 15, FEEDS) as response:
            raw = bounded(response, 64 * MB)
        rows = follow(raw, src)
        art = emblem(raw, cache)
        emit(rows=[row | dict(cover=art) for row in rows] if art else rows)
    elif op == 'torrent':
        emit(rows=torrent(src, Path(job['downloads']) / hashlib.sha256(src.encode()).hexdigest()[:16], cache=cache))
    elif op == 'chapters':
        try:
            result = subprocess.check_output(['ffprobe', '-v', 'error', '-protocol_whitelist', 'file',
                                              '-show_chapters', '-of', 'json', src], timeout=12, stderr=subprocess.DEVNULL)
        except (OSError, subprocess.SubprocessError):
            result = b'{}'  # Chapters are a bonus. The player reports a file it can't play.
        art = ''
        target = cache / (digest(src+str(path.stat().st_mtime_ns))+'-1200.jpg')
        if not target.exists():
            try:
                picture = subprocess.run(['ffmpeg','-nostdin','-v','error','-protocol_whitelist','file',
                    '-i',src,'-map','0:v:0','-frames:v','1','-vf',"scale='min(1200,iw)':-2",'-f','image2pipe',
                    '-vcodec','mjpeg','-'],capture_output=True,timeout=6)
                if picture.returncode==0 and picture.stdout.startswith(b'\xff\xd8'):
                    store(target, picture.stdout)
            except (OSError,subprocess.TimeoutExpired):
                pass
        if target.exists():
            art = target.as_uri()
        emit(art=art,chapters=[dict(ms=int(float(c['start_time'])*1000), name=c.get('tags', {}).get('title', str(i+1)))
                       for i, c in enumerate(json.loads(result).get('chapters', []))])
    else:
        raise ValueError('Invalid source')


def explain(error):
    """One sentence for the reader instead of Python's own words."""
    packages = dict(bsdtar='libarchive', curl='curl', ffprobe='FFmpeg', libtorrent='libtorrent-rasterbar')
    packages |= {'ebook-convert': 'Calibre', 'avahi-browse': 'Avahi'}
    if isinstance(error, (FileNotFoundError, ImportError)):
        missing = str(getattr(error, 'filename', None) or getattr(error, 'name', None) or '')
        if missing in packages:
            return f'Install {packages[missing]} to use this'
    if isinstance(error, subprocess.SubprocessError):
        tool = str(error.cmd[0])
        if isinstance(error, subprocess.TimeoutExpired):
            return f'{tool} took too long'
        return f'{tool} could not read this file. It may be damaged or protected'
    if isinstance(error, (*DAMAGED, json.JSONDecodeError, UnicodeError)):
        return 'The file or response is damaged or not supported'
    if isinstance(error, URLError) and not isinstance(error, HTTPError):
        error = error.reason
    if isinstance(error, OSError) and error.strerror and not isinstance(error, HTTPError):
        return error.strerror + (f': {Path(os.fsdecode(error.filename)).name}' if isinstance(error.filename, (str, bytes)) else '')
    return clean(error)[:300] or type(error).__name__


class Expired(BaseException):
    """Not an Exception, so no handler for a bad file can swallow it."""


def expire(*_):
    raise Expired


if __name__ == '__main__':
    try:
        job = json.load(sys.stdin)
        if job['op'] not in ENDLESS:
            signal.signal(signal.SIGALRM, expire)
            signal.alarm(LONG_LIMIT if job['op'] in LONG_JOBS else LIMIT)
        main(job)
    except Expired:
        emit(error='This took too long and was stopped')
    except Exception as error:
        emit(error=explain(error))
