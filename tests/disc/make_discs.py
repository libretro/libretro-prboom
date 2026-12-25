#!/usr/bin/env python3
"""Makes the images tests/disc plays from: a game's CD in the ways one is
kept, and archives of its directory and of its image, all of the same IWAD.

    make_discs.py <iwad> <directory> [name of the IWAD on them]
"""
import lzma
import os
import struct
import sys
import zipfile
import zlib

SECTOR = 2048


def both32(n):
    return struct.pack('<I', n) + struct.pack('>I', n)


def both16(n):
    return struct.pack('<H', n) + struct.pack('>H', n)


def record(name, at, size, directory):
    n = 33 + len(name)
    r = both32(at) + both32(size) + bytes(7) + bytes([2 if directory else 0, 0, 0])
    r = bytes([n + n % 2, 0]) + r + both16(1) + bytes([len(name)]) + name
    return r + bytes(n % 2)


def iso(files):
    """files: {'DIR/NAME.EXT': bytes}, a directory or two deep"""
    dirs = {'': []}
    for path in files:
        parts = path.split('/')
        for i in range(1, len(parts)):
            d = '/'.join(parts[:i])
            if d not in dirs:
                dirs[d] = []
                dirs['/'.join(parts[:i - 1])].append((parts[i - 1], d, True))
        dirs['/'.join(parts[:-1])].append((parts[-1], path, False))
    at, where = 20, {}
    for d in dirs:
        where[d] = at
        at += 2
    for path, data in files.items():
        where[path] = at
        at += (len(data) + SECTOR - 1) // SECTOR
    out = bytearray(at * SECTOR)
    for path, data in files.items():
        out[where[path] * SECTOR:where[path] * SECTOR + len(data)] = data
    for d, entries in dirs.items():
        up = where['/'.join(d.split('/')[:-1])]
        b = record(b'\0', where[d], 2 * SECTOR, True) + record(b'\1', up, 2 * SECTOR, True)
        for name, path, is_dir in sorted(entries):
            r = record((name if is_dir else name + ';1').encode(), where[path],
                       2 * SECTOR if is_dir else len(files[path]), is_dir)
            if len(b) // SECTOR != (len(b) + len(r) - 1) // SECTOR:
                b += bytes(SECTOR - len(b) % SECTOR)
            b += r
        out[where[d] * SECTOR:where[d] * SECTOR + len(b)] = b
    pvd = bytearray(SECTOR)
    pvd[0:7] = b'\1CD001\1'
    pvd[80:88] = both32(at)
    pvd[128:132] = both16(SECTOR)
    pvd[156:190] = record(b'\0', where[''], 2 * SECTOR, True)
    out[16 * SECTOR:17 * SECTOR] = pvd
    out[17 * SECTOR:17 * SECTOR + 7] = b'\xffCD001\1'
    return bytes(out)


def raw(image, mode):
    """all 2352 bytes of each sector"""
    out = bytearray()
    for i in range(0, len(image), SECTOR):
        out += b'\0' + b'\xff' * 10 + b'\0' + bytes([0, 2, 0, mode])
        if mode == 2:
            out += bytes(8) + image[i:i + SECTOR] + bytes(280)
        else:
            out += image[i:i + SECTOR] + bytes(288)
    return bytes(out)


def small_wad(kind, lumps):
    data, table = b'', b''
    for name, body in lumps:
        table += struct.pack('<ii8s', 12 + len(data), len(body), name)
        data += body
    return kind + struct.pack('<ii', len(lumps), 12 + len(data)) + data + table


def rar(files):
    """RAR 5, its files stored"""
    def vint(n):
        out = b''
        while n > 127:
            out += bytes([n & 127 | 128])
            n >>= 7
        return out + bytes([n])

    def block(body):
        body = vint(len(body)) + body
        return struct.pack('<I', zlib.crc32(body)) + body

    out = b'Rar!\x1a\7\1\0' + block(vint(1) + vint(0) + vint(0))
    for name, data in files.items():
        name = name.encode()
        out += block(vint(2) + vint(2) + vint(len(data)) + vint(4) + vint(len(data))
                     + vint(0) + struct.pack('<I', zlib.crc32(data)) + vint(0)
                     + vint(0) + vint(len(name)) + name) + data
    return out + block(vint(5) + vint(0) + vint(0))


def sevenzip(files):
    """7z, its files one after another in one LZMA stream"""
    def num(n):
        if n < 128:
            return bytes([n])
        return b'\xff' + struct.pack('<Q', n)

    names = b''.join(n.encode('utf-16-le') + b'\0\0' for n in files)
    whole = b''.join(files.values())
    how = {'id': lzma.FILTER_LZMA1, 'preset': 0, 'dict_size': 1 << 20,
           'lc': 3, 'lp': 0, 'pb': 2}
    packed = lzma.compress(whole, lzma.FORMAT_RAW, filters=[how])
    header = (b'\1\4' + b'\6\0\1\x09' + num(len(packed)) + b'\0'
              + b'\7\x0b\1\0\1\x23\3\1\1\5\x5d' + struct.pack('<I', 1 << 20)
              + b'\x0c' + num(len(whole)) + b'\0'
              + b'\x08\x0d' + num(len(files)) + b'\x09'
              + b''.join(num(len(d)) for d in list(files.values())[:-1])
              + b'\x0a\1' + b''.join(struct.pack('<I', zlib.crc32(d))
                                      for d in files.values()) + b'\0\0'
              + b'\5' + num(len(files)) + b'\x11' + num(len(names) + 1) + b'\0'
              + names + b'\0\0')
    start = struct.pack('<QQI', len(packed), len(header), zlib.crc32(header))
    return (b'7z\xbc\xaf\x27\x1c\0\4' + struct.pack('<I', zlib.crc32(start))
            + start + packed + header)


