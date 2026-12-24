"""Short-lived, isolated media jobs. Only plain text and local image paths reach Qt."""
import hashlib
import json
import os
import posixpath
import re
import subprocess
import sys
import tempfile
import time
import zipfile
from html.parser import HTMLParser
from pathlib import Path
from urllib.parse import unquote, urlsplit
from urllib.request import Request, urlopen
from xml.etree import ElementTree as ET

BOOKS = 'epub pdf txt md markdown html htm fb2 cbz cbr mobi azw azw3'.split()
AUDIO = 'mp3 m4b m4a aac opus flac ogg wav'.split()
MB = 1024 ** 2


def emit(**data):
    print(json.dumps(data, ensure_ascii=False), flush=True)


def bounded(stream, size=16 * MB):
    data = stream.read(size + 1)
    if len(data) > size:
        raise ValueError("File exceeds reader limit")
    return data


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
        cover = file.parent / 'cover.jpg'
        rows.append(dict(key=str(file), title=file.stem, author=file.parent.name,
                         kind=1 if ext in AUDIO else 0, ext=ext.upper(),
                         cover=cover.as_uri() if valid_cover(cover) else ''))
        if len(rows) >= 20000:
            break
        if ext == 'epub' and cache:
            try:
                rows[-1].update(artwork(file,cache))
            except (KeyError, ValueError, ET.ParseError, OSError, zipfile.BadZipFile, AttributeError, RuntimeError):
                pass
    return sorted(rows, key=lambda row: natural(row['key']))


class Text(HTMLParser):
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
            self.blocks.append(text)


def decode(raw):
    if raw.startswith((b'\xff\xfe', b'\xfe\xff')):
        return raw.decode('utf-16')
    try:
        return raw.decode('utf-8-sig')
    except UnicodeError:
        return raw.decode('cp1252', 'replace')


def plain(raw, illustration=None):
    parser = Text(illustration)
    parser.feed(decode(raw))
    parser.close()
    return re.sub(r'\n\s*\n+', '\n\n', ''.join(parser.blocks)).strip()


def epub(path, cache, images):
    with zipfile.ZipFile(path) as archive:
        def get(name):
            with archive.open(posixpath.normpath(name)) as stream:
                return bounded(stream, 6 * MB)
        container = ET.fromstring(get('META-INF/container.xml'))
        package = container.find('.//{*}rootfile').attrib['full-path']
        root = ET.fromstring(get(package))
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
                    target.write_bytes(data)
                images.append(target.as_uri())
                resolved[name]=chr(0xe000+len(images)-1)
                return resolved[name]
            except (KeyError,ValueError,RuntimeError,OSError,zipfile.BadZipFile):
                return ''

        size = 0
        for ref in root.findall('.//{*}itemref'):
            href = manifest.get(ref.get('idref'))
            if not href:
                continue
            chapter=posixpath.join(posixpath.dirname(package), unquote(urlsplit(href).path))
            raw=get(chapter)
            size += len(raw)
            if size > 32 * MB:
                raise ValueError('EPUB exceeds reader limit')
            yield plain(raw, illustration)


def pages(path, page, cache):
    if path.suffix.lower() != '.epub':
        return render_pages(path, page, cache)
    # Keep only the last parsed book. Replace atomically across concurrent readers.
    stat = path.stat()
    key = digest(f'v1:{path.resolve()}:{stat.st_size}:{stat.st_mtime_ns}:{stat.st_ctime_ns}')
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


