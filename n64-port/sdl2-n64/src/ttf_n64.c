/*
 * sdl2-n64: SDL_ttf stand-in using bitmap fonts baked at build time.
 *
 * FreeType is too heavy for the N64, so tools/bake_fonts.py renders Aleph
 * One's built-in fonts (Aleph Sans Mono, ProFont, Courier Prime) at sizes
 * 5-24 into rom:/fonts/f<id>_<size>.fnt. sdl_fonts.cpp's placeholder font data
 * is "FNT" + id, which tells TTF_OpenFontRW which font is meant; any other
 * font (from a scenario's files) falls back to ProFont ("Monaco").
 *
 * Fonts are loaded from the ROM when first opened and shared: Aleph One opens
 * each font in several styles, and those (and repeated opens of a size) use
 * one copy. Glyphs are 4-bit coverage. Bold is synthesised by drawing each
 * glyph twice, one pixel apart.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "SDL2/SDL_ttf.h"

#define FONT_FALLBACK 1         /* ProFont AO, Aleph One's "Monaco" */
#define FONT_SIZE_MIN 5
#define FONT_SIZE_MAX 24

typedef struct { Uint16 code; Sint8 xoff, yoff; Uint8 w, h, adv; Uint32 offset; } glyph_t;

typedef struct fontdata {
    struct fontdata *next;
    int id, size, refs;
    int ascent, descent, lineskip, nglyphs;
    glyph_t *glyphs;
    const Uint8 *bitmaps;
    Uint8 *data;                /* whole file */
} fontdata_t;
static fontdata_t *g_loaded;

struct _TTF_Font { int style; fontdata_t *d; };
static int g_ttf_init;
/* font memory comes from a pool reserved at startup (src/soundpool_n64.c) */
void *n64_font_alloc(size_t n);
void n64_font_free(void *p);

/* Solid (unsmoothed) text: the lowest coverage, out of 15, drawn as a pixel.
 * At half coverage, thin strokes falling between two pixel columns vanish
 * (small "m" read as "n", "w" as "u"); a third keeps them. */
#define SOLID_MIN 5

int  TTF_Init(void) { g_ttf_init = 1; return 0; }
void TTF_Quit(void) { g_ttf_init = 0; }
int  TTF_WasInit(void) { return g_ttf_init; }

static Uint8 *read_file(const char *path, long *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); *len = ftell(f); fseek(f, 0, SEEK_SET);
    Uint8 *d = n64_font_alloc((size_t)*len);
    if (d && fread(d, 1, (size_t)*len, f) != (size_t)*len) { n64_font_free(d); d = NULL; }
    fclose(f);
    return d;
}

