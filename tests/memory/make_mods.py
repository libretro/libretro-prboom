#!/usr/bin/env python3
"""make_mods.py <iwad> <directory>: the IWAD and small mods for it, laid out
in ways that have gone wrong."""
import os
import struct
import sys
import zipfile
import zlib


def lumps_of(path):
    data = open(path, 'rb').read()
    count, at = struct.unpack('<ii', data[4:12])
    out = []
    for i in range(count):
        pos, size, name = struct.unpack('<ii8s', data[at + i * 16:at + i * 16 + 16])
        out.append((name, data[pos:pos + size]))
    return out


def wad(kind, lumps, askew=False, extra=()):
    """One of these lumps; askew, with none where a number could be read."""
    body, entries = bytearray(12), []
    for i, (name, data) in enumerate(lumps):
        if askew:
            while len(body) % 4 != 1 + i % 3:
                body.append(0)
        else:
            while len(body) % 4:
                body.append(0)
        entries.append(struct.pack('<ii8s', len(body), len(data), name))
        body += data
    entries += [struct.pack('<ii8s', *e) for e in extra]
    while len(body) % 4:
        body.append(0)
    body[:12] = struct.pack('<4sii', kind, len(entries), len(body))
    return bytes(body) + b''.join(entries)


def deep(level):
    """The map with the nodes of DeePBSP, which have 32-bit numbers."""
    out = []
    for name, data in level:
        key = name.rstrip(b'\0')
        if key == b'SEGS':
            data = b''.join(struct.pack('<ii', *struct.unpack('<HH', data[i:i + 4]))
                            + data[i + 4:i + 12] for i in range(0, len(data), 12))
        elif key == b'SSECTORS':
            data = b''.join(struct.pack('<Hi', *struct.unpack('<HH', data[i:i + 4]))
                            for i in range(0, len(data), 4))
        elif key == b'NODES':
            new = b'xNd4' + bytes(4)
            for i in range(0, len(data), 28):
                new += data[i:i + 24]
                for child in struct.unpack('<HH', data[i + 24:i + 28]):
                    new += struct.pack('<I', child & 0x7fff | (child & 0x8000) << 16)
            data = new
        out.append((name, data))
    return out


