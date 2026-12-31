#!/usr/bin/env python3
"""
Bakes the N64 title screen and main menu (src/images/<game>/menu, src/models)
into one ROM file, read by src/menu_n64.cpp.

  bake_menu.py <menu image dir> <logo .obj> <out Menu.n64> [<credits .txt> [<Aleph One AUTHORS> [<port credits .txt> [<map file>]]]]

Menu.n64 ('N6MU', all big-endian):
  u16 320, u16 240, then the background (Menu_bg.png), RGBA5551
  u16 rows, then the main menu's title strip (menu_part_1_logo.png over the
      background's top rows), RGBA5551; the credits are on the plain background
  u16 x, u16 y, u16 w, u16 h, then the title screen's title
      (Marathon2_black.png, on black), RGBA5551
  u8 r, g, b, 0: the logo's colour
  u16 face count; per face u16 vertex count, then x, y as s16 in 1/16
      pixel (screen position at 320x240): the logo, filled at runtime
  u16 credits height, u16 line count; per line u8 flags (1: a heading, in
      gold), u8 0, s16 left, s16 top (from the credits' top), u16 w, u16 h,
      then (zeros to an 8-byte boundary in the file) h rows of coverage, each
      w rounded up to 8 bytes: the credits, one column, scrolled by the game
  u16 menu item count; per item u8 item (interface_menus.h), u8 0, s16 left,
      s16 top, u16 w, u16 h, then its coverage, as for the credits: its label
  u16 w, u16 h, then the Bungie splash (src/images/Bungie.png), RGBA5551;
      0, 0 if there's none
  u16 map count; per map u16 level, u16 entry flags (map.h), u8 length, its
      name (Mac Roman), u16 w, u16 h, then its preview, RGBA5551 (0, 0: none):
      the versus lobby's maps
"""
import io, math, struct, sys, os
from PIL import Image
from gothic import Gothic

LOGO_CX, LOGO_CY, LOGO_R = 160.0, 148.5, 36.5   # where the mockups put it
TITLE_X, TITLE_Y = 24, 19
LOGO_SHADE = 0.67    # the mockups' gold is the material colour at this brightness
INF_GREY = (168, 168, 168)   # Infinity's logo is grey metal (as k_logo, src/menu_n64.cpp)
M1_BLUE = (0, 107, 231)      # and Marathon 1's blue


def rgba5551(im):
    im = im.convert('RGB')
    out = bytearray()
    px = im.tobytes()
    for i in range(0, len(px), 3):
        r, g, b = px[i], px[i + 1], px[i + 2]
        out += struct.pack('>H', ((r >> 3) << 11) | ((g >> 3) << 6) | ((b >> 3) << 1) | 1)
    return out


def read_obj(path):
    vs, faces, kd = [], [], (1.0, 0.8, 0.0)
    base = os.path.dirname(path)
    for line in open(path):
        p = line.split()
        if not p:
            continue
        if p[0] == 'v':
            vs.append((float(p[1]), float(p[2]), float(p[3])))
        elif p[0] == 'f':
            faces.append([int(q.split('/')[0]) - 1 for q in p[1:]])
        elif p[0] == 'mtllib':
            for m in open(os.path.join(base, p[1])):
                q = m.split()
                if q and q[0] == 'Kd':
                    kd = tuple(float(x) for x in q[1:4])
    return vs, faces, kd


# ---- credits: sections (a heading, then names) separated by blank lines, in
# one centred column that the game scrolls up the screen (src/menu_n64.cpp);
# then "Powered by Aleph One" with Aleph One's authors (its AUTHORS file), and
# last the N64 port's own credits (src/text/n64portcredits.txt, same format)
HEAD_SIZE, NAME_SIZE = 14, 12

# ---- the main menu's items: one column on the left, beside the logo
# (item numbers: Misc/interface_menus.h)
MENU_SIZE = 11
# x: the left edge of the letters, lined up with the title's "M" (menu_part_1_logo.png)
MENU_X = 35
MENU_ITEMS = [(1, 'NEW GAME', MENU_X, 116), (2, 'CONTINUE', MENU_X, 131), (3, 'VERSUS', MENU_X, 146),
              (4, 'SURVIVAL', MENU_X, 161), (5, 'OPTIONS', MENU_X, 176), (6, 'CHEATS', MENU_X, 191), (9, 'CREDITS', MENU_X, 206),
              (65, 'NEW GAME+', MENU_X, 116)]   # 64 more than an item: its words once New Game + is there (menu_n64.cpp, label_item)