def render_pages(path, page, cache):
    ext = path.suffix.lower()
    if ext in ('.pdf', '.cbz', '.cbr'):
        stat = path.stat()
        target = cache / (hashlib.sha256(f'{path}:{stat.st_mtime_ns}:{page}'.encode()).hexdigest() + '.png')
        if ext == '.pdf':
            import gi
            gi.require_version('Poppler', '0.18')
            from gi.repository import Poppler
            import cairo
            doc = Poppler.Document.new_from_file(path.as_uri(), None)
            count = doc.get_n_pages()
            item = doc.get_page(min(count - 1, page))
            if not target.exists():
                w, h = item.get_size()
                scale = min(2000 / w, 3000 / h)
                surface = cairo.ImageSurface(cairo.FORMAT_RGB24, int(w * scale), int(h * scale))
                ctx = cairo.Context(surface)
                ctx.set_source_rgb(1, 1, 1)
                ctx.paint()
                ctx.scale(scale, scale)
                item.render(ctx)
                surface.write_to_png(str(target))
        else:
            names = subprocess.check_output(['bsdtar', '-tf', path], timeout=15).decode().splitlines()
            images = sorted((n for n in names if n.lower().endswith(('.png','.jpg','.jpeg','.webp'))), key=natural)
            count = len(images)
            member = images[min(page, count - 1)]
            if not target.exists():
                with subprocess.Popen(['bsdtar', '-xOf', path, '--', member], stdout=subprocess.PIPE) as proc:
                    try:
                        data = bounded(proc.stdout, 32 * MB)
                    finally:
                        proc.stdout.close()
                if proc.returncode or not data.startswith((b'\x89PNG', b'\xff\xd8', b'RIFF')):
                    raise ValueError('Invalid comic image')
                target.write_bytes(data)
        return dict(image=target.as_uri(), count=count)
    images=[]
    if ext in ('.mobi', '.azw', '.azw3'):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / 'book.epub'
            subprocess.run(['ebook-convert', path, out], stdout=subprocess.DEVNULL, check=True, timeout=120)
            sections = list(epub(out,cache,images))
    elif ext == '.epub':
        sections = list(epub(path,cache,images))
    else:
        with path.open('rb') as file:
            raw = bounded(file)
        sections = [plain(raw) if ext in ('.fb2', '.htm', '.html') else decode(raw)]
    chunks = []
    for section in sections:
        while len(section) > 6000:
            end = max(section.rfind('\n', 3500, 6000), section.rfind(' ', 3500, 6000))
            end = end + 1 if end >= 0 else 6000
            chunks.append(section[:end])
            section = section[end:]
        if section.strip():
            chunks.append(section)
    if not chunks:
        raise ValueError('No readable text')
    return dict(chunks=chunks, count=len(chunks),images=images)


def web(url):
    parts = urlsplit(url)
    return parts.scheme in ('http', 'https') and parts.hostname and not parts.username


def feed(raw, url):
    root = ET.fromstring(raw)
    channel = root.find('{*}channel')
    if channel is None:
        channel = root
    title = channel.findtext('{*}title') or url
    rows = []
    for item in channel.findall('{*}item') + channel.findall('{*}entry'):
        for link in item:
            if link.tag.split('}')[-1] != 'enclosure' and link.get('rel') != 'enclosure':
                continue
            src = link.get('url') or link.get('href') or ''
            if web(src) and len(src) <= 4096:
                uid = item.findtext('{*}guid') or item.findtext('{*}id') or src
                key = hashlib.sha256((url + '\0' + uid).encode()).hexdigest()
                rows.append(dict(key=key, source=src, title=(item.findtext('{*}title') or title)[:500],
                                 author=title[:300], kind=2, ext='RSS', feed=url))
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
        root = ET.fromstring(read('META-INF/container.xml'))
        opf = root.find('.//{*}rootfile').attrib['full-path']
        package = ET.fromstring(read(opf))
        meta = package.find('{*}metadata')
        if meta is None:
            return {}
        info = {}
        for field, tag in [('author','creator'),('title','title')]:
            value = meta.findtext('{*}'+tag)
            if value:
                info[field] = value.strip()[:300]
        cover_id = next((m.get('content') for m in meta.findall('{*}meta') if m.get('name') == 'cover'), 'cover')
        for item in package.findall('.//{*}item'):
            if item.get('id') != cover_id and 'cover-image' not in item.get('properties','').split():
                continue
            target = cache / (digest(str(file)+str(file.stat().st_mtime_ns))+'.jpg')
            if not target.exists():
                data = read(posixpath.join(posixpath.dirname(opf),unquote(item.get('href'))), 8*MB)
                if not data.startswith((b'\xff\xd8',b'\x89PNG',b'RIFF')):
                    continue
                target.write_bytes(data)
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
    if not web(url):
        raise ValueError('Expected HTTP or HTTPS')
    target.parent.mkdir(parents=True, exist_ok=True)
    with urlopen(url, timeout=20) as response, tempfile.NamedTemporaryFile(dir=target.parent,delete=False) as tmp:
        try:
            if not web(response.url):
                raise ValueError('Invalid redirect')
            while part := response.read(256*1024):
                if tmp.tell()+len(part)>2*1024*MB:
                    raise ValueError('File too large')
                tmp.write(part)
            tmp.flush()
            os.replace(tmp.name,target)
        finally:
            Path(tmp.name).unlink(missing_ok=True)


def catalog(url):
    from urllib.parse import urljoin
    if not web(url):
        raise ValueError('Expected HTTP or HTTPS')
    with urlopen(url,timeout=15) as response:
        root = ET.fromstring(bounded(response, 5*MB))
        base = response.url
    links = []
    for entry in root.findall('{*}entry')[:500] + [root]:
        title = entry.findtext('{*}title') or 'Book'
        for node in entry.findall('{*}link'):
            href = urljoin(base,node.get('href',''))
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
    args = ['curl','-q','--fail','--silent','--show-error','--globoff','--max-time','135','--connect-timeout','15','--max-filesize',str(4*1024*MB)]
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
            found.append(dict(title=fields[3]+' · '+url, link=url))
    return found[:100]


