"""Loopback only. Seed an original text and verify download + import."""
import sys
import tempfile
from pathlib import Path
import libtorrent as lt
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'src'))
import worker

config = dict(listen_interfaces='127.0.0.1:0', enable_dht=False, enable_lsd=False,
              enable_natpmp=False, enable_upnp=False, allow_multiple_connections_per_ip=True)
with tempfile.TemporaryDirectory() as root:
    root = Path(root)
    seed = root / 'seed'
    seed.mkdir()
    source = seed / 'Bookiro.txt'
    source.write_text('Bookiro loopback test.\n'*10000)
    fs = lt.file_storage()
    fs.add_file(source.name, source.stat().st_size)
    builder = lt.create_torrent(fs)
    lt.set_piece_hashes(builder, str(seed))
    torrent = root / 'local.torrent'
    torrent.write_bytes(lt.bencode(builder.generate()))
    peer = lt.session(config)
    params = lt.load_torrent_file(str(torrent))
    params.save_path = str(seed)
    handle = peer.add_torrent(params)
    rows = worker.torrent(str(torrent), root/'download', config, ('127.0.0.1',peer.listen_port()))
    assert len(rows)==1 and Path(rows[0]['key']).read_bytes()==source.read_bytes()
    # A magnet tells nothing until it has the list of files from the other side.
    magnet = lt.make_magnet_uri(handle)
    rows = worker.torrent(magnet, root/'magnet', config, ('127.0.0.1',peer.listen_port()))
    assert len(rows)==1 and Path(rows[0]['key']).read_bytes()==source.read_bytes()
    # Too much for the budget: not a byte is written.
    worker.TORRENT_SIZE = 1000
    try:
        worker.torrent(magnet, root/'refused', config, ('127.0.0.1',peer.listen_port()))
        raise SystemExit('The budget was not kept')
    except ValueError as error:
        assert 'too large' in str(error)
    assert not [file for file in (root/'refused').rglob('*') if file.is_file()]
    print('Loopback transfer and import passed')
