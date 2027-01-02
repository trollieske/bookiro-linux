"""Folders on a server: look around in them, fetch from them and keep up with them.

worker.py reads this in when a job needs it, and it uses the names from there. curl speaks FTP, FTPS,
SFTP and WebDAV, and smbclient speaks SMB. Passwords go to them over a pipe or their environment,
never as an argument, which others on the machine could read.
"""
import fcntl
import ipaddress
import resource
import shutil
import signal
import socket
from contextlib import contextmanager, suppress
from datetime import datetime, timezone
from email.utils import parsedate_to_datetime
from threading import Event, Timer
from urllib.parse import unquote_to_bytes, urljoin

PORTS = dict(ftp=21, ftps=990, sftp=22, smb=445, http=80, https=443)
ALIASES = dict(dav='http', davs='https', webdav='http', webdavs='https', ftpes='ftp', ssh='sftp', cifs='smb')
# What a folder may hold here, how deep one is searched, and how many folders are asked for at a time.
ENTRIES = 20000
DEPTH = 12
BATCH = 40
LISTED = 8 * MB
# The largest file, the room left on the disk, and tries for a file whose connection breaks.
LARGEST = 4 * 1024 * MB
ROOM = 1024 * MB
# The largest cover, and the largest file of positions from another machine.
JACKET = 12 * MB
PLACES = 32 * MB
TRIES = 3
JACKETS = ('cover.jpg', 'folder.jpg', 'cover.jpeg', 'folder.jpeg')
# curl's exit codes. The first are about the connection and may pass.
BROKEN = (18, 28, 52, 55, 56)
AWAY = (6, 7)
SAID = {3: 'Enter the address of a server', 6: 'Name or service not known', 7: 'Connection refused', 9: 'HTTP Error 403: Forbidden',
        18: 'The connection was lost', 28: 'timed out', 52: 'The connection was lost', 55: 'The connection was lost', 56: 'The connection was lost',
        63: 'File too large', 67: 'HTTP Error 401: Unauthorized', 78: 'HTTP Error 404: Not Found', 79: 'The connection was lost'}


class Refused(ValueError):
    def __init__(self, code, told='', status=0):
        self.code, self.status = code, status
        super().__init__(f'HTTP Error {status}: refused' if status else SAID.get(code) or told or 'The server does not answer')


class Ask(Exception):
    """Something only the reader can decide: login, plain, loose or key."""
    def __init__(self, kind, detail=''):
        self.kind, self.detail = kind, detail


def near(host):
    """Whether a server is on this machine or in the house."""
    try:
        found = {ipaddress.ip_address(item[4][0].split('%')[0]) for item in socket.getaddrinfo(host, None)}
    except (OSError, ValueError):
        return False
    return bool(found) and all(ip.is_private or ip.is_loopback or ip.is_link_local for ip in found)


def guess(address):
    """nas.local is enough. The first of these that answers is what it is taken for."""
    host = urlsplit('//' + address)
    if not host.hostname:
        raise ValueError('Enter the address of a server')
    if host.port:
        return next((scheme for scheme, port in PORTS.items() if port == host.port), 'ftp') + '://' + address
    from concurrent.futures import ThreadPoolExecutor

    def open_at(scheme):
        try:
            socket.create_connection((host.hostname, PORTS[scheme]), 3).close()
            return True
        except OSError:
            return False
    socket.getaddrinfo(host.hostname, None)  # A name nobody knows is told as that.
    wanted = 'ftp ftps sftp smb https http'.split()
    with ThreadPoolExecutor(6) as pool:
        for scheme, there in zip(wanted, pool.map(open_at, wanted)):
            if there:
                return f'{scheme}://{address}'
    raise Refused(7)


