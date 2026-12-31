#!/usr/bin/env python3
"""
Bake Aleph One's built-in TrueType fonts into small bitmap font files for the
N64 build (read by sdl2-n64/src/ttf_n64.c).

usage: bake_fonts.py <alephone-master dir> <output dir>

Font ids match the placeholder data in sdl_fonts.cpp ("FNT" + id):
  0 mono (Aleph Sans Mono Bold)   1 Monaco (ProFont AO)
  2 Courier Prime  3 Bold  4 Italic  5 Bold Italic

File layout (big-endian), one file per font and pixel size, fonts/f<id>_<size>.fnt:
  'A1F4'  u8 size  u8 ascent  u8 descent  u8 lineskip  u16 glyph_count
  per glyph (sorted by code): u16 code  i8 xoff  i8 yoff (top, above baseline)
                              u8 w  u8 h  u8 advance  u8 pad  u32 bitmap offset
  bitmaps: 4-bit coverage, two pixels per byte (high nibble first), (w*h+1)/2 bytes per glyph,
           offsets from the start of the bitmap block
"""
import io, os, re, struct, sys
from PIL import Image, ImageDraw, ImageFont
from gothic import Gothic

SIZES = range(5, 25)
CODES = list(range(32, 127)) + [0x2018, 0x2019, 0x201C, 0x201D, 0x2026, 0x2013, 0x2014,
                                0x00A0, 0x00A9, 0x00AE, 0x00B0, 0x2022] \
        + list(range(0xC0, 0x100))   # accented letters (names in the credits, for one)

def header_bytes(path):
    """TTF bytes from one of Aleph One's generated C headers (a byte array)."""
    text = open(path, encoding='latin-1').read()
    body = text[text.index('{') + 1:text.rindex('}')]
    return bytes(int(v, 0) for v in re.findall(r'0[xX][0-9a-fA-F]+|\d+', body))

def bake(ttf, size, mono=False, codes=CODES):
    """mono: draw unsmoothed with the font's hinting (pixel fonts such as
    ProFont, which are designed pixel by pixel): smoothed glyphs turned solid
    later lose strokes (a reads as o, i as l)."""
    font = Gothic(size) if ttf is Gothic else ImageFont.truetype(io.BytesIO(ttf), size)
    ascent, descent = font.getmetrics()
    glyphs, bitmaps = [], bytearray()
    for code in codes:
        ch = chr(code)
        adv = int(round(font.getlength(ch)))
        x0, y0, x1, y1 = font.getbbox(ch, anchor='ls')
        w, h = max(0, x1 - x0), max(0, y1 - y0)
        data = b''
        if w and h and code != 32 and code != 0xA0:
            img = Image.new('L', (w, h), 0)
            d = ImageDraw.Draw(img)
            if mono:
                d.fontmode = '1'
            if ttf is Gothic:
                font.draw(img, (-x0, -y0), ch)
            else:
                d.text((-x0, -y0), ch, font=font, fill=255, anchor='ls')
            px = img.tobytes()
            nib = [(v * 15 + 127) // 255 for v in px] + [0]
            data = bytes((nib[i] << 4) | nib[i + 1] for i in range(0, len(px), 2))
        else:
            w = h = 0
        glyphs.append((code, max(-128, min(127, x0)), max(-128, min(127, -y0)),
                       min(w, 255), min(h, 255), min(adv, 255), len(bitmaps)))
        bitmaps += data
    out = bytearray(b'A1F4')
    out += struct.pack('>BBBBH', size, min(ascent, 255), min(descent, 255),
                       min(ascent + descent, 255), len(glyphs))
    for g in sorted(glyphs):
        out += struct.pack('>HbbBBBxI', *g)
    return bytes(out + bitmaps)

def main():
    a1, outdir = sys.argv[1], sys.argv[2]
    os.makedirs(outdir, exist_ok=True)
    misc = os.path.join(a1, 'Source_Files', 'Misc')
    fonts = [
        open(os.path.join(a1, 'data', 'AlephSansMono-Bold.ttf'), 'rb').read(),
        open(os.path.join(a1, 'data', 'ProFontAO.ttf'), 'rb').read(),
        header_bytes(os.path.join(misc, 'CourierPrime.h')),
        header_bytes(os.path.join(misc, 'CourierPrimeBold.h')),
        header_bytes(os.path.join(misc, 'CourierPrimeItalic.h')),
        header_bytes(os.path.join(misc, 'CourierPrimeBoldItalic.h')),
    ]
    # 6: Bank Gothic Medium, the N64 menu's font (src/menu_n64.cpp), from pictures
    # of its letters (tools/gothic.py); only the sizes the menus use
    sizes = {len(fonts): list(range(8, 17)) + [18, 20, 22, 28]}   # (over 16: the 640x480 menus')
    fonts.append(Gothic)
    total = 0
    for fid, ttf in enumerate(fonts):
        for size in sizes.get(fid, SIZES):
            data = bake(ttf, size, mono=(fid == 1))   # 1: ProFont
            with open(os.path.join(outdir, 'f%d_%d.fnt' % (fid, size)), 'wb') as f:
                f.write(data)
            total += len(data)
    # the Versus menu's RANDOM map: a question mark for the map picture's
    # place there, at 320x240 and 640x480, and a smaller one for its place among all
    # the maps (nothing else is that big: only its glyph)
    for size in (48, 96, 76, 152):
        with open(os.path.join(outdir, 'f6_%d.fnt' % size), 'wb') as f:
            f.write(bake(Gothic, size, codes=[ord('?')]))
    print('baked %d fonts, %d KB' % (len(fonts), total // 1024))

if __name__ == '__main__':
    main()