def main():
    iwad = open(sys.argv[1], 'rb').read()
    out = sys.argv[2]
    name = sys.argv[3] if len(sys.argv) > 3 else 'DOOM.WAD'
    os.makedirs(out, exist_ok=True)

    def put(path, data):
        with open(os.path.join(out, path), 'wb') as f:
            f.write(data)

    # what a port leaves beside the game, and a game that is not whole
    mode = small_wad(b'PWAD', [(b'STTNUM0', b'x' * 40)])
    bare = small_wad(b'IWAD', [(b'NOTHING', b'x')])
    files = {'AUTORUN.INF': b'[autorun]', 'GAME/' + name: iwad,
             'GAME/MODE16.WAD': mode, 'GAME/A.WAD': bare,
             'GAME/DOCS/README.TXT': b'text' * 900}
    for i in range(80):         # its directory goes over a sector's end
        files['GAME/DATA%03d.BIN' % i] = b'.'
    plain = iso(files)
    put('plain.iso', plain)
    put('raw.iso', raw(plain, 1))
    # (its own name for the file is one it had elsewhere)
    put('mode1.bin', raw(plain, 1))
    put('mode1.cue', b'FILE "D:\\Discs\\Some Name.bin" BINARY\r\n'
        b'  TRACK 01 MODE1/2352\r\n    INDEX 01 00:00:00\r\n')
    put('mode 2 (data).bin', raw(plain, 2))
    put('mode2.cue', b'\xef\xbb\xbfCATALOG 0000000000000\n'
        b'FILE "mode 2 (data).bin" BINARY\n'
        b'  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n')
    # the music first, then two seconds of nothing, then the data
    put('music.bin', bytes(75 * 3 * 2352) + raw(plain, 1))
    put('music.cue', b'FILE music.bin BINARY\n  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n'
        b'  TRACK 02 MODE1/2352\n    INDEX 00 00:01:00\n    INDEX 01 00:03:00\n')
    # (by themselves: with a disc beside it an archive that is not known for a
    # game would still be played, as an add-on to that)
    os.makedirs(os.path.join(out, 'arc'), exist_ok=True)
    for how, level in (('deflated', zipfile.ZIP_DEFLATED), ('stored', zipfile.ZIP_STORED)):
        with zipfile.ZipFile(os.path.join(out, 'arc', how + '.zip'), 'w', level) as z:
            z.writestr('AUTOEXEC.BAT', '@cd GAME\r\n')
            z.writestr('GAME/', '')
            for path, data in files.items():
                z.writestr(path, data)
            z.comment = b'PK\5\6 is not it'
    put('arc/stored.rar', rar(files))
    put('arc/packed.7z', sevenzip(files))
    # an archive of the image, with what comes beside one
    sheet = b'FILE "image.img" BINARY\n TRACK 1 MODE1/2352\n INDEX 1 00:00:00\n'
    clone = {'disc/image.ccd': b'[CloneCD]\nVersion=3\n', 'disc/image.cue': sheet,
             'disc/image.img': raw(plain, 1), 'disc/image.sub': bytes(96 * 40)}
    put('arc/image.rar', rar(clone))
    put('arc/image.7z', sevenzip(clone))
    with zipfile.ZipFile(os.path.join(out, 'arc/image.zip'), 'w', zipfile.ZIP_DEFLATED) as z:
        for path, data in clone.items():
            z.writestr(path, data)
    put('clone.ccd', clone['disc/image.ccd'])
    put('clone.img', raw(plain, 1))
    # Chex Quest's disc: its wad says PWAD, and so does one called doom.wad
    chex = b'PWAD' + iwad[4:]
    put('chex.iso', iso({'CHEX.WAD': chex, 'MACINTOS/' + name: b'PWAD' + bare[4:]}))
    # beside a disc: a mod by itself, and a playlist that names a wad on it
    os.makedirs(os.path.join(out, 'mod'), exist_ok=True)
    put('mod/anything.iso', plain)
    mod = small_wad(b'PWAD', [(b'E1M9', b''), (b'NOTE', b'x')])
    put('mod/mod.wad', mod)
    packed_mod = {'readme.txt': b'a mod', 'mod.wad': mod}
    put('mod/mod.rar', rar(packed_mod))
    put('mod/mod.7z', sevenzip(packed_mod))
    with zipfile.ZipFile(os.path.join(out, 'mod/mod.zip'), 'w', zipfile.ZIP_DEFLATED) as z:
        for path, data in packed_mod.items():
            z.writestr(path, data)
    put('list.m3u', ('plain.iso#%s\nmod/mod.wad\n' % name.lower()).encode())
    put('packed.m3u', ('arc/packed.7z\nmod/mod.rar\n').encode())
    # with no game on it
    put('none.iso', iso({'GAME/MODE16.WAD': mode, 'GAME/A.WAD': bare}))
    put('none.cue', b'FILE "nowhere.bin" BINARY\n TRACK 01 MODE1/2352\n INDEX 01 00:00:00\n')
    # cut short, and its directory damaged
    put('short.iso', plain[:len(plain) // 2])
    hurt = bytearray(plain)
    hurt[20 * SECTOR:24 * SECTOR] = bytes([0x22]) * (4 * SECTOR)
    put('hurt.iso', bytes(hurt))


main()
