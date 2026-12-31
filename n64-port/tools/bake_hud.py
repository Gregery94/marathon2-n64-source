#!/usr/bin/env python3
"""
Bake the HUD's shield / oxygen bar for the N64 (read by sdl2-n64/src/sdl_n64.c).

usage: bake_hud.py <images dir: left.png, mid.png, right.png (optional), background.png> <out Hud.n64> [<hud dir: pistolamo.png, pistolamoused.png>]

The pieces are drawn in shades of red only: their brightness is what's kept,
and the game colours it (a palette for each colour: the shield's three
charges, red, yellow and purple, the oxygen's blue, and a dim shell for what's
empty). The bar is put together once, wide: the left end, middle pieces, and
the right end (right.png, or the left end mirrored); then scaled to the HUD's size.

File layout (big-endian): 'N6HD'  u16 width  u16 height
                          width*height bytes of brightness (0-255)
                          width*height bytes of opacity (0-255)
then, if background.png is there (the motion sensor's disc, scaled by the game
to each size it's drawn at):
                          'CMPS'  u16 width  u16 height  width*height*4 bytes RGBA
then, with the hud directory, the weapons' ammo strips (AMMO_STRIPS, in that
order; a missing one is 0x0):
                          'AMMO'  u16 count  u16 0
                          per strip: u16 width  u16 height  u8 vertical  u8 segments
                                     segments * (u16 start, u16 length)
                                     width*height*4 bytes RGBA (full), the same (used)
"""
import os, struct, sys
from PIL import Image

MIDDLES = 8          # middle pieces between the ends (8: 70 px long)
DISC_OPACITY = 0.6    # the motion sensor's circle: how solid (1: not see-through)
HEIGHT = 7           # pixels tall on the 320x240 screen (the pieces are 17)
# the weapons' ammo strips: full, used, height on the HUD, and whether the
# segments are stacked bottom to top (a gauge) instead of left to right.
# The game (sdl_n64.c) knows them by this order.
AMMO_STRIPS = [
    ('pistolamo.png', 'pistolamoused.png', 12, False),      # 0 pistol: 8 rounds
    ('shotgunamo.png', 'shotgunamoused.png', 12, False),    # 1 shotgun: 2 shells
    ('arramo.png', 'arramoused.png', 8, False),             # 2 assault rifle bullets
    ('grenadeamo.png', 'grenadeamoused.png', 10, False),    # 3 assault rifle grenades: 7
    ('spnkramo.png', 'spnkramoused.png', 24, False),        # 4 rocket launcher: 2 rockets
    ('fill.png', 'fillshell.png', 20, True),                # 5 a gauge: fusion pistol, flamethrower, alien weapon
    ('flechette_on.png', 'flechette_off.png', 8, False),    # 6 SMG
]


