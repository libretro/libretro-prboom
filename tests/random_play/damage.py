#!/usr/bin/env python3
"""A map or a game as a bad download or a bad tool leaves it, told by a seed.

damage.py in.wad out.wad seed map
damage.py in.wad out.wad seed
damage.py --mod out.wad seed
damage.py --hub hexen.wad out.wad seed [changed]
damage.py --demo in.wad out.wad seed

With a map named, writes it alone to out.wad with a few of its lumps damaged:
cut short, with numbers at their extremes, with records copied, swapped or
gone, with bytes of nothing, or with a lump missing. With none, writes the
whole of in.wad: cut short, with its directory damaged, or with lumps of it
that are, those that the core reads most of all. --mod writes a mod of the
kind ZDoom plays, a room and all the texts that come with one, and damages the
texts: words gone, twice or elsewhere, numbers there is no room for. --hub has two of
Hexen's maps with many a line that leads to the other one, and "changed" has
one of them with more lines, sides or sectors than that. --demo has the game's
demos, damaged.
The core is to refuse it, or to play it, and never to crash, hang or read what
is not there.
"""
import os
import random
import re
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "memory"))
import make_mods  # noqa: E402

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


NUMBERS = (b"0 -1 1 255 256 32768 -32769 65536 2147483647 -2147483648 4294967295"
           b" 1e30 -0.00001 99999999999999999999 nan").split()
SIGNS = (b"{", b"}", b'"', b"(", b")", b",", b";", b"//", b"/*", b"*/", b":", b"=", b"|",
         b"loop", b"goto", b"\0", b"\\", b"\xe9", b"x" * 8, b"y" * 9, b"z" * 64, b"w" * 5000)

# The texts that make_mods has none of.
TEXTS = (
    (b"ZMAPINFO", b"""map E1M1 "A room" { sky1 = "SKY1", 0.5 cluster = 1 next = "E1M2" music = "D_E1M1"
  nojump par = 30 SpecialAction = "Cyberdemon", "Exit_Normal", 0 }
cluster 1 { flat = "FLOOR4_8" exittext = "It is", "over." }
episode E1M1 { name = "Rooms" key = "r" }
"""),
    (b"LANGUAGE", b"""[enu default]
GOTSTIM = "One" " and two";
HUSTR_E1M1 = "A room";
"""),
    (b"TEXTURES", b"""WallTexture "BRICKS", 64, 128 { XScale 2.0 YScale 2.0
  Patch "WALL00_3", 0, 0 { FlipX Rotate 90 Alpha 0.5 Style Translucent } Patch "WALL00_3", 32, 64 }
Flat "FLOOR4_8", 64, 64 { Patch "WALL00_3", 0, 0 }
"""),
    (b"GLDEFS", b"""pointlight LAMP { color 1.0 0.5 0.2 size 64 offset 0 32 0 }
flickerlight2 FIRE { color 1.0 0.5 0.2 size 48 secondarySize 64 interval 0.1 }
object ZombieMan { frame POSS { light LAMP } frame POSSA { light FIRE } }
brightmap flat FLOOR4_8 { map "FLOOR4_8" iwad }
glow { flats { FLOOR4_8 CEIL3_5 } }
"""),
    (b"DECALDEF", b"""decal Chip1 { pic CHIP1 shade "00 00 00" x-scale 0.5 y-scale 0.5 randomflipx add 1 }
decalgroup Chip { Chip1 10 Chip1 5 }
generator Pistol Chip
"""),
)


def damage_text(b, r):
    if r.random() < 0.1:
        return b[:r.randrange(len(b))]
    words = re.findall(rb'"[^"\n]*"?|[A-Za-z0-9_.$#+-]+|\s+|.', b, re.S)
    at = [i for i, w in enumerate(words) if not w.isspace()]
    numbers = [i for i in at if re.match(rb"[+-]?[0-9.]+$", words[i])]
    for _ in range(r.choice((1, 2, 5, 20, 100))):
        i, what = r.choice(at), r.randrange(8)
        if what < 2 and numbers:
            words[r.choice(numbers)] = r.choice(NUMBERS)
        elif what == 2:
            words[i] = b""
        elif what == 3:
            words[i] += b" " + words[i]
        elif what == 4:
            words[i] = words[r.choice(at)]
        elif what < 7:
            words[i] = r.choice(SIGNS)
        else:
            for k in range(i, min(len(words), i + r.randrange(40))):
                words[k] = b""
    return b"".join(words)


