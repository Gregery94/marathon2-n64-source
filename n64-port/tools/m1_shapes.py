#!/usr/bin/env python3
"""
Marathon 1's shapes in Marathon 2's file format, at build time, so the tools
that prepare Marathon 2's (bake_sprites.py, prehalve_shapes.py) and the game's
4 MB loader, which reads a set a piece at a time and streams its sprites, work
for it too. Marathon 1 keeps each set (collection) in a resource, '.256' 128 +
its number, which had to be read whole, up to 545 KB in one piece.

The sets themselves are laid out as Marathon 2's; only the sprites are packed
another way: a line is a list of 16-bit counts, > 0: that many pixels follow,
< 0: that many clear ones, 0: the end. Marathon 2's: where the first and the
last solid pixel are, then all of them between (RenderMain/shapes.cpp's
convert_m1_rle does the same in the game).

usage: m1_shapes.py <Shapes.shps> <out: Marathon 2 format>

The sets are dropped from Shapes.shps afterwards; its pictures stay.
"""
import os, struct, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from map_resources import macbinary, read_fork, strip
from prehalve_shapes import COLUMN_ORDER, NONE, s16, s32

COLLECTIONS = 32


def unpack_line(blob, p, length):
    """a line of a Marathon 1 sprite: its pixels, and where the next one starts"""
    line = bytearray()
    while True:
        n = s16(blob, p); p += 2
        if n == 0:
            break
        if n > 0:
            line += blob[p:p + n]; p += n
        else:
            line += bytes(-n)
    assert len(line) == length, (len(line), length)
    return line, p


def convert(blob):
    """one set, its sprites packed Marathon 2's way"""
    count, table = s16(blob, 26), s32(blob, 28)
    if count <= 0:
        return bytes(blob)
    offs = [s32(blob, table + 4 * i) for i in range(count)]
    out = bytearray(blob[:min(offs)])
    # (the sprites come last: everything before them stays where it was)
    hl, ll = s16(blob, 14), s16(blob, 20)
    before = [s32(blob, 10), table] + [s32(blob, s32(blob, 16) + 4 * i) for i in range(hl)] + [s32(blob, s32(blob, 22) + 4 * i) for i in range(ll)]
    assert max(before) < min(offs)
    for i, off in enumerate(offs):
        w, h, bpr, flags = struct.unpack_from('>hhhh', blob, off)
        rows, length = (w, h) if flags & COLUMN_ORDER else (h, w)
        p = off + 26 + (rows + 1) * 4
        while len(out) % 4:
            out += b'\0'
        struct.pack_into('>i', out, table + 4 * i, len(out))
        out += blob[off:p]
        if bpr != NONE:
            out += blob[p:p + rows * bpr]
            continue
        for _ in range(rows):
            line, p = unpack_line(blob, p, length)
            solid = [k for k, v in enumerate(line) if v]
            first, last = (solid[0], solid[-1] + 1) if solid else (0, 0)
            out += struct.pack('>hh', first, last) + line[first:last]
    struct.pack_into('>i', out, 34, len(out))   # size
    return bytes(out)


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    res, _h, _m = read_fork(macbinary(open(sys.argv[1], 'rb').read())[1])
    out, n = bytearray(COLLECTIONS * 32), 0
    for c in range(COLLECTIONS):
        r = res.get((b'.256', 128 + c))
        blob = convert(r[2]) if r else b''
        # status, flags, offset, length, the 16-bit copy's (none)
        struct.pack_into('>hHiiii', out, c * 32, 0, 0, len(out) if r else -1, len(blob), -1, 0)
        out += blob + bytes(-len(blob) % 4)
        n += r is not None
    open(sys.argv[2], 'wb').write(out)
    print('shapes: %d sets of Marathon 1 in Marathon 2\'s format (%d KB)' % (n, len(out) // 1024))
    strip(sys.argv[1], lambda k: k[0] == b'.256', 'Shapes.shps: %d sets dropped')


if __name__ == '__main__':
    main()