HEAD_LINE, NAME_LINE, GAP = 17, 14, 14
COL_X, COL_W = 160, 280


def sections(text):
    out, cur = [], []
    for line in text.replace('\r', '').split('\n'):
        line = line.strip()
        if not line:
            if cur:
                out.append(cur); cur = []
        else:
            cur.append(line)
    if cur:
        out.append(cur)
    return out


def aleph_one_authors(path):
    """the names in Aleph One's AUTHORS file (after its "...made by:" line)"""
    names, started = [], False
    for line in open(path, encoding='utf-8', errors='replace'):
        line = line.strip()
        if started and line:
            names.append(line)
        elif line.endswith('made by:'):
            started = True
    return names


def wrap(s, font, w):
    lines, cur = [], ''
    for wd in s.split():
        t = (cur + ' ' + wd).strip()
        if font.getlength(t) <= w or not cur:
            cur = t
        else:
            lines.append(cur); cur = wd
    if cur:
        lines.append(cur)
    return lines


def wrap_even(s, font, w):
    """wrap(), its lines about as long as each other: no word left alone on the last one"""
    lines = wrap(s, font, w)
    while len(lines) > 1 and w > 1:
        w -= 1
        t = wrap(s, font, w)
        if len(t) > len(lines) or max(font.getlength(l) for l in t) > w:
            break
        lines = t
    return lines


def credits_layout(secs):
    """[(0, centre x, baseline from the top of the credits, heading, text, size)], total height"""
    hf, nf = Gothic(HEAD_SIZE), Gothic(NAME_SIZE)
    items, y = [], 0
    for sec in secs:
        for t in wrap_even(sec[0].upper(), hf, COL_W):   # (as drawn: capitals are wider)
            y += HEAD_LINE; items.append((0, COL_X, y - 4, True, t, HEAD_SIZE))
        for n in sec[1:]:
            for t in wrap_even(n, nf, COL_W):
                y += NAME_LINE; items.append((0, COL_X, y - 3, False, t, NAME_SIZE))
        y += GAP
    return items, y


# ---- the versus lobby's maps
PREVIEW_W, PREVIEW_H = 160, 92
# too slow with four players (6.5 fps in its worst place without fog): left out (the user's choice, 2026-12-24)
CUT = ('Route 66 (604',)
SOLO, COOP = 1, 2   # entry point flags (map.h): which game types a level is made for


def multiplayer_maps(map_path, image_dir):
    """[(level, entry flags, name, preview image or None)] for the levels made for something other
    than solo play"""
    import difflib, glob
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import map_resources as mr
    d = open(map_path, 'rb').read()
    mb = mr.macbinary(d)
    df = mb[0] if mb else d
    dir_off, count, app, _ehs, base = struct.unpack('>iHHHH', df[72:84])
    norm = lambda t: ''.join(c for c in t.lower() if c.isalnum())
    images = {norm(os.path.splitext(os.path.basename(f))[0]): f for f in glob.glob(os.path.join(image_dir, '*.png'))}
    out = []
    levels = []     # (level, entry flags, name)
    if app:
        for i in range(count):
            e = dir_off + i * (base + app)
            a = df[e + base:e + base + app]
            if len(a) >= 74:
                levels.append((i, struct.unpack('>i', a[4:8])[0], a[8:74]))
    else:   # Marathon 1's directory hasn't these: from each level's own Minf (as game_wad.cpp get_entry_points)
        for i, tags in enumerate(mr.wads(df)):
            m = tags.get(b'Minf', b'')
            if len(m) >= 88:
                flags = struct.unpack('>I', m[84:88])[0] or SOLO
                if flags & 4:   # (made for every player for himself: not co-op)
                    flags &= ~COOP
                levels.append((i, flags, m[18:84]))
    for i, flags, name in levels:
        name = name.split(b'\0')[0].decode('mac_roman')
        if not flags & ~SOLO:
            continue
        if name.startswith(CUT):
            continue
        preview = None
        best = difflib.get_close_matches(norm(name), list(images), n=1, cutoff=0.7)
        if best:
            im = Image.open(images[best[0]]).convert('RGBA')
            flat = Image.new('RGBA', im.size, (0, 0, 0, 255))
            flat.alpha_composite(im)
            preview = flat.convert('RGB').resize((PREVIEW_W, PREVIEW_H), Image.LANCZOS)
        out.append((i, flags & 0xffff, name, preview))
    return out


