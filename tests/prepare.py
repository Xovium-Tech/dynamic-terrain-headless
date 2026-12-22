"""Prepare and reopen a portable dataset, with local files substituting for HTTP."""
import json
from pathlib import Path
import struct
import subprocess as sp
import sys
import tempfile
import zlib

prepare, probe = sys.argv[1:]


def chunk(tag, data):
    return struct.pack('>I', len(data)) + tag + data + struct.pack('>I', zlib.crc32(tag+data))


with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    source = root/'source'
    config = root/'terrain.json'
    template = source.as_uri()+'/{z}/{x}/{y}.png'
    config.write_text(json.dumps(dict(schema=1, origin=dict(latitude=0, longitude=0, altitude=5),
                                      cache='cache', zoom=12, radius=0,
                                      elevation_url=template, imagery_url=template, imagery_extension='png')))
    data = (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>2I5B', 256, 256, 8, 2, 0, 0, 0))
            + chunk(b'IDAT', zlib.compress((b'\x00'+b'\x80\x64\x80'*256)*256)) + chunk(b'IEND', b''))
    for x in range(2047, 2050):
        for y in range(2047, 2050):
            tile = source/'12'/str(x)/f'{y}.png'
            tile.parent.mkdir(parents=True, exist_ok=True)
            tile.write_bytes(data)
    outcome = root/'world'
    cmd = [prepare, config, outcome, '--imagery']
    # Neither fetch from a URL nor create folders unless requested.
    assert sp.run(cmd, timeout=5).returncode == 1
    assert not outcome.exists()
    sp.run([*cmd, '--fetch'], check=True, timeout=10)
    assert len(list(outcome.rglob('*.png'))) == 10
    assert 'file://' not in (outcome/'terrain.json').read_text()
    assert sp.run([*cmd, '--fetch'], timeout=5).returncode == 1
    assert sp.run([prepare, config, root/'cache'/'unsafe', '--fetch'], timeout=5).returncode == 1
    assert not (root/'cache').exists()
    source.rename(root/'unavailable')
    result = sp.check_output([probe, outcome/'terrain.json', '0', '0'], text=True, timeout=5)
    assert ',100.5,0,5,' in result
    sp.run([prepare, outcome/'terrain.json', root/'second'], check=True, timeout=5)
    assert len(list((root/'second').rglob('*.png'))) == 9