static fontdata_t *load_data(int id, int size)
{
    if (size < FONT_SIZE_MIN) size = FONT_SIZE_MIN;
    if (size > FONT_SIZE_MAX) size = FONT_SIZE_MAX;
    for (fontdata_t *d = g_loaded; d; d = d->next)
        if (d->id == id && d->size == size) { d->refs++; return d; }
    char path[64];
    snprintf(path, sizeof path, "rom:/fonts/f%d_%d.fnt", id, size);
    long len = 0;
    Uint8 *d = read_file(path, &len);
    if (!d && id != FONT_FALLBACK) return load_data(FONT_FALLBACK, size);
    if (!d) return NULL;
    if (len < 10 || memcmp(d, "A1F4", 4)) { n64_font_free(d); return NULL; }
    fontdata_t *f = n64_font_alloc(sizeof *f);
    if (!f) { n64_font_free(d); return NULL; }
    memset(f, 0, sizeof *f);
    f->data = d; f->id = id; f->size = size; f->refs = 1;
    f->ascent = d[5]; f->descent = d[6]; f->lineskip = d[7];
    f->nglyphs = (d[8] << 8) | d[9];
    f->glyphs = n64_font_alloc((size_t)f->nglyphs * sizeof(glyph_t));
    if (!f->glyphs) { n64_font_free(d); n64_font_free(f); return NULL; }
    const Uint8 *p = d + 10;
    for (int i = 0; i < f->nglyphs; i++, p += 12) {
        glyph_t *g = &f->glyphs[i];
        g->code = (Uint16)((p[0] << 8) | p[1]);
        g->xoff = (Sint8)p[2]; g->yoff = (Sint8)p[3];
        g->w = p[4]; g->h = p[5]; g->adv = p[6];
        g->offset = ((Uint32)p[8] << 24) | ((Uint32)p[9] << 16) | ((Uint32)p[10] << 8) | p[11];
    }
    f->bitmaps = p;
    {   /* 4 MB: only the characters the game's text uses: the accented
         * letters (U+00C0-00FF, the credits' names) are dropped, and the
         * kept glyphs' pixels copied into a block of their own */
        extern int n64_low_ram;
        if (n64_low_ram) {
            int n = 0; size_t bytes = 0;
            for (int i = 0; i < f->nglyphs; i++) {
                const glyph_t *g = &f->glyphs[i];
                if (g->code >= 0xC0 && g->code <= 0xFF) continue;
                n++; bytes += ((size_t) g->w * g->h + 1) / 2;
            }
            glyph_t *ng = n64_font_alloc((size_t) (n ? n : 1) * sizeof(glyph_t));
            Uint8 *nb = n64_font_alloc(bytes ? bytes : 1);
            if (ng && nb) {
                int k = 0; size_t at = 0;
                for (int i = 0; i < f->nglyphs; i++) {
                    const glyph_t *g = &f->glyphs[i];
                    if (g->code >= 0xC0 && g->code <= 0xFF) continue;
                    const size_t sz = ((size_t) g->w * g->h + 1) / 2;
                    ng[k] = *g; ng[k].offset = (Uint32) at;
                    memcpy(nb + at, f->bitmaps + g->offset, sz);
                    at += sz; k++;
                }
                n64_font_free(f->glyphs); n64_font_free(d);
                f->glyphs = ng; f->nglyphs = n; f->data = nb; f->bitmaps = nb;
            } else { n64_font_free(ng); n64_font_free(nb); }
        }
    }
    f->next = g_loaded; g_loaded = f;
    return f;
}
static void release(fontdata_t *d);
static TTF_Font *load(int id, int size)
{
    fontdata_t *d = load_data(id, size);
    if (!d) return NULL;
    TTF_Font *f = calloc(1, sizeof *f);
    if (!f) { release(d); return NULL; }
    f->d = d;
    return f;
}
static void release(fontdata_t *d)
{
    if (--d->refs > 0) return;
    for (fontdata_t **pp = &g_loaded; *pp; pp = &(*pp)->next)
        if (*pp == d) { *pp = d->next; break; }
    n64_font_free(d->glyphs); n64_font_free(d->data); n64_font_free(d);
}

TTF_Font *TTF_OpenFontRW(SDL_RWops *src, int freesrc, int ptsize)
{
    int id = FONT_FALLBACK;
    if (src) {
        char tag[4] = { 0 };
        if (SDL_RWread(src, tag, 1, 4) == 4 && tag[0] == 'F' && tag[1] == 'N' && tag[2] == 'T' &&
            tag[3] >= '0' && tag[3] <= '6')
            id = tag[3] - '0';
        if (freesrc) SDL_RWclose(src);
    }
    return load(id, ptsize > 0 ? ptsize : 12);
}
TTF_Font *TTF_OpenFont(const char *file, int ptsize) { (void)file; return load(FONT_FALLBACK, ptsize); }
void TTF_CloseFont(TTF_Font *f) { if (f) { release(f->d); free(f); } }
void TTF_SetFontStyle(TTF_Font *f, int s) { f->style = s; }
int  TTF_GetFontStyle(const TTF_Font *f) { return f->style; }
void TTF_SetFontHinting(TTF_Font *f, int h) { (void)f; (void)h; }
int  TTF_FontHeight(const TTF_Font *f) { return f->d->ascent + f->d->descent; }
int  TTF_FontAscent(const TTF_Font *f) { return f->d->ascent; }
int  TTF_FontDescent(const TTF_Font *f) { return -f->d->descent; }
int  TTF_FontLineSkip(const TTF_Font *f) { return f->d->lineskip + 1; }

static const glyph_t *find(const TTF_Font *f, Uint32 code)
{
    const fontdata_t *d = f->d;
    int lo = 0, hi = d->nglyphs - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (d->glyphs[mid].code == code) return &d->glyphs[mid];
        if (d->glyphs[mid].code < code) lo = mid + 1; else hi = mid - 1;
    }
    return code == '?' ? NULL : find(f, '?');
}
static int bold(const TTF_Font *f) { return (f->style & TTF_STYLE_BOLD) ? 1 : 0; }
static int advance(const TTF_Font *f, const glyph_t *g) { return g ? g->adv + bold(f) : 0; }

