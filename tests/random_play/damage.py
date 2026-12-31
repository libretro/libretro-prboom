#!/usr/bin/env python3
"""A map or a game as a bad download or a bad tool leaves it, told by a seed.

damage.py in.wad out.wad seed map
damage.py in.wad out.wad seed

With a map named, writes it alone to out.wad with a few of its lumps damaged:
cut short, with numbers at their extremes, with records copied, swapped or
gone, with bytes of nothing, or with a lump missing. With none, writes the
whole of in.wad: cut short, with its directory damaged, or with lumps of it
that are, those that the core reads most of all.
The core is to refuse it, or to play it, and never to crash, hang or read what
is not there.
"""
import random
import struct
import sys

PARTS = (b"THINGS LINEDEFS SIDEDEFS VERTEXES SEGS SSECTORS NODES SECTORS REJECT"
         b" BLOCKMAP BEHAVIOR SCRIPTS TEXTMAP ZNODES ENDMAP DIALOGUE LIGHTMAP").split()
RECORD = {b"THINGS": 10, b"LINEDEFS": 14, b"SIDEDEFS": 30, b"VERTEXES": 4,
          b"SEGS": 12, b"SSECTORS": 4, b"NODES": 28, b"SECTORS": 26}
READ_FIRST = (b"TEXTURE1 TEXTURE2 PNAMES PLAYPAL COLORMAP DEHACKED UMAPINFO MAPINFO"
              b" GENMIDI ANIMATED SWITCHES ANIMDEFS SNDINFO SNDSEQ ENDOOM DBIGFONT"
              b" TITLEPIC STBAR").split()
READ_TOO = (b"STCF", b"STTN", b"FONT", b"M_DO", b"D_E1", b"D_IN", b"DEMO")
EXTREMES = (0, 1, 0x7FFF, 0x8000, 0xFFFF, 0xFFFE)


def read_map(path, wanted):
    with open(path, "rb") as f:
        wad = f.read()
    count, at = struct.unpack_from("<ii", wad, 4)
    lumps = []
    for i in range(count):
        pos, size, name = struct.unpack_from("<ii8s", wad, at + 16 * i)
        lumps.append([name.rstrip(b"\0").upper(), bytearray(wad[pos:pos + size])])
    for i in range(count - 1):
        if lumps[i + 1][0] in (b"THINGS", b"TEXTMAP") and wanted == lumps[i][0]:
            end = i + 1
            while end < count and lumps[end][0] in PARTS:
                end += 1
            return lumps[i:end]
    sys.exit("no such map in " + path)


def damage(lumps, r):
    record = dict(RECORD)
    if any(name == b"BEHAVIOR" for name, _ in lumps):
        record[b"THINGS"], record[b"LINEDEFS"] = 20, 16
    whole = [l for l in lumps if l[1]]
    way = r.randrange(5)
    for _ in range(r.choice((1, 1, 2, 4))):
        name, b = r.choice(whole)
        size = record.get(name)
        if way == 0:
            del b[r.randrange(len(b) + 1):]
        elif way in (1, 2) and size:
            for _ in range(r.choice((1, 3, 20))):
                if len(b) >= 2:
                    value = r.choice(EXTREMES + (r.randrange(65536), r.randrange(256)))
                    struct.pack_into("<H", b, r.randrange(len(b) // 2) * 2, value)
        elif way == 3 and size:
            for _ in range(r.choice((1, 5, 20))):
                n = len(b) // size
                if n < 2:
                    break
                x, y = r.randrange(n) * size, r.randrange(n) * size
                one, other = b[x:x + size], b[y:y + size]
                what = r.randrange(3)
                if what == 2:
                    del b[x:x + size]
                else:
                    b[x:x + size] = other
                    if what:
                        b[y:y + size] = one
        else:
            for _ in range(r.choice((1, 4, 30))):
                if b:
                    b[r.randrange(len(b))] = r.randrange(256)
    if r.random() < 0.15:
        lumps.remove(r.choice(whole))


def damage_game(path, out, r):
    with open(path, "rb") as f:
        wad = bytearray(f.read())
    count, at = struct.unpack_from("<ii", wad, 4)
    lumps = [struct.unpack_from("<ii8s", wad, at + 16 * i) for i in range(count)]
    first = [i for i, l in enumerate(lumps)
             if l[2].rstrip(b"\0") in READ_FIRST or l[2][:4] in READ_TOO]
    way = r.random()
    if way < 0.08:
        del wad[r.randrange(len(wad)):]
    elif way < 0.12:
        wad[4 + r.randrange(8)] = r.randrange(256)
    elif way < 0.25:
        for _ in range(r.choice((1, 10, 100))):
            wad[at + r.randrange(16 * count)] = r.randrange(256)
    else:
        for _ in range(r.choice((1, 5, 40, 400))):
            i = r.choice(first) if r.random() < 0.5 else r.randrange(count)
            pos, size, _ = lumps[i]
            what = r.randrange(3)
            if not size:
                continue
            if what == 0:
                struct.pack_into("<i", wad, at + 16 * i + 4, r.randrange(size + 1))
            elif what == 1:
                for _ in range(r.choice((1, 4, 30))):
                    wad[pos + r.randrange(size)] = r.randrange(256)
            elif size > 1:
                for _ in range(r.choice((1, 3, 10))):
                    n = min(size, 64) if r.random() < 0.6 else size
                    struct.pack_into("<H", wad, pos + r.randrange(n // 2) * 2, r.choice(EXTREMES))
    with open(out, "wb") as f:
        f.write(wad)


def main():
    if len(sys.argv) < 5:
        damage_game(sys.argv[1], sys.argv[2], random.Random(int(sys.argv[3])))
        return
    lumps = read_map(sys.argv[1], sys.argv[4].upper().encode())
    damage(lumps, random.Random(int(sys.argv[3])))
    data, names, pos = b"", b"", 12
    for name, b in lumps:
        names += struct.pack("<ii8s", pos, len(b), name)
        data += bytes(b)
        pos += len(b)
    with open(sys.argv[2], "wb") as f:
        f.write(b"PWAD" + struct.pack("<ii", len(lumps), pos) + data + names)


if __name__ == "__main__":
    main()