def dithered(im):
    """im in 256 colours, dithered between them (its slow gradients showed as
      bands): the picture, and the colours. They're rounded to the N64's 5 bits
      a channel first, so the dithering makes up for that too; the places that
      frees (many become the same) go to greys, for the stars' white."""
    raw = im.quantize(256).getpalette()[:768]
    five = lambda v: (v >> 3) << 3 | v >> 5     # as the N64 shows it
    pal = sorted({tuple(five(v) for v in raw[i:i + 3]) for i in range(0, len(raw), 3)})
    for v in (255, 0, 222, 189, 156, 123, 90, 57):
        if len(pal) < 256 and (five(v),) * 3 not in pal:
            pal.append((five(v),) * 3)
    pal += [pal[0]] * (256 - len(pal))
    p = Image.new('P', (1, 1))
    p.putpalette([v for colour in pal for v in colour])
    return im.quantize(palette=p, dither=Image.Dither.FLOYDSTEINBERG), pal


def write_spin(path, space, title, at):
    """Spin.n64 (src/menu_n64.cpp: the main menu's turning background), big-endian:
      'N6SB'  u16 w  u16 h  256 colours RGBA5551  w*h bytes of colour index
      u16 x  u16 y  u16 w  u16 h  then the title, RGBA (8 bits each), to draw
      over it at x, y"""
    q, pal = dithered(space)
    out = bytearray(b'N6SB') + struct.pack('>HH', *q.size)
    for r, g, b in pal:
        out += struct.pack('>H', ((r >> 3) << 11) | ((g >> 3) << 6) | ((b >> 3) << 1) | 1)
    out += q.tobytes()
    out += struct.pack('>HHHH', at[0], at[1], *title.size) + title.tobytes()
    with open(path, 'wb') as f:
        f.write(out)
    print('turning background: %dx%d, title %dx%d' % (q.width, q.height, title.width, title.height))


LARGE = 2    # the 640x480 menu's art: this many pixels to one of the 320x240 menu's


def write_spin_large(path, space, title, at, labels):
    """SpinL.n64 (8 MB: the same menu at 640x480): as Spin.n64, but 'N6SL', the
      background and the title twice the size (the title's x, y still in
      320x240 pixels), and then the main menu's labels at 640x480:
      u16 count; per item u8 item, u8 0, s16 left, s16 top, u16 w, u16 h,
      zeros to an 8-byte boundary, its coverage"""
    write_spin(path, space, title, at)
    with open(path, 'rb') as f:
        out = bytearray(f.read())
    out[:4] = b'N6SL'
    out += struct.pack('>H', len(labels))
    for item, (left, top, w, h, m) in labels:
        out += struct.pack('>BBhhHH', item, 0, left, top, w, h)
        out += bytes((-len(out)) % 8) + m
    with open(path, 'wb') as f:
        f.write(out)


def write_cheat_logo(path, picture):
    """CheatLogo.n64 (src/menu_n64.cpp: the big, faint picture behind Cheats),
      big-endian: 'N6CL'  u8 r g b 0  u16 w  u16 h (for 640x480)  u16 w  u16 h
      (for 320x240)  then each one's coverage, w*h bytes (w a multiple of 8).
      One colour, the picture's solid parts'; its see-through parts stay so"""
    im = Image.open(picture).convert('RGBA')
    im = im.crop(im.getchannel('A').getbbox())
    solid = [p[:3] for p in im.getdata() if p[3] > 200]
    rgb = [round(sum(p[i] for p in solid) / len(solid)) for i in range(3)]
    masks = []
    for w in (480, 240):        # as wide as the menus' words reach (a TV hides the edges)
        masks.append(im.getchannel('A').resize((w, round(im.height * w / im.width)), Image.LANCZOS))
    out = b'N6CL' + bytes(rgb) + b'\0' + b''.join(struct.pack('>HH', *m.size) for m in masks) + b''.join(m.tobytes() for m in masks)
    with open(path, 'wb') as f:
        f.write(out)
    print('cheats picture: %dx%d and %dx%d, colour %s' % (*masks[0].size, *masks[1].size, rgb))


