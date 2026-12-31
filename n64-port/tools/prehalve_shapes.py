#!/usr/bin/env python3
"""
Prepare a Marathon 2 / Infinity shapes file for the N64 build, at build time
instead of on every level load:

  * Sprites (RLE bitmaps) are halved exactly as the game's loader would
    (RenderMain/shapes.cpp: halve_bitmap / n64_average_pixels): each 2x2 block
    becomes the average of its solid pixels as the nearest colour of the
    collection's first colour table, glowing colours standing in only for
    glowing colours, transparent unless at least two pixels are solid. Pickups
    (collection 7) keep their full size; full-size copies of the others are
    streamed while on screen (tools/bake_sprites.py).
    The game is built with N64_PREHALVED_SPRITES so it doesn't halve them again.
  * The 16-bit copies of every collection, unused on the N64, are dropped.
  * Wall textures (square, raw) get their finished RDP textures made here,
    from the full picture, in both sizes the renderer uses: 32x32 and 64x64,
    16 colours (CI4), with the same block averaging and colour choice as
    build_wall in RenderMain/Rasterizer_N64.cpp. They go into a separate file
    (see write_walls); the game only maps their 16 colours to the level's
    palette. The walls themselves are stored halved (64x64), as the loader
    would halve them.

usage: prehalve_shapes.py <in Shapes.shpA> <out Shapes.shpA> [<out walls file> [<map file>]]

With the map file, only control panels' textures get the full-size copy.

The skies' full-colour versions (with 8 MB) go into Skies.n64, beside the
output (see write_skies).
"""
import os, struct, sys
import numpy as np

COLUMN_ORDER = 0x8000
SELF_LUMINESCENT = 0x80
KEEP_FULL = {7}               # items (the weapons in hand are halved too now: their
                              # full-size frames stream from Sprites.n64s while shown)
NONE = -1
N64_HALF = 0x1000             # bitmap flag: a landscape stored at half size (the renderer's size)
HALVE_SKIES = False           # sky panoramas at full size now (512x270): halved, they were blurry


def s16(b, o): return struct.unpack_from('>h', b, o)[0]
def s32(b, o): return struct.unpack_from('>i', b, o)[0]