def premul_resize(im, size):
    """scaled with opacity premultiplied, so soft edges keep their colour; RGBA bytes"""
    r, g, b, a = im.split()
    zero = Image.new('L', im.size, 0)
    prem = Image.merge('RGBA', [Image.composite(c, zero, a) for c in (r, g, b)] + [a]).resize(size, Image.LANCZOS)
    out, px = bytearray(), prem.load()
    for y in range(size[1]):
        for x in range(size[0]):
            rr, gg, bb, aa = px[x, y]
            if aa: rr, gg, bb = (min(255, v * 255 // aa) for v in (rr, gg, bb))
            out += bytes((rr, gg, bb, aa))
    return out


def segments(im, vertical):
    """the runs of columns (or rows, for a gauge: one run) that have something in them"""
    px, w, h = im.load(), im.width, im.height
    if vertical: return [(0, h)]
    cols = [any(px[x, y][3] > 40 for y in range(h)) for x in range(w)]
    out, x = [], 0
    while x < w:
        if cols[x]:
            s0 = x
            while x < w and cols[x]: x += 1
            out.append((s0, x - s0))
        else: x += 1
    return out


def write_ammo(f, hud):
    f.write(b'AMMO' + struct.pack('>HH', len(AMMO_STRIPS), 0))
    for full, used, th, vertical in AMMO_STRIPS:
        pf, pu = os.path.join(hud, full), os.path.join(hud, used)
        if not (os.path.exists(pf) and os.path.exists(pu)):
            f.write(struct.pack('>HHBB', 0, 0, 0, 0))
            continue
        a = Image.open(pf).convert('RGBA'); b = Image.open(pu).convert('RGBA')
        k = th / a.height
        tw = max(1, round(a.width * k))
        segs = segments(a, vertical)
        scaled = [(round(s0 * k), max(1, round((s0 + n) * k) - round(s0 * k))) for s0, n in segs] if not vertical else [(0, th)]
        f.write(struct.pack('>HHBB', tw, th, 1 if vertical else 0, len(scaled)))
        for s0, n in scaled: f.write(struct.pack('>HH', s0, n))
        f.write(premul_resize(a, (tw, th)) + premul_resize(b, (tw, th)))
        print('ammo %s: %dx%d, %d segments' % (full, tw, th, len(scaled)))


def main():
    src, out = sys.argv[1], sys.argv[2]
    def piece(*names):
        for n in names:
            if os.path.exists(os.path.join(src, n)):
                return Image.open(os.path.join(src, n)).convert('RGBA')
        return None
    left = piece('left.png', 'left_shield1x.png')
    mid = piece('mid.png', 'mid_shield1x.png')
    right = piece('right.png', 'right_shield1x.png') or left.transpose(Image.FLIP_LEFT_RIGHT)
    w = left.width + MIDDLES * mid.width + right.width
    h = max(left.height, mid.height)
    bar = Image.new('RGBA', (w, h), (0, 0, 0, 0))
    bar.paste(left, (0, 0))
    for i in range(MIDDLES):
        bar.paste(mid, (left.width + i * mid.width, 0))
    bar.paste(right, (w - right.width, 0))

    # brightness from the red channel, stretched to the full range; scaled with
    # opacity premultiplied, so the see-through edge doesn't darken it
    r, _g, _b, a = bar.split()
    peak = max(r.getextrema()[1], 1)
    bright = r.point(lambda v: min(255, v * 255 // peak))
    pre_full = Image.composite(bright, Image.new('L', bar.size, 0), a)

    def bake(height):
        nw = max(1, round(w * height / h))
        pre = pre_full.resize((nw, height), Image.LANCZOS)
        alpha = a.resize((nw, height), Image.LANCZOS)
        pp, ap = pre.load(), alpha.load()
        bright_out, alpha_out = bytearray(), bytearray()
        for y in range(height):
            for x in range(nw):
                al = ap[x, y]
                bright_out.append(min(255, pp[x, y] * 255 // al) if al else 0)
                alpha_out.append(al)
        return nw, bytes(bright_out) + bytes(alpha_out)

    nw, data = bake(HEIGHT)
    hw, hdata = bake(max(1, HEIGHT // 2))   # half size, scaled from the source: 3-4 players' quarters
    with open(out, 'wb') as f:
        f.write(b'N6HD' + struct.pack('>HH', nw, HEIGHT) + data)
        f.write(b'BARH' + struct.pack('>HH', hw, max(1, HEIGHT // 2)) + hdata)
        disc = os.path.join(src, 'background.png')
        if os.path.exists(disc):
            im = Image.open(disc).convert('RGBA')
            # as solid as the user wants it, whatever the picture is at its most solid
            most = max(1, im.getchannel('A').getextrema()[1])
            im.putalpha(im.getchannel('A').point(lambda a: round(a * 255 * DISC_OPACITY / most)))
            f.write(b'CMPS' + struct.pack('>HH', im.width, im.height) + im.tobytes())
            print('motion sensor disc: %dx%d' % im.size)
        hud = sys.argv[3] if len(sys.argv) > 3 else None
        if hud:
            write_ammo(f, hud)
    print('HUD bar: %dx%d, half %dx%d' % (nw, HEIGHT, hw, max(1, HEIGHT // 2)))


if __name__ == '__main__':
    main()
