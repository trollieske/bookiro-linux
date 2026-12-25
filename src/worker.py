"""Short-lived, isolated media jobs. Only plain text and local image paths reach Qt."""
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
from html.entities import html5
from html.parser import HTMLParser
from pathlib import Path
from urllib.parse import quote, unquote, urlsplit
from urllib.error import HTTPError, URLError
from urllib.request import Request, urlopen
from xml.etree import ElementTree as ET

BOOKS = 'epub pdf txt md markdown html htm fb2 cbz cbr mobi azw azw3'.split()
AUDIO = 'mp3 m4b m4a aac opus flac ogg wav'.split()
MB = 1024 ** 2
# Seconds. Bookiro kills the process a little later, which would leave partial files.
LIMIT = 140
LONG_LIMIT = 3590
LONG_JOBS = 'scan backup restore offline acquire'.split()
DAMAGED = (KeyError, IndexError, TypeError, AttributeError, OverflowError, RecursionError, EOFError,
           ET.ParseError, zipfile.BadZipFile, zlib.error)


def emit(**data):
    print(clean(json.dumps(data, ensure_ascii=False)), flush=True)


def bounded(stream, size=16 * MB):
    data = stream.read(size + 1)
    if len(data) > size:
        raise ValueError("File exceeds reader limit")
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
    return [int(x) if x.isdigit() else x.lower() for x in re.split(r'(\d+)', str(name))]


def valid_cover(path):
    try:
        if path.is_file() and not path.is_symlink() and path.stat().st_size < 12 * MB:
            with path.open("rb") as file:
                return file.read(3) == b"\xff\xd8\xff"
    except OSError:
        pass
    return False


def scan(path, cache=None):
    files = path.rglob('*') if path.is_dir() else [path]
    rows = []
    for file in files:
        ext = file.suffix[1:].lower()
        if ext not in BOOKS + AUDIO or file.is_symlink() or not file.is_file():
            continue
        try:
            str(file).encode()
        except UnicodeEncodeError:
            continue  # Qt can't open a name that isn't UTF-8.
        cover = file.parent / 'cover.jpg'
        rows.append(dict(key=str(file), title=file.stem, author=file.parent.name,
                         kind=1 if ext in AUDIO else 0, ext=ext.upper(),
                         cover=cover.as_uri() if valid_cover(cover) else ''))
        if len(rows) >= 20000:
            break
        if ext == 'epub' and cache:
            try:
                rows[-1].update(artwork(file,cache))
            except (*DAMAGED, ValueError, OSError, RuntimeError):
                pass
    return sorted(rows, key=lambda row: natural(row['key']))


class Text(HTMLParser):
    # FB2 has markup inside its titles.
    RCDATA_CONTENT_ELEMENTS = ()

    def __init__(self, illustration=None):
        self.illustration = illustration
        super().__init__()
        self.blocks = []
        self.skip = 0

    def handle_starttag(self, tag, attrs):
        if tag in ('script', 'style', 'head', 'binary'):
            self.skip += 1
        if not self.skip and self.illustration and tag.split(':')[-1] in ('img','image'):
            attrs = dict(attrs)
            href = attrs.get('src') or attrs.get('xlink:href') or attrs.get('href')
            if href:
                token = self.illustration(href)
                if token:
                    self.blocks.append(token)
        if tag in ('p', 'br', 'li', 'div', 'h1', 'h2', 'h3', 'title', 'section'):
            self.blocks.append('\n')

    def handle_endtag(self, tag):
        if tag in ('script', 'style', 'head', 'binary'):
            self.skip = max(0, self.skip - 1)
        if tag in ('p', 'li', 'h1', 'h2', 'h3'):
            self.blocks.append('\n')

    def handle_data(self, text):
        if not self.skip:
            # These characters stand for illustrations.
            self.blocks.append(re.sub('[\ue000-\ue1ff]', ' ', text) if self.illustration else text)


def decode(raw):
    if raw.startswith((b'\xff\xfe', b'\xfe\xff')):
        return raw.decode('utf-16', 'replace')
    if raw.startswith((b'<\0', b'\0<')):
        return raw.decode('utf-16-le' if raw[0] else 'utf-16-be', 'replace')
    try:
        return raw.decode('utf-8-sig')
    except UnicodeError:
        named = re.search(rb'(?:encoding|charset)\s*=\s*["\']?([\w.:-]+)', raw[:1024])
        name = named[1].decode('ascii', 'replace').lower() if named else ''
        if name not in ('', 'utf-8', 'utf8', 'ascii', 'us-ascii', 'iso-8859-1', 'latin1'):
            try:
                return raw.decode(name, 'replace')
            except (LookupError, ValueError):
                pass
        return raw.decode('cp1252', 'replace')


def plain(raw, illustration=None):
    parser = Text(illustration)
    parser.feed(decode(raw))
    parser.close()
    return re.sub(r'\n\s*\n+', '\n\n', ''.join(parser.blocks)).strip()


def tidy(part):
    """Collapse blanks as the rich text view does, so a character index means the same in both."""
    return re.sub(r' *\n *', '\n', re.sub(r'[ \t\r\f\v]+', ' ', part)).strip(' ')