def extended(level, packed):
    """The map with the nodes of ZDBSP, as they are or compressed."""
    parts = {n.rstrip(b'\0'): d for n, d in level}
    verts = len(parts[b'VERTEXES']) // 4
    segs, subs, nodes = parts[b'SEGS'], parts[b'SSECTORS'], parts[b'NODES']
    new = struct.pack('<III', verts, 0, len(subs) // 4)
    for i in range(0, len(subs), 4):
        new += struct.pack('<I', struct.unpack('<H', subs[i:i + 2])[0])
    new += struct.pack('<I', len(segs) // 12)
    for i in range(0, len(segs), 12):
        v1, v2, _, line, side, _ = struct.unpack('<HHhHhh', segs[i:i + 12])
        new += struct.pack('<IIHB', v1, v2, line, side)
    new += struct.pack('<I', len(nodes) // 28)
    for i in range(0, len(nodes), 28):
        new += nodes[i:i + 24]
        for child in struct.unpack('<HH', nodes[i + 24:i + 28]):
            new += struct.pack('<I', child & 0x7fff | (child & 0x8000) << 16)
    new = b'ZNOD' + zlib.compress(new) if packed else b'XNOD' + new
    empty = (b'SEGS', b'SSECTORS')
    return [(n, new if n.rstrip(b'\0') == b'NODES'
             else b'' if n.rstrip(b'\0') in empty else d) for n, d in level]


def room(fill, sides=70000, nodes=None):
    """A UDMF map of one room, with a zombie that looks at the player.  It
    has more sides than 16 bits count, of which it uses the last ones, and
    after it, where a map of another format has its REJECT, is `fill`."""
    corners = ((0, 0), (0, 512), (512, 512), (512, 0))
    text = ['namespace = "doom";']
    for x, y in corners:
        text.append('vertex { x = %d.0; y = %d.0; }' % (x, y))
    text.append('sidedef { sector = 0; }\n' * (sides - 4))
    for i in range(4):
        text.append('sidedef { sector = 0; texturemiddle = "STARTAN3"; }')
        text.append('linedef { v1 = %d; v2 = %d; sidefront = %d; blocking = true; }'
                    % (i, (i + 1) % 4, sides - 4 + i))
    text.append('sector { heightfloor = 0; heightceiling = 128; texturefloor = '
                '"FLOOR4_8"; textureceiling = "CEIL3_5"; lightlevel = 192; }')
    skills = ' '.join('skill%d = true;' % i for i in range(1, 6))
    for x, angle, kind in ((64, 0, 1), (400, 180, 3004)):
        text.append('thing { x = %d.0; y = 256.0; angle = %d; type = %d; %s '
                    'single = true; }' % (x, angle, kind, skills))
    if nodes is None:
        nodes = b'XGL3' + struct.pack('<IIII', 4, 0, 1, 4) + struct.pack('<I', 4)
        for i in range(4):
            nodes += struct.pack('<IIIB', i, 0xffffffff, i, 0)
        nodes += struct.pack('<I', 0)
    lumps = [(b'E1M1', b''), (b'TEXTMAP', '\n'.join(text).encode()),
             (b'ZNODES', nodes), (b'ENDMAP', b'')]
    while len(lumps) < 9:
        lumps.append((b'NOTHING%d' % len(lumps), b''))
    return lumps + [(b'FILL', fill * 4096)]


def png(w, h):
    """A truecolour picture, which is kept as it was decoded."""
    def chunk(kind, data):
        return (struct.pack('>I', len(data)) + kind + data
                + struct.pack('>I', zlib.crc32(kind + data)))
    rows = b''.join(b'\0' + bytes(v for x in range(w) for v in (x & 255, y & 255, 128))
                    for y in range(h))
    return (b'\x89PNG\r\n\x1a\n'
            + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0))
            + chunk(b'IDAT', zlib.compress(rows)) + chunk(b'IEND', b''))


# All that a mod can name: none of it is the next game's.
NAMES = (
    (b'UMAPINFO', """MAP E1M1 { levelname = "Mine" episode = "", "My episode", "m"
intertext = "First,", "then second." intertextsecret = "Hush." }
MAP E1M1 { levelname = "Mine again" episode = "", "My other one", "o"
intertext = "First." intertext = "No, this." }
"""),
    (b'MAPINFO', """skill baby { Name = "Mild" }
skill easy { Name = "Medium" }
skill normal { Name = "Hot" }
"""),
    (b'ANIMDEFS', """flat FLOOR4_8
pic 1 tics 8
pic 2 tics 8
texture STARTAN3
pic STARTAN3 tics 8
pic SW1BRN1 tics 8
"""),
    (b'SNDINFO', """mine/sight dspistol
mine/hurt dsitemup
$random mine/any { mine/sight mine/hurt }
"""),
    (b'DECORATE', """ACTOR MyMan : ZombieMan replaces ZombieMan
{
  SeeSound "mine/first"
  PainSound "mine/second"
  DeathSound "mine/any"
  ActiveSound "mine/fourth"
  States
  {
  Spawn:
    QQQQ AB 10 A_Look
    Loop
  }
}
ACTOR MyThing 9900
{
  States
  {
  Spawn:
    WWWW A -1
    Stop
  }
}
"""),
    (b'DEHACKED', """Patch File for DeHackEd v3.0
Doom version = 21
Patch format = 6

Ammo 0 (Bullets)
Max ammo = 77
Per ammo = 3

Weapon 1 (Pistol)
Shooting frame = 30

Misc 0
Initial Health = 55
Initial Bullets = 33

Text 4 4
PUNGPISG
[PARS]
par 1 1 5

[STRINGS]
GOTSTIM = One
GOTSTIM = Two\\nlines

[SPRITES]
TROO = POSS
TROO = SPOS
150 = NEWS

[SOUNDS]
PISTOL = SHOTGN
PISTOL = PUNCH
600 = PISTOL

[MUSIC]
E1M1 = E1M2
E1M1 = E1M3
"""),
)


def main():
    iwad, out = sys.argv[1:]
    os.makedirs(out, exist_ok=True)
    lumps = lumps_of(iwad)
    at = [n.rstrip(b'\0') for n, _ in lumps].index(b'E1M1')
    level = lumps[at:at + 11] + [(b'ZEROES', bytes(4 << 20))]

    def save(name, data):
        with open(os.path.join(out, name), 'wb') as f:
            f.write(data)

    save('straight.wad', wad(b'IWAD', lumps))
    save('askew.wad', wad(b'IWAD', lumps, askew=True))
    save('mod.wad', wad(b'PWAD', level))
    save('mod_askew.wad', wad(b'PWAD', level, askew=True))
    save('mod_deep.wad', wad(b'PWAD', deep(level), askew=True))
    save('xnod.wad', wad(b'PWAD', extended(level, False)))
    save('znod.wad', wad(b'PWAD', extended(level, True), askew=True))
    # lumps that are not in the file, not all in it, and of no size there is
    save('mod_cut.wad', wad(b'PWAD', level, extra=(
        (0x7ffffff0, 4096, b'BEYOND'), (4 << 20, 0x7fffff00, b'TOOLONG'),
        (-4096, 4096, b'BEFORE'), (64, -64, b'NEGATIVE'))))
    # unpacked, larger than the archive it is in
    with zipfile.ZipFile(os.path.join(out, 'mod.pk3'), 'w',
                         zipfile.ZIP_DEFLATED) as z:
        z.writestr('mod.wad', wad(b'PWAD', level, askew=True))
    with zipfile.ZipFile(os.path.join(out, 'mod_stored.pk3'), 'w') as z:
        z.writestr('readme.txt', 'x')
        z.writestr('maps/e1m1.wad', wad(b'PWAD', level))
    # a song that the map names itself
    song = next(d for n, d in lumps if n.rstrip(b'\0') == b'D_E1M1')
    save('song.wad', wad(b'PWAD', level + [(b'D_ITSOWN', song), (b'UMAPINFO',
        b'MAP E1M1 { music = "D_ITSOWN" }')]))
    save('names.wad', wad(b'PWAD', level + [(n, t.encode()) for n, t in NAMES]
                          + [(b'TITLEPIC', png(640, 400))]))
    save('room.wad', wad(b'PWAD', room(b'\0')))
    save('room_fill.wad', wad(b'PWAD', room(b'\xff')))
    # its only episode starts on a map there is none of
    save('gone.wad', wad(b'PWAD', [(b'UMAPINFO', b"""MAP E1M1 { episode = clear }
MAP E9M9 { episode = "", "Gone", "g" }
""")]))
    save('room_bad.wad', wad(b'PWAD', room(b'\0', 8, b'XGL9' + bytes(64))))


if __name__ == "__main__":
    main()
