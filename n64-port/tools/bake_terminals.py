#!/usr/bin/env python3
"""Terminal pictures for the N64, shrunk here instead of in the game.

The N64 lays terminals out at 304x224 (screen_drawing.cpp), so most terminal
pictures (about 307x266) are shrunk to fit their box. Doing that in the game
was either lossy (nearest pixel: thin lines vanished) or slow (filtering
every time a page is drawn). Here each picture is shrunk with a bicubic
filter (widened by the shrink factor, so every source pixel counts) to the
exact size the terminal draws it at, for each place it can go:

  side:   left or right of the text (_terminal_left_rect / _right_rect)
  centre: logon, logoff and centred pictures (_terminal_logon_graphic_rect)

Each is made twice: for the 304x224 layout, and for the 576x432 one that
terminals have on a 640x480 screen (8 MB, screen_drawing.cpp's
n64_set_terminal_layout), where the originals keep most of their pixels.

Only the places each picture is actually used are made: the map's terminals
say which (pict pages: side, logon/logoff screens: centre); pictures no
terminal uses are left alone. A picture that already fits a box is stored as it is (the game would draw it
1:1). Each is 8-bit with its own 256 colours, like Chapters.n64. The game
(computer_interface.cpp) looks a picture up by its id and drawn size, so it
never decodes the PICT; those PICTs are then dropped from the map.

usage: bake_terminals.py <map file> <out Terminals.n64> [<list of baked PICT ids>]

Output: 'N6TP', u16 count, then per picture a 20-byte entry:
  u16 id (the terminal's picture number: the PICT resource's id), u16 original width, u16 original height,
  u16 width, u16 height, u16 0, u32 palette offset (256 RGBA5551, big-endian),
  u32 pixel offset (width*height bytes, row by row)
"""
import struct, sys
import numpy as np
from PIL import Image

sys.path.insert(0, __import__('os').path.dirname(__file__))
from bake_chapters import resources, decode_pict, palette5551, unpackbits
from map_resources import macbinary, wads