def android_index(z):
    import sqlite3
    with z.open('db/shelf.db') as stream:
        data = bounded(stream, 128*MB)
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
            with zipfile.ZipFile(tmp,'w',allowZip64=True) as z:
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
            os.link(tmp.name,target)
        finally:
            Path(tmp.name).unlink(missing_ok=True)


def restore(path,root):
    import shutil
    root.mkdir(parents=True,exist_ok=True)
    with zipfile.ZipFile(path) as z, tempfile.TemporaryDirectory(dir=root) as temp:
        with z.open('manifest.json') as stream:
            manifest=json.loads(bounded(stream,16*MB))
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
            item=scan(folder/name)[0]
            item['key']=str(final/str(i)/name)
            meta=index.get(f.filename,{})
            item.update(title=meta.get('title') or item['title'],author=meta.get('author') or '',state=meta.get('state',{}))
            result.append(item)
        if not android:
            for entry in manifest['episodes']:
                if not web(entry['source']) or not web(entry['feed']) or not re.fullmatch('[a-f0-9]{64}',entry['key']):
                    raise ValueError('Invalid episode')
                result.append({k:entry[k] for k in ('key','source','feed','title','author','state')}|dict(kind=2,ext='RSS'))
        if not result:
            raise ValueError('No supported media in backup')
        for item in result:
            state=item.pop('state')
            marks=[]
            for m in state.get('marks',[])[:10000]:
                marks.append(dict(page=max(0,int(m['page'])),offset=max(0,min(1,float(m['offset']))),start=max(0,int(m['start'])),end=max(0,int(m['end'])),label=str(m['label'])[:240]))
            item['restored']=dict(page=max(0,int(state.get('page',0))),audio=max(0,int(state.get('audio',0))),offset=max(0,min(1,float(state.get('offset',0)))),marks=json.dumps(marks))
        dest.rename(final)
        return result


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
    elif op == 'backup':
        backup(src)
        emit(saved=True)
    elif op == 'restore':
        emit(rows=restore(path,Path(job['downloads'])))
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
        name = re.sub(r'[^\w -]','_',entry['title'])[:90]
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
            cover = int(json.loads(bounded(response,MB))['docs'][0]['cover_i'])
        target = cache / ('openlibrary-'+str(cover)+'.jpg')
        with urlopen(f'https://covers.openlibrary.org/b/id/{cover}-M.jpg',timeout=12) as response:
            data = bounded(response,4*MB)
        if not data.startswith(b'\xff\xd8'):
            raise ValueError('No JPEG cover')
        target.write_bytes(data)
        entry['cover'] = target.as_uri()
        emit(rows=[entry])
    elif op == 'read':
        emit(**pages(path, job['page'], cache))
    elif op == 'feed' and web(src):
        with urlopen(Request(src,headers={"User-Agent":"Bookiro/0.1 (Linux; Podcast Reader)", "Accept":"application/rss+xml, application/atom+xml, application/xml, text/xml, */*;q=0.2"}), timeout=15) as response:
            if not web(response.url):
                raise ValueError('Invalid redirect')
            emit(rows=feed(bounded(response, 8 * MB), src))
    elif op == 'torrent':
        emit(rows=torrent(src, Path(job['downloads']) / hashlib.sha256(src.encode()).hexdigest()[:16]))
    elif op == 'chapters':
        result = subprocess.check_output(['ffprobe', '-v', 'error', '-protocol_whitelist', 'file',
                                          '-show_chapters', '-of', 'json', src], timeout=12)
        art = ''
        target = cache / (digest(src+str(path.stat().st_mtime_ns))+'.jpg')
        if not target.exists():
            try:
                picture = subprocess.run(['ffmpeg','-nostdin','-v','error','-protocol_whitelist','file',
                    '-i',src,'-map','0:v:0','-frames:v','1','-vf','scale=480:-2','-f','image2pipe',
                    '-vcodec','mjpeg','-'],capture_output=True,timeout=6)
                if picture.returncode==0 and picture.stdout.startswith(b'\xff\xd8'):
                    target.write_bytes(picture.stdout)
            except (OSError,subprocess.TimeoutExpired):
                pass
        if target.exists():
            art = target.as_uri()
        emit(art=art,chapters=[dict(ms=int(float(c['start_time'])*1000), name=c.get('tags', {}).get('title', str(i+1)))
                       for i, c in enumerate(json.loads(result)['chapters'])])
    else:
        raise ValueError('Invalid source')


if __name__ == '__main__':
    try:
        main(json.load(sys.stdin))
    except Exception as error:
        emit(error=str(error)[:300] or type(error).__name__)