class Server:
    def __init__(self, given):
        address = str(given.get('url', '')).strip()
        if any(ord(c) < 32 for c in address):
            raise ValueError('Enter the address of a server')
        if '://' not in address:
            address = guess(address)
        parts = urlsplit(address)
        self.scheme = ALIASES.get(parts.scheme.lower(), parts.scheme.lower())
        if self.scheme not in PORTS or not parts.hostname:
            raise ValueError('Enter the address of a server')
        if parts.password:
            raise ValueError('Enter a server URL without credentials')
        self.host = parts.hostname
        self.length = -1  # What the server says of the file it is sending, when its list didn't.
        self.port = parts.port or PORTS[self.scheme]
        self.user = str(given.get('user') or unquote(parts.username or ''))
        self.secret = str(given.get('secret') or '')
        if any(ord(c) < 32 for c in self.user + self.secret):
            raise ValueError('Invalid credentials')
        self.mode = given.get('mode') or ''
        self.accept = given.get('accept') or ''
        # The key of an SSH server, as it was accepted. Without one, ssh has to know the server.
        self.pin = re.sub(r'[^\w+/=]', '', str(given.get('pin') or ''), flags=re.ASCII)
        self.plainlist = bool(given.get('plainlist'))
        name = f'[{self.host}]' if ':' in self.host else self.host
        self.root = f'{self.scheme}://{name}' + ('' if self.port == PORTS[self.scheme] else f':{self.port}')
        path = parts.path or '/'
        if self.scheme == 'sftp' and path == '/':
            path = '/~/'  # Where a login lands. The root is a folder further up.
        self.url = self.root + quote(path, safe='/%~')
        self.remembered = None

    @property
    def name(self):
        """What its password is kept under."""
        return f'{self.scheme}://{self.user}@{self.host}:{self.port}'

    def tell(self):
        return dict(url=self.url, user=self.user, mode=self.mode, pin=self.pin, plainlist=self.plainlist, host=self.host, scheme=self.scheme)

    def owns(self, url):
        """An address on this server and nowhere else."""
        path = url[len(self.root):]
        if self.scheme in ('http', 'https'):
            path = path.partition('?')[0] if not re.search(r'[\x00-\x20"\\#]', path) else '"'
        return url.startswith(self.root + '/') and not re.search(r'[\x00-\x20"\\?#]', path) \
            and not re.search(r'[\x00-\x1f]|/\.\.?(/|$)', unquote(path, 'latin-1'))

    def recall(self):
        if self.user and not self.secret:
            with suppress(OSError, ValueError, subprocess.SubprocessError):
                self.secret = listing(['secret-tool', 'lookup', 'application', 'bookiro', 'server', self.name], size=4096, limit=60).decode()

    def remember(self):
        self.remembered = False
        if self.user and self.secret:
            with suppress(OSError, subprocess.SubprocessError):
                self.remembered = not subprocess.run(['secret-tool', 'store', '--label', f'Bookiro: {self.host}', 'application', 'bookiro', 'server', self.name],
                                                     input=self.secret.encode(), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=60).returncode

    def forget(self):
        with suppress(OSError, subprocess.SubprocessError):
            subprocess.run(['secret-tool', 'clear', 'application', 'bookiro', 'server', self.name], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=30)

    # curl

    def setup(self):
        lines = ['silent', 'show-error', 'globoff', 'fail', 'connect-timeout = 15', 'speed-limit = 1', 'speed-time = 60', f'proto = "={self.scheme}"']
        if self.user:
            lines.append('user = ' + json.dumps(f'{self.user}:{self.secret}', ensure_ascii=False))
        if self.scheme == 'ftp' and self.mode in ('tls', 'loose'):
            lines.append('ssl-reqd')
        if self.mode == 'loose':
            lines.append('insecure')
        if self.scheme in ('http', 'https'):
            lines += ['location', 'max-redirs = 5', f'proto-redir = "={"https" if self.scheme == "https" else "http,https"}"', 'user-agent = "Bookiro/0.1"']
        if self.scheme == 'sftp':
            lines += [f'hostpubsha256 = "{self.pin}"'] if self.pin else []
        return lines

    @staticmethod
    def cap(proc, most):
        """No file it writes gets larger than this. The kernel sees to it, whatever the server says or sends.
        Called before the program has been told what to fetch."""
        with suppress(ProcessLookupError):
            resource.prlimit(proc.pid, resource.RLIMIT_FSIZE, (most, most))

    def curl(self, lines, size=LISTED, limit=100, watch=None, most=LISTED):
        """What curl writes. watch is called now and then while it works, and then only it limits the time."""
        late = Event()
        with tempfile.TemporaryFile() as told:
            with subprocess.Popen(['curl', '-q', '-K', '-'], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=told) as proc:
                clock = Timer(limit, lambda: (late.set(), proc.kill()))
                clock.daemon = True
                if not watch:
                    clock.start()
                try:
                    self.cap(proc, most)
                    with suppress(BrokenPipeError):
                        proc.stdin.write(('\n'.join(self.setup() + lines) + '\n').encode())
                        proc.stdin.close()
                    while watch and proc.poll() is None:
                        watch()
                        time.sleep(.1)
                    data = bounded(proc.stdout, size)
                    proc.wait()
                finally:
                    clock.cancel()
                    proc.kill()
            if late.is_set():
                raise Refused(28)
            if proc.returncode == -signal.SIGXFSZ:
                raise ValueError('File too large')
            if proc.returncode:
                told.seek(0)
                words = told.read(4000).decode(errors='replace').strip()
                status = re.search(r'returned error: (\d{3})', words)
                raise Refused(proc.returncode, re.sub(r'^curl: \(\d+\) ', '', words.splitlines()[0] if words else '')[:200], int(status[1]) if status else 0)
        return data

    # smbclient

    def share(self, url):
        path = unquote(urlsplit(url).path).strip('/')
        share, _, rest = path.partition('/')
        if re.search(r'["\r\n]', path):
            raise ValueError('The name of this file can\'t be used')
        return share, rest.replace('/', '\\')

    def smb(self, target, order=None, limit=100, watch=None, most=64 * MB):
        # Few have a smb.conf, and without one smbclient won't start.
        command = ['smbclient', '-s', '/dev/null', '-p', str(self.port), '-t', '30']
        env = os.environ | dict(LC_ALL='C.UTF-8', USER=self.user or 'guest', PASSWD=self.secret)
        if not self.user:
            command.append('-N')
        command += ['-g', '-L', f'//{self.host}'] if order is None else [f'//{self.host}/{target}']
        late = Event()
        # Orders are lines on its input. As an argument, a semicolon in a name would end one.
        with subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env) as proc:
            clock = Timer(limit, lambda: (late.set(), proc.kill()))
            clock.daemon = True
            if not watch:
                clock.start()
            try:
                self.cap(proc, most)
                with suppress(BrokenPipeError):
                    proc.stdin.write(''.join(line + '\n' for line in order or []).encode())
                    proc.stdin.close()
                while watch and proc.poll() is None:
                    watch()
                    time.sleep(.1)
                data = bounded(proc.stdout, LISTED).decode(errors='replace')
                proc.wait()
            finally:
                clock.cancel()
                proc.kill()
        if late.is_set():
            raise Refused(28)
        if proc.returncode == -signal.SIGXFSZ:
            raise ValueError('File too large')
        # The names of files are set in, and a share has bars around it.
        wrong = re.search(r'^(?!  )[^|\n]*?NT_STATUS_(\w+)', data, re.M)
        if wrong:
            kind = wrong[1]
            if kind in ('LOGON_FAILURE', 'ACCESS_DENIED', 'ACCOUNT_DISABLED', 'WRONG_PASSWORD', 'NO_SUCH_USER'):
                raise Refused(67)
            if kind.startswith(('OBJECT_', 'BAD_NETWORK_NAME', 'NO_SUCH_FILE')):
                raise Refused(78)
            raise Refused(28 if 'TIMEOUT' in kind else 7 if kind in ('CONNECTION_REFUSED', 'HOST_UNREACHABLE', 'NETWORK_UNREACHABLE') else 1, 'The server does not answer')
        if proc.returncode:
            raise Refused(1, data.strip()[:200])
        return data

    # Folders

    def asking(self):
        """How each protocol is asked what a folder holds."""
        if self.scheme in ('http', 'https'):
            return ['request = "PROPFIND"', 'header = "Depth: 1"', 'header = "Content-Type: application/xml"',
                    r'data = "<?xml version=\"1.0\"?><propfind xmlns=\"DAV:\"><prop><resourcetype/><getcontentlength/><getlastmodified/></prop></propfind>"'] \
                if not self.plainlist else []
        return ['request = "MLSD"'] if self.scheme.startswith('ftp') and not self.plainlist else []

    def read(self, url, data):
        if self.scheme in ('http', 'https'):
            return webpage(data, url) if self.plainlist else webdav(data, url)
        rows = machine(data) if self.scheme.startswith('ftp') and not self.plainlist else printed_list(data)
        return [dict(name=shown(raw), url=url + quote(raw, safe='') + ('/' if folder else ''), folder=folder, size=size, time=when, exact=exact, link=link)
                for raw, folder, size, when, exact, link in rows if raw not in (b'.', b'..') and b'/' not in raw]

    def list(self, url):
        """What one folder holds."""
        if self.scheme == 'smb':
            share, path = self.share(url)
            if not share:
                return [dict(name=name, url=url + quote(name, safe='') + '/', folder=True, size=-1, time=0, exact=True, link=False)
                        for name in re.findall(r'^Disk\|([^|\n]+)\|', self.smb('', None), re.M) if not name.endswith('$')]
            return windows(self.smb(share, ([f'cd "{path}"'] if path else []) + ['ls']), url)
        lines = ['url = ' + json.dumps(url)]
        try:
            data = self.curl(self.asking() + lines)
            found = self.read(url, data)
        except (Refused, ET.ParseError, ValueError) as error:
            # A server without the newer way to list, or a web server that only shows its folders.
            old = self.scheme.startswith('ftp') and getattr(error, 'code', 0) in (8, 19, 21) or \
                self.scheme.startswith('http') and (getattr(error, 'status', 0) in (400, 404, 405, 501) or not isinstance(error, Refused))
            if self.plainlist or not old:
                raise
            self.plainlist = True
            try:
                found = self.read(url, self.curl(self.asking() + lines))
            except Refused:
                self.plainlist = False
                raise error from None
        return found

    def many(self, urls):
        """Several folders over one connection. None stands for one that could not be read."""
        if self.scheme == 'smb':
            result = []
            for url in urls:
                try:
                    result.append(self.list(url))
                except Refused as error:
                    if error.code in AWAY:
                        raise
                    result.append(None)
            return result
        with tempfile.TemporaryDirectory() as tmp:
            lines = self.asking() + [f'max-filesize = {LISTED}']
            for i, url in enumerate(urls):
                lines += ['url = ' + json.dumps(url), 'output = ' + json.dumps(f'{tmp}/{i}')]
            trouble = None
            try:
                self.curl(lines, limit=600)
            except Refused as error:
                trouble = error
                if error.code in AWAY:
                    raise
            result = []
            for i, url in enumerate(urls):
                try:
                    with open(f'{tmp}/{i}', 'rb') as file:
                        result.append(self.read(url, bounded(file, LISTED)))
                except FileNotFoundError:
                    # An empty folder leaves no file, and neither does one that was refused.
                    try:
                        result.append([] if trouble is None else self.list(url))
                    except Refused as error:
                        if error.code in AWAY:
                            raise
                        result.append(None)
                except (OSError, ValueError, ET.ParseError):
                    result.append(None)
            return result

    def walk(self, url, report=lambda count: None):
        """All files below a folder, and how many folders could not be read. Links to folders are not followed."""
        files, missed, level, seen = [], 0, [url], {url}
        for _ in range(DEPTH):
            below = []
            for at in range(0, len(level), BATCH):
                part = level[at:at + BATCH]
                for rows in self.many(part):
                    if rows is None:
                        missed += 1
                        continue
                    for row in rows:
                        if row['name'].startswith('.'):
                            continue
                        if not row['folder']:
                            files.append(row)
                        elif not row['link'] and row['url'] not in seen:
                            seen.add(row['url'])
                            below.append(row['url'])
                        if len(files) + len(seen) > ENTRIES:
                            raise ValueError('This folder holds too much. Choose one inside it')
                report(len(files))
            level = below
            if not level:
                break
        return files, missed

    def open(self, url):
        """The first look at a server. Finds out how safe it is, and asks when that is for the reader to say."""
        self.recall()
        if self.scheme == 'http' and self.user and not self.mode:
            if not near(self.host) and self.accept != 'plain':
                raise Ask('plain')
            self.mode = 'plain'
        searching = self.scheme == 'ftp' and not self.mode
        if searching:
            self.mode = 'tls'
        while True:
            try:
                return self.list(url)
            except Refused as error:
                if error.code == 67 or error.status == 401:
                    raise Ask('login', 'wrong' if self.user else '') from None
                if searching and self.mode == 'tls' and error.code in (8, 35, 59, 60, 64):
                    weak = 'loose' if error.code == 60 else 'plain'
                    if self.user and not near(self.host) and self.accept != weak:
                        raise Ask(weak) from None
                    self.mode, searching = weak, False
                elif self.scheme in ('https', 'ftps') and error.code == 60 and self.mode != 'loose':
                    if self.accept != 'loose':
                        raise Ask('loose') from None
                    self.mode = 'loose'
                elif self.scheme == 'sftp' and self.pin and 'fingerprint' in str(error):
                    raise ValueError('The server shows another key than before') from None
                elif self.scheme == 'sftp' and error.code in (51, 60) and not self.pin:
                    self.meet()
                else:
                    raise

    def meet(self):
        """A server nobody has met shows its key first. Asking for one it can't have ends the talk before any login."""
        pin, self.pin = self.pin, 'A' * 43
        try:
            self.curl(['url = ' + json.dumps(self.url)])
        except Refused as error:
            shows = re.search(r'fingerprint\. Remote ([\w+/=]{43,44}) ', str(error))
            if not shows:
                raise
        finally:
            self.pin = pin
        if self.accept != shows[1]:
            raise Ask('key', shows[1])
        self.pin = self.accept

    # Files

    def fetch(self, row, target, watch, most=LARGEST):
        """One file, going on from where an earlier try ended. It is stopped at most bytes, and while there still is room on the disk."""
        had = target.stat().st_size if target.exists() else 0
        if row['size'] >= 0 and had > row['size']:
            os.truncate(target, 0)
            had = 0
        if had and had == row['size']:
            return
        if max(row['size'], had) > most:
            raise ValueError('File too large')
        room = shutil.disk_usage(target.parent).free - ROOM // 2
        if max(1, row['size'] - had) > room:
            raise ValueError('Not enough room for this transfer')
        try:
            self.bring(row, target, had, watch, min(most, had + room))
        except (Refused, ValueError) as error:
            if had + room < most and (getattr(error, 'code', 0) == 63 or 'large' in str(error)):
                raise ValueError('Not enough room for this transfer') from None
            raise

    def bring(self, row, target, had, watch, most):
        if self.scheme == 'smb':
            share, path = self.share(row['url'])
            if not path or '"' in str(target):
                raise ValueError('The name of this file can\'t be used')
            self.smb(share, [f'{"reget" if had else "get"} "{path}" "{target}"'], watch=watch, most=most)
            return
        lines = ['url = ' + json.dumps(row['url']), 'output = ' + json.dumps(str(target), ensure_ascii=False), f'max-filesize = {most}']
        with tempfile.NamedTemporaryFile() as head:
            if row['size'] < 0 and self.scheme in ('http', 'https'):
                # A page that lists files seldom tells how large they are, but the answer does.
                lines.append('dump-header = ' + json.dumps(head.name))
                inner = watch

                def watch():
                    if self.length < 0:
                        head.seek(0)
                        last = head.read(100000).split(b'HTTP/')[-1]
                        found = re.match(rb'[\d.]+ 20\d', last) and re.search(rb'(?im)^content-length: *(\d{1,15})\r?$', last)
                        if found:
                            self.length = int(found[1]) + (had if b' 206' in last[:9] else 0)
                    inner()
            self.length = -1
            try:
                self.curl(lines + ([f'continue-at = {had}'] if had else []), watch=watch, most=most)
            except Refused as error:
                if not had or error.code not in (31, 33, 36) and error.status != 416:
                    raise
                os.truncate(target, 0)  # It can't go on from there.
                self.length = -1
                self.curl(lines, watch=watch, most=most)

    def send(self, file, url):
        if self.scheme == 'smb':
            share, path = self.share(url)
            self.smb(share, [f'put "{file}" "{path}"'])
        else:
            self.curl(['upload-file = ' + json.dumps(str(file), ensure_ascii=False), 'url = ' + json.dumps(url), 'output = "/dev/null"'])