# screen_drawing.cpp's terminal rectangles {top, left, bottom, right} at
# 640x320, scaled to each layout's size the same way (integer maths)
SRC_W, SRC_H = 640, 320
LAYOUTS = ((304, 224), (576, 432))    # 4 MB (and 8 MB short of memory); 640x480
def scaled(r, size):
    w, h = size
    t, l, b, rt = r
    return (t * h // SRC_H, l * w // SRC_W, b * h // SRC_H, rt * w // SRC_W)
LEFT = [scaled((27, 9, 293, 316), k) for k in LAYOUTS]
RIGHT = [scaled((27, 324, 293, 631), k) for k in LAYOUTS]
CENTRE = [scaled((27, 9, 293, 631), k) for k in LAYOUTS]


def ctrunc(a, b):
    """C integer division (towards zero)"""
    q = abs(a) // abs(b)
    return q if (a >= 0) == (b >= 0) else -q


def drawn_size(w, h, box, centre):
    """display_picture's size for a w x h picture in box (calculate_bounds_for_object)"""
    t, l, b, r = box
    sw, sh = r - l, b - t
    if w <= sw and h <= sh:
        return w, h                    # fits: drawn as it is
    if h - sh >= w - sw:               # height is the limit
        aw = ctrunc(sh * w, h)
        return sw - 2 * ctrunc(sw - aw, 2), sh
    ah = ctrunc(sw * h, w)             # width is
    return sw, sh - 2 * ctrunc(sh - ah, 2)


def placements(path):
    """{picture id: {'side', 'centre'}} from every level's terminals ('term')"""
    d = open(path, 'rb').read()
    mb = macbinary(d)
    use = {}
    for lv in wads(mb[0] if mb else d):
        t = lv.get(b'term')
        at = 0
        while t and at + 10 <= len(t):
            total, _f, _lpp, groups, _fonts = struct.unpack('>hhhhh', t[at:at + 10])
            if total <= 0:
                break
            for g in range(groups):
                flags, typ, perm = struct.unpack('>hhh', t[at + 10 + 12 * g:at + 16 + 12 * g])
                if typ in (0, 13):         # logon, logoff: centred
                    use.setdefault(perm, set()).add('centre')
                elif typ == 12:            # pict: beside the text, or centred
                    use.setdefault(perm, set()).add('centre' if flags & 2 else 'side')
            at += total
    return use


def decode_direct(p):
    """direct-colour PICTs (opcode 0x9A, 32-bit, packType 4: each row packed,
    as planes R, G, B): RGB HxWx3 uint8"""
    i = p.find(b'\x00\x9a', 10)
    if i < 0:
        return None
    j = i + 2 + 4                                  # baseAddr
    row_bytes = struct.unpack_from('>H', p, j)[0] & 0x7FFF
    top, left, bottom, right = struct.unpack_from('>hhhh', p, j + 2)
    pack_type = struct.unpack_from('>H', p, j + 12)[0]
    pixel_size, cmp_count = struct.unpack_from('>HH', p, j + 2 + 8 + 2 + 2 + 4 + 4 + 4 + 2)
    if pixel_size != 32 or pack_type != 4 or cmp_count not in (3, 4):
        return None
    i = j + 46 + 18                                # pixmap, then src/dst rects and mode
    w, h = right - left, bottom - top
    out = np.zeros((h, w, 3), dtype=np.uint8)
    for y in range(h):
        if row_bytes > 250:
            n = struct.unpack_from('>H', p, i)[0]; i += 2
        else:
            n = p[i]; i += 1
        row = unpackbits(p, i, n); i += n
        planes = np.frombuffer(bytes(row[:w * cmp_count]).ljust(w * cmp_count, b'\0'), dtype=np.uint8).reshape(cmp_count, w)
        out[y] = planes[cmp_count - 3:].T
    return out


def shrink(rgb, w, h):
    img = Image.fromarray(rgb, 'RGB')
    if img.size != (w, h):
        img = img.resize((w, h), Image.BICUBIC)   # Pillow widens the filter when shrinking
    q = img.quantize(256, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE)
    pl = q.getpalette()[:768]
    return np.array(q, dtype=np.uint8), np.array(pl + [0] * (768 - len(pl))).reshape(256, 3)


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    res = resources(sys.argv[1])
    use = placements(sys.argv[1])
    entries, blobs, baked = [], [], []
    for (typ, rid), data in sorted(res.items()):
        if typ != 'PICT':
            continue
        where = use.get(rid) if use else {'side', 'centre'}   # terminals name the resource itself
        if not where:
            continue                   # no terminal shows it
        d = decode_pict(data)
        if d is not None:
            rgb = d[1][d[0]].astype(np.uint8)
        else:
            rgb = decode_direct(data)
        if rgb is None:
            print('terminals: PICT %d: unknown format, left to the game' % rid)
            continue
        h, w = rgb.shape[:2]
        sizes = []
        boxes = []
        for n in range(len(LAYOUTS)):
            boxes += ([(LEFT[n], False), (RIGHT[n], False)] if 'side' in where else []) + ([(CENTRE[n], True)] if 'centre' in where else [])
        for box, centre in boxes:
            s = drawn_size(w, h, box, centre)
            if s not in sizes:
                sizes.append(s)
        for sw, sh in sizes:
            if d is not None and (sw, sh) == (w, h):
                p, pl = d                  # drawn 1:1: its own pixels and colours
            else:
                p, pl = shrink(rgb, sw, sh)
            entries.append((rid, w, h, sw, sh, len(blobs)))
            blobs.append((palette5551(pl), p.tobytes()))
        baked.append(rid)
    head = 6 + 20 * len(entries)
    out = bytearray(b'N6TP' + struct.pack('>H', len(entries)))
    body = bytearray()
    for pid, w, h, sw, sh, bi in entries:
        pal, pix = blobs[bi]
        po = head + len(body); body += pal
        xo = head + len(body); body += pix
        out += struct.pack('>HHHHHHII', pid, w, h, sw, sh, 0, po, xo)
    open(sys.argv[2], 'wb').write(out + body)
    kb = sum(len(data) for (t, r), data in res.items() if t == 'PICT' and r in baked) // 1024
    print('terminals: %d pictures, %d sizes, %d KB (the PICTs were %d KB)' % (len(baked), len(entries), len(out + body) // 1024, kb))
    if len(sys.argv) > 3:
        open(sys.argv[3], 'w').write(' '.join('PICT:%d' % r for r in baked) + '\n')


if __name__ == '__main__':
    main()
