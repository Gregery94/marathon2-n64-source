#!/usr/bin/env python3
"""Full-size sprite frames for the N64, streamed from the cartridge.

The shapes file keeps sprites at half size (tools/prehalve_shapes.py): all of
a level's enemies at full size wouldn't fit in RAM. Instead, every sprite that
gets halved is also stored here at full size, uncompressed and laid out
exactly as the renderer's sprite textures are (8-bit, row by row on screen,
rows padded to 8 bytes, the collection's own colour numbers, 0 = clear). The
game (RenderMain/Rasterizer_N64.cpp) copies the frames it's drawing straight
from the cartridge into a cache by DMA, no decoding, and draws the halved one
until the copy is in. Each also has a quarter-size copy, for enemies far
away: averaged 4x4 blocks (in effect a mipmap: drawn from the full or half
size, a distant sprite shimmers as it moves, and loads more texture than it
shows). The player's own sprites (collection 6) only get the quarter-size copy:
they're only ever seen in multiplayer, where 8 MB keeps them at half size in
RAM, and 4 MB's Versus streams that copy.
Pickups (collection 7), kept at full size in RAM with 8 MB, only get the
quarter- and half-size copies: 4 MB streams the half-size ones (no pickup
pictures in its RAM). The weapons in hand (collection 1) get a half-size
copy too, also for 4 MB.

usage: bake_sprites.py <in Shapes.shpA, before halving> <out Sprites.n64s> [m1]

Output: 'N6SP', u16 count, u16 0, then per frame a 16-byte entry, sorted by
collection and bitmap:
  u8 collection, u8 size (0: full, 1: quarter), u16 bitmap, u16 width,
  u16 height, u16 row bytes, u16 0, u32 offset (16-byte aligned; row bytes *
  height, padded to 16)
"""
import os, struct, sys
import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from prehalve_shapes import read_bitmap, KEEP_FULL, COLUMN_ORDER, NONE, SELF_LUMINESCENT, s16, s32
# (KEEP_FULL: pickups, kept at full size in RAM: nothing to stream)


NOT_STREAMED = set()           # (the player, 6: only seen in multiplayer: a quarter-size copy only, for 4 MB's Versus)
PLAYER = 6
# Survival's aliens (src/survival_n64.cpp): kept at quarter size in RAM there,
# so they get a half-size ("medium") copy to stream too
SURVIVAL_ALIENS = {2, 5, 8, 9, 10, 11, 12, 14, 15, 16, 31}
# Marathon 1's monsters (its sets have other numbers): for 4 MB, whose closest ones are drawn from this size
M1_MONSTERS = {3, 5, 9, 12, 14, 15, 16, 21, 22, 26, 27, 29}


def frame(bm):
    """an RLE sprite as the renderer's texture (build_sprite): pixels[y][x]"""
    W, H = bm['w'], bm['h']
    stride = (W + 7) & ~7
    px = np.zeros((H, stride), dtype=np.uint8)
    column = bm['flags'] & COLUMN_ORDER
    for j, (first, last, data) in enumerate(bm['runs']):
        if last <= first:
            continue
        run = np.frombuffer(bytes(data), dtype=np.uint8)
        i0, i1 = max(first, 0), min(last, H if column else W)
        if i1 <= i0:
            continue
        seg = run[i0 - first:i1 - first]
        if column:
            if j < W: px[i0:i1, j] = seg
        else:
            if j < H: px[j, i0:i1] = seg
    return W, H, stride, px.tobytes()