# What servers answer


def shown(raw):
    try:
        return raw.decode()
    except UnicodeDecodeError:
        return raw.decode('latin-1')


def stamp(moment):
    try:
        return max(0, int(moment.timestamp() * 1000))
    except (OverflowError, OSError, ValueError):
        return 0


def machine(data):
    """MLSD: type=file;size=12;modify=20261231120000; Name"""
    rows = []
    for line in data.splitlines():
        facts, _, name = line.partition(b' ')
        told = dict(part.lower().split(b'=', 1) for part in facts.split(b';') if b'=' in part)
        kind = told.get(b'type', b'')
        if not name or kind in (b'cdir', b'pdir'):
            continue
        when = 0
        with suppress(ValueError):
            when = stamp(datetime.strptime(told.get(b'modify', b'')[:14].decode(), '%Y%m%d%H%M%S').replace(tzinfo=timezone.utc))
        size = told.get(b'size', b'')
        rows.append((name, kind == b'dir', int(size) if size.isdigit() else -1, when, bool(when), b'link' in kind))
    return rows


UNIX = re.compile(rb'^([-dl])[-\w]{9}\S?\s+\d+\s.*?\s*(\d+)\s+(\w{3}\s+\d{1,2}\s+(?:\d{4}|\d{1,2}:\d\d)|\d{4}-\d\d-\d\d\s+\d\d:\d\d)\s(.+)$')
DOS = re.compile(rb'^(\d\d-\d\d-\d\d(?:\d\d)?\s+\d\d:\d\d(?:[AP]M)?)\s+(<DIR>|[\d,.]+)\s+(.+)$')


