"""A podcast host that can misbehave. The first part of the address says how, and
the file `mood` in the folder changes it for everyone at once.

ok        answers ranges, as most hosts do
plain     knows no ranges
hop       sends on to another address
gone 403  answer with an error
slow      a little less than the sound needs
stall     says nothing more, but keeps the line open
drop      hangs up in the middle
picky     turns away FFmpeg by its name, as Buzzsprout does
"""
import sys
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

root = Path(sys.argv[1])


class Host(BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'

    def mood(self):
        try:
            return (root / 'mood').read_text().strip() or self.way
        except OSError:
            return self.way

    def do_GET(self):
        self.way, name = self.path.strip('/').split('?')[0].split('/', 1)
        with open(root / 'asked', 'a') as log:
            log.write(f'{self.path} {self.headers.get("Range")} {self.headers.get("User-Agent")}\n')
        mood = self.mood()
        if mood == 'hop':
            self.send_response(302)
            self.send_header('Location', '/ok/' + name)
            self.send_header('Content-Length', '0')
            self.end_headers()
            return
        if mood == 'picky' and not self.headers.get('User-Agent', '').startswith('Bookiro'):
            mood = '403'
        if mood in ('gone', '403', 'drop'):
            if mood == 'drop':
                self.close_connection = True
                return
            self.send_error(404 if mood == 'gone' else 403)
            return
        data = (root / name).read_bytes()
        first = 0
        asked = self.headers.get('Range', '')
        if asked.startswith('bytes=') and mood != 'plain' and self.way != 'plain':
            first = int(asked[6:].split('-')[0] or 0)
            if first >= len(data):
                self.send_response(416)
                self.send_header('Content-Range', f'bytes */{len(data)}')
                self.send_header('Content-Length', '0')
                self.end_headers()
                return
            self.send_response(206)
            self.send_header('Content-Range', f'bytes {first}-{len(data) - 1}/{len(data)}')
        else:
            self.send_response(200)
        if self.way != 'plain':
            self.send_header('Accept-Ranges', 'bytes')
        self.send_header('Content-Type', 'application/rss+xml' if name.endswith('.rss') else 'audio/mpeg')
        self.send_header('Content-Length', str(len(data) - first))
        self.end_headers()
        # Not much faster than it is heard, so most is still to come when it fails.
        for at in range(first, len(data), 4096):
            while self.mood() == 'stall':
                time.sleep(.05)
            if self.mood() == 'drop':
                self.close_connection = True
                return
            self.wfile.write(data[at:at + 4096])
            if name.endswith('.mp3'):
                time.sleep(4096 / (6000 if self.mood() == 'slow' else 80000))

    def log_message(self, *_):
        pass

    def handle(self):
        try:
            super().handle()
        except OSError:
            pass


server = ThreadingHTTPServer(('127.0.0.1', 0), Host)
server.daemon_threads = True
print(server.server_port, flush=True)
server.serve_forever()
