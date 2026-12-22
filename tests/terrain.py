"""Offline black-box tests for Dynamic Terrain schema 1 and Terrarium sampling."""
import csv
import json
import math
from pathlib import Path
import struct
import subprocess as sp
import sys
import tempfile
import zlib

PROBE = Path(sys.argv[1]).resolve()
ZOOM = 15
MID = 1 << (ZOOM - 1)
WIDTH = 2 * math.pi * 6378137 / (2 * MID)


def chunk(tag, data):
    return struct.pack('>I', len(data)) + tag + data + struct.pack('>I', zlib.crc32(tag+data))


def png(x, y, void=False):
    # A continuous ramp across the prime meridian and equator, below sea level.
    rgb = bytearray()
    for row in range(256):
        rgb.append(0)
        start = (32768-20)*256 + 32 + x*256*8 - (y*256+row)*4
        for col in range(256):
            rgb.extend((start+col*8).to_bytes(3, 'big'))
            if void:
                rgb.append(0 if col == row == 100 else 255)
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>2I5B', 256, 256, 8, 6 if void else 2, 0, 0, 0))
            + chunk(b'IDAT', zlib.compress(rgb, 1)) + chunk(b'IEND', b''))


def query(*points, error=None):
    cmd = [PROBE, config, *(str(v) for p in points for v in p)]
    result = sp.run(cmd, capture_output=True, text=True, timeout=10)
    if error:
        assert result.returncode and error in result.stderr, result
        return
    assert result.returncode == 0, result.stderr
    return [{k: float(v) for k, v in row.items()} for row in csv.DictReader(result.stdout.splitlines())]


with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    config = root/'world'/'terrain.json'
    config.parent.mkdir()
    cfg = dict(schema=1, origin=dict(latitude=0, longitude=0, altitude=23.5), zoom=ZOOM,
               radius=2, cache='../tiles',
               elevation_url='https://s3.amazonaws.com/elevation-tiles-prod/terrarium/{z}/{x}/{y}.png')
    config.write_text(json.dumps(cfg))
    source = root/'tiles'/'elevation'/'terrarium_e2a6330801e9398d'/str(ZOOM)
    for dx in range(-2, 10):
        for dy in range(-2, 2):
            path = source/str(MID+dx)/f'{MID+dy}.png'
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(png(dx, dy))

    # Visit more grids than the LRU can hold, then return to the start.
    points = [(0, 0), (.0001, .0001), (-.0001, -.0001), (12, -48), (-14, 53)]
    points += [(0, (i+.25)*WIDTH) for i in range(9)] + [(0, 0)]
    rows = query(*points)
    assert rows[0] == rows[-1] and len(rows) == len(points)
    assert rows[0]['dem_m'] == -20 + (32-4+2)/256
    assert rows[1]['y'] == MID-1 and rows[2]['y'] == MID
    assert rows[1]['x'] == MID and rows[2]['x'] == MID-1
    for (n, e), row in zip(points, rows):
        expected = (8*e + 4*n) / WIDTH
        assert abs(row['up_m'] - expected) < 1e-8, row
        assert abs(row['msl_m'] - (expected+23.5)) < 1e-8
        nn, ne, nd = (row['normal_'+axis] for axis in 'ned')
        assert nd < 0 and abs(nn**2 + ne**2 + nd**2 - 1) < 1e-12
        assert abs(nn/nd - 4/WIDTH) < 1e-9 and abs(ne/nd - 8/WIDTH) < 1e-9
    query((0, 40*WIDTH), error="missing or unreadable")
    query(('nan', 0), error="outside local Mercator")
    # Compact XYZ fallback. Reject corruption instead of consulting other providers.
    target = source/str(MID)/f'{MID}.png'
    compact = root/'tiles'/'17959cc5cb21ed83'/str(ZOOM)/str(MID)/target.name
    compact.parent.mkdir(parents=True)
    target.rename(compact)
    assert query((0, 0))[0] == rows[0]
    target.write_bytes(b'bad')
    query((0, 0), error="invalid Terrarium")
    assert target.read_bytes() == b'bad'
    target.write_bytes(png(0, 0, void=True))
    query((0, 0), error="no-data")
    for change in (dict(schema=2), dict(zoom=31), dict(zoom=12.4), dict(radius=-2),
                   dict(cache=''), dict(origin=None), dict(imagery_extension='../jpg')):
        config.write_text(json.dumps({**cfg, **change}))
        result = sp.run([PROBE, config, '0', '0'], capture_output=True, timeout=5)
        assert result.returncode == 1 and b"Terrarium" not in result.stderr