int TTF_GlyphMetrics(TTF_Font *f, Uint16 ch, int *minx, int *maxx, int *miny, int *maxy, int *adv)
{
    const glyph_t *g = find(f, ch);
    if (!g) return -1;
    if (minx) *minx = g->xoff;
    if (maxx) *maxx = g->xoff + g->w + bold(f);
    if (maxy) *maxy = g->yoff;
    if (miny) *miny = g->yoff - g->h;
    if (adv) *adv = advance(f, g);
    return 0;
}

/* UTF-8 → code points (invalid bytes are taken as Latin-1) */
static int decode_utf8(const char *s, Uint32 *out, int max)
{
    int n = 0;
    const Uint8 *p = (const Uint8 *)s;
    while (*p && n < max) {
        Uint32 c = *p++;
        if (c >= 0xC0 && c < 0xE0 && (p[0] & 0xC0) == 0x80) { c = ((c & 0x1F) << 6) | (p[0] & 0x3F); p += 1; }
        else if (c >= 0xE0 && c < 0xF0 && (p[0] & 0xC0) == 0x80 && (p[1] & 0xC0) == 0x80) {
            c = ((c & 0x0F) << 12) | ((p[0] & 0x3F) << 6) | (p[1] & 0x3F); p += 2;
        }
        out[n++] = c;
    }
    return n;
}
static int u16_len(const Uint16 *s) { int n = 0; while (s[n]) n++; return n; }

static int width_of(TTF_Font *f, const Uint32 *cp, int n)
{
    int w = 0;
    for (int i = 0; i < n; i++) w += advance(f, find(f, cp[i]));
    return w;
}

#define MAX_TEXT 512
int TTF_SizeUTF8(TTF_Font *f, const char *t, int *w, int *h)
{
    static Uint32 cp[MAX_TEXT];
    int n = decode_utf8(t, cp, MAX_TEXT);
    if (w) *w = width_of(f, cp, n);
    if (h) *h = TTF_FontHeight(f);
    return 0;
}
int TTF_SizeText(TTF_Font *f, const char *t, int *w, int *h) { return TTF_SizeUTF8(f, t, w, h); }
int TTF_SizeUNICODE(TTF_Font *f, const Uint16 *t, int *w, int *h)
{
    static Uint32 cp[MAX_TEXT];
    int n = u16_len(t); if (n > MAX_TEXT) n = MAX_TEXT;
    for (int i = 0; i < n; i++) cp[i] = t[i];
    if (w) *w = width_of(f, cp, n);
    if (h) *h = TTF_FontHeight(f);
    return 0;
}

/* Text as a 32-bit surface: the colour everywhere, glyph coverage in alpha
 * (as SDL_ttf's Blended); solid=1 makes coverage all-or-nothing (Solid). */
/* Solid text as an 8-bit image: index 1 is the colour, index 0 transparent
 * (colour key), one byte per pixel instead of four. */
static SDL_Surface *render_solid8(TTF_Font *f, const Uint32 *cp, int n, SDL_Color fg)
{
    int w = width_of(f, cp, n), h = TTF_FontHeight(f);
    SDL_Surface *s = SDL_CreateRGBSurface(0, w > 0 ? w : 1, h > 0 ? h : 1, 8, 0, 0, 0, 0);
    if (!s) return NULL;
    SDL_Color pal[2] = { { 0, 0, 0, 255 }, { fg.r, fg.g, fg.b, 255 } };
    if (fg.r == 0 && fg.g == 0 && fg.b == 0) pal[0].r = 255;   /* keep the two entries distinct */
    SDL_SetPaletteColors(s->format->palette, pal, 0, 2);
    SDL_SetColorKey(s, SDL_TRUE, 0);
    memset(s->pixels, 0, (size_t)s->pitch * s->h);
    int pen = 0, b = bold(f);
    for (int i = 0; i < n; i++) {
        const glyph_t *g = find(f, cp[i]);
        if (!g) continue;
        const Uint8 *bm = f->d->bitmaps + g->offset;
        for (int pass = 0; pass <= b; pass++) {
            int x0 = pen + g->xoff + pass, y0 = f->d->ascent - g->yoff;
            for (int gy = 0; gy < g->h; gy++) {
                int y = y0 + gy;
                if (y < 0 || y >= s->h) continue;
                Uint8 *row = (Uint8 *)s->pixels + y * s->pitch;
                for (int gx = 0; gx < g->w; gx++) {
                    int x = x0 + gx;
                    if (x < 0 || x >= s->w) continue;
                    int k = gy * g->w + gx;
                    int a = (k & 1) ? (bm[k >> 1] & 15) : (bm[k >> 1] >> 4);
                    if (a >= SOLID_MIN) row[x] = 1;
                }
            }
        }
        pen += advance(f, g);
    }
    return s;
}

