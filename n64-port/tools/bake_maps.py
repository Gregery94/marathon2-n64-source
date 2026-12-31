#!/usr/bin/env python3
"""Multiplayer levels from another game, added after Marathon 2's own.

Return to Waldo and Mars Needs Women (Infinity's versions of Marathon 1's), the
user's wish. Infinity's levels are in the format of Marathon 2's, so one is
copied as it is, but for its walls: Marathon 2 has others under the same
numbers, some of them loud next to each other, so LEVELS says which of Marathon
2's go where. Run before the other bakers, which then treat it as any other.

usage: bake_maps.py <Map.sceA> <Infinity's Map.sceA>
(the first is changed in place; its checksum isn't, so saved games still fit)
"""
import os, struct, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import map_resources as mr

# level: {(w)all, (f)loor or (c)eiling and number there: number in Marathon 2}; the others stay
LEVELS = {
    'Return to Waldo': {'w0d': 0x12, 'w08': 0x15, 'w07': 0x15, 'f1c': 0x14, 'f0e': 0x14, 'c0e': 0x14, 'f0b': 0x14, 'f0d': 0x17, 'c0d': 0x17, 'c06': 0x14, 'w16': 0x15},
}
# levels with walls Marathon 2 doesn't have at all, moved to another set: from and to (the collection), and its number in the
# level's header. Its switches and terminals are 11 to a set, in the sets' order (GameWorld/devices.cpp; jjaro's come last)
SETS = {'Mars Needs Women': (20, 21, 4, 32 - 43)}
LEVELS['Mars Needs Women'] = {   # Infinity's jjaro walls to the Pfhor ship's, put together as Sorry Don't Make It So's are
    'w05': 0x0f, 'w06': 0x15, 'w07': 0x08, 'w08': 0x08, 'w0a': 0x15, 'w0b': 0x1d, 'w11': 0x0c, 'w12': 0x0f, 'w13': 0x08, 'w14': 0x0a, 'w15': 0x07, 'w17': 0x16, 'w19': 0x1d, 'w1d': 0x17, 'w1e': 0x1b, 'w20': 0x0a,
    'f06': 0x14, 'f0b': 0x11, 'f12': 0x09, 'f13': 0x11, 'f14': 0x14, 'f17': 0x16, 'f1a': 0x09, 'f22': 0x11,
    'c07': 0x0a, 'c0b': 0x19, 'c12': 0x19, 'c13': 0x19, 'c14': 0x14, 'c17': 0x16, 'c1a': 0x19, 'c22': 0x19}
PHYSICS = (b'MNpx', b'FXpx', b'PRpx', b'PXpx', b'WPpx')   # a level's own: left out, it plays as the others do
ITEMS_PLACED = 64 * 12          # 'plac': how many of each item there are, then of each alien
SIDE, POLYGON = 64, 128
SIDE_TEXTURES = (8, 14, 20)     # in a side: the primary, secondary and transparent ones
FLOOR, CEILING = 40, 42         # in a polygon
SIDE_FLAGS, PANEL = 2, 38       # in a side: 2 in its flags, it's a control panel, and which


def retexture(data, size, places, walls, moved=None):
    data = bytearray(data)
    for at in range(0, len(data), size):
        for kind, o in places:
            v = struct.unpack_from('>H', data, at + o)[0]
            if v == 0xffff or moved and v >> 8 & 31 != moved[0]:   # (none, or the sky)
                continue
            new = walls.get('%s%02x' % (kind, v & 255), v & 255)
            struct.pack_into('>H', data, at + o, (moved[1] << 8 if moved else v & 0xff00) | new)
    return bytes(data)


def level(tags, walls, moved=None):
    """the level's tags with other walls"""
    tags = {t: d for t, d in tags.items() if t not in PHYSICS}
    tags[b'SIDS'] = retexture(tags[b'SIDS'], SIDE, [('w', o) for o in SIDE_TEXTURES], walls, moved)
    tags[b'POLY'] = retexture(tags[b'POLY'], POLYGON, [('f', FLOOR), ('c', CEILING)], walls, moved)
    # (never there in Versus, but their pictures and sounds would be loaded: Mars Needs Women had seven kinds, and
    # without the Expansion Pak stalled for lack of memory)
    tags[b'plac'] = tags[b'plac'][:ITEMS_PLACED] + bytes(len(tags[b'plac']) - ITEMS_PLACED)
    if moved:
        tags[b'Minf'] = struct.pack('>h', moved[2]) + tags[b'Minf'][2:]
        sides = bytearray(tags[b'SIDS'])
        for at in range(0, len(sides), SIDE):
            if struct.unpack_from('>H', sides, at + SIDE_FLAGS)[0] & 2:
                struct.pack_into('>h', sides, at + PANEL, struct.unpack_from('>h', sides, at + PANEL)[0] + moved[3])
        tags[b'SIDS'] = bytes(sides)
    return tags


def added(levels):
    """another game's levels (map_resources.wads): the ones to add, in order, with their walls"""
    name = lambda t: t[b'Minf'][18:84].split(b'\0')[0].decode('mac_roman')
    return [level(t, LEVELS[n], SETS.get(n)) for n in LEVELS for t in levels if name(t) == n]


def main():
    path, other = sys.argv[1:3]
    d = open(path, 'rb').read()
    fork, resources = mr.macbinary(d)
    theirs = mr.macbinary(open(other, 'rb').read())[0]
    at, count, app, head, base = struct.unpack('>iHHHH', fork[72:84])
    t_at, t_count, t_app, _, t_base = struct.unpack('>iHHHH', theirs[72:84])
    assert (app, base) == (t_app, t_base) == (74, 10) and at + count * (base + app) == len(fork)
    levels = mr.wads(theirs)
    body, directory = bytearray(fork[:at]), bytearray(fork[at:])
    for name, walls in LEVELS.items():
        found = []
        for i in range(t_count):
            info = theirs[t_at + i * (base + app) + base:][:app]
            if info[8:74].split(b'\0')[0].decode('mac_roman') == name:
                found.append((i, info))
        assert len(found) == 1, name
        i, info = found[0]
        start, tags = len(body), level(levels[i], walls, SETS.get(name))
        for k, (tag, data) in enumerate(tags.items()):
            here = len(body) - start
            body += struct.pack('>4sii', tag, here + head + len(data) if k < len(tags) - 1 else 0, len(data)) + bytes(head - 12) + data
        directory += struct.pack('>iih', start, len(body) - start, count) + info
        count += 1
    struct.pack_into('>iH', body, 72, len(body), count)
    fork = bytes(body + directory)
    h = bytearray(d[:128])
    struct.pack_into('>I', h, 83, len(fork))
    struct.pack_into('>H', h, 124, mr.crc(h[:124]))
    pad = lambda b: b + bytes(-len(b) % 128)
    open(path, 'wb').write(bytes(h) + pad(fork) + pad(resources))
    print('map: %s added' % ', '.join(LEVELS))


if __name__ == '__main__':
    main()
