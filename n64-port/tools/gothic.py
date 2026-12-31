"""
Bank Gothic, the N64 menus' font, from pictures of its letters (src/fonts/bank-gothic: a picture and a
table for each size), so the font file itself isn't needed. Does what the bakers used of PIL's
ImageFont, and draws the same pixels.
"""
import json, os
import numpy as np
from PIL import Image

DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'src', 'fonts', 'bank-gothic')


class Gothic:
    def __init__(self, size):
        self.size = size
        with open(os.path.join(DIR, '%d.json' % size)) as f:
            t = json.load(f)
        self.sheet = Image.open(os.path.join(DIR, '%d.png' % size)).convert('L')
        self.glyphs, self.kern, self.metrics = t['glyphs'], t['kern'], (t['ascent'], t['descent'])

    def getmetrics(self):
        return self.metrics

    def places(self, text):
        """[(where the pen is, in 1/64 pixels, glyph)], and where it ends"""
        out, pen = [], 0
        for i, c in enumerate(text):
            g = self.glyphs[c]
            if i:
                pen += self.kern.get(text[i - 1] + c, 0)
            out.append((pen, g))
            pen += g[6]
        return out, pen

    def getlength(self, text):
        return self.places(text)[1] / 64

    def getbbox(self, text, anchor='ls'):
        """about the start of the baseline"""
        if len(text) == 1:
            return tuple(self.glyphs[text][7:11])
        at, end = self.places(text)
        ink = [((p + 32 >> 6) + g[2], g[3], (p + 32 >> 6) + g[4], g[5]) for p, g in at if g[4] > g[2]]
        return (min([b[0] for b in ink] + [0]), min([b[1] for b in ink], default=0),
                max([b[2] for b in ink] + [end + 32 >> 6]), max([b[3] for b in ink], default=0))

    def draw(self, im, xy, text):
        """white on an 'L' picture, the baseline's start at xy"""
        for p, (sx, sy, x0, y0, x1, y1, *_rest) in self.places(text)[0]:
            if x1 > x0 and y1 > y0:
                x, y = xy[0] + (p + 32 >> 6) + x0, xy[1] + y0
                box = (x, y, x + x1 - x0, y + y1 - y0)
                a, b = (np.asarray(i, np.uint32) for i in (im.crop(box), self.sheet.crop((sx, sy, sx + x1 - x0, sy + y1 - y0))))
                t = a * b + 128     # (where letters touch: as PIL blends them)
                im.paste(Image.fromarray((a + b - ((t >> 8) + t >> 8)).astype(np.uint8)), box)
