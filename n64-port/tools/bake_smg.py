#!/usr/bin/env python3
"""Infinity's SMG for Marathon 2's New Game +, added to its shapes and sounds.

Marathon 2's code (Aleph One's) knows the gun, its magazines and its bullets,
but its data doesn't have their pictures and sounds. Infinity's weapons in hand
(collection 1) are Marathon 2's with the SMG after them, so the new shapes keep
their numbers; so do its pickups (7), where only the first two after Marathon
2's own are the SMG's (its magazine, 24, and the gun, 25). The two sounds have
empty places in Marathon 2's file. Run before the other bakers, which then
treat them as any other.

usage: bake_smg.py <Shapes.shpA> <Sounds.sndA> <Infinity's Shapes.shpA> <Infinity's Sounds.sndA>
(the first two are changed in place)
"""
import os, struct, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from prehalve_shapes import read_bitmap, s16, s32

SHAPES = {1: range(23, 27), 7: range(24, 26)}   # collection: the animations to add
SOUNDS = (30, 31)                               # _snd_smg_firing, _snd_smg_reloading
SOUND_HEADER, SOUND_DEFINITION = 260, 64


class Collection:
    def __init__(self, d, c):
        o, n = s32(d, c * 32 + 4), s32(d, c * 32 + 8)
        self.b = d[o:o + n]
        def table(at):
            return [s32(self.b, s32(self.b, at + 2) + 4 * i) for i in range(s16(self.b, at))]
        self.high, self.low, self.bitmaps = table(14), table(20), table(26)
        ends = sorted(set(self.high + self.low + self.bitmaps + [s32(self.b, a) for a in (10, 16, 22, 28)] + [n]))
        self.end = {a: b for a, b in zip(ends, ends[1:])}

    def colours(self):
        return self.b[s32(self.b, 10):][:8 * s16(self.b, 6) * s16(self.b, 8)]


def pixels(col, i):
    bm = read_bitmap(col.b, col.bitmaps[i])
    return bm['w'], bm['h'], bm['runs'] or col.b[bm['end'] - bm['rows'] * bm['bpr']:bm['end']]


def add_shapes(d, inf, c, animations):
    m, g = Collection(d, c), Collection(inf, c)
    if m.colours() != g.colours() or len(m.high) != animations[0]:
        sys.exit("bake_smg: collection %d isn't as expected" % c)
    # the pictures last (all of the game's are): prehalve_shapes.py can then
    # leave out the full-size ones instead of adding to them
    first = min(m.bitmaps)
    if max(m.high + m.low + [s32(m.b, a) for a in (10, 16, 22, 28)]) > first:
        sys.exit("bake_smg: collection %d's pictures aren't last" % c)
    b = bytearray(m.b[:first])

    def put(data):
        b.extend(bytes(-len(b) % 4))
        b.extend(data)
        return len(b) - len(data)
    lows, bitmaps, own = {}, {}, len(m.bitmaps)
    pictures = [m.b[o:m.end[o]] for o in m.bitmaps]
    for a in animations:
        o = g.high[a]
        shape = bytearray(g.b[o:g.end[o]])
        # (the frames' numbers, after its 88 bytes: one view each)
        views, frames = struct.unpack_from('>hh', shape, 38)
        if views not in (1, 10):
            sys.exit('bake_smg: animation %d has more than one view' % a)
        for k in range(frames):
            low = s16(shape, 88 + 2 * k)
            if low not in lows:
                frame = bytearray(g.b[g.low[low]:g.low[low] + 36])
                bi = s16(frame, 6)
                if bi not in bitmaps:
                    # one Marathon 2 has already (the pistol's, say) is used as it is
                    same = bi < own and pixels(m, bi) == pixels(g, bi)
                    if same:
                        bitmaps[bi] = bi
                    else:
                        bitmaps[bi] = len(pictures)
                        pictures.append(g.b[g.bitmaps[bi]:g.end[g.bitmaps[bi]]])
                struct.pack_into('>h', frame, 6, bitmaps[bi])
                lows[low] = len(m.low)
                m.low.append(put(frame))
            struct.pack_into('>h', shape, 88 + 2 * k, lows[low])
        m.high.append(put(shape))
    table_at = put(bytes(4 * len(pictures)))
    offsets = [put(p) for p in pictures]
    b[table_at:table_at + 4 * len(offsets)] = struct.pack('>%di' % len(offsets), *offsets)
    struct.pack_into('>hi', b, 26, len(offsets), table_at)
    for at, table in ((14, m.high), (20, m.low)):
        struct.pack_into('>hi', b, at, len(table), put(struct.pack('>%di' % len(table), *table)))
    b.extend(bytes(-len(b) % 4))
    struct.pack_into('>i', b, 34, len(b))
    # at the end of the file: prehalve_shapes.py writes it out again without the old one
    struct.pack_into('>ii', d, c * 32 + 4, len(d), len(b))
    d.extend(b)
    return len(b) - len(m.b)


def add_sounds(d, inf):
    sources, count = struct.unpack_from('>hh', d, 8)
    inf_sources, inf_count = struct.unpack_from('>hh', inf, 8)
    if sources != inf_sources:
        sys.exit("bake_smg: the sounds files don't match")
    placed = {}
    for s in range(sources):
        for i in SOUNDS:
            at = SOUND_HEADER + SOUND_DEFINITION * (s * count + i)
            q = SOUND_HEADER + SOUND_DEFINITION * (s * inf_count + i)
            if s16(d, at) != -1:
                sys.exit('bake_smg: sound %d is in use' % i)
            entry = bytearray(inf[q:q + SOUND_DEFINITION])
            group, _single, total = struct.unpack_from('>iii', entry, 20)
            if group not in placed:      # (the reload is one sound for both sources)
                d.extend(bytes(-len(d) % 4))
                placed[group] = len(d)
                d.extend(inf[group:group + total])
            struct.pack_into('>i', entry, 20, placed[group])
            d[at:at + SOUND_DEFINITION] = entry


def main():
    if len(sys.argv) != 5:
        sys.exit(__doc__)
    shapes, sounds, inf_shapes, inf_sounds = (bytearray(open(p, 'rb').read()) for p in sys.argv[1:])
    n = sum(add_shapes(shapes, inf_shapes, c, a) for c, a in SHAPES.items())
    before = len(sounds)
    add_sounds(sounds, inf_sounds)
    open(sys.argv[1], 'wb').write(shapes)
    open(sys.argv[2], 'wb').write(sounds)
    print("SMG: %d KB of Infinity's pictures and %d KB of sounds" % (n // 1024, (len(sounds) - before) // 1024))


main()
