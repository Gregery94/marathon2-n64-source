#!/usr/bin/env python3
"""Chapter screens for the N64 (Marathon 2 and Infinity keep them in the map
file's Mac resource fork as 640x480-or-larger PICTs, 'PICT' 1500+level, with
a 'snd ' of the same id). Decoding one at runtime needs ~300 KB in one piece,
which a running game can't count on, so they're converted here:

  picture: 44% size (half the 640x480 screen's, then 88% of that, so the
           text near its edges stays inside the TV's visible area; shown
           centred on black), 8-bit with its own 256 colours (RGBA5551)
  sound:   Chapter<id>.wav beside it, 16-bit mono 22050 Hz like Music.wav:
           the game streams it with the music player, so it needs no memory

usage: bake_chapters.py <map file> <out Chapters.n64>

Output: 'N6CH', u16 count, then per picture a 24-byte entry:
  u16 id, u16 width, u16 height, u16 flags (1: has a sound),
  u32 palette offset (512 bytes), u32 pixel offset (width*height bytes,
  row by row), u32 offset of the pixels at 640x480 (the ending only: its text
  can't be read at 320x240; 8 MB; same palette; 0: none), u16 their width, u16
  their height
"""
import os, struct, sys
import numpy as np


def resources(path):
    d = open(path, 'rb').read()
    if len(d) < 128 or d[0] != 0 or d[74] != 0:
        return {}
    dl, rl = struct.unpack_from('>II', d, 83)
    if rl == 0:
        return {}
    r = d[128 + ((dl + 127) // 128) * 128:][:rl]
    doff, moff, _dlen, mlen = struct.unpack_from('>IIII', r, 0)
    m = r[moff:moff + mlen]
    tl = struct.unpack_from('>H', m, 24)[0]
    n = struct.unpack_from('>H', m, tl)[0] + 1
    res = {}
    for t in range(n):
        typ, cnt, ref = struct.unpack_from('>4sHH', m, tl + 2 + 8 * t)
        for k in range(cnt + 1):
            rid, _name, ao = struct.unpack_from('>hhI', m, tl + ref + 12 * k)
            do = ao & 0xFFFFFF
            ln = struct.unpack_from('>I', r, doff + do)[0]
            res[(typ.decode('latin1'), rid)] = r[doff + do + 4:doff + do + 4 + ln]
    return res


def unpackbits(src, i, n):
    out = bytearray()
    end = i + n
    while i < end:
        c = src[i]; i += 1
        if c < 128:
            out += src[i:i + c + 1]; i += c + 1
        elif c > 128:
            out += bytes([src[i]]) * (257 - c); i += 1
    return out


def decode_pict(p):
    """8-bit PackBitsRect PICTs (opcode 0x98): (pixels HxW uint8, palette Nx3)"""
    i = 10
    while i + 2 <= len(p):
        i += i & 1
        op = struct.unpack_from('>H', p, i)[0]; i += 2
        if op == 0x0011: i += 2
        elif op == 0x0C00: i += 24
        elif op in (0x0000, 0x001E): pass
        elif op == 0x0001: i += struct.unpack_from('>H', p, i)[0]
        elif op == 0x00A0: i += 2
        elif op == 0x00A1: i += 2; i += 2 + struct.unpack_from('>H', p, i)[0]
        elif op == 0x0098: break
        else: return None
    else:
        return None
    row_bytes = struct.unpack_from('>H', p, i)[0] & 0x7FFF
    top, left, bottom, right = struct.unpack_from('>hhhh', p, i + 2)
    pixel_size = struct.unpack_from('>H', p, i + 2 + 8 + 2 + 2 + 4 + 4 + 4 + 2)[0]
    if pixel_size != 8:
        return None
    i += 46
    _seed, flags, size = struct.unpack_from('>IHH', p, i); i += 8
    pal = np.zeros((256, 3), dtype=np.int64)
    for k in range(size + 1):
        v, r, g, b = struct.unpack_from('>HHHH', p, i + 8 * k)
        idx = k if flags & 0x8000 else v
        if idx < 256:
            pal[idx] = (r >> 8, g >> 8, b >> 8)
    i += (size + 1) * 8 + 18
    w, h = right - left, bottom - top
    px = np.zeros((h, w), dtype=np.uint8)
    for y in range(h):
        if row_bytes > 250:
            n = struct.unpack_from('>H', p, i)[0]; i += 2
        else:
            n = p[i]; i += 1
        row = unpackbits(p, i, n) if row_bytes >= 8 else p[i:i + row_bytes]
        i += n
        row = bytes(row[:w]).ljust(w, b'\0')
        px[y] = np.frombuffer(row, dtype=np.uint8)
    return px, pal


def halve(px, pal):
    """2x2 average in colour, then the nearest of the picture's own colours"""
    h, w = px.shape[0] // 2 * 2, px.shape[1] // 2 * 2
    rgb = pal[px[:h, :w]]
    avg = rgb.reshape(h // 2, 2, w // 2, 2, 3).sum(axis=(1, 3)) // 4
    flat = avg.reshape(-1, 3)
    out = np.empty(len(flat), dtype=np.uint8)
    used = np.unique(px)
    cand = pal[used]
    for s in range(0, len(flat), 8192):
        d = ((flat[s:s + 8192, None, :] - cand[None, :, :]) ** 2).sum(axis=2)
        out[s:s + 8192] = used[d.argmin(axis=1)]
    return out.reshape(h // 2, w // 2)


LARGE_IDS = {1599}     # the ending (1500 + LoadLevelScripts' default end screen, 99)
LARGE_SCALE = 0.825    # 528 of 640 across (rows a multiple of 8 bytes, for the RDP): its text, 12 pixels from the
                       # picture's edge, starts 10% into the screen, inside a CRT's safe area for text
CHAPTER_SCALE = 0.44   # half size (the N64's 320x240), then 88%: the TV crops the edges


def shrink(px, pal, scale):
    """resized in colour (Lanczos), then the nearest of the picture's own colours"""
    from PIL import Image
    h, w = px.shape
    rgb = pal[px].astype(np.uint8)
    nw, nh = max(1, int(round(w * scale))) & ~1, max(1, int(round(h * scale)))
    img = Image.fromarray(rgb, 'RGB').resize((nw, nh), Image.LANCZOS)
    flat = np.asarray(img, dtype=np.int64).reshape(-1, 3)
    used = np.unique(px)
    cand = pal[used]
    out = np.empty(len(flat), dtype=np.uint8)
    for s in range(0, len(flat), 8192):
        d = ((flat[s:s + 8192, None, :] - cand[None, :, :]) ** 2).sum(axis=2)
        out[s:s + 8192] = used[d.argmin(axis=1)]
    return out.reshape(nh, nw)


def palette5551(pal):
    out = bytearray()
    for r, g, b in pal:
        out += struct.pack('>H', ((int(r) >> 3) << 11) | ((int(g) >> 3) << 6) | ((int(b) >> 3) << 1) | 1)
    return bytes(out)


def snd_to_pcm(s):
    """'snd ' format 1 (standard or extended header) -> int16 mono at 22050 Hz"""
    if len(s) < 42 or struct.unpack_from('>H', s, 0)[0] != 1:
        return None
    nmods = struct.unpack_from('>H', s, 2)[0]
    o = 4 + 6 * nmods
    ncmds = struct.unpack_from('>H', s, o)[0]; o += 2
    hdr = None
    for k in range(ncmds):
        cmd, _p1, p2 = struct.unpack_from('>HHI', s, o + 8 * k)
        if cmd & 0x7FFF in (0x50, 0x51):
            hdr = p2
    if hdr is None or hdr + 22 > len(s):
        return None
    _ptr, n_or_ch, rate, _ls, _le, enc, _base = struct.unpack_from('>IIIIIBB', s, hdr)
    rate >>= 16
    if enc == 0:          # standard: 8-bit unsigned, n_or_ch = bytes
        a = np.frombuffer(s[hdr + 22:hdr + 22 + n_or_ch], dtype=np.uint8).astype(np.int32)
        a = (a - 128) * 256
    elif enc == 0xFF:     # extended: n_or_ch = channels
        ch = n_or_ch
        frames = struct.unpack_from('>I', s, hdr + 22)[0]
        bits = struct.unpack_from('>H', s, hdr + 48)[0]
        data = s[hdr + 64:]
        if bits == 16:
            a = np.frombuffer(data[:frames * ch * 2], dtype='>i2').astype(np.int32)
        elif bits == 8:
            a = (np.frombuffer(data[:frames * ch], dtype=np.uint8).astype(np.int32) - 128) * 256
        else:
            return None
        if ch > 1:
            a = a[:len(a) // ch * ch].reshape(-1, ch).mean(axis=1).astype(np.int32)
    else:
        return None
    if rate >= 40000:     # 44100 -> 22050
        n = len(a) // 2
        a = (a[0:2 * n:2] + a[1:2 * n:2]) // 2
        rate //= 2
    if not 20000 <= rate <= 24000:
        # anything else: nearest-sample resampling to 22050
        idx = (np.arange(int(len(a) * 22050 / rate)) * rate / 22050).astype(np.int64)
        a = a[np.clip(idx, 0, len(a) - 1)]
    return np.clip(a, -32768, 32767).astype('<i2').tobytes()


def write_wav(path, pcm):
    import wave
    w = wave.open(path, 'wb')
    w.setnchannels(1); w.setsampwidth(2); w.setframerate(22050)
    w.writeframes(pcm)
    w.close()


def main():
    src, dst = sys.argv[1], sys.argv[2]
    res = resources(src)
    ids = sorted(rid for (t, rid) in res if t == 'PICT' and 1500 <= rid < 1600)
    entries, blobs, wav_kb = [], bytearray(), 0
    base = 6 + 24 * len(ids)
    for rid in ids:
        dec = decode_pict(res[('PICT', rid)])
        if dec is None:
            print(f'chapters: PICT {rid} not decoded, skipped'); continue
        px, pal = dec
        small = shrink(px, pal, CHAPTER_SCALE)
        h, w = small.shape
        pal_off = base + len(blobs); blobs += palette5551(pal)
        pix_off = base + len(blobs); blobs += small.tobytes()
        while len(blobs) % 8: blobs += b'\0'
        big_off = bw = bh = 0
        if rid in LARGE_IDS and int(round(px.shape[1] * LARGE_SCALE)) % 8 == 0:
            big = shrink(px, pal, LARGE_SCALE)
            bh, bw = big.shape
            big_off = base + len(blobs); blobs += big.tobytes()
            while len(blobs) % 8: blobs += b'\0'
        pcm = snd_to_pcm(res[('snd ', rid)]) if ('snd ', rid) in res else None
        if pcm:
            write_wav(os.path.join(os.path.dirname(dst) or '.', f'Chapter{rid}.wav'), pcm)
            wav_kb += len(pcm) // 1024
        elif ('snd ', rid) in res:
            print(f'chapters: snd {rid} not converted, left out')
        entries.append(struct.pack('>HHHHIIIHH', rid, w, h, 1 if pcm else 0, pal_off, pix_off, big_off, bw, bh))
    # entries skipped above leave the offsets as computed for the full count:
    # pad the directory back to that size
    out = bytearray(b'N6CH' + struct.pack('>H', len(entries)))
    for e in entries: out += e
    out += bytes(24 * (len(ids) - len(entries)))
    out += blobs
    open(dst, 'wb').write(out)
    print(f'chapters: {len(entries)} screens, {len(out) // 1024} KB; sounds {wav_kb} KB')


if __name__ == '__main__':
    main()
