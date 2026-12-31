#!/usr/bin/env python3
"""
The biggest counts of map data over every level of a map file, for the N64 build's 4 MB mode: the game sets aside room for the
biggest level's map once, on the first level, and every level reuses it
(Files/game_wad.cpp allocate_map_for_counts), so a level change never needs
new unbroken memory for its map.

usage: map_max.py <Map.sceA> <out MapMax.n64>

Output (big-endian): 'N6MX'  u32 endpoints  u32 lines  u32 sides  u32 polygons
A map file this can't read gives no output file: the game then
sizes each level's map for that level, as before.
"""
import os, struct, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import map_resources

# bytes per item in the file: endpoints, lines, sides, polygons
UNITS = ((b'EPNT', 16), (b'LINS', 32), (b'SIDS', 64), (b'POLY', 128))


def main():
    src, out = sys.argv[1], sys.argv[2]
    data = open(src, 'rb').read()
    levels = None
    for skip in (0, 128):   # plain, or with a MacBinary header in front
        try:
            levels = map_resources.wads(data[skip:])
            break
        except Exception as e:
            err = e
    if levels is None:
        e = err
        print('map_max: %s: not read (%s): no MapMax.n64' % (src, e))
        if os.path.exists(out):
            os.remove(out)
        return
    best = [0] * len(UNITS)
    for tags in levels:
        for k, (tag, unit) in enumerate(UNITS):
            best[k] = max(best[k], len(tags.get(tag, b'')) // unit)
    with open(out, 'wb') as f:
        f.write(b'N6MX' + struct.pack('>4I', *best))
    print('map_max: %d levels, biggest: %d endpoints, %d lines, %d sides, %d polygons' % ((len(levels),) + tuple(best)))


if __name__ == '__main__':
    main()
