#!/usr/bin/env python3
"""make_wad.py <iwad> <out.wad> [exit]: the first map with floors that scroll,
and a song that its MUSINFO thing starts where the player does.  With "exit"
every line that did nothing ends the level when it is walked over: what a load
counts of the map, its monsters and items, is in the state from there on."""
import os
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'memory'))
from make_mods import lumps_of, wad  # noqa: E402

FLOOR_SCROLLS, TAG, MUSIC_CHANGER, WALK_EXIT = 251, 777, 14101, 52

lumps = lumps_of(sys.argv[1])
at = [n.rstrip(b'\0') for n, _ in lumps].index(b'E1M1')
level = []
for name, data in lumps[at:at + 11]:
    key, data = name.rstrip(b'\0'), bytearray(data)
    if key == b'THINGS':
        start = next(i for i in range(0, len(data), 10)
                     if struct.unpack_from('<h', data, i + 6)[0] == 1)
        x, y = struct.unpack_from('<hh', data, start)
        data += struct.pack('<hhhhh', x, y, 0, MUSIC_CHANGER, 7)
    elif key == b'LINEDEFS':
        line = next(i for i in range(0, len(data), 14)
                    if not struct.unpack_from('<h', data, i + 6)[0])
        struct.pack_into('<hh', data, line + 6, FLOOR_SCROLLS, TAG)
        for i in range(0, len(data), 14):
            if sys.argv[3:] == ['exit'] and not struct.unpack_from('<h', data, i + 6)[0]:
                struct.pack_into('<h', data, i + 6, WALK_EXIT)
    elif key == b'SECTORS':
        for i in range(24, len(data), 26):
            if not struct.unpack_from('<h', data, i)[0]:
                struct.pack_into('<h', data, i, TAG)
    level.append((name, bytes(data)))
level.append((b'MUSINFO', b'E1M1\n1 D_E1M2\n'))
with open(sys.argv[2], 'wb') as f:
    f.write(wad(b'PWAD', level))