def epub(path, cache, images):
    with zipfile.ZipFile(path) as archive:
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
                if data.startswith(b'\x89PNG\r\n\x1a\n'):
                    suffix='.png'
                elif data.startswith(b'\xff\xd8\xff'):
                    suffix='.jpg'
                elif data.startswith(b'RIFF') and data[8:12]==b'WEBP':
                    suffix='.webp'
                else:
                    return ''
                target=cache/(hashlib.sha256(data).hexdigest()+suffix)
                if not target.exists():
                    store(target, data)
                images.append(target.as_uri())
                resolved[name]=chr(0xe000+len(images)-1)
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
            if size > 32 * MB:
                raise ValueError('EPUB exceeds reader limit')
            yield chapter, plain(raw, illustration)


def contents(path):
    """The author's table of contents. EPUB 3 has a nav page, older books an NCX."""
    try:
        with zipfile.ZipFile(path) as archive:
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
                if title and link.path and not link.scheme and len(rows) < 2000:
                    target = posixpath.normpath(posixpath.join(posixpath.dirname(base), unquote(link.path)))
                    rows.append(dict(title=title[:200], level=min(level, 4), href=target))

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
    key = digest(f'v4:{path.resolve()}:{stat.st_size}:{stat.st_mtime_ns}:{stat.st_ctime_ns}')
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
        images = sorted((n for n in names if n.lower().endswith(('.png', '.jpg', '.jpeg', '.webp'))
                         and not n.startswith('__MACOSX/') and not posixpath.basename(n).startswith('.')), key=natural)
        if not images:
            raise ValueError('No pictures in this comic')
        return len(images), images[min(page, len(images) - 1)]

    if zipfile.is_zipfile(path):
        with zipfile.ZipFile(path) as archive:
            count, member = pick(archive.namelist())

        def read():
            with zipfile.ZipFile(path) as archive, archive.open(member) as stream:
                return bounded(stream, 32 * MB)
        return count, read
    env = os.environ | dict(LC_ALL='C.UTF-8')
    names = subprocess.check_output(['bsdtar', '-tf', path], timeout=15, env=env, stderr=subprocess.DEVNULL)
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
    if ext in ('.mobi', '.azw', '.azw3'):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / 'book.epub'
            subprocess.run(['ebook-convert', path, out], stdout=subprocess.DEVNULL, check=True, timeout=120)
            sections = [text for _, text in epub(out,cache,images)]
    elif ext == '.epub':
        chapters = list(epub(path,cache,images))
        names = [name for name, _ in chapters]
        sections = [text for _, text in chapters]
    else:
        with path.open('rb') as file:
            raw = bounded(file)
        sections = [plain(raw) if ext in ('.fb2', '.htm', '.html') else decode(raw)]
    chunks = []
    hrefs = []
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
    if not chunks:
        raise ValueError('No readable text')
    doc = dict(chunks=chunks, count=len(chunks),images=images)
    return doc | dict(hrefs=hrefs, toc=contents(path)) if names else doc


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
    response = urlopen(Request(parts._replace(fragment='', **safe).geturl(), headers={
        'User-Agent': 'Bookiro/0.1 (Linux; Podcast Reader)', 'Accept': accept}), timeout=timeout)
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
                break
        if len(rows) >= 1000:
            break
    if not rows:
        raise ValueError('No audio enclosures')
    return rows


def torrent(source, folder, settings=None, peer=None):
    import libtorrent as lt
    params = lt.parse_magnet_uri(source) if source.startswith('magnet:') else lt.load_torrent_file(source)
    folder.mkdir(parents=True, exist_ok=True)
    params.save_path = str(folder)
    session = lt.session(settings or {})
    handle = session.add_torrent(params)
    if peer:
        handle.connect_peer(peer)
    while True:
        status = handle.status()
        if status.errc.value():
            raise ValueError(status.errc.message())
        emit(progress=status.progress, rate=status.download_rate)
        if status.is_seeding:
            handle.pause()
            return scan(folder)
        time.sleep(1)


def digest(value):
    return hashlib.sha256(value.encode()).hexdigest()


def artwork(file, cache):
    """Read only EPUB metadata, never extract paths from the archive."""
    with zipfile.ZipFile(file) as z:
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


def discover(term):
    from urllib.parse import urlencode
    url = 'https://itunes.apple.com/search?' + urlencode(dict(term=term[:180],media='podcast',limit=35))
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
        title = entry.findtext('{*}title') or 'Book'
        for node in entry.findall('{*}link'):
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
                links.append(dict(title=title[:240]+' · '+ext.upper(),link=href,ext=ext))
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
    args = ['curl','-q','--fail','--location','--max-redirs','5','--proto-redir','=https' if parts.scheme=='https' else '=http,https','--silent','--show-error','--globoff','--max-time','135','--connect-timeout','15','--max-filesize',str(4*1024*MB)]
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
            proc = subprocess.run(args+['--url',url],input=config,stdout=tmp,stderr=subprocess.PIPE,timeout=140)
            if proc.returncode:
                raise ValueError(proc.stderr.decode(errors='replace')[:200])
            os.replace(tmp.name, folder/name)
        finally:
            Path(tmp.name).unlink(missing_ok=True)
    return scan(folder/name,cache)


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