def printed_list(data, now=None):
    """The list as people read it, as Unix or Windows prints it. Its times are rough, so they decide nothing."""
    now = now or datetime.now()
    rows = []
    for line in data.splitlines():
        line = line.rstrip(b'\r')
        if match := UNIX.match(line):
            kind, size, date, name = match.groups()
            link = kind == b'l'
            if link:
                name = name.split(b' -> ')[0]
            text, when = b' '.join(date.split()).decode(errors='replace'), 0
            for form in ('%b %d %Y', '%b %d %H:%M %Y', '%Y-%m-%d %H:%M'):
                with suppress(ValueError):
                    told = datetime.strptime(f'{text} {now.year}' if '%H:%M %Y' in form else text, form)
                    when = stamp(told.replace(year=told.year - 1) if (told - now).days > 1 and '%H:%M %Y' in form else told)
                    break
            # Where a link leads isn't told. The name of a book tells enough.
            folder = kind == b'd' or link and shown(name).rpartition('.')[2].lower() not in BOOKS + AUDIO
            rows.append((name, folder, -1 if folder or link else int(size), when, False, link))
        elif match := DOS.match(line):
            date, size, name = match.groups()
            text, when = b' '.join(date.split()).decode(), 0
            for form in ('%m-%d-%y %I:%M%p', '%m-%d-%Y %I:%M%p', '%m-%d-%Y %H:%M', '%m-%d-%y %H:%M'):
                with suppress(ValueError):
                    when = stamp(datetime.strptime(text, form))
                    break
            folder = size == b'<DIR>'
            rows.append((name, folder, -1 if folder else int(re.sub(rb'\D', b'', size)), when, False, False))
    return rows