def write_faint_logo(path, faces):
    """The huge, faint logo behind Versus' and Options' words (src/menu_n64.cpp),
    drawn here since the console took a third of a second over it: "N6FL", u16
    w, h at 640x480, u16 w, h at 320x240, u32 0, then each's coverage, rows
    padded to 8 bytes. Even-odd, 4 sub-rows a row, exact across, as draw_logo."""
    xs = [x for f in faces for x, y in f]
    ys = [y for f in faces for x, y in f]
    head, body = b'N6FL', b''
    for tall in (424, 212):   # LOBBY_LOGO_H
        s = tall / (max(ys) - min(ys))
        w, h = math.ceil((max(xs) - min(xs)) * s) + 2, tall + 2
        moved = [[((x - min(xs)) * s + 1, (y - min(ys)) * s + 1) for x, y in f] for f in faces]
        for y in range(h):
            cov = [0.0] * (w + 1)
            for sub in range(4):
                sy = y + (sub + .5) / 4
                for f in moved:
                    cut = sorted(ax + (sy - ay) / (by - ay) * (bx - ax) for (ax, ay), (bx, by) in zip(f, f[1:] + f[:1]) if (ay <= sy) != (by <= sy))
                    for a, b in zip(cut[::2], cut[1::2]):
                        for x in range(int(a), min(int(b), w - 1) + 1):
                            cov[x] += (min(b, x + 1) - max(a, x)) / 4
            row = bytes(round(min(c, 1) * 255) for c in cov[:w])
            body += row + bytes(-w % 8)
        head += struct.pack('>HH', w, h)
    open(path, 'wb').write(head + bytes(4) + body)


def large_splash(small_path, large_path):
    """(x, y, picture) at 640x480: the large Bungie logo, on black, at the size
    and place of the small splash's, whatever size it was drawn at"""
    def flat(path):
        im = Image.open(path).convert('RGBA')
        f = Image.new('RGBA', im.size, (0, 0, 0, 255))
        f.alpha_composite(im)
        return f.convert('RGB')

    def box(im):
        return im.convert('L').point(lambda v: 255 if v > 40 else 0).getbbox()
    small, large = flat(small_path), flat(large_path)
    a, b = box(small), box(large)
    k = (a[2] - a[0]) * LARGE / (b[2] - b[0])
    im = large.resize((round(large.width * k), round(large.height * k)), Image.LANCZOS)
    x = round(a[0] * LARGE - b[0] * k) & ~1       # (even: the game places it in 320x240 pixels)
    y = round(a[1] * LARGE - b[1] * k) & ~1
    return x, y, padded(im)


def padded(im):
    """rows a multiple of 8 bytes, for the RDP"""
    out = Image.new('RGB', ((im.width + 3) & ~3, im.height))
    out.paste(im, (0, 0))
    return out