class Palette:
    def __init__(self, colors):
        self.c = colors              # [(flags, r8, g8, b8)]
        self.cache = {}

    def nearest(self, r, g, b, glowing):
        key = (r >> 3, g >> 3, b >> 3, glowing)
        if key in self.cache:
            return self.cache[key]
        best, bd = 0, 1 << 30
        for pas in (0, 1):
            if best:
                break
            for k in range(1, len(self.c)):
                fl, cr, cg, cb = self.c[k]
                lum = (fl & SELF_LUMINESCENT) != 0
                if (lum == glowing) == (pas == 1):
                    continue
                d = (r - cr) ** 2 + (g - cg) ** 2 + (b - cb) ** 2
                if d < bd:
                    bd, best = d, k
        if best:
            self.cache[key] = best
        return best

    def average(self, px):
        r = g = b = solid = lum = 0
        n = len(self.c)
        for v in px:
            if v <= 0 or v >= n:
                continue
            fl, cr, cg, cb = self.c[v]
            r += cr; g += cg; b += cb
            solid += 1
            if fl & SELF_LUMINESCENT:
                lum += 1
        if solid < 2:
            return 0
        return self.nearest(r // solid, g // solid, b // solid, lum * 2 >= solid)


def read_bitmap(blob, off):
    w, h, bpr, flags, depth = struct.unpack_from('>hhhhh', blob, off)
    extra = blob[off + 10:off + 26]
    rows = w if flags & COLUMN_ORDER else h
    row_len = h if flags & COLUMN_ORDER else w
    p = off + 26 + (rows + 1) * 4
    runs = None
    if bpr == NONE:
        runs = []
        for _ in range(rows):
            first, last = struct.unpack_from('>hh', blob, p)
            runs.append((first, last, blob[p + 4:p + 4 + (last - first)]))
            p += 4 + (last - first)
    else:
        p += rows * bpr
    return dict(w=w, h=h, bpr=bpr, flags=flags, depth=depth, extra=extra,
                rows=rows, row_len=row_len, runs=runs, end=p)


def write_rle(bm, w, h, runs):
    rows = len(runs)
    out = bytearray(struct.pack('>hhhhh', w, h, NONE, bm['flags'], bm['depth']))
    out += bm['extra']
    out += bytes((rows + 1) * 4)
    for first, last, data in runs:
        out += struct.pack('>hh', first, last) + bytes(data)
    return out


def halve(bm, pal):
    rows, nrows, nlen = bm['rows'], bm['rows'] // 2, bm['row_len'] // 2
    runs = bm['runs']
    col = bm['flags'] & COLUMN_ORDER
    nw, nh = (nrows, nlen) if col else (nlen, nrows)
    out_runs = []
    if pal is not None:
        def at(j, i):
            if j >= rows:
                return 0
            first, last, data = runs[j]
            return data[i - first] if first <= i < last else 0
        for r2 in range(nrows):
            a, b = 2 * r2, 2 * r2 + 1
            line = [pal.average((at(a, 2 * i), at(a, 2 * i + 1), at(b, 2 * i), at(b, 2 * i + 1)))
                    for i in range(nlen)]
            nz = [i for i, v in enumerate(line) if v]
            lo, hi = (nz[0], nz[-1] + 1) if nz else (0, 0)
            out_runs.append((lo, hi, bytes(line[lo:hi])))
    else:   # no colours: every other pixel, as the loader does then
        for j in range(0, 2 * nrows, 2):
            first, last, data = runs[j]
            f2, l2 = (first + 1) // 2, (last + 1) // 2
            l2 = min(l2, nlen)
            l2 = max(l2, f2)
            out_runs.append((f2, l2, bytes(data[2 * i - first] for i in range(f2, l2))))
    return write_rle(bm, nw, nh, out_runs)


# ---------------------------------------------------------------- walls

def build_wall(src, N, S, rgb):
    """src: N*N pixel values, column order (src[c*N + y]). rgb: (n, 3) ints,
    the collection's colours (8-bit). Returns (alpha, idx[16], ci4 bytes),
    as build_wall in Rasterizer_N64.cpp."""
    ncolors = len(rgb)
    B = N // S
    a = np.frombuffer(bytes(src), dtype=np.uint8).astype(np.int64).reshape(N, N)   # [c][y]
    a = np.where(a >= ncolors, 0, a)
    # blocks: [tc][sr][B*B]
    blk = a.reshape(S, B, S, B).transpose(0, 2, 1, 3).reshape(S, S, B * B)
    solid = blk != 0
    n = solid.sum(axis=2)
    cols = rgb[blk]                                   # [tc][sr][B*B][3]
    sums = (cols * solid[..., None]).sum(axis=2)
    clear = n * 2 < B * B
    nn = np.where(n == 0, 1, n)
    avg = sums // nn[..., None]                       # [S][S][3]
    count = np.bincount(a[a != 0].ravel(), minlength=ncolors)
    any_clear = bool(clear.any())
    first = 1 if any_clear else 0
    used = [i for i in range(1, ncolors) if count[i]]
    nused = len(used)
    for x in range(nused):                            # same swap sort as the C++
        for y in range(x + 1, nused):
            if count[used[y]] > count[used[x]]:
                used[x], used[y] = used[y], used[x]
    K = min(nused, 16 - first)
    if K == 0:
        K = 1; used = [0]; nused = 1
    m = np.array([rgb[used[k]] for k in range(K)], dtype=np.int64)
    pts = avg.reshape(-1, 3); live = ~clear.reshape(-1)
    for _ in range(4):
        d = ((pts[:, None, :] - m[None, :, :]) ** 2).sum(axis=2)
        best = d.argmin(axis=1)
        for c in range(K):
            sel = live & (best == c)
            cnt = int(sel.sum())
            if cnt:
                m[c] = pts[sel].sum(axis=0) // cnt
    idx = [0] * 16
    urgb = np.array([rgb[u] for u in used], dtype=np.int64)
    p = np.zeros((K, 3), dtype=np.int64)
    for c in range(K):
        d = ((urgb - m[c]) ** 2).sum(axis=1)
        b = used[int(d.argmin())]
        idx[first + c] = b
        p[c] = rgb[b]
    if first:
        idx[0] = 0
    for c in range(first + K, 16):
        idx[c] = idx[first]
    d = ((pts[:, None, :] - p[None, :, :]) ** 2).sum(axis=2)
    assign = np.where(live, first + d.argmin(axis=1), 0).astype(np.uint8).reshape(S, S)
    ci4 = ((assign[:, 0::2] << 4) | assign[:, 1::2]).astype(np.uint8).tobytes()
    return any_clear, idx, ci4


def build_rgba64(src, N, rgb, flags):
    """Full-colour 64x64 version (control panels): RGBA5551, alpha bit = glowing.
    65x65 with the first row and column repeated at the end, so the renderer's
    32x32 quarters (33x33 loaded) filter seamlessly; rows of 68 texels (136
    bytes, 8-byte aligned). Rows are source columns, like the CI4 textures."""
    B = N // 64
    a = np.frombuffer(bytes(src), dtype=np.uint8).astype(np.int64).reshape(N, N)
    a = np.where(a >= len(rgb), 0, a)
    blk = a.reshape(64, B, 64, B).transpose(0, 2, 1, 3).reshape(64, 64, B * B)
    solid = blk != 0
    n = np.maximum(solid.sum(axis=2), 1)
    col = (rgb[blk] * solid[..., None]).sum(axis=2) // n[..., None]
    lum = np.array([(f & SELF_LUMINESCENT) != 0 and int(r) + int(g) + int(b) >= 90
                    for f, (r, g, b) in zip(flags, rgb)])
    glow = (lum[blk] & solid).sum(axis=2) * 2 >= solid.sum(axis=2).clip(min=1)
    glow &= solid.any(axis=2)
    px = ((col[..., 0] >> 3) << 11) | ((col[..., 1] >> 3) << 6) | ((col[..., 2] >> 3) << 1) | glow.astype(np.int64)
    out = np.zeros((65, 68), dtype='>u2')
    out[:64, :64] = px
    out[64, :64] = px[0]
    out[:64, 64] = px[:, 0]
    out[64, 64] = px[0, 0]
    return out.tobytes()


def build_ci8(src, N, ncolors):
    """Full-size 8-bit version (control panels): the collection's own colour
    indices, (N+1)x(N+1) with the first row and column repeated at the end so
    the renderer's 32x32 pieces (33x33 loaded) filter seamlessly; rows of
    N+8 bytes. Rows are source columns, like the other wall textures."""
    a = np.frombuffer(bytes(src), dtype=np.uint8).reshape(N, N)
    a = np.where(a >= ncolors, 0, a).astype(np.uint8)
    out = np.zeros((N + 1, N + 8), dtype=np.uint8)
    out[:N, :N] = a
    out[N, :N] = a[0]
    out[:N, N] = a[:, 0]
    out[N, N] = a[0, 0]
    return out.tobytes()


def glows(src, rgb, flags):
    """at least 2% glowing (self-luminous, not near-black) pixels"""
    a = np.frombuffer(bytes(src), dtype=np.uint8)
    a = a[a < len(rgb)]
    lum = np.array([(f & SELF_LUMINESCENT) != 0 and int(r) + int(g) + int(b) >= 90
                    for f, (r, g, b) in zip(flags, rgb)])
    return int(lum[a].sum()) * 50 >= len(src)


WALLS = []   # (collection, bitmap, flags, idx32, ci32, idx64, ci64)
RGBA = []    # (collection, bitmap, 65x68 RGBA5551)
CI8 = []     # (collection, bitmap, 129x136 collection colour indices): control panels at full size


def process_collection(blob, index):
    ctype = s16(blob, 2)
    color_count, clut_count = s16(blob, 6), s16(blob, 8)
    ct_off = s32(blob, 10)
    hl_count, hl_off = s16(blob, 14), s32(blob, 16)
    ll_count, ll_off = s16(blob, 20), s32(blob, 22)
    bm_count, bm_off = s16(blob, 26), s32(blob, 28)
    if index in KEEP_FULL or bm_count <= 0:
        return bytes(blob), 0
    pal = None
    if color_count > 1 and clut_count > 0:
        cols = []
        for k in range(color_count):
            fl, _v, r, g, b = struct.unpack_from('>BBHHH', blob, ct_off + 8 * k)
            cols.append((fl, r >> 8, g >> 8, b >> 8))
        pal = Palette(cols)
    offs = [s32(blob, bm_off + 4 * i) for i in range(bm_count)]
    # bitmaps shown by control panels: the only ones kept at full size (Walls.ci8)
    panel_bms = {s16(blob, s32(blob, ll_off + 4 * k) + 6) for k in range(ll_count) if (index, k) in PANELS}
    rgb = flags = None
    if pal is not None:
        rgb = np.array([(r, g, b) for _f, r, g, b in pal.c], dtype=np.int64)
        flags = [f for f, _r, _g, _b in pal.c]
    new_bms, halved = [], 0
    for bi, off in enumerate(offs):
        bm = read_bitmap(blob, off)
        is_wall = (bm['bpr'] != NONE and bm['depth'] == 8 and bm['w'] == bm['h'] and bm['w'] in (64, 128)
                   and (bm['flags'] & COLUMN_ORDER) and bm['bpr'] == bm['w'])
        if bm['bpr'] == NONE and bm['depth'] == 8 and bm['rows'] >= 16 and bm['row_len'] >= 16:
            new_bms.append(halve(bm, pal)); halved += 1
        elif is_wall and rgb is not None:
            N = bm['w']
            p0 = off + 26 + (bm['rows'] + 1) * 4
            src = blob[p0:p0 + N * N]
            a32, i32, c32 = build_wall(src, N, 32, rgb)
            a64, i64, c64 = build_wall(src, N, 64, rgb)
            fl = (1 if a32 else 0) | (2 if a64 else 0) | (4 if glows(src, rgb, flags) else 0)
            WALLS.append((index, bi, fl, i32, c32, i64, c64))
            if N != 128:   # full colour 64x64: only for panels with no full-size picture
                RGBA.append((index, bi, build_rgba64(src, N, rgb, flags)))
            if N == 128 and bi in panel_bms:
                CI8.append((index, bi, build_ci8(src, N, len(rgb))))
            if N == 128:   # stored halved, as the loader would (every other pixel)
                half = bytes(src[(2 * j) * N + 2 * i] for j in range(64) for i in range(64))
                out = bytearray(struct.pack('>hhhhh', 64, 64, 64, bm['flags'], bm['depth']))
                out += bm['extra'] + bytes(65 * 4) + half
                new_bms.append(bytes(out)); halved += 1
            else:
                new_bms.append(bytes(blob[off:bm['end']]))
        elif (HALVE_SKIES and bm['bpr'] != NONE and bm['depth'] == 8 and bm['rows'] >= 128 and bm['row_len'] >= 256
              and bm['bpr'] >= bm['row_len']):
            # sky panoramas: the renderer keeps them at half size (every other
            # texel, every other line), so store them that way; the game then
            # never needs one big block for the full-size picture
            rows, ln, bpr = bm['rows'], bm['row_len'], bm['bpr']
            nr, nl = rows // 2, ln // 2
            p0 = off + 26 + (rows + 1) * 4
            half = bytes(blob[p0 + (2 * y) * bpr + 2 * x] for y in range(nr) for x in range(nl))
            col = bm['flags'] & COLUMN_ORDER
            w, h = (nr, nl) if col else (nl, nr)
            out = bytearray(struct.pack('>hhhhh', w, h, nl, bm['flags'] | N64_HALF, bm['depth']))
            out += bm['extra'] + bytes((nr + 1) * 4) + half
            new_bms.append(bytes(out)); halved += 1
        else:
            new_bms.append(bytes(blob[off:bm['end']]))
    # bitmaps are rebuilt after everything else when they all come last;
    # otherwise the new ones are appended (the old ones are then unused)
    first_bm = min(offs)
    others = [ct_off, hl_off + 4 * max(hl_count, 0), ll_off + 4 * max(ll_count, 0), bm_off + 4 * bm_count]
    others += [s32(blob, hl_off + 4 * i) for i in range(max(hl_count, 0))]
    others += [s32(blob, ll_off + 4 * i) for i in range(max(ll_count, 0))]
    cut = first_bm if max(others) <= first_bm else len(blob)
    out = bytearray(blob[:cut])
    while len(out) % 4:
        out += b'\0'
    for i, data in enumerate(new_bms):
        struct.pack_into('>i', out, bm_off + 4 * i, len(out))
        out += data
        while len(out) % 2:
            out += b'\0'
    struct.pack_into('>i', out, 34, len(out))   # size
    return bytes(out), halved


def write_walls(path):
    """'N64W', u16 count; then per wall texture: u8 collection, u8 0,
    u16 bitmap, u8 flags (1: 32x32 has see-through texels, 2: 64x64 has,
    4: glowing), u8 0, 16 colour values (the collection's) for 32x32, 16 for
    64x64, 32x32 CI4 (512 bytes, a row per source column), 64x64 CI4 (2048)"""
    out = bytearray(b'N64W' + struct.pack('>H', len(WALLS)))
    for c, b, fl, i32, c32, i64, c64 in WALLS:
        out += struct.pack('>BBHBB', c, 0, b, fl, 0) + bytes(i32) + bytes(i64) + c32 + c64
    open(path, 'wb').write(out)
    # full-colour versions for control panels: same file name, ".rgb" in place
    # of the extension; 'N6RG', u16 count, then u8 collection, u8 0, u16
    # bitmap, 65 rows x 136 bytes
    out = bytearray(b'N6RG' + struct.pack('>H', len(RGBA)))
    for c, b, data in RGBA:
        out += struct.pack('>BBH', c, 0, b) + data
    if RGBA:
        open(path.rsplit('.', 1)[0] + '.rgb', 'wb').write(out)
    # control panels at full size: ".ci8"; 'N6C8', u16 count, then u8
    # collection, u8 0, u16 bitmap, 129 rows x 136 bytes of colour indices
    out = bytearray(b'N6C8' + struct.pack('>H', len(CI8)))
    for c, b, data in CI8:
        out += struct.pack('>BBH', c, 0, b) + data
    open(path.rsplit('.', 1)[0] + '.ci8', 'wb').write(out)


# ---------------------------------------------------------------- skies

SKIES = []   # (collection, bitmap, offset of the 8-bit pixels in the new file, 256 RGBA5551, pixels)


def to5(a):
    """8-bit colour values to the nearest 5-bit ones (given as 8 bits)"""
    l = (a * 31 + 127) // 255
    return (l << 3) | (l >> 2)


def sky_palette(own, half):
    """256 colours the RDP can show (5 bits each): the artist's own and black,
    then, in the places rounding freed, whichever colour of the picture is
    farthest from them all"""
    pal = np.unique(np.vstack([to5(own), [[0, 0, 0]]]), axis=0)[:256]
    px = half.reshape(-1, 3) * 31 / 255
    steps = np.concatenate([np.floor(px), np.minimum(31, np.ceil(px))]).astype(np.int64)
    cand = np.unique((steps << 3) | (steps >> 2), axis=0)
    dist = np.full(len(cand), 1 << 30, dtype=np.int64)
    for c in pal:
        dist = np.minimum(dist, ((cand - c) ** 2).sum(axis=1))
    while len(pal) < 256 and dist.max() > 0:
        c = cand[dist.argmax()]
        pal = np.vstack([pal, c])
        dist = np.minimum(dist, ((cand - c) ** 2).sum(axis=1))
    return np.vstack([pal, np.repeat(pal[-1:], 256 - len(pal), axis=0)])


def sky_dither(half, pal, wrap=64):
    """Floyd-Steinberg onto the palette; the panorama goes round, so some of
    each end is put beside the other and cut off after (no seam)"""
    from PIL import Image
    t = np.concatenate([half[:, -wrap:], half, half[:, :wrap]], axis=1)
    p = Image.new('P', (1, 1))
    p.putpalette([int(v) for c in pal for v in c])
    im = Image.fromarray(np.round(t).clip(0, 255).astype(np.uint8))
    return np.asarray(im.quantize(palette=p, dither=Image.Dither.FLOYDSTEINBERG))[:, wrap:-wrap]


def read_sky(blob, index):
    """one bitmap of a landscape collection: offset of its pixels in the blob,
    the pixels (a line of the panorama per row) and the colours"""
    color_count, ct_off, bm_off = s16(blob, 6), s32(blob, 10), s32(blob, 28)
    colors = np.zeros((256, 3), dtype=np.int64)
    for k in range(color_count):
        colors[k] = [v >> 8 for v in struct.unpack_from('>HHH', blob, ct_off + 8 * k + 2)]
    off = s32(blob, bm_off + 4 * index)
    bm = read_bitmap(blob, off)
    assert bm['flags'] & COLUMN_ORDER and bm['depth'] == 8 and bm['bpr'] == bm['row_len']
    p = off + 26 + (bm['rows'] + 1) * 4
    px = np.frombuffer(bytes(blob[p:p + bm['rows'] * bm['bpr']]), dtype=np.uint8).reshape(bm['rows'], bm['bpr'])
    return p, px, colors


def build_skies(collection, blob8, blob16, at):
    """blob8: the collection as written to the new file, at offset 'at'.
    The 16-bit copy's picture is twice the size each way, with its own colours:
    averaged down to the 8-bit one's size, it takes its place with 8 MB."""
    for bi in range(s16(blob8, 26)):
        p, px8, _ = read_sky(blob8, bi)
        _, px16, own = read_sky(blob16, bi)
        h, w = px8.shape
        assert px8.shape == (270, 512) and px16.shape == (2 * h, 2 * w)
        half = own[px16].astype(float).reshape(h, 2, w, 2, 3).mean(axis=(1, 3))
        pal = sky_palette(own[np.unique(px16)], half)
        rgba = ((pal[:, 0] >> 3) << 11) | ((pal[:, 1] >> 3) << 6) | ((pal[:, 2] >> 3) << 1) | 1
        SKIES.append((collection, bi, at + p, rgba.astype('>u2').tobytes(), sky_dither(half, pal).tobytes()))


def write_skies(path):
    """'N6SK', u16 count, zeros to 16 bytes; then per sky: u8 collection, u8 0,
    u16 bitmap, u32 where its 8-bit pixels are in the shapes file, u32 their
    size, u32 0, 256 RGBA5551 colours, the full-colour pixels (same size)"""
    out = bytearray(b'N6SK' + struct.pack('>H', len(SKIES)) + bytes(10))
    for c, b, at, colors, pixels in SKIES:
        out += struct.pack('>BBHIII', c, 0, b, at, len(pixels), 0) + colors + pixels
    open(path, 'wb').write(out)


PANELS = set()   # (collection, low-level shape) a control panel can show (tools/map_resources.py)


def main():
    global PANELS
    src, dst = sys.argv[1], sys.argv[2]
    if len(sys.argv) > 4:
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        from map_resources import control_panel_textures
        PANELS = control_panel_textures(sys.argv[4])
    d = open(src, 'rb').read()
    headers = [bytearray(d[i * 32:(i + 1) * 32]) for i in range(32)]
    out = bytearray(32 * 32)
    total_halved = 0
    for i, h in enumerate(headers):
        off, length = s32(h, 4), s32(h, 8)
        if off > 0 and length > 0:
            blob, n = process_collection(d[off:off + length], i)
            total_halved += n
            off16, length16 = s32(h, 12), s32(h, 16)
            if 27 <= i <= 30 and off16 > 0 and length16 > 0:
                build_skies(i, blob, d[off16:off16 + length16], len(out))
            struct.pack_into('>ii', h, 4, len(out), len(blob))
            out += blob
            while len(out) % 4:
                out += b'\0'
        struct.pack_into('>ii', h, 12, -1, 0)    # no 16-bit copy
        out[i * 32:(i + 1) * 32] = h
    open(dst, 'wb').write(out)
    write_skies(os.path.join(os.path.dirname(dst), 'Skies.n64'))
    print('skies: %d in full colour' % len(SKIES))
    print('shapes: %d bitmaps pre-halved, %d KB -> %d KB' % (total_halved, len(d) // 1024, len(out) // 1024))
    if len(sys.argv) > 3:
        write_walls(sys.argv[3])
        print('walls: %d textures prebuilt (%d KB)' % (len(WALLS), (len(WALLS) * 2598) // 1024))
        print('walls: %d control panels at full size, %d full-colour' % (len(CI8), len(RGBA)))


if __name__ == '__main__':
    main()