def child(href, url):
    """The name of what lies right in this folder, and whether it is one itself. None for all else."""
    whole = urljoin(url, href)
    here, there = urlsplit(url), urlsplit(whole)
    if there.query or there.fragment or (there.scheme, there.hostname, there.port) != (here.scheme, here.hostname, here.port):
        return None
    base, path = unquote_to_bytes(here.path), unquote_to_bytes(there.path)
    rest = path[len(base):]
    name = rest.rstrip(b'/')
    return (name, rest.endswith(b'/')) if path.startswith(base) and name and b'/' not in name and name not in (b'.', b'..') else None


def webdav(data, url):
    tree = xml(data)
    if tree.tag != '{DAV:}multistatus':
        raise ValueError('Not a folder')
    rows = []
    for item in tree.iter('{DAV:}response'):
        # Some give their address as they see it themselves, behind another name.
        found = child(urlsplit((item.findtext('{DAV:}href') or '').strip()).path, url)
        if not found:
            continue
        folder = item.find('.//{DAV:}resourcetype/{DAV:}collection') is not None
        size, when = (item.findtext('.//{DAV:}getcontentlength') or '').strip(), 0
        with suppress(ValueError, TypeError):
            when = stamp(parsedate_to_datetime((item.findtext('.//{DAV:}getlastmodified') or '').strip()))
        rows.append(dict(name=shown(found[0]), url=url + quote(found[0], safe='') + ('/' if folder else ''), folder=folder,
                         size=-1 if folder or not size.isdigit() else int(size), time=when, exact=bool(when), link=False))
    return rows