def write_menu_large(path, lines, splash, title):
    """MenuL.n64 (8 MB: the credits at 640x480),
    big-endian: 'N6ML'; u16 line count, u16 0; per credits line u8
      flags (as in Menu.n64), u8 0, s16 left, s16 top, u16 w, u16 h, u16 0,
      u32 where its coverage is in the file; the
      Bungie splash's logo, then the title screen's title: u16 w, u16 h (0:
      none), u16 x, u16 y, u32 where its pixels are, u32 0; then those, each 16-byte aligned: read as they're shown, not all kept"""
    at = 8 + 16 * len(lines) + 32
    table, blob = bytearray(b'N6ML') + struct.pack('>HH', len(lines), 0), bytearray()

    def add(b):
        blob.extend(bytes(-(at + len(blob)) % 16))
        where = at + len(blob)
        blob.extend(b)
        return where
    for ident, (left, top, w, h, m) in lines:
        table += struct.pack('>BBhhHHHI', ident, 0, left, top, w, h, 0, add(m))
    for p in (splash, title):
        table += struct.pack('>HHHHII', *p[2].size, p[0], p[1], add(rgba5551(p[2])), 0) if p else bytes(16)
    assert len(table) == at
    with open(path, 'wb') as f:
        f.write(table + blob)
    print('640x480 menus: %d credits lines, %d KB' % (len(lines), (at + len(blob)) // 1024))


def main():
    src, obj, out = sys.argv[1:4]
    m1 = os.path.basename(os.path.dirname(os.path.normpath(src))) == 'm1'
    bg = Image.open(os.path.join(src, 'Menu_bg.png')).convert('RGBA')
    # the main menu's turning background (src/images/Space_new.png, square, at
    # least 400 across): its middle 320x240 is also the menus' still
    # background, so it starts turning from what the fade-in showed
    # (a game's own, in its menu folder, goes first: Infinity's)
    space_path = os.path.join(src, 'Space_new.png')
    if not os.path.exists(space_path):
        space_path = os.path.join(src, '..', '..', 'Space_new.png')
    space = Image.open(space_path).convert('RGB') if os.path.exists(space_path) else None
    if space:
        sx, sy = (space.width - 320) // 2, (space.height - 240) // 2
        bg = space.crop((sx, sy, sx + 320, sy + 240)).convert('RGBA')
    top = Image.open(os.path.join(src, 'menu_part_1_logo.png')).convert('RGBA')
    strip = bg.crop((0, 0, bg.size[0], top.size[1]))
    logo = os.path.join(src, 'Marathon2.png')
    title_rgba = None
    if os.path.exists(logo):
        # the title on its own (see-through round it) over the background,
        # at the old strip's size and place: its letters 253 px across from
        # x 36, y 29, so the menu's items stay lined up with the "M"
        t = Image.open(logo).convert('RGBA')
        k = 253 / 272
        t = t.resize((round(t.width * k), round(t.height * k)), Image.LANCZOS)
        strip.alpha_composite(t, (36, 29))
        title_rgba = t
    else:
        strip.alpha_composite(top, (0, 0))
    title = Image.open(os.path.join(src, 'Marathon2_black.png')).convert('RGBA')
    black = Image.new('RGBA', title.size, (0, 0, 0, 255))
    black.alpha_composite(title)
    data = bytearray(b'N6MU') + struct.pack('>HH', *bg.size) + rgba5551(bg)
    data += struct.pack('>H', strip.size[1]) + rgba5551(strip)
    data += struct.pack('>HHHH', TITLE_X, TITLE_Y, *title.size) + rgba5551(black)
    if space and title_rgba is not None:
        write_spin(os.path.join(os.path.dirname(out), 'Spin.n64'), space, title_rgba, (36, 29))

    cheat_logo = os.path.join(src, '..', '..', 'Phor.png')
    if os.path.exists(cheat_logo):
        write_cheat_logo(os.path.join(os.path.dirname(out), 'CheatLogo.n64'), cheat_logo)

    vs, faces, kd = read_obj(obj)
    # the logo lies in the model's x-z plane, facing up (+y): seen from above,
    # x is across and z is down the screen
    rmax = max((v[0] ** 2 + v[2] ** 2) ** 0.5 for v in vs)
    k = LOGO_R / rmax
    col = [max(0, min(255, round(c * 255 * LOGO_SHADE))) for c in kd]
    col = {'inf': INF_GREY, 'm1': M1_BLUE}.get(os.path.basename(os.path.dirname(os.path.abspath(src))), col)
    data += bytes(col) + b'\0' + struct.pack('>H', len(faces))
    for f in faces:
        data += struct.pack('>H', len(f))
        for i in f:
            x, _, z = vs[i]
            data += struct.pack('>hh', round((LOGO_CX + x * k) * 16), round((LOGO_CY + z * k) * 16))
    write_faint_logo(os.path.join(os.path.dirname(out), 'FaintLogo.n64'),
                     [[(round((LOGO_CX + vs[i][0] * k) * 16) / 16, round((LOGO_CY + vs[i][2] * k) * 16) / 16) for i in f] for f in faces])
    # text: drawn here, each line once, as a coverage mask (0-255) that the
    # game blends in gold or white with a shadow; no font rendering at runtime
    fonts = {}

    def mask(text, size, x, baseline, align):
        """x is the left edge (align 1) or the centre (align 0); returns left, top, w, h, bytes"""
        f = fonts.get(size) or fonts.setdefault(size, Gothic(size))
        x0, y0, x1, y1 = f.getbbox(text, anchor='ls')
        w, h = max(1, x1 - x0), max(1, y1 - y0)
        stride = (w + 7) & ~7          # rows padded to 8 bytes: the RDP draws these as textures
        im = Image.new('L', (stride, h), 0)
        f.draw(im, (-x0, -y0), text)
        left = x if align else x - round(f.getlength(text) / 2) + x0   # align 1: the letters' left edge at x
        return left, baseline + y0, w, h, im.tobytes()

    def put_mask(ident, left, top, w, h, m):
        nonlocal data
        data += struct.pack('>BBhhHH', ident, 0, left, top, w, h)
        data += bytes((-len(data)) % 8) + m   # each mask starts 8-byte aligned in the file

    items, height = [], 0
    if len(sys.argv) > 4 and os.path.exists(sys.argv[4]):
        secs = sections(open(sys.argv[4], encoding='utf-8', errors='replace').read())
        if len(sys.argv) > 5 and os.path.exists(sys.argv[5]):
            secs.append(['Powered by Aleph One'] + aleph_one_authors(sys.argv[5]))
        if len(sys.argv) > 6 and not m1:   # XBLA Survival (src/text/survivalcredits.txt), before the port's
            sv = os.path.join(os.path.dirname(sys.argv[6]), 'survivalcredits.txt')
            if os.path.exists(sv):
                secs += sections(open(sv, encoding='utf-8', errors='replace').read())
        if len(sys.argv) > 6 and os.path.exists(sys.argv[6]):   # last: the N64 port
            secs += sections(open(sys.argv[6], encoding='utf-8', errors='replace').read())
        items, height = credits_layout(secs)
    data += struct.pack('>HH', height, len(items))
    for _page, cx, y, head, t, size in items:
        put_mask(1 if head else 0, *mask(t, size, cx, y, 0))
    labels = MENU_ITEMS
    if m1:   # no SURVIVAL in Marathon 1: the ones under it move up (as k_items, menu_n64.cpp)
        labels = [(i, t, x, y - 15 if y > 161 else y) for i, t, x, y in labels if t != 'SURVIVAL']
    data += struct.pack('>H', len(labels))
    for item, t, x, y in labels:
        put_mask(item, *mask(t, MENU_SIZE, x, y, 1))
    # the 640x480 menu's own art, if it's there: without it the menu stays at 320x240
    large_bg = os.path.join(src, 'Space_large.png')
    if not os.path.exists(large_bg):
        large_bg = os.path.join(src, '..', '..', 'Space_large.png')
    large_title = os.path.join(src, 'Marathon2_large.png')
    if title_rgba is not None and labels and os.path.exists(large_bg) and os.path.exists(large_title):
        lt = Image.open(large_title).convert('RGBA').resize((title_rgba.width * LARGE, title_rgba.height * LARGE), Image.LANCZOS)
        write_spin_large(os.path.join(os.path.dirname(out), 'SpinL.n64'), Image.open(large_bg).convert('RGB'), lt, (36, 29),
                         [(item, mask(t, MENU_SIZE * LARGE, x * LARGE, y * LARGE, 1)) for item, t, x, y in labels])
    # the Bungie splash before the title (src/images/Bungie.png), if there is one
    bungie = os.path.join(src, '..', '..', 'Bungie.png')
    if os.path.exists(bungie):
        im = Image.open(bungie).convert('RGBA')
        flat = Image.new('RGBA', im.size, (0, 0, 0, 255))
        flat.alpha_composite(im)
        data += struct.pack('>HH', *flat.size) + rgba5551(flat)
    else:
        data += struct.pack('>HH', 0, 0)
    # the versus lobby's maps (from the map file): every multiplayer map, what
    # game types it has, and its preview (src/images/<game>/<name>.png) if any
    maps = []
    if len(sys.argv) > 7 and os.path.exists(sys.argv[7]):
        maps = multiplayer_maps(sys.argv[7], os.path.join(src, '..'))
    data += struct.pack('>H', len(maps))
    for level, flags, name, preview in maps:
        b = name.encode('mac_roman', 'replace')[:63]
        data += struct.pack('>HHB', level, flags, len(b)) + b
        if preview:
            data += struct.pack('>HH', *preview.size) + rgba5551(preview)
        else:
            data += struct.pack('>HH', 0, 0)
    open(out, 'wb').write(data)
    large_bungie = os.path.join(src, '..', '..', 'bungie_large.png')
    big_title = None
    if os.path.exists(large_title):     # the title screen's, on black, twice the small one's size and place
        size = (title.width * LARGE, title.height * LARGE)
        flat = Image.new('RGBA', size, (0, 0, 0, 255))
        flat.alpha_composite(Image.open(large_title).convert('RGBA').resize(size, Image.LANCZOS))
        big_title = TITLE_X * LARGE, TITLE_Y * LARGE, padded(flat.convert('RGB'))
    if items:
        write_menu_large(os.path.join(os.path.dirname(out), 'MenuL.n64'),
                         [(1 if head else 0, mask(t, size * LARGE, cx * LARGE, y * LARGE, 0)) for _page, cx, y, head, t, size in items],
                         large_splash(bungie, large_bungie) if os.path.exists(bungie) and os.path.exists(large_bungie) else None,
                         big_title)
    print('menu: %d versus maps, %d with previews' % (len(maps), sum(1 for m in maps if m[3])))
    print('menu: credits %d lines, %d pixels tall' % (len(items), height))
    print('menu: %d KB, logo %d faces, %d points, colour %s' % (len(data) // 1024, len(faces), sum(len(f) for f in faces), col))


if __name__ == '__main__':
    main()
