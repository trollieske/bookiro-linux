"""Test RSS, offline audio and OPDS against a local HTTP server."""
import sys
import tempfile
import threading
from http.server import ThreadingHTTPServer, SimpleHTTPRequestHandler
from pathlib import Path
from functools import partial
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'src'))
import worker

with tempfile.TemporaryDirectory() as d:
    root=Path(d)
    server=ThreadingHTTPServer(('127.0.0.1',0),partial(SimpleHTTPRequestHandler,directory=d))
    url=f'http://127.0.0.1:{server.server_port}/'
    thread=threading.Thread(target=server.serve_forever,daemon=True)
    thread.start()
    (root/'rss').write_text(f'<rss><channel><item><title>Track</title><enclosure url="{url}audio"/></item></channel></rss>')
    (root/'audio').write_bytes(b'Bookiro')
    (root/'opds').write_text('<feed><entry><title>Book</title><link rel="http://opds-spec.org/acquisition" href="/demo.epub" type="application/epub+zip"/></entry></feed>')
    output=[]
    worker.emit=lambda **data:output.append(data)
    job=dict(cache=d,downloads=d,page=0)
    worker.main(dict(job,op='feed',src=url+'rss'))
    row=output.pop()['rows'][0]
    worker.main(dict(job,op='offline',src=worker.json.dumps(row)))
    assert Path(worker.urlsplit(output.pop()['offline']).path).read_bytes()==b'Bookiro'
    assert worker.catalog(url+'opds')[0]['link']==url+'demo.epub'
    (root/"Nordic.txt").write_text("Å")
    asked=worker.json.dumps(dict(id=1,server=dict(url=url),entries=[dict(name="Nordic.txt",url=url+"Nordic.txt",folder=False,size=-1,time=0,exact=False,link=False)]))
    worker.main(dict(job,op='grab',src=asked,downloads=str(root/'got')))
    assert [row["title"] for data in output for row in data.get("rows",[])]==["Nordic"], output
    server.shutdown()
    server.server_close()
    print('Feed, offline download and OPDS passed')