def webpage(data, url):
    """The links of a page that lists a folder, as web servers make them."""
    class Links(HTMLParser):
        found = {}

        def handle_starttag(self, tag, attrs):
            href = dict(attrs).get('href') if tag == 'a' else None
            with suppress(ValueError):
                if href and (at := child(href.strip(), url)):
                    self.found.setdefault(*at)
    links = Links()
    links.found = {}
    links.feed(decode(data))
    return [dict(name=shown(name), url=url + quote(name, safe='') + ('/' if folder else ''), folder=folder, size=-1, time=0, exact=False, link=False)
            for name, folder in links.found.items()]


def windows(text, url):
    """smbclient's ls."""
    rows = []
    for line in text.splitlines():
        match = re.match(r'^  (.+?)\s+([A-Za-z]*)\s+(\d+)  (\w{3} \w{3} [ \d]\d \d\d:\d\d:\d\d \d{4})$', line)
        if not match or match[1] in ('.', '..'):
            continue
        folder, when = 'D' in match[2], 0
        with suppress(ValueError):
            when = stamp(datetime.strptime(match[4], '%a %b %d %H:%M:%S %Y'))
        rows.append(dict(name=match[1], url=url + quote(match[1], safe='') + ('/' if folder else ''), folder=folder,
                         size=-1 if folder else int(match[3]), time=when, exact=True, link=False))
    return rows


# What is kept here


class Shelves:
    """The files of one server, in a folder of its own, and what is known of them. Several jobs may fetch into it at a time."""
    def __init__(self, server, downloads):
        name = server.host if server.port == PORTS[server.scheme] and server.scheme != 'http' else f'{server.host} {server.scheme} {server.port}'
        self.server = server
        self.folder = downloads / 'Servers' / (re.sub(r'[^\w. -]', '_', name).strip('. ')[:120] or 'server')
        self.file = self.folder / '.bookiro.json'
        self.known, self.news = {}, {}

    @contextmanager
    def alone(self):
        """A moment without the other jobs. Never held while a book is on its way."""
        self.folder.mkdir(parents=True, exist_ok=True)
        with (self.folder / '.lock').open('w') as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            yield

    def load(self):
        with suppress(OSError, ValueError, AttributeError, RecursionError):
            data = json.loads(self.file.read_bytes())
            self.known = {url: row for url, row in data.items() if isinstance(row, list) and len(row) == 3}
        return self

    def save(self):
        """Adds what this job has learned to what others have written since."""
        with self.alone():
            self.load()
            self.known |= self.news
            replace(self.file, self.known)
        self.news = {}

    def place(self, url):
        """Where a file from the server goes. Its folders keep their names, as they often tell the author."""
        parts = []
        for raw in urlsplit(url).path.strip('/').split('/'):
            name = shown(unquote_to_bytes(raw))
            safe = re.sub(r'[/\x00-\x1f\x7f]', '_', name).rstrip()
            if name == '~' and not parts:
                continue
            stem, dot, ext = safe.rpartition('.')
            if safe.startswith('.') or len(safe.encode()) > 200:
                stem, dot, ext = (stem or 'file').lstrip('.').encode()[:180].decode(errors='ignore'), dot, ext[:12]
                safe = f'{stem} {digest(name)[:6]}{dot}{ext}'
            elif safe != name:
                safe = f'{stem} {digest(name)[:6]}{dot}{ext}' if dot else f'{safe} {digest(name)[:6]}'
            parts.append(safe)
        return self.folder.joinpath(*parts)

    def state(self, row):
        """here, changed, gone (deleted here), seen (left where it was) or new."""
        old = self.known.get(row['url'])
        file = self.place(row['url'])
        if not old:
            return 'here' if row['size'] >= 0 and file.is_file() and file.stat().st_size == row['size'] else 'new'
        if row['size'] >= 0 and old[0] != row['size'] or row['exact'] and old[1] and old[1] != row['time']:
            return 'changed'
        return 'here' if file.is_file() else 'gone' if old[2] else 'seen'

    def note(self, row, here):
        self.known[row['url']] = self.news[row['url']] = [row['size'], row['time'] if row['exact'] else 0, here]


def readable(name):
    return name.rpartition('.')[2].lower() in BOOKS + AUDIO and not name.startswith('.')


def wanted(files):
    """Books and sound, each with the cover beside it, which is fetched first so that it is there when the book is added."""
    media = [row for row in files if readable(row['name'])]
    jackets = {}
    for row in files:
        folder = row['url'].rpartition('/')[0]
        if row['name'].lower() in JACKETS and row['size'] < JACKET:
            best = jackets.get(folder)
            if not best or JACKETS.index(row['name'].lower()) < JACKETS.index(best['name'].lower()):
                jackets[folder] = row
    for row in media:
        if jacket := jackets.get(row['url'].rpartition('/')[0]):
            row['cover'] = jacket
    return sorted(media, key=lambda row: natural(unquote(row['url'])))


