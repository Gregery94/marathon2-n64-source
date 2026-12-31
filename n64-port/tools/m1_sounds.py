#!/usr/bin/env python3
"""
Marathon 1's sounds in Marathon 2's file format, at build time, as m1_shapes.py
does its shapes: Marathon 1 keeps each in a resource, 'snd ' and its number,
which was read whole into memory of its own before it was copied (on 4 MB there
wasn't always a piece that big free: no first level). In this format they're
read straight into place, at half rate (prehalve_sounds.py), and 4 MB packs them.

Marathon 1's code asks for a sound by its resource's number, so that's each
definition's sound code here, in order (SoundFile.cpp's M2SoundFile looks for it
there). The rest of a definition is what M1SoundFile::GetSoundDefinition makes
up: loud, and with as many takes as there are resources numbered on from it.

usage: m1_sounds.py <Sounds.sndz> <out: Marathon 2 format>
"""
import os, struct, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from map_resources import macbinary, read_fork

HEADER, DEFINITION = 260, 64
TAKES = 5
LOUD = 2
BUFFER_COMMAND = 0x8051


def sound(res):
    """a resource's sound: its header (22 bytes) and samples"""
    fmt, n = struct.unpack_from('>hh', res, 0)
    p = 4 + 6 * n if fmt == 1 else 4
    for k in range(struct.unpack_from('>h', res, p)[0]):
        command, _, at = struct.unpack_from('>Hhi', res, p + 2 + 8 * k)
        if command == BUFFER_COMMAND:
            length, = struct.unpack_from('>i', res, at + 4)
            assert res[at + 20] == 0 and at + 22 + length <= len(res)   # (the standard header, 8 bits: all of Marathon 1's)
            return bytes(res[at:at + 22 + length])
    raise ValueError('no sound in the resource')


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    res, _h, _m = read_fork(macbinary(open(sys.argv[1], 'rb').read())[1])
    ids = sorted(i for t, i in res if t == b'snd ')
    data, at = bytearray(), {}
    start = HEADER + DEFINITION * len(ids)
    for i in ids:
        at[i] = start + len(data)
        s = sound(res[(b'snd ', i)][2])
        data += s + bytes(-len(s) % 4)
    out = bytearray(struct.pack('>i4shh', 1, b'snd2', 1, len(ids)))
    out += bytes(HEADER - len(out))
    for i in ids:
        takes = 1
        while takes < TAKES and i + takes in at:
            takes += 1
        offs = [at[i + k] - at[i] if k < takes else 0 for k in range(TAKES)]
        d = struct.pack('>hhHHiihhiii5i', i, LOUD, 0, 0, 0, 0, takes, 0, at[i], 0, 0, *offs)
        out += d + bytes(DEFINITION - len(d))
    open(sys.argv[2], 'wb').write(out + data)
    print("sounds: %d of Marathon 1 in Marathon 2's format (%d KB)" % (len(ids), (len(out) + len(data)) // 1024))


if __name__ == '__main__':
    main()