static SDL_Surface *render(TTF_Font *f, const Uint32 *cp, int n, SDL_Color fg, int solid)
{
    if (solid) return render_solid8(f, cp, n, fg);
    int w = width_of(f, cp, n), h = TTF_FontHeight(f);
    SDL_Surface *s = SDL_CreateRGBSurface(0, w > 0 ? w : 1, h > 0 ? h : 1, 32,
                                          0xFF000000, 0x00FF0000, 0x0000FF00, 0x000000FF);
    if (!s) return NULL;
    SDL_SetSurfaceBlendMode(s, SDL_BLENDMODE_BLEND);
    Uint32 rgb = ((Uint32)fg.r << 24) | ((Uint32)fg.g << 16) | ((Uint32)fg.b << 8);
    for (int y = 0; y < s->h; y++) {
        Uint32 *row = (Uint32 *)((Uint8 *)s->pixels + y * s->pitch);
        for (int x = 0; x < s->w; x++) row[x] = rgb;
    }
    int pen = 0, b = bold(f);
    for (int i = 0; i < n; i++) {
        const glyph_t *g = find(f, cp[i]);
        if (!g) continue;
        const Uint8 *bm = f->d->bitmaps + g->offset;
        for (int pass = 0; pass <= b; pass++) {
            int x0 = pen + g->xoff + pass, y0 = f->d->ascent - g->yoff;
            for (int gy = 0; gy < g->h; gy++) {
                int y = y0 + gy;
                if (y < 0 || y >= s->h) continue;
                Uint32 *row = (Uint32 *)((Uint8 *)s->pixels + y * s->pitch);
                for (int gx = 0; gx < g->w; gx++) {
                    int x = x0 + gx;
                    if (x < 0 || x >= s->w) continue;
                    int k = gy * g->w + gx;
                    Uint32 a = ((k & 1) ? (bm[k >> 1] & 15) : (bm[k >> 1] >> 4)) * 17;
                    if (solid) a = a >= SOLID_MIN * 17 ? 255 : 0;
                    Uint32 old = row[x] & 0xFF;
                    if (a > old) row[x] = rgb | a;
                }
            }
        }
        pen += advance(f, g);
    }
    return s;
}

SDL_Surface *TTF_RenderUTF8_Blended(TTF_Font *f, const char *t, SDL_Color fg)
{
    static Uint32 cp[MAX_TEXT];
    return render(f, cp, decode_utf8(t, cp, MAX_TEXT), fg, 0);
}
SDL_Surface *TTF_RenderUTF8_Solid(TTF_Font *f, const char *t, SDL_Color fg)
{
    static Uint32 cp[MAX_TEXT];
    return render(f, cp, decode_utf8(t, cp, MAX_TEXT), fg, 1);
}
static SDL_Surface *render16(TTF_Font *f, const Uint16 *t, SDL_Color fg, int solid)
{
    static Uint32 cp[MAX_TEXT];
    int n = u16_len(t); if (n > MAX_TEXT) n = MAX_TEXT;
    for (int i = 0; i < n; i++) cp[i] = t[i];
    return render(f, cp, n, fg, solid);
}
SDL_Surface *TTF_RenderUNICODE_Blended(TTF_Font *f, const Uint16 *t, SDL_Color fg) { return render16(f, t, fg, 0); }
SDL_Surface *TTF_RenderUNICODE_Solid(TTF_Font *f, const Uint16 *t, SDL_Color fg) { return render16(f, t, fg, 1); }