def gather(server, shelves, rows, cache, tell):
    """Fetches files one by one, and tells how it goes with each. A bad one doesn't stop the rest."""
    shelves.folder.mkdir(parents=True, exist_ok=True)
    jackets = {row['cover']['url']: row['cover'] for row in rows if row.get('cover')}
    if sum(max(0, row['size']) for row in [*rows, *jackets.values()]) > shutil.disk_usage(shelves.folder).free - ROOM:
        raise ValueError('Not enough room for this transfer')
    partial = shelves.folder / '.partial'
    for old in partial.glob('*'):
        # Called off, and not asked for again.
        with suppress(OSError):
            if time.time() - old.stat().st_mtime > 7 * 86400:
                old.unlink()
    ready, given = [], 0

    def give(all_of_it=False):
        # Shown as they come, but not one by one, as each time redraws the library.
        nonlocal ready, given
        if ready and (all_of_it or time.monotonic() - given > 3):
            shelves.save()
            books = []
            for file in ready:
                books += scan(file, cache)
            for book in books:
                # The server itself, or a share on it, is nobody's name.
                deep = len(Path(book['key']).relative_to(shelves.folder).parts)
                if deep == 1 or deep == 2 and server.scheme == 'smb' and book['author'] == Path(book['key']).parent.name:
                    book['author'] = ''
            tell(rows=books)
            ready, given = [], time.monotonic()

    def bring(row, target, most=LARGEST, quiet=False):
        tmp = partial / digest(f'{row["url"]}\n{row["size"]}\n{row["time"] if row["exact"] else 0}')
        with shelves.alone():
            partial.mkdir(exist_ok=True)
            hold = tmp.open('ab')
        with hold:
            # One that was stopped a moment ago may still be letting go of it.
            fcntl.flock(hold, fcntl.LOCK_EX)
            tmp.touch()
            server.length = -1
            start, begun, told = tmp.stat().st_size, time.monotonic(), 0

            def watch():
                nonlocal told
                if time.monotonic() - told < .4:
                    return
                told = time.monotonic()
                size = tmp.stat().st_size if tmp.exists() else 0
                if size > most:
                    raise ValueError('File too large')
                if shutil.disk_usage(shelves.folder).free < ROOM // 2:
                    raise ValueError('Not enough room for this transfer')
                if quiet:
                    return
                tell(url=row['url'], bytes=size, size=row['size'] if row['size'] >= 0 else server.length, rate=round(max(0, size - start) / max(.5, told - begun)))
            for attempt in range(TRIES):
                try:
                    watch()
                    server.fetch(row, tmp, watch, most)
                    size = tmp.stat().st_size if tmp.exists() else -1
                    if size < 0 or row['size'] >= 0 and size != row['size']:
                        raise Refused(18)  # Cut short, or still on its way to the server.
                    break
                except Refused as error:
                    if error.code not in BROKEN + AWAY or attempt == TRIES - 1:
                        if error.code == 63 or not tmp.stat().st_size:
                            tmp.unlink()  # Nothing to go on with.
                        raise
                    time.sleep(attempt + 1)
                except ValueError:
                    # Too large, or the disk is full. What came of it is not left to fill it.
                    tmp.unlink(missing_ok=True)
                    raise
            target.parent.mkdir(parents=True, exist_ok=True)
            os.replace(tmp, target)
            if row['time']:
                os.utime(target, (time.time(), row['time'] / 1000))
            shelves.note(row, 'here')
    try:
        for row in rows:
            target = shelves.place(row['url'])
            jacket = row.get('cover')
            if jacket and jackets.pop(jacket['url'], None) and server.owns(jacket['url']):
                front = shelves.place(jacket['url']).with_name('cover.jpg')
                if shelves.state(jacket) == 'changed' or not front.is_file():
                    try:
                        bring(jacket, front, JACKET, quiet=True)
                    except (Refused, OSError):
                        pass  # Two jobs may want the same, and a book can do without.
                    except ValueError as error:
                        if 'room' in str(error):
                            raise
            old = shelves.known.get(row['url'])
            # Someone has changed it here, and theirs stays.
            mine = old and old[2] and old[0] >= 0 and target.is_file() and target.stat().st_size != old[0]
            try:
                if mine or shelves.state(row) == 'here' and target.is_file():
                    shelves.note(row, 'here')
                else:
                    bring(row, target)
                ready.append(target)
                give()  # In the library first, so that it can be opened once it is said to be here.
                tell(ended=row['url'], key=str(target))
            except Refused as error:
                # What is wrong with the server is wrong for the rest as well.
                if error.code in AWAY + (8, 67) or error.status == 401:
                    raise
                tell(ended=row['url'], key='', why=explain(error), away=error.code in BROKEN)
            except ValueError as error:
                if 'room' in str(error):
                    raise
                tell(ended=row['url'], key='', why=explain(error))
    finally:
        give(True)
        with suppress(OSError), shelves.alone():
            partial.rmdir()  # Only when nothing is left to go on with.


# Jobs


def ordered(rows):
    return sorted(rows, key=lambda row: (not row['folder'], natural(row['name'])))


