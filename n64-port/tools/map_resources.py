#!/usr/bin/env python3
"""
Helpers for the Marathon 2 / Infinity map file (MacBinary: wad data fork plus a
Mac resource fork), used at build time.

  python3 map_resources.py drop <file> TYPE:ID ...
      Drops those resources (e.g. PICT:1100) from any MacBinary file's fork.

  python3 map_resources.py strip <Map.sceA>
      Drops the chapter screens' pictures, colour tables and sounds (ids
      1500-1599, and their 16-bit copies 11500-11599) from the resource fork.
      The N64 build never reads them: tools/bake_chapters.py has already
      turned them into Chapters.n64 and Chapter<id>.wav. Run it after that.

  control_panel_textures(path) -> {(collection, low-level shape)}
      Every texture a control panel can show: the textures of sides marked as
      control panels on any level, plus the panel definitions' active and
      inactive shapes (GameWorld/devices.cpp: shapes 0-4 of the wall
      collections 17-21).
"""
import struct, sys


def macbinary(d):
    if len(d) < 128 or d[0] or d[1] > 63 or d[74] or d[123] > 0x81 or crc(d[:124]) != struct.unpack('>H', d[124:126])[0]:
        return None
    dl, rl = struct.unpack('>II', d[83:91])
    rs = 128 + (dl + 127) // 128 * 128
    return d[128:128 + dl], d[rs:rs + rl]


def crc(b):
    c = 0
    for x in b:
        c ^= x << 8
        for _ in range(8):
            c = ((c << 1) ^ 0x1021) if c & 0x8000 else c << 1
            c &= 0xffff
    return c


def read_fork(r):
    """{(type, id): (attributes, name or None, data)} in file order"""
    do, mo, _dlen, mlen = struct.unpack('>IIII', r[:16])
    m = r[mo:mo + mlen]
    tl, nl = struct.unpack('>HH', m[24:28])
    out = {}
    nt = struct.unpack('>H', m[tl:tl + 2])[0] + 1
    for i in range(nt):
        t, n, ro = struct.unpack('>4sHH', m[tl + 2 + 8 * i:tl + 10 + 8 * i])
        for k in range(n + 1):
            rid, no, ad = struct.unpack('>hhI', m[tl + ro + 12 * k:tl + ro + 12 * k + 8])
            off = do + (ad & 0xffffff)
            ln = struct.unpack('>I', r[off:off + 4])[0]
            name = None
            if no != -1:
                p = nl + no
                name = m[p + 1:p + 1 + m[p]]
            out[(t, rid)] = (ad >> 24, name, r[off + 4:off + 4 + ln])
    return out, r[:16], m[16:24]


def write_fork(res, attrs_hdr):
    data = bytearray()
    types = {}
    for key, (attr, name, blob) in res.items():
        types.setdefault(key[0], []).append((key[1], attr, name, len(data)))
        data += struct.pack('>I', len(blob)) + blob
    names = bytearray()
    tlist = bytearray(struct.pack('>H', len(types) - 1))
    refs = bytearray()
    reflist_base = 2 + 8 * len(types)
    for t, items in types.items():
        tlist += struct.pack('>4sHH', t, len(items) - 1, reflist_base + len(refs))
        for rid, attr, name, off in items:
            no = -1
            if name is not None:
                no = len(names); names += bytes([len(name)]) + name
            refs += struct.pack('>hhII', rid, no, (attr << 24) | off, 0)
    tl = 28
    nl = tl + len(tlist) + len(refs)
    m = bytearray(16) + bytearray(4) + bytearray(2) + attrs_hdr[6:8] + struct.pack('>HH', tl, nl) + tlist + refs + names
    do = 256
    mo = do + len(data)
    hdr = struct.pack('>IIII', do, mo, len(data), len(m))
    m[:16] = hdr
    return hdr + bytes(do - 16) + data + m


def strip(path, dropped=None, what='map: %d chapter resources dropped'):
    """drops resources (by default the chapter screens') from a MacBinary file's resource fork"""
    if dropped is None:
        dropped = lambda k: k[0] in (b'PICT', b'clut', b'snd ') and (1500 <= k[1] < 1600 or 11500 <= k[1] < 11600)
    d = open(path, 'rb').read()
    mb = macbinary(d)
    if not mb:
        print('%s: not MacBinary, left as it is' % path); return
    dfork, rfork = mb
    if not rfork:
        return
    res, _h, mattrs = read_fork(rfork)
    keep = {k: v for k, v in res.items() if not dropped(k)}
    r = write_fork(keep, bytes(16) + mattrs) if keep else b''
    h = bytearray(d[:128])
    struct.pack_into('>II', h, 83, len(dfork), len(r))
    struct.pack_into('>H', h, 124, crc(h[:124]))
    pad = lambda b: b + bytes((-len(b)) % 128)
    open(path, 'wb').write(bytes(h) + pad(dfork) + pad(r))
    print((what + ', %d KB -> %d KB') %
          (len(res) - len(keep), len(d) // 1024, (128 + len(pad(dfork)) + len(pad(r))) // 1024))


def wads(dfork):
    """the tags of every level: [{tag: data}]"""
    dir_off, count, app_size, head, base = struct.unpack('>iHHHH', dfork[72:84])
    # Marathon 1's map leaves these sizes 0: 12-byte tag headers, 8-byte directory entries
    head, base = head or 12, base or 8
    out = []
    for i in range(count):
        e = dir_off + i * (base + app_size)
        start, length = struct.unpack('>ii', dfork[e:e + 8])
        w, tags, at = dfork[start:start + length], {}, 0
        while True:
            tag, nxt, ln = struct.unpack('>4sii', w[at:at + 12])
            tags[tag] = w[at + head:at + head + ln]
            if nxt == 0 or nxt <= at:
                break
            at = nxt
        out.append(tags)
    return out


def control_panel_textures(path):
    d = open(path, 'rb').read()
    mb = macbinary(d)
    dfork = mb[0] if mb else d
    found = {(c, s) for c in range(17, 22) for s in range(5)}
    if path.endswith('.scen'):   # Marathon 1's are in two sets of their own (its Scripts/Marathon.mml)
        found = {(8, s) for s in range(7)} | {(24, s) for s in (0, 1, 2, 3, 5)}
    for tags in wads(dfork):
        sids = tags.get(b'SIDS', b'')
        for o in range(0, len(sids) - 63, 64):
            flags, tex = struct.unpack_from('>H', sids, o + 2)[0], struct.unpack_from('>H', sids, o + 8)[0]
            if flags & 2 and tex != 0xffff:
                found.add(((tex >> 8) & 0x1f, tex & 0xff))
    return found


if __name__ == '__main__':
    if len(sys.argv) == 3 and sys.argv[1] == 'strip':
        strip(sys.argv[2])
    elif len(sys.argv) >= 4 and sys.argv[1] == 'drop':
        # drop <file> TYPE:ID ...  (e.g. PICT:1100): resources nothing reads any more
        ids = set()
        for a in sys.argv[3:]:
            t, n = a.split(':')
            ids.add((t.encode('latin-1').ljust(4)[:4], int(n)))
        strip(sys.argv[2], lambda k: k in ids, sys.argv[2].rsplit('/', 1)[-1] + ': %d resources dropped')
    else:
        print(__doc__); sys.exit(1)
