#!/usr/bin/env python3
"""A game of a few hundred bytes, for make_discs.py to put on discs."""
import struct
import sys

lumps = [(b'PLAYPAL', bytes(768)), (b'E1M1', b''), (b'THINGS', b'x' * 20)]
data, table = b'', b''
for name, body in lumps:
    table += struct.pack('<ii8s', 12 + len(data), len(body), name)
    data += body
with open(sys.argv[1], 'wb') as f:
    f.write(b'IWAD' + struct.pack('<ii', len(lumps), 12 + len(data)) + data + table)