def looked(server, url, downloads):
    """A folder as it is shown: what can be opened here, and how it stands with each of it."""
    rows = [row for row in server.open(url) if not row['name'].startswith('.')]
    shelves = Shelves(server, downloads).load()
    shown_rows, other = [], 0
    wanted(rows)
    for row in ordered(rows)[:ENTRIES]:
        if row['folder']:
            shown_rows.append(row)
        elif readable(row['name']):
            state = shelves.state(row)
            shown_rows.append(row | dict(state=state, key=str(shelves.place(row['url'])) if state in ('here', 'changed') else ''))
        else:
            other += 1
    return dict(entries=shown_rows, other=other)


def followed(server, job):
    """What has come to the folders someone follows since the last look. What was deleted here is not among it."""
    fresh, missed = [], 0
    shelves = Shelves(server, Path(job['downloads'])).load()
    for url in job['folders']:
        if not server.owns(url):
            continue
        files, lost = server.walk(url)
        missed += lost
        for row in wanted(files):
            state = shelves.state(row)
            if job.get('mark'):
                if state == 'new':
                    shelves.note(row, '')
            elif state in ('new', 'changed'):
                fresh.append(row)
    if job.get('mark'):
        shelves.save()
    return dict(checked=True, files=list({row['url']: row for row in fresh}.values()), missed=missed)


def shared(job, cache):
    """sync(), with a folder on a server. Its files are copied here, merged, and ours is sent back when it is new."""
    server = Server(job['server'])
    url = job['folder']
    if not server.owns(url):
        raise ValueError('Sync folder is unavailable')
    try:
        there = {row['name']: row for row in server.open(url) if re.fullmatch(r'bookiro-sync-[\w. -]+\.json', row['name']) and not row['folder']}
    except Ask as ask:
        raise ValueError('HTTP Error 401: Unauthorized' if ask.kind == 'login' else 'Sync folder is unavailable') from None
    own = f'bookiro-sync-{job["device"]}.json'
    mirror = cache / 'mirrors' / digest(server.name + url)[:16]
    mirror.mkdir(parents=True, exist_ok=True)
    for file in mirror.glob('bookiro-sync-*.json'):
        if file.name not in there and file.name != own:
            file.unlink()
    for name, row in sorted(there.items())[:200]:
        target = mirror / name
        if name == own and target.exists() or row['size'] > PLACES:
            continue
        tmp = mirror / '.incoming'
        tmp.unlink(missing_ok=True)
        with suppress(Refused, ValueError):  # One that can't be read now is read the next time.
            server.fetch(row | dict(size=-1), tmp, lambda: None, PLACES)
            os.replace(tmp, target)
        tmp.unlink(missing_ok=True)
    result = sync(job | dict(folder=str(mirror)), cache)
    sent = mirror / '.sent'
    print_now = digest((mirror / own).read_text()) if (mirror / own).exists() else ''
    if print_now and (own not in there or not sent.exists() or sent.read_text() != print_now):
        server.send(mirror / own, url + quote(own))
        sent.write_text(print_now)
    return result


def serve(job, cache):
    asked = json.loads(job['src'])
    asked['downloads'] = job['downloads']
    op = job['op']

    def tell(**data):
        emit(id=asked.get('id'), **data)
    server = None
    try:
        server = Server(asked['server'])
        if op == 'forget':
            server.forget()
            return
        if op == 'browse':
            url = asked.get('url') or server.url
            picked = ''
            if not url.endswith('/'):
                # The address of a book leads to the folder it is in.
                folder, _, name = url.rpartition('/')
                if readable(unquote(name)):
                    url, picked = folder + '/', unquote(name)
                else:
                    url += '/'
            if not server.owns(url):
                raise ValueError('Enter the address of a server')
            found = looked(server, url, Path(job['downloads']))
            if asked.get('remember'):
                server.remember()
            server.url = server.url if asked.get('url') else url
            tell(server=server.tell(), url=url, picked=picked, remembered=server.remembered, near=near(server.host), **found)
            return
        server.recall()
        if op == 'survey':
            files, missed = server.walk(asked['url'], lambda count: tell(searching=count))
            media = wanted(files)
            tell(surveyed=len(media), size=sum(max(0, row['size']) for row in media), missed=missed, files=media if asked.get('files') else [])
        elif op == 'grab':
            if not all(server.owns(row['url']) and not row['folder'] for row in asked['entries']):
                raise ValueError('Enter the address of a server')
            gather(server, Shelves(server, Path(job['downloads'])).load(), asked['entries'], cache, tell)
            tell(finished=True)
        elif op == 'follow':
            tell(**followed(server, asked))
    except Ask as ask:
        tell(ask=ask.kind, detail=ask.detail, server=server.tell())
    except (*DAMAGED, OSError, ValueError, RuntimeError, ImportError, subprocess.SubprocessError) as error:
        away = isinstance(error, Refused) and error.code in AWAY + BROKEN + (8,) or isinstance(error, socket.gaierror)
        tell(trouble=SAID[6] if isinstance(error, socket.gaierror) else explain(error), away=away)
