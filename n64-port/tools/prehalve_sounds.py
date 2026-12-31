#!/usr/bin/env python3
"""The sounds at half rate, made at build time.

The game keeps 8-bit sounds over 16 kHz at half rate (SoundFile.cpp's
N64HalveRate). Doing that as each one loaded meant reading twice the bytes from
the cartridge and averaging them on the CPU, in the middle of play: ~120 ms for
the biggest, a visible stall. Here the same averaging is done beforehand, so a
load is one read straight into the sound's memory.

Every sound stays where it was in the file (the definitions' offsets, some
shared, needn't change); the half it no longer needs is zeros. The top bit of
the header's base note, which the game doesn't use, says it's been done: 4 MB
halves its long sounds once more (they were cut to a quarter).

The environment sounds, which play over and over, are joined up as well: some
don't end where they begin, and each time round was a click (the electric hum in
What About Bob?'s basement, every 3/4 of a second; a flaw of the original file).

usage: prehalve_sounds.py <Sounds.sndA, changed in place> [m1]
"""
import struct, sys
import numpy as np

HEADER, DEFINITION, DONE = 260, 64, 0x80
# ambient_sound_definitions (sound_definitions.h), as numbers in SoundManagerEnums.h
AMBIENT = (90, 91, 92, 93, 94, 95, 96, 97, 98, 99, 100, 144, 102, 103, 104, 105, 106, 169, 170, 171, 172, 173,
            174, 193, 189, 201, 202, 101)


def join_loop(x):
    """The last 40 ms fade into the first (half rate), so the end runs on into the
    start; None if it does already. Cut where the two are most alike: a hum's waves
    then add up instead of cancelling out."""
    x = x.astype(float) - 128
    n = min(441, len(x) // 4)
    if abs(x[0] - x[-1]) <= 2 * np.abs(np.diff(x)).mean() + 1:
        return None
    head = x[:n]
    def alike(cut):
        t = x[len(x) - cut - n:len(x) - cut]
        return (t * head).sum() / max(1e-9, np.sqrt((t * t).sum() * (head * head).sum()))
    cut = max(range(min(400, len(x) // 8)), key=alike)
    tail, same = x[len(x) - cut - n:len(x) - cut], max(0.0, alike(cut))
    b = (np.arange(n) + 0.5) / n
    a = 1 - b
    out = x[:len(x) - cut - n].copy()
    out[:n] = (tail * a + head * b) / np.sqrt(a * a + b * b + 2 * a * b * same)     # (as loud all through)
    return np.clip(np.round(out + 128), 0, 255).astype(np.uint8)


def level_ends(sounds):
    """Several takes, played in any order: they all start and end at one level."""
    c = np.mean([v for x in sounds for v in (float(x[0]), float(x[-1]))])
    res = []
    for x in sounds:
        n = min(220, len(x) // 4)
        w = 0.5 + 0.5 * np.cos(np.pi * np.arange(n) / n)
        y = x.astype(float)
        y[:n] += (c - float(x[0])) * w
        y[-n:] += (c - float(x[-1])) * w[::-1]
        res.append(np.clip(np.round(y), 0, 255).astype(np.uint8))
    return res


def join_loops(d, sources, count):
    done, joined = set(), 0
    for i in [s * count + a for s in range(sources) for a in AMBIENT if a < count]:
        q = HEADER + DEFINITION * i
        code, = struct.unpack_from('>h', d, q)
        perms, _played, group = struct.unpack_from('>hhi', d, q + 16)
        if code == -1 or perms <= 0:
            continue
        at = [group + off for off in struct.unpack_from('>5i', d, q + 32)[:perms]]
        # (8-bit ones, halved above)
        if any(p in done or p + 22 > len(d) or d[p + 20] != 0 or not d[p + 21] & DONE for p in at):
            continue
        done.update(at)
        old = [np.frombuffer(bytes(d[p + 22:p + 22 + struct.unpack_from('>i', d, p + 4)[0]]), dtype=np.uint8) for p in at]
        new = level_ends(old) if len(old) > 1 else [join_loop(old[0])]
        for p, o, x in zip(at, old, new):
            if x is None:
                continue
            d[p + 22:p + 22 + len(o)] = x.tobytes() + bytes(len(o) - len(x))
            struct.pack_into('>i', d, p + 4, len(x))
            struct.pack_into('>II', d, p + 12, max(0, len(x) - 2), max(0, len(x) - 1))
            joined += 1
    return joined


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    d = bytearray(open(sys.argv[1], 'rb').read())
    version, tag, sources, count = struct.unpack_from('>i4shh', d, 0)
    if tag != b'snd2':
        sys.exit('prehalve_sounds: not a sounds file')
    if count == 0:      # (as M2SoundFile::Open)
        sources, count = 1, sources
    seen, halved, saved = set(), 0, 0
    for i in range(sources * count):
        q = HEADER + DEFINITION * i
        code, = struct.unpack_from('>h', d, q)
        perms, _played, group = struct.unpack_from('>hhi', d, q + 16)
        if code == -1 or perms <= 0:
            continue
        for off in struct.unpack_from('>5i', d, q + 32)[:perms]:
            p = group + off
            if p in seen or p + 22 > len(d):
                continue
            seen.add(p)
            length, rate, start, end = struct.unpack_from('>iIII', d, p + 4)
            # the standard 8-bit header only, and the same sounds N64HalveRate halves
            if d[p + 20] != 0 or d[p + 21] & DONE or length < 2048 or rate < 16000 << 16:
                continue
            if p + 22 + length > len(d):
                continue
            n = length // 2
            a = np.frombuffer(bytes(d[p + 22:p + 22 + 2 * n]), dtype=np.uint8).astype(np.uint16)
            d[p + 22:p + 22 + length] = ((a[0::2] + a[1::2] + 1) >> 1).astype(np.uint8).tobytes() + bytes(length - n)
            struct.pack_into('>iIII', d, p + 4, n, rate // 2, start // 2, end // 2)
            d[p + 21] |= DONE
            halved += 1
            saved += length - n
    joined = join_loops(d, sources, count) if sys.argv[2:] != ['m1'] else 0   # (AMBIENT: Marathon 2's numbers)
    open(sys.argv[1], 'wb').write(d)
    print('sounds: %d of %d at half rate (%d KB less to read), %d loops joined up' % (halved, len(seen), saved // 1024, joined))


main()