def damaged_mod(r):
    lumps = make_mods.room(b"\0", 8)
    names = [(n, t.encode()) for n, t in make_mods.NAMES] + list(TEXTS)
    # one map text rules out the other: a mod has what it was made for
    left_out = r.choice((b"UMAPINFO", b"ZMAPINFO", b"MAPINFO"))
    lumps += [l for l in names if l[0] != left_out]
    texts = [i for i, l in enumerate(lumps) if l[1] and l[0] not in (b"ZNODES", b"FILL")]
    for i in r.sample(texts, r.choice((1, 1, 2, 4, 8))):
        lumps[i] = (lumps[i][0], damage_text(lumps[i][1], r))
    if r.random() < 0.2:
        i = [l[0] for l in lumps].index(b"ZNODES")
        b = bytearray(lumps[i][1])
        for _ in range(r.choice((1, 4))):
            b[r.randrange(len(b))] = r.choice((0, 1, 4, 127, 128, 255))
        lumps[i] = (b"ZNODES", bytes(b))
    return make_mods.wad(b"PWAD", lumps)


def hub(path, r, changed):
    lumps = []
    second = 2 + r.randrange(4)
    for number, other in ((1, second), (second, 1)):
        level = read_map(path, b"MAP%02d" % number)
        lines = [l for l in level if l[0] == b"LINEDEFS"][0][1]
        for at in range(0, len(lines), 16):
            flags, = struct.unpack_from("<H", lines, at + 4)
            back, = struct.unpack_from("<H", lines, at + 14)
            if back != 0xFFFF and not lines[at + 6] and r.random() < 0.3:
                # again and again, by who walks over it, Teleport_NewMap
                struct.pack_into("<H", lines, at + 4, flags & ~0x1C00 | 0x200)
                lines[at + 6:at + 12] = bytes((74, other, 0, 0, 0, 0))
        lumps.append(level)
    if changed:
        name, size = r.choice(((b"LINEDEFS", 16), (b"SIDEDEFS", 30), (b"SECTORS", 26)))
        b = [l for l in r.choice(lumps) if l[0] == name][0][1]
        b += b[-size:] * r.randrange(1, 50)
    return [l for level in lumps for l in level]


def demos(path, r):
    with open(path, "rb") as f:
        wad = f.read()
    count, at = struct.unpack_from("<ii", wad, 4)
    lumps = []
    for i in range(count):
        pos, size, name = struct.unpack_from("<ii8s", wad, at + 16 * i)
        if name[:4] == b"DEMO" and size > 20:
            b = bytearray(wad[pos:pos + size])
            # who is in it and what is played, as often as not what there is
            # not; and a save, a load or a pause among what was pressed
            for _ in range(r.randrange(4)):
                b[r.randrange(13)] = r.choice((0, 1, 1, 2, 3, 4, 7, 99, 128, 255))
            way = r.randrange(5)
            if way == 0:    # a deathmatch, by all but the first
                b[4], b[8:13] = 1, bytes((1, 0, 1, 1, r.randrange(2)))
            elif way == 1:  # saved on a map there is none of
                b[3], b[16 + 4 * r.randrange(20)] = 99, 130
            elif way == 2:  # soon over, for the next one to be seen
                del b[13 + 4 * 30:]
                size = len(b)
            for _ in range(r.randrange(6)):
                b[13 + r.randrange(min(size - 13, r.choice((40, 400, size))))] = r.choice((129, 130, 131, 134, r.randrange(256)))
            if r.random() < 0.2:
                del b[r.randrange(size):]
            lumps.append((name.rstrip(b"\0"), b))
    return lumps


def main():
    if sys.argv[1] in ("--hub", "--demo"):
        r = random.Random(int(sys.argv[4]))
        lumps = demos(sys.argv[2], r) if sys.argv[1] == "--demo" else hub(sys.argv[2], r, len(sys.argv) > 5)
        with open(sys.argv[3], "wb") as f:
            f.write(make_mods.wad(b"PWAD", lumps))
        return
    if sys.argv[1] == "--mod":
        with open(sys.argv[2], "wb") as f:
            f.write(damaged_mod(random.Random(int(sys.argv[3]))))
        return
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
