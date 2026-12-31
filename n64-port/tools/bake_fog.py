#!/usr/bin/env python3
"""Bake each level's fog colour (Rasterizer_N64.cpp's fog) from its sky.

  bake_fog.py <Shapes.shpA> <Map.sceA> <Fog.n64>

For every level in the map: the landscape (sky) texture its polygons and walls
use most, then that image's rows around the horizon (its middle quarter)
averaged through the collection's first colour table. Worked out here rather
than in the game, where the sky may not be loaded or seen when the fog needs
its colour. A level with no sky gets black.
Twice: from the 8-bit skies (4 MB) and from the full-colour ones that replace
them with 8 MB (Skies.n64 beside the output, tools/prehalve_shapes.py), some of
which are different pictures.

File layout (big-endian): 'N6FG', u16 level count, then per level
u8 has_sky, u8 r, u8 g, u8 b; then the same again for the full-colour skies.
"""
import os
import struct
import sys
from collections import Counter

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from map_resources import macbinary, wads  # noqa: E402

XFER_LANDSCAPE = 9
NONE = -1
COLUMN_ORDER = 0x8000


def s16(b, o): return struct.unpack_from('>h', b, o)[0]
def u16(b, o): return struct.unpack_from('>H', b, o)[0]
def s32(b, o): return struct.unpack_from('>i', b, o)[0]


def level_skies(tags):
    """the landscape shape descriptors a level uses, most used first"""
    c = Counter()
    poly = tags.get(b'POLY', b'')
    for o in range(0, len(poly) - 127, 128):
        if s16(poly, o + 64) == XFER_LANDSCAPE and u16(poly, o + 40) != 0xffff:
            c[u16(poly, o + 40)] += 1      # floor
        if s16(poly, o + 66) == XFER_LANDSCAPE and u16(poly, o + 42) != 0xffff:
            c[u16(poly, o + 42)] += 1      # ceiling
    sids = tags.get(b'SIDS', b'')
    for o in range(0, len(sids) - 63, 64):
        for tex_at, mode_at in ((8, 42), (14, 44), (20, 46)):
            if s16(sids, o + mode_at) == XFER_LANDSCAPE and u16(sids, o + tex_at) != 0xffff:
                c[u16(sids, o + tex_at)] += 1
    return [d for d, _n in c.most_common()]


def collection(shapes, index):
    h = shapes[index * 32:(index + 1) * 32]
    off, length = s32(h, 4), s32(h, 8)
    return shapes[off:off + length] if off > 0 and length > 0 else None


def horizon_colour(blob, low_level):
    """the average colour of a landscape bitmap's middle rows (0..255 rgb), or None"""
    color_count, clut_count, ct_off = s16(blob, 6), s16(blob, 8), s32(blob, 10)
    ll_count, ll_off = s16(blob, 20), s32(blob, 22)
    bm_count, bm_off = s16(blob, 26), s32(blob, 28)
    if color_count <= 1 or clut_count <= 0 or not (0 <= low_level < ll_count):
        return None
    cols = []
    for k in range(color_count):
        _fl, _v, r, g, b = struct.unpack_from('>BBHHH', blob, ct_off + 8 * k)
        cols.append((r >> 8, g >> 8, b >> 8))
    bi = s16(blob, s32(blob, ll_off + 4 * low_level) + 6)
    if not (0 <= bi < bm_count):
        return None
    off = s32(blob, bm_off + 4 * bi)
    w, h, bpr, flags, depth = struct.unpack_from('>hhhhh', blob, off)
    if bpr == NONE or depth != 8:
        return None
    # (a landscape is stored on its side, "columns" that are the panorama's rows)
    rows = w if flags & COLUMN_ORDER else h
    row_len = h if flags & COLUMN_ORDER else w
    p0 = off + 26 + (rows + 1) * 4
    return middle_rows(blob[p0:p0 + rows * bpr], rows, row_len, bpr, cols)


def middle_rows(px, rows, row_len, bpr, cols):
    y0, y1 = rows * 3 // 8, max(rows * 5 // 8, rows * 3 // 8 + 1)
    r = g = b = n = 0
    for y in range(y0, min(y1, rows)):
        for ci in px[y * bpr:y * bpr + row_len:2]:
            if ci < len(cols):
                cr, cg, cb = cols[ci]
                r += cr; g += cg; b += cb; n += 1
    return (r // n, g // n, b // n) if n else None


def full_colour_skies(path):
    """{(collection, bitmap): its horizon's colour} from Skies.n64; none if there isn't one"""
    if not os.path.exists(path):
        return {}
    d = open(path, 'rb').read()
    out, o = {}, 16
    for _ in range(u16(d, 4)):
        size = s32(d, o + 8)
        cols = []
        for k in range(256):
            c = u16(d, o + 16 + 2 * k)
            cols.append(tuple(v << 3 | v >> 2 for v in (c >> 11 & 31, c >> 6 & 31, c >> 1 & 31)))
        out[d[o], u16(d, o + 2)] = middle_rows(d[o + 528:o + 528 + size], size // 512, 512, 512, cols)
        o += 528 + size
    return out


def bitmap_of(blob, low_level):
    ll_count, ll_off = s16(blob, 20), s32(blob, 22)
    return s16(blob, s32(blob, ll_off + 4 * low_level) + 6) if 0 <= low_level < ll_count else NONE


def main():
    shapes_path, map_path, out = sys.argv[1], sys.argv[2], sys.argv[3]
    shapes = open(shapes_path, 'rb').read()
    d = open(map_path, 'rb').read()
    mb = macbinary(d)
    dfork = mb[0] if mb else d
    levels = wads(dfork)
    skies = full_colour_skies(os.path.join(os.path.dirname(out), 'Skies.n64'))
    table, full = [], []
    for tags in levels:
        rgb = rgb_full = None
        for desc in level_skies(tags):
            c = (desc >> 8) & 0x1f
            blob = collection(shapes, c)
            if blob is not None:
                rgb = horizon_colour(blob, desc & 0xff)
            if rgb:
                rgb_full = skies.get((c, bitmap_of(blob, desc & 0xff))) or rgb
                break
        table.append(rgb)
        full.append(rgb_full)
    with open(out, 'wb') as f:
        f.write(b'N6FG' + struct.pack('>H', len(table)))
        for rgb in table + full:
            f.write(struct.pack('>BBBB', 1, *rgb) if rgb else bytes(4))
    print('fog: %d levels, %d with a sky' % (len(table), sum(1 for t in table if t)))


if __name__ == '__main__':
    main()
