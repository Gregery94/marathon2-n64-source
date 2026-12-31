#!/usr/bin/env python3
"""Marathon 1's menu background: stars only, no clouds (the user's choice, 2026-12-26).
Always the same ones. Run by hand, its pictures are kept:

  make_stars.py src/images/m1/menu     (writes Space_large.png and Space_new.png)
"""
import os, sys
import numpy as np
from PIL import Image

N = 832     # the 640x480 menu's; the 320x240 one's is half
rng = np.random.default_rng(1994)
TINTS = np.array([(1, 1, 1), (.75, .86, 1), (.6, .76, 1), (1, .93, .8), (1, .82, .66)])


def stars(count, low, high, size, glow=0.):
    """soft round dots, none cut off at the edge; few bright ones, many faint"""
    im = np.zeros((N, N, 3))
    r = int(size * 4 + glow * 3 + 2)
    yy, xx = np.mgrid[-r:r + 1, -r:r + 1]
    for _ in range(count):
        x, y = rng.uniform(r + 1, N - r - 2, 2)
        d2 = (xx - x % 1) ** 2 + (yy - y % 1) ** 2
        dot = np.exp(-d2 / (2 * size * size)) + (.22 * np.exp(-d2 / (2 * glow * glow)) if glow else 0)
        light = low + (high - low) * rng.random() ** 3
        c = TINTS[rng.choice(5, p=(.4, .25, .15, .12, .08))]
        im[int(y) - r:int(y) + r + 1, int(x) - r:int(x) + r + 1] += dot[..., None] * light * c
    return im


sky = stars(1500, 25, 110, .55) + stars(420, 70, 230, .75) + stars(60, 170, 255, 1.05, 3.) + stars(9, 235, 255, 1.5, 6.)
big = Image.fromarray(np.clip(sky, 0, 255).astype('uint8'))
small = np.array(big.resize((N // 2, N // 2), Image.BOX)).astype(float) * 1.7    # (halved, a small star is a quarter as bright)
big.save(os.path.join(sys.argv[1], 'Space_large.png'), optimize=True)
Image.fromarray(np.clip(small, 0, 255).astype('uint8')).save(os.path.join(sys.argv[1], 'Space_new.png'), optimize=True)