def backup(src):
    job = json.loads(src)
    target = Path(job['path'])
    with tempfile.NamedTemporaryFile(dir=target.parent,delete=False) as tmp:
        try:
            with zipfile.ZipFile(tmp,'w',allowZip64=True,strict_timestamps=False) as z:
                index = {}
                episodes = []
                for i,row in enumerate(job['rows']):
                    if row['kind']==2:
                        episodes.append(row)
                        continue
                    path = Path(row['key'])
                    if not path.is_file() or path.is_symlink():
                        raise ValueError('Unavailable file: '+path.name)
                    name = f'media/{i}/{path.name}'
                    z.write(path,name)
                    index[name]=dict(title=row['title'],author=row['author'],state=row['state'])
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


def restore(path,root,cache=None):
    import shutil
    root.mkdir(parents=True,exist_ok=True)
    with zipfile.ZipFile(path) as z, tempfile.TemporaryDirectory(dir=root) as temp:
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
            result.append(item)
        if not android:
            for entry in manifest['episodes']:
                if not web(entry['source']) or not web(entry['feed']) or not re.fullmatch('[a-f0-9]{64}',entry['key']):
                    raise ValueError('Invalid episode')
                result.append({k:entry[k] for k in ('key','source','feed','title','author','state','sync') if k in entry}|dict(kind=2,ext='RSS'))
                if not named(entry.get('sync')):
                    result[-1].pop('sync',None)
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
        result = scan(path, cache)
        if not result:
            raise ValueError('No supported files')
        emit(rows=result)
    elif op == 'sync':
        # Background work, so a missing folder is a status and not an alert.
        try:
            emit(**sync(json.loads(src), cache))
        except (OSError, ValueError) as error:
            emit(synced=[], problem=explain(error))
    elif op == 'backup':
        backup(src)
        emit(saved=True)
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
        name = re.sub(r'[^\w -]','_',entry['title'])[:90].encode()[:200].decode(errors='ignore')
        target = Path(job['downloads']) / 'Calibre' / digest(entry['link'])[:16] / (name+'.'+entry['ext'])
        fetch(entry['link'],target)
        emit(rows=scan(target, cache))
    elif op == 'offline':
        entry = json.loads(src)
        target = Path(job['downloads']) / 'Podcasts' / (digest(entry['key'])+'.audio')
        fetch(entry['source'],target)
        emit(offline=target.as_uri(),key=entry['key'])
    elif op == 'cover':
        from urllib.parse import urlencode
        entry = json.loads(src)
        url = 'https://openlibrary.org/search.json?' + urlencode(dict(title=entry['title'][:220],fields='cover_i',limit=1))
        with urlopen(url,timeout=12) as response:
            found = json.loads(bounded(response,MB)).get('docs') or [{}]
        if not found[0].get('cover_i'):
            raise ValueError('No cover found')
        cover = int(found[0]['cover_i'])
        target = cache / ('openlibrary-'+str(cover)+'.jpg')
        with urlopen(f'https://covers.openlibrary.org/b/id/{cover}-M.jpg',timeout=12) as response:
            data = bounded(response,4*MB)
        if not data.startswith(b'\xff\xd8'):
            raise ValueError('No JPEG cover')
        store(target, data)
        entry['cover'] = target.as_uri()
        emit(rows=[entry])
    elif op == 'read':
        emit(**pages(path, job['page'], cache))
    elif op == 'feed' and web(src):
        with download(src, 15, 'application/rss+xml, application/atom+xml, application/xml, text/xml, */*;q=0.2') as response:
            emit(rows=feed(bounded(response, 8 * MB), src))
    elif op == 'torrent':
        emit(rows=torrent(src, Path(job['downloads']) / hashlib.sha256(src.encode()).hexdigest()[:16]))
    elif op == 'chapters':
        try:
            result = subprocess.check_output(['ffprobe', '-v', 'error', '-protocol_whitelist', 'file',
                                              '-show_chapters', '-of', 'json', src], timeout=12, stderr=subprocess.DEVNULL)
        except (OSError, subprocess.SubprocessError):
            result = b'{}'  # Chapters are a bonus. The player reports a file it can't play.
        art = ''
        target = cache / (digest(src+str(path.stat().st_mtime_ns))+'.jpg')
        if not target.exists():
            try:
                picture = subprocess.run(['ffmpeg','-nostdin','-v','error','-protocol_whitelist','file',
                    '-i',src,'-map','0:v:0','-frames:v','1','-vf','scale=480:-2','-f','image2pipe',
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
        if job['op'] != 'torrent':
            signal.signal(signal.SIGALRM, expire)
            signal.alarm(LONG_LIMIT if job['op'] in LONG_JOBS else LIMIT)
        main(job)
    except Expired:
        emit(error='This took too long and was stopped')
    except Exception as error:
        emit(error=explain(error))