def quarter(W, H, stride, px, cols, k=4):
    """k x k blocks of a frame (pixels[y][x], 0 = clear; k 4: quarter size, 2:
    half): the average colour of the solid pixels, as the nearest of the
    collection's colours (glowing colours only for mostly-glowing blocks);
    clear unless half are solid"""
    a = np.frombuffer(px, dtype=np.uint8).reshape(H, stride)[:, :W]
    W4, H4 = (W + k - 1) // k, (H + k - 1) // k
    p = np.zeros((H4 * k, W4 * k), dtype=np.int64)
    p[:H, :W] = a
    n = len(cols)
    p = np.where(p >= n, 0, p)
    rgb = np.array([(r, g, b) for _f, r, g, b in cols], dtype=np.int64)
    lum = np.array([(f & SELF_LUMINESCENT) != 0 for f, _r, _g, _b in cols])
    blk = p.reshape(H4, k, W4, k).transpose(0, 2, 1, 3).reshape(H4, W4, k * k)
    solid = blk != 0
    ns = solid.sum(axis=2)
    avg = (rgb[blk] * solid[..., None]).sum(axis=2) // np.maximum(ns, 1)[..., None]
    glow = (lum[blk] & solid).sum(axis=2) * 2 >= np.maximum(ns, 1)
    live = ns * 2 >= k * k
    out = np.zeros((H4, W4), dtype=np.uint8)
    cand = np.arange(1, n)
    for g in (False, True):
        sel = live & (glow == g)
        if not sel.any():
            continue
        c = cand[lum[1:] == g]
        if len(c) == 0:
            c = cand                                     # none of that kind: any colour
        d = ((avg[sel][:, None, :] - rgb[c][None, :, :]) ** 2).sum(axis=2)
        out[sel] = c[d.argmin(axis=1)]
    stride4 = (W4 + 7) & ~7
    q = np.zeros((H4, stride4), dtype=np.uint8)
    q[:, :W4] = out
    return W4, H4, stride4, q.tobytes()


def colours(blob):
    """the collection's first colour table: [(flags, r, g, b)]"""
    n, clut, off = s16(blob, 6), s16(blob, 8), s32(blob, 10)
    if n <= 1 or clut <= 0:
        return None
    return [(blob[off + 8 * k], struct.unpack_from('>H', blob, off + 8 * k + 2)[0] >> 8,
             struct.unpack_from('>H', blob, off + 8 * k + 4)[0] >> 8, struct.unpack_from('>H', blob, off + 8 * k + 6)[0] >> 8)
            for k in range(n)]


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    monsters = M1_MONSTERS if sys.argv[3:] == ['m1'] else SURVIVAL_ALIENS
    d = open(sys.argv[1], 'rb').read()
    entries, body = [], bytearray()
    for c in range(32):
        off, length = s32(d, c * 32 + 4), s32(d, c * 32 + 8)
        if off <= 0 or length <= 0 or c in NOT_STREAMED:
            continue
        pickups = c in KEEP_FULL   # (kept at full size in RAM with 8 MB: only a quarter-size copy, for 4 MB's streaming)
        player = c == PLAYER       # (8 MB keeps them at half size in RAM: only the quarter-size copy, for 4 MB)
        blob = d[off:off + length]
        cols = colours(blob)
        bm_count, bm_off = s16(blob, 26), s32(blob, 28)
        for bi in range(max(bm_count, 0)):
            bm = read_bitmap(blob, s32(blob, bm_off + 4 * bi))
            # the sprites prehalve_shapes.py halves
            if not (bm['bpr'] == NONE and bm['depth'] == 8 and bm['rows'] >= 16 and bm['row_len'] >= 16):
                continue
            W, H, stride, px = frame(bm)
            if W * H > 160 * 1024:       # (the renderer's limit)
                continue
            if not pickups and not player:
                entries.append((c, 0, bi, W, H, stride, len(body)))
                body += px
                while len(body) % 16:
                    body += b'\0'
            if cols and c != 1 and W >= 8 and H >= 8:   # (not the weapons in hand: always close)
                W4, H4, s4, q = quarter(W, H, stride, px, cols)
                entries.append((c, 1, bi, W4, H4, s4, len(body)))
                body += q
                while len(body) % 16:
                    body += b'\0'
            if cols and not player and (c in monsters or pickups or c == 1) and W >= 8 and H >= 8:   # (pickups and the weapons in hand: 4 MB streams their half-size copies)   # half size: Survival streams these
                W2, H2, s2, q = quarter(W, H, stride, px, cols, 2)
                entries.append((c, 2, bi, W2, H2, s2, len(body)))
                body += q
                while len(body) % 16:
                    body += b'\0'
    head = 8 + 16 * len(entries)
    head += -head % 16
    out = bytearray(b'N6SP' + struct.pack('>HH', len(entries), 0))
    for c, kind, bi, W, H, stride, at in entries:
        out += struct.pack('>BBHHHHHI', c, kind, bi, W, H, stride, 0, head + at)
    out += bytes(head - len(out))
    open(sys.argv[2], 'wb').write(out + body)
    nq = sum(1 for e in entries if e[1] == 1)
    nm = sum(1 for e in entries if e[1] == 2)
    print('sprites: %d full-size, %d quarter-size and %d half-size frames to stream, %d KB' % (len(entries) - nq - nm, nq, nm, (len(out) + len(body)) // 1024))


if __name__ == '__main__':
    main()
