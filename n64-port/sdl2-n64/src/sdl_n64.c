/*
 * sdl2-n64: SDL2 subset on libdragon (preview branch).
 *
 * Covers what Aleph One's software-rendered path needs: RWops over the ROM
 * filesystem / SD card, software surfaces with blits and palettes, a window
 * surface presented through libdragon's display, N64 pads exposed as SDL
 * game controllers, and timers. Threads are not supported: Aleph One is run
 * single-threaded on the N64 (see config.h).
 */
#include <libdragon.h>
#include "n64_names.h"
#include <joybus_accessory.h>
#include <usb.h>
#include <stdarg.h>
#include <stdio.h>
#include <malloc.h>
#include <math.h>
#include "SDL2/SDL.h"
/* a cheap microsecond clock for the game's own timing (see n64_compat.h):
 * the CPU's counter (46.875 MHz: 375/8 counts a microsecond), kept as a
 * running count in 32-bit arithmetic */
uint64_t n64_ticks_us(void)
{
    /* microseconds = counts * 8 / 375, as a 32.32 fixed-point multiply (one
     * multiply instead of a division: the profiler found the division at 4% of
     * the CPU, from the hundreds of timers a frame) */
    static uint32_t last, frac;
    static uint64_t us;
    static int started;
    const uint32_t c = C0_COUNT();
    if (!started) { started = 1; last = c; us = get_ticks_us(); }   /* (libdragon's, once: the same start) */
    const uint64_t t = (uint64_t) (c - last) * 91625968ull + frac;   /* (2^32 * 8 / 375) */
    last = c;
    us += t >> 32; frac = (uint32_t) t;
    return us;
}
#define get_ticks_us n64_ticks_us

/* =========================================================== errors / init */
static char g_error[256];
const char *SDL_GetError(void) { return g_error; }
int SDL_SetError(const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    vsnprintf(g_error, sizeof g_error, fmt, ap);
    va_end(ap);
    return -1;
}
SDL_bool SDL_SetHint(const char *n, const char *v) { (void)n; (void)v; return SDL_TRUE; }
int SDL_setenv(const char *n, const char *v, int o) { (void)n; (void)v; (void)o; return 0; }

static int g_video_up, g_pads_up;
static void video_init(void);
int SDL_Init(Uint32 flags)
{
    if ((flags & SDL_INIT_VIDEO) && !g_video_up) { video_init(); g_video_up = 1; }
    if ((flags & (SDL_INIT_JOYSTICK | SDL_INIT_GAMECONTROLLER)) && !g_pads_up) { joypad_init(); g_pads_up = 1; }
    return 0;
}
void SDL_Quit(void) {}

/* =========================================================== timer */
Uint32 SDL_GetTicks(void) { return (Uint32)get_ticks_ms(); }
Uint64 SDL_GetPerformanceCounter(void) { return get_ticks(); }
Uint64 SDL_GetPerformanceFrequency(void) { return TICKS_PER_SECOND; }
void SDL_Delay(Uint32 ms) { wait_ms(ms); }

/* =========================================================== threads */
SDL_mutex *SDL_CreateMutex(void) { return calloc(1, sizeof(SDL_mutex)); }
void SDL_DestroyMutex(SDL_mutex *m) { free(m); }
int SDL_LockMutex(SDL_mutex *m) { if (m) m->locked++; return 0; }
int SDL_UnlockMutex(SDL_mutex *m) { if (m && m->locked) m->locked--; return 0; }
SDL_sem *SDL_CreateSemaphore(Uint32 v) { SDL_sem *s = malloc(sizeof *s); if (s) s->value = v; return s; }
void SDL_DestroySemaphore(SDL_sem *s) { free(s); }
int SDL_SemWait(SDL_sem *s) { if (s && s->value) s->value--; return 0; }
int SDL_SemPost(SDL_sem *s) { if (s) s->value++; return 0; }
SDL_Thread *SDL_CreateThread(SDL_ThreadFunction fn, const char *name, void *data)
{
    (void)fn; (void)name; (void)data;
    SDL_SetError("threads are not available on N64");
    return NULL;
}
void SDL_WaitThread(SDL_Thread *t, int *status) { (void)t; if (status) *status = 0; }

/* =========================================================== RWops */
static void io_alive(void);   /* watchdog: file reading counts as (limited) progress */
static void audio_pump(void);

/* ---------------------------------------------------------- profiling */
#include "n64_prof.h"
#include "rsp_surface_n64.h"
#include "n64_cheats.h"
static uint32_t g_prof[N64_PROF_COUNT], g_prof_shown[N64_PROF_COUNT], g_prof_all;
/* stall finder: the longest recent gap between two frames, split by bucket */
static uint32_t g_prof_total[N64_PROF_COUNT], g_prof_at_present[N64_PROF_COUNT];
static uint32_t g_last_present_us, g_gap_ms, g_gap_at_ms, g_gap_split[N64_PROF_COUNT + 1];
/* markers placed along slow paths (interface.cpp): the ones inside the worst gap are shown */
#define N64_MARKS 48
static struct { char c; uint32_t us; } g_marks[N64_MARKS];
static int g_nmarks;
static char g_gap_marks[80];
/* the slowest input event and sound load lately (detail overlay): type or sound, ms */
uint32_t n64_slow_event[2], n64_slow_sound[2];
static uint32_t g_slow_at_ms;
void n64_slow_note(int which, uint32_t what, uint32_t us)
{
    uint32_t *s = which ? n64_slow_sound : n64_slow_event, ms = us / 1000, now = (uint32_t)get_ticks_ms();
    if (now - g_slow_at_ms > 8000) { n64_slow_event[1] = n64_slow_sound[1] = 0; }   /* forget old ones */
    if (ms >= 30 && ms >= s[1]) { s[0] = what; s[1] = ms; g_slow_at_ms = now; }
}
uint32_t n64_now_us(void) { return (uint32_t)get_ticks_us(); }
void n64_mark(char c)
{
    if (g_nmarks == N64_MARKS) { memmove(g_marks, g_marks + N64_MARKS / 2, N64_MARKS / 2 * sizeof g_marks[0]); g_nmarks = N64_MARKS / 2; }
    g_marks[g_nmarks].c = c; g_marks[g_nmarks].us = (uint32_t)get_ticks_us(); g_nmarks++;
    audio_pump();   /* markers sit between slow steps: keep the music fed there too */
}
/* the fine-grained timers (per surface, per sprite, per ray: n64_fine_us in n64_compat.h) run only
 * with the overlay on everything; set once a frame, as the view starts */
int n64_prof_fine;
void n64_prof_begin(unsigned *t, unsigned *inner) { *t = (unsigned)get_ticks_us(); *inner = g_prof_all; }
void n64_prof_end(int b, unsigned t, unsigned inner)
{
    uint32_t elapsed = (uint32_t)get_ticks_us() - t, nested = g_prof_all - inner;
    uint32_t own = elapsed > nested ? elapsed - nested : 0;
    if (b >= 0 && b < N64_PROF_COUNT) { g_prof[b] += own; g_prof_total[b] += own; }
    g_prof_all += own;
}

static Sint64 stdio_size(SDL_RWops *c)
{
    FILE *f = c->hidden.stdio.fp; long here = ftell(f);
    fseek(f, 0, SEEK_END); long end = ftell(f); fseek(f, here, SEEK_SET);
    return end;
}
static Sint64 stdio_seek(SDL_RWops *c, Sint64 off, int whence)
{
    static const int map[3] = { SEEK_SET, SEEK_CUR, SEEK_END };
    FILE *f = c->hidden.stdio.fp;
    if (whence < 0 || whence > 2 || fseek(f, (long)off, map[whence]) != 0) return -1;
    return ftell(f);
}
static size_t stdio_read(SDL_RWops *c, void *p, size_t s, size_t n) { io_alive(); return fread(p, s, n, c->hidden.stdio.fp); }
static size_t stdio_write(SDL_RWops *c, const void *p, size_t s, size_t n) { return fwrite(p, s, n, c->hidden.stdio.fp); }
static int stdio_close(SDL_RWops *c) { int r = fclose(c->hidden.stdio.fp); free(c); return r ? -1 : 0; }

/* ---- rom:/ files: read-only with a one-block cache ----
 * Aleph One's loaders seek before almost every small read. With stdio, each
 * seek discards the buffer and the next read refills all of it from the
 * cartridge. Here a seek only moves the position; data comes from a cached
 * 4 KB block and the cartridge is read only when a read leaves that block. */
#define ROM_BLOCK 4096
/* I/O statistics for the overlay: reads, bytes and cartridge fetches per
 * second, and which file most of the bytes came from */
static uint32_t g_io_calls, g_io_bytes, g_io_fetches, g_io_shown[3];
static char g_io_top[12], g_io_top_shown[12];
static uint32_t g_io_top_bytes, g_io_epoch;
/* sound loads (cache misses) and low-memory evictions per second, last sound loaded */
static uint32_t g_snd_loads, g_snd_evicts, g_snd_shown[2];
static int g_snd_last = -1, g_snd_last_shown = -1;
void n64_sound_stat(int load, int index) { if (load) { g_snd_loads++; g_snd_last = index; } else g_snd_evicts++; }
typedef struct { FILE *fp; pi_addr_t rom; long size, pos, block_start; int block_len; char name[12]; uint32_t sec_bytes, epoch;
                 Uint8 block[ROM_BLOCK] __attribute__((aligned(16))); } romfile_t;
/* Read n bytes at offset off: by DMA straight from the file's place in the
 * cartridge when its address is known (fast, any alignment), else via stdio. */
static size_t rom_fetch(romfile_t *r, void *dst, long off, size_t n)
{
    if (off >= r->size) return 0;
    if ((long)n > r->size - off) n = (size_t)(r->size - off);
    g_io_fetches++;
    pi_addr_t pi = r->rom + (pi_addr_t)off;
    /* DMA writes to memory behind the CPU's cache: flush the destination's
     * cache lines first, or the CPU keeps reading stale data. The source and
     * destination must also agree on odd/even address, else use stdio. */
    if (r->rom && !(((uintptr_t)dst ^ pi) & 1)) {
        data_cache_hit_writeback_invalidate(dst, n);
        dma_read(dst, pi, n);
        return n;
    }
    fseek(r->fp, off, SEEK_SET);
    return fread(dst, 1, n, r->fp);
}
static Sint64 rom_size(SDL_RWops *c) { return ((romfile_t *)c->hidden.unknown.data1)->size; }
static Sint64 rom_seek(SDL_RWops *c, Sint64 off, int whence)
{
    romfile_t *r = c->hidden.unknown.data1;
    long np = whence == RW_SEEK_SET ? (long)off : whence == RW_SEEK_CUR ? r->pos + (long)off : r->size + (long)off;
    if (np < 0) return -1;
    r->pos = np;
    return np;
}
static size_t rom_read_(SDL_RWops *c, void *ptr, size_t size, size_t maxnum);
static size_t rom_read(SDL_RWops *c, void *ptr, size_t size, size_t maxnum)
{
    unsigned t, inner; n64_prof_begin(&t, &inner);
    size_t n = rom_read_(c, ptr, size, maxnum);
    n64_prof_end(N64_PROF_IO, t, inner);
    romfile_t *r = c->hidden.unknown.data1;
    g_io_calls++; g_io_bytes += (uint32_t)(n * size);
    if (r->epoch != g_io_epoch) { r->epoch = g_io_epoch; r->sec_bytes = 0; }
    r->sec_bytes += (uint32_t)(n * size);
    if (r->sec_bytes > g_io_top_bytes) { g_io_top_bytes = r->sec_bytes; memcpy(g_io_top, r->name, sizeof g_io_top); }
    return n;
}
static size_t rom_read_(SDL_RWops *c, void *ptr, size_t size, size_t maxnum)
{
    romfile_t *r = c->hidden.unknown.data1;
    if (!size || r->pos >= r->size) return 0;
    size_t want = size * maxnum, got = 0;
    if ((long)want > r->size - r->pos) want = (size_t)(r->size - r->pos) / size * size;
    io_alive();
    audio_pump();   /* keep music going through long loads */
    Uint8 *out = ptr;
    while (got < want) {
        long p = r->pos;
        if (p >= r->block_start && p < r->block_start + r->block_len) {   /* cached */
            size_t n = (size_t)(r->block_start + r->block_len - p);
            if (n > want - got) n = want - got;
            memcpy(out + got, r->block + (p - r->block_start), n);
            got += n; r->pos += (long)n;
        } else if (want - got >= ROM_BLOCK) {   /* large read: straight from the cartridge */
            size_t n = (want - got) / ROM_BLOCK * ROM_BLOCK;
            size_t rd = rom_fetch(r, out + got, p, n);
            got += rd; r->pos += (long)rd;
            if (rd < n) break;
        } else {   /* load the block that holds pos */
            long bs = p / ROM_BLOCK * ROM_BLOCK;
            r->block_len = (int)rom_fetch(r, r->block, bs, ROM_BLOCK);
            r->block_start = bs;
            if (r->block_len <= p - bs) break;
        }
    }
    return got / size;
}
static size_t rom_write(SDL_RWops *c, const void *p, size_t s, size_t n) { (void)c; (void)p; (void)s; (void)n; return 0; }
/* Marathon 1, 8 MB: open files (4 KB each) have a place of their own, at the front, as the
 * smallest blocks do (memtrack_n64.c): one opened as a level ended stayed in the middle of
 * the room for the menu's two pictures, which came up at 320x240. All in use: the heap. */
#ifdef N64_GAME_M1
#define FILES_KEPT 12
#else
#define FILES_KEPT 0
#endif
extern int n64_low_ram;
static romfile_t *g_files;
static void files_start(void) { if (FILES_KEPT && !n64_low_ram) g_files = calloc(FILES_KEPT, sizeof *g_files); }
static romfile_t *file_new(void)
{
    for (int i = 0; g_files && i < FILES_KEPT; i++)
        if (!g_files[i].fp) { memset(&g_files[i], 0, sizeof *g_files); return &g_files[i]; }
    return calloc(1, sizeof(romfile_t));
}
static void file_free(romfile_t *r)
{
    if (g_files && r >= g_files && r < g_files + FILES_KEPT) r->fp = NULL;
    else free(r);
}
static int rom_close(SDL_RWops *c)
{
    romfile_t *r = c->hidden.unknown.data1;
    fclose(r->fp); file_free(r); free(c);
    return 0;
}

SDL_RWops *SDL_AllocRW(void) { return calloc(1, sizeof(SDL_RWops)); }
void SDL_FreeRW(SDL_RWops *c) { free(c); }

extern SDL_RWops *sdl_n64_save_open(const char *mode);   /* src/save_n64.c */
SDL_RWops *SDL_RWFromFile(const char *file, const char *mode)
{
    if (!file) return NULL;
    if (strncmp(file, "save:", 5) == 0) return sdl_n64_save_open(mode);   /* the saved game, in FlashRAM */
    /* The ROM filesystem is read-only: refuse writes there instead of failing later. */
    if (strncmp(file, "rom:/", 5) == 0 && strpbrk(mode, "wa+")) { SDL_SetError("rom:/ is read-only"); return NULL; }
    FILE *f = fopen(file, mode);
    if (!f) { SDL_SetError("could not open %s", file); return NULL; }
    if (strncmp(file, "rom:/", 5) == 0) {
        setvbuf(f, NULL, _IONBF, 0);   /* romfile_t does the buffering */
        romfile_t *r = file_new();
        if (!r) { fclose(f); SDL_SetError("out of memory"); return NULL; }
        r->fp = f;
        fseek(f, 0, SEEK_END); r->size = ftell(f); fseek(f, 0, SEEK_SET);
        /* the file's address in the cartridge, for DMA reads (0 = use stdio) */
        { const char *b = strrchr(file, '/'); snprintf(r->name, sizeof r->name, "%s", b ? b + 1 : file); }
        r->rom = dfs_rom_addr(file + 5);
        if (!r->rom) r->rom = dfs_rom_addr(file + 4);
        r->block_start = -ROM_BLOCK;
        SDL_RWops *c = SDL_AllocRW();
        c->size = rom_size; c->seek = rom_seek; c->read = rom_read; c->write = rom_write; c->close = rom_close;
        c->hidden.unknown.data1 = r;
        return c;
    }
    SDL_RWops *c = SDL_AllocRW();
    c->size = stdio_size; c->seek = stdio_seek; c->read = stdio_read;
    c->write = stdio_write; c->close = stdio_close;
    c->hidden.stdio.fp = f; c->hidden.stdio.autoclose = 1;
    return c;
}

static Sint64 mem_size(SDL_RWops *c) { return c->hidden.mem.stop - c->hidden.mem.base; }
static Sint64 mem_seek(SDL_RWops *c, Sint64 off, int whence)
{
    Uint8 *p;
    switch (whence) {
    case RW_SEEK_SET: p = c->hidden.mem.base + off; break;
    case RW_SEEK_CUR: p = c->hidden.mem.here + off; break;
    case RW_SEEK_END: p = c->hidden.mem.stop + off; break;
    default: return -1;
    }
    if (p < c->hidden.mem.base) p = c->hidden.mem.base;
    if (p > c->hidden.mem.stop) p = c->hidden.mem.stop;
    c->hidden.mem.here = p;
    return p - c->hidden.mem.base;
}
static size_t mem_read(SDL_RWops *c, void *p, size_t s, size_t n)
{
    if (!s) return 0;
    size_t avail = (size_t)(c->hidden.mem.stop - c->hidden.mem.here) / s;
    if (n > avail) n = avail;
    memcpy(p, c->hidden.mem.here, n * s);
    c->hidden.mem.here += n * s;
    return n;
}
static size_t mem_write(SDL_RWops *c, const void *p, size_t s, size_t n)
{
    if (!s) return 0;
    size_t avail = (size_t)(c->hidden.mem.stop - c->hidden.mem.here) / s;
    if (n > avail) n = avail;
    memcpy(c->hidden.mem.here, p, n * s);
    c->hidden.mem.here += n * s;
    return n;
}
static size_t mem_nowrite(SDL_RWops *c, const void *p, size_t s, size_t n) { (void)c; (void)p; (void)s; (void)n; return 0; }
static int mem_close(SDL_RWops *c) { free(c); return 0; }

SDL_RWops *SDL_RWFromMem(void *mem, int size)
{
    SDL_RWops *c = SDL_AllocRW();
    c->size = mem_size; c->seek = mem_seek; c->read = mem_read; c->write = mem_write; c->close = mem_close;
    c->hidden.mem.base = c->hidden.mem.here = mem;
    c->hidden.mem.stop = (Uint8 *)mem + size;
    return c;
}
SDL_RWops *SDL_RWFromConstMem(const void *mem, int size)
{
    SDL_RWops *c = SDL_RWFromMem((void *)mem, size);
    c->write = mem_nowrite;
    return c;
}

Uint8  SDL_ReadU8(SDL_RWops *s) { Uint8 v = 0; SDL_RWread(s, &v, 1, 1); return v; }
Uint16 SDL_ReadBE16(SDL_RWops *s) { Uint16 v = 0; SDL_RWread(s, &v, 2, 1); return v; }
Uint32 SDL_ReadBE32(SDL_RWops *s) { Uint32 v = 0; SDL_RWread(s, &v, 4, 1); return v; }
Uint64 SDL_ReadBE64(SDL_RWops *s) { Uint64 v = 0; SDL_RWread(s, &v, 8, 1); return v; }
Uint16 SDL_ReadLE16(SDL_RWops *s) { return SDL_Swap16(SDL_ReadBE16(s)); }
Uint32 SDL_ReadLE32(SDL_RWops *s) { return SDL_Swap32(SDL_ReadBE32(s)); }
size_t SDL_WriteU8(SDL_RWops *d, Uint8 v) { return SDL_RWwrite(d, &v, 1, 1); }
size_t SDL_WriteBE16(SDL_RWops *d, Uint16 v) { return SDL_RWwrite(d, &v, 2, 1); }
size_t SDL_WriteBE32(SDL_RWops *d, Uint32 v) { return SDL_RWwrite(d, &v, 4, 1); }
size_t SDL_WriteLE16(SDL_RWops *d, Uint16 v) { v = SDL_Swap16(v); return SDL_RWwrite(d, &v, 2, 1); }
size_t SDL_WriteLE32(SDL_RWops *d, Uint32 v) { v = SDL_Swap32(v); return SDL_RWwrite(d, &v, 4, 1); }

/* =========================================================== pixel formats */
static void mask_info(Uint32 m, Uint8 *shift, Uint8 *loss)
{
    Uint8 s = 0, l = 8;
    if (m) { while (!(m & 1)) { m >>= 1; s++; } while (m & 1) { m >>= 1; l--; } }
    *shift = s; *loss = l;
}

static SDL_PixelFormat *format_from_masks(int depth, Uint32 R, Uint32 G, Uint32 B, Uint32 A)
{
    SDL_PixelFormat *f = calloc(1, sizeof *f);
    f->BitsPerPixel = (Uint8)depth;
    f->BytesPerPixel = (Uint8)((depth + 7) / 8);
    f->refcount = 1;
    if (depth == 8) {
        f->format = SDL_PIXELFORMAT_INDEX8;
        f->palette = calloc(1, sizeof(SDL_Palette));
        f->palette->ncolors = 256;
        f->palette->colors = calloc(256, sizeof(SDL_Color));
        for (int i = 0; i < 256; i++) {
            SDL_Color *c = &f->palette->colors[i];
            c->r = c->g = c->b = (Uint8)i; c->a = 255;
        }
        f->Rloss = f->Gloss = f->Bloss = f->Aloss = 8;
        return f;
    }
    if (!R && !G && !B) {
        /* Callers that pass zero masks get the N64 framebuffer formats. */
        if (depth == 16) { R = 0xF800; G = 0x07C0; B = 0x003E; A = 0x0001; }
        else { R = 0xFF000000; G = 0x00FF0000; B = 0x0000FF00; A = 0x000000FF; }
    }
    f->Rmask = R; f->Gmask = G; f->Bmask = B; f->Amask = A;
    mask_info(R, &f->Rshift, &f->Rloss);
    mask_info(G, &f->Gshift, &f->Gloss);
    mask_info(B, &f->Bshift, &f->Bloss);
    mask_info(A, &f->Ashift, &f->Aloss);
    if (depth == 16) f->format = (A ? SDL_PIXELFORMAT_RGBA5551 : SDL_PIXELFORMAT_RGB565);
    else f->format = (R == 0x00FF0000) ? SDL_PIXELFORMAT_ARGB8888 : SDL_PIXELFORMAT_RGBA8888;
    return f;
}

SDL_PixelFormat *SDL_AllocFormat(Uint32 pf)
{
    switch (pf) {
    case SDL_PIXELFORMAT_INDEX8:   return format_from_masks(8, 0, 0, 0, 0);
    case SDL_PIXELFORMAT_RGB565:   return format_from_masks(16, 0xF800, 0x07E0, 0x001F, 0);
    case SDL_PIXELFORMAT_RGBA5551: return format_from_masks(16, 0xF800, 0x07C0, 0x003E, 0x0001);
    case SDL_PIXELFORMAT_ARGB8888: return format_from_masks(32, 0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000);
    case SDL_PIXELFORMAT_BGRA8888: return format_from_masks(32, 0x0000FF00, 0x00FF0000, 0xFF000000, 0x000000FF);
    default:                       return format_from_masks(32, 0xFF000000, 0x00FF0000, 0x0000FF00, 0x000000FF);
    }
}
void SDL_FreeFormat(SDL_PixelFormat *f)
{
    if (!f || --f->refcount > 0) return;
    if (f->palette) { free(f->palette->colors); free(f->palette); }
    free(f);
}

Uint32 SDL_MapRGBA(const SDL_PixelFormat *f, Uint8 r, Uint8 g, Uint8 b, Uint8 a)
{
    if (f->palette) {
        /* nearest palette entry, cached per RGB444 bucket (blits of true-colour
         * pictures into 8-bit surfaces would otherwise search 256 entries per pixel) */
        static Uint16 cache[4096];
        static const SDL_Palette *cache_pal;
        static Uint32 cache_ver;
        if (cache_pal != f->palette || cache_ver != f->palette->version) {
            memset(cache, 0xFF, sizeof cache);
            cache_pal = f->palette; cache_ver = f->palette->version;
        }
        unsigned key = ((unsigned)(r >> 4) << 8) | ((unsigned)(g >> 4) << 4) | (b >> 4);
        if (cache[key] != 0xFFFF) return cache[key];
        int best = 0, bestd = 1 << 30;
        for (int i = 0; i < f->palette->ncolors; i++) {
            const SDL_Color *c = &f->palette->colors[i];
            int dr = c->r - r, dg = c->g - g, db = c->b - b, d = dr * dr + dg * dg + db * db;
            if (d < bestd) { bestd = d; best = i; if (!d) break; }
        }
        cache[key] = (Uint16)best;
        return (Uint32)best;
    }
    return ((Uint32)(r >> f->Rloss) << f->Rshift) | ((Uint32)(g >> f->Gloss) << f->Gshift) |
           ((Uint32)(b >> f->Bloss) << f->Bshift) | (((Uint32)(a >> f->Aloss) << f->Ashift) & f->Amask);
}
Uint32 SDL_MapRGB(const SDL_PixelFormat *f, Uint8 r, Uint8 g, Uint8 b) { return SDL_MapRGBA(f, r, g, b, 255); }

static inline Uint8 expand(Uint32 v, Uint8 loss) { if (loss >= 8) return 0; v <<= loss; return (Uint8)(v | (v >> (8 - loss))); }
void SDL_GetRGBA(Uint32 p, const SDL_PixelFormat *f, Uint8 *r, Uint8 *g, Uint8 *b, Uint8 *a)
{
    if (f->palette) {
        const SDL_Color *c = &f->palette->colors[p & 0xFF];
        *r = c->r; *g = c->g; *b = c->b; if (a) *a = 255;
        return;
    }
    *r = expand((p & f->Rmask) >> f->Rshift, f->Rloss);
    *g = expand((p & f->Gmask) >> f->Gshift, f->Gloss);
    *b = expand((p & f->Bmask) >> f->Bshift, f->Bloss);
    if (a) *a = f->Amask ? expand((p & f->Amask) >> f->Ashift, f->Aloss) : 255;
}
void SDL_GetRGB(Uint32 p, const SDL_PixelFormat *f, Uint8 *r, Uint8 *g, Uint8 *b) { SDL_GetRGBA(p, f, r, g, b, NULL); }

int SDL_SetPaletteColors(SDL_Palette *p, const SDL_Color *colors, int first, int n)
{
    if (!p || first < 0 || first + n > p->ncolors) return -1;
    memcpy(p->colors + first, colors, (size_t)n * sizeof(SDL_Color));
    p->version++;
    return 0;
}
int SDL_SetSurfacePalette(SDL_Surface *s, SDL_Palette *p)
{
    if (!s->format->palette || !p) return -1;
    return SDL_SetPaletteColors(s->format->palette, p->colors, 0, p->ncolors < 256 ? p->ncolors : 256);
}

/* =========================================================== surfaces */
static SDL_Surface *surface_new(void *pixels, int w, int h, SDL_PixelFormat *f, int pitch)
{
    SDL_Surface *s = calloc(1, sizeof *s);
    s->format = f; s->w = w; s->h = h; s->refcount = 1; s->alpha_mod = 255;
    if (pixels) { s->pixels = pixels; s->pitch = pitch; s->flags = SDL_PREALLOC; }
    else {
        s->pitch = (w * f->BytesPerPixel + 7) & ~7;   /* 8-byte rows suit the RDP and memcpy */
        /* 64-byte aligned: the RDP can only draw into images that start on a
         * 64-byte boundary (the screen surface is its render target) */
        s->pixels = memalign(64, (size_t)s->pitch * h);   /* cached RAM: the CPU draws into these */
        if (!s->pixels) {
            /* Make out-of-memory obvious instead of a NULL crash somewhere later. */
            heap_stats_t hs; sys_get_heap_stats(&hs);
            static char report[1024];
            extern int memtrack_report(char *buf, int len);
            memtrack_report(report, sizeof report);
            assertf(0, "Out of memory: %dx%d surface, %d bpp (%d KB)\n"
                       "heap: %d KB used, %d KB free, %d KB total\n%s",
                    w, h, f->BitsPerPixel, s->pitch * h / 1024,
                    hs.used / 1024, hs.free / 1024, hs.total / 1024, report);
        }
        memset(s->pixels, 0, (size_t)s->pitch * h);
    }
    s->clip_rect.w = w; s->clip_rect.h = h;
    return s;
}
SDL_Surface *SDL_CreateRGBSurface(Uint32 fl, int w, int h, int d, Uint32 R, Uint32 G, Uint32 B, Uint32 A)
{ (void)fl; return surface_new(NULL, w, h, format_from_masks(d, R, G, B, A), 0); }
SDL_Surface *SDL_CreateRGBSurfaceFrom(void *px, int w, int h, int d, int pitch, Uint32 R, Uint32 G, Uint32 B, Uint32 A)
{ return surface_new(px, w, h, format_from_masks(d, R, G, B, A), pitch); }
SDL_Surface *SDL_CreateRGBSurfaceWithFormat(Uint32 fl, int w, int h, int d, Uint32 pf)
{ (void)fl; (void)d; return surface_new(NULL, w, h, SDL_AllocFormat(pf), 0); }
extern int n64_frame_open;
extern void n64_rdp_sync_c(void);
void SDL_FreeSurface(SDL_Surface *s)
{
    if (!s || (s->flags & SDL_DONTFREE) || --s->refcount > 0) return;
    if (n64_frame_open && !(s->flags & SDL_PREALLOC)) n64_rdp_sync_c();
    if (!(s->flags & SDL_PREALLOC)) free(s->pixels);
    SDL_FreeFormat(s->format);
    free(s);
}
/* the CPU is about to use a surface: if the RDP is still drawing the last frame, on the game's picture, that first */
extern int n64_frame_open;   /* Rasterizer_N64.cpp, n64_view_sent */
extern void n64_rdp_sync_c(void);
static const void *g_frame_pic;   /* the game's picture, as last copied to the screen */
static inline void cpu_uses(const SDL_Surface *s) { if (n64_frame_open && (s->pixels == g_frame_pic || !g_frame_pic)) n64_rdp_sync_c(); }
int SDL_LockSurface(SDL_Surface *s) { cpu_uses(s); s->locked++; return 0; }
void SDL_UnlockSurface(SDL_Surface *s) { if (s->locked) s->locked--; }
int SDL_SetColorKey(SDL_Surface *s, int flag, Uint32 key) { s->has_colorkey = flag; s->colorkey = key; return 0; }
int SDL_SetSurfaceAlphaMod(SDL_Surface *s, Uint8 a) { s->alpha_mod = a; return 0; }
int SDL_SetSurfaceBlendMode(SDL_Surface *s, SDL_BlendMode m) { s->blend = m; return 0; }
int SDL_SetSurfaceRLE(SDL_Surface *s, int flag) { (void)s; (void)flag; return 0; }
SDL_bool SDL_SetClipRect(SDL_Surface *s, const SDL_Rect *r)
{
    SDL_Rect full = { 0, 0, s->w, s->h };
    if (!r) { s->clip_rect = full; return SDL_TRUE; }
    int x0 = r->x > 0 ? r->x : 0, y0 = r->y > 0 ? r->y : 0;
    int x1 = r->x + r->w < s->w ? r->x + r->w : s->w, y1 = r->y + r->h < s->h ? r->y + r->h : s->h;
    s->clip_rect.x = x0; s->clip_rect.y = y0;
    s->clip_rect.w = x1 > x0 ? x1 - x0 : 0; s->clip_rect.h = y1 > y0 ? y1 - y0 : 0;
    return s->clip_rect.w && s->clip_rect.h ? SDL_TRUE : SDL_FALSE;
}

static inline Uint32 get_px(const SDL_Surface *s, int x, int y)
{
    const Uint8 *p = (const Uint8 *)s->pixels + y * s->pitch + x * s->format->BytesPerPixel;
    switch (s->format->BytesPerPixel) {
    case 1: return *p;
    case 2: return *(const Uint16 *)p;
    case 3: return (Uint32)p[0] << 16 | (Uint32)p[1] << 8 | p[2];   /* big-endian byte order */
    default: return *(const Uint32 *)p;
    }
}
static inline void put_px(SDL_Surface *s, int x, int y, Uint32 v)
{
    Uint8 *p = (Uint8 *)s->pixels + y * s->pitch + x * s->format->BytesPerPixel;
    switch (s->format->BytesPerPixel) {
    case 1: *p = (Uint8)v; break;
    case 2: *(Uint16 *)p = (Uint16)v; break;
    case 3: p[0] = (Uint8)(v >> 16); p[1] = (Uint8)(v >> 8); p[2] = (Uint8)v; break;
    default: *(Uint32 *)p = v; break;
    }
}

int SDL_FillRect(SDL_Surface *d, const SDL_Rect *r, Uint32 color)
{
    cpu_uses(d);
    SDL_Rect a = r ? *r : (SDL_Rect){ 0, 0, d->w, d->h };
    const SDL_Rect *c = &d->clip_rect;
    int x0 = a.x > c->x ? a.x : c->x, y0 = a.y > c->y ? a.y : c->y;
    int x1 = a.x + a.w < c->x + c->w ? a.x + a.w : c->x + c->w;
    int y1 = a.y + a.h < c->y + c->h ? a.y + a.h : c->y + c->h;
    if (x1 <= x0 || y1 <= y0) return 0;
    int bpp = d->format->BytesPerPixel;
    for (int y = y0; y < y1; y++) {
        Uint8 *row = (Uint8 *)d->pixels + y * d->pitch + x0 * bpp;
        if (bpp == 1) memset(row, (int)color, (size_t)(x1 - x0));
        else if (bpp == 2) { Uint16 *p = (Uint16 *)row; for (int x = x0; x < x1; x++) *p++ = (Uint16)color; }
        else { Uint32 *p = (Uint32 *)row; for (int x = x0; x < x1; x++) *p++ = color; }
    }
    return 0;
}

/* Builds a lookup from an 8-bit source palette into the destination format. */
/* Two palettes with the same colours: indices can be copied as they are. */
static int same_palette(const SDL_PixelFormat *sf, const SDL_PixelFormat *df)
{
    if (!sf->palette || !df->palette) return !sf->palette == !df->palette;
    return sf->palette == df->palette ||
           (sf->palette->ncolors == df->palette->ncolors &&
            !memcmp(sf->palette->colors, df->palette->colors, sf->palette->ncolors * sizeof(SDL_Color)));
}

static void palette_lut(const SDL_Surface *src, const SDL_PixelFormat *df, Uint32 lut[256])
{
    for (int i = 0; i < 256; i++) {
        const SDL_Color *c = &src->format->palette->colors[i];
        lut[i] = SDL_MapRGBA(df, c->r, c->g, c->b, 255);
    }
}

int SDL_UpperBlit(SDL_Surface *src, const SDL_Rect *sr, SDL_Surface *dst, SDL_Rect *dr)
{
    cpu_uses(src); cpu_uses(dst);
    SDL_Rect s = sr ? *sr : (SDL_Rect){ 0, 0, src->w, src->h };
    int dx = dr ? dr->x : 0, dy = dr ? dr->y : 0;
    /* clip against source bounds */
    if (s.x < 0) { dx -= s.x; s.w += s.x; s.x = 0; }
    if (s.y < 0) { dy -= s.y; s.h += s.y; s.y = 0; }
    if (s.x + s.w > src->w) s.w = src->w - s.x;
    if (s.y + s.h > src->h) s.h = src->h - s.y;
    /* clip against destination clip rect */
    const SDL_Rect *c = &dst->clip_rect;
    if (dx < c->x) { s.x += c->x - dx; s.w -= c->x - dx; dx = c->x; }
    if (dy < c->y) { s.y += c->y - dy; s.h -= c->y - dy; dy = c->y; }
    if (dx + s.w > c->x + c->w) s.w = c->x + c->w - dx;
    if (dy + s.h > c->y + c->h) s.h = c->y + c->h - dy;
    if (dr) { dr->x = dx; dr->y = dy; dr->w = s.w > 0 ? s.w : 0; dr->h = s.h > 0 ? s.h : 0; }
    if (s.w <= 0 || s.h <= 0) return 0;

    const SDL_PixelFormat *sf = src->format, *df = dst->format;
    int same = sf->BytesPerPixel == df->BytesPerPixel && sf->Rmask == df->Rmask &&
               sf->Gmask == df->Gmask && sf->Bmask == df->Bmask && same_palette(sf, df);
    int blend = (src->blend == SDL_BLENDMODE_BLEND && (sf->Amask || src->alpha_mod < 255));

    if (same && !src->has_colorkey && !blend) {
        size_t bytes = (size_t)s.w * sf->BytesPerPixel;
        for (int y = 0; y < s.h; y++)
            memcpy((Uint8 *)dst->pixels + (dy + y) * dst->pitch + dx * df->BytesPerPixel,
                   (Uint8 *)src->pixels + (s.y + y) * src->pitch + s.x * sf->BytesPerPixel, bytes);
        return 0;
    }

    if (sf->BytesPerPixel == 2 && df->BytesPerPixel == 2 && sf->Gmask == 0x07E0 && df->Gmask == 0x07C0 &&
        !src->has_colorkey && !blend) {   /* RGB565 → RGBA5551 */
        /* This copies every finished frame into the (uncached) framebuffer,
         * where each store is a separate bus write: convert and store four
         * pixels at a time as one 64-bit word when the rows allow it. */
        for (int y = 0; y < s.h; y++) {
            const Uint16 *sp = (const Uint16 *)((const Uint8 *)src->pixels + (s.y + y) * src->pitch) + s.x;
            Uint16 *dp = (Uint16 *)((Uint8 *)dst->pixels + (dy + y) * dst->pitch) + dx;
            int x = 0;
            if ((((uintptr_t)sp | (uintptr_t)dp) & 7) == 0) {
                const uint64_t *s64 = (const uint64_t *)sp;
                uint64_t *d64 = (uint64_t *)dp;
                int n4 = s.w >> 2;
                for (int i = 0; i < n4; i++) {
                    uint64_t p = s64[i];
                    d64[i] = (p & 0xFFC0FFC0FFC0FFC0ull) | ((p & 0x001F001F001F001Full) << 1) | 0x0001000100010001ull;
                }
                x = n4 << 2;
            }
            for (; x < s.w; x++) { Uint16 p = sp[x]; dp[x] = (Uint16)((p & 0xFFC0) | ((p & 0x001F) << 1) | 1); }
        }
        return 0;
    }

    Uint32 lut[256];
    int use_lut = sf->palette && !same;
    if (use_lut) palette_lut(src, df, lut);
    /* fast path: 8-bit palette → 16-bit (the 3D view onto the screen, every frame) */
    if (use_lut && sf->BytesPerPixel == 1 && df->BytesPerPixel == 2 && !src->has_colorkey && !blend) {
        Uint16 lut16[256];
        for (int i = 0; i < 256; i++) lut16[i] = (Uint16)lut[i];
        for (int y = 0; y < s.h; y++) {
            const Uint8 *sp = (const Uint8 *)src->pixels + (s.y + y) * src->pitch + s.x;
            Uint16 *dp = (Uint16 *)((Uint8 *)dst->pixels + (dy + y) * dst->pitch) + dx;
            for (int x = 0; x < s.w; x++) dp[x] = lut16[sp[x]];
        }
        return 0;
    }
    for (int y = 0; y < s.h; y++) {
        for (int x = 0; x < s.w; x++) {
            Uint32 p = get_px(src, s.x + x, s.y + y);
            if (src->has_colorkey && p == src->colorkey) continue;
            if (same && !blend) { put_px(dst, dx + x, dy + y, p); continue; }
            if (use_lut && !blend) { put_px(dst, dx + x, dy + y, lut[p & 0xFF]); continue; }
            Uint8 r, g, b, a;
            SDL_GetRGBA(p, sf, &r, &g, &b, &a);
            if (blend) {
                unsigned alpha = (unsigned)a * src->alpha_mod / 255;
                if (!alpha) continue;
                Uint8 r0, g0, b0;
                SDL_GetRGB(get_px(dst, dx + x, dy + y), df, &r0, &g0, &b0);
                r = (Uint8)((r * alpha + r0 * (255 - alpha)) / 255);
                g = (Uint8)((g * alpha + g0 * (255 - alpha)) / 255);
                b = (Uint8)((b * alpha + b0 * (255 - alpha)) / 255);
                a = 255;
            }
            put_px(dst, dx + x, dy + y, SDL_MapRGBA(df, r, g, b, a));
        }
    }
    return 0;
}

/* N64 extension: scaled blit that averages every source pixel each destination
 * pixel covers (a box filter), for shrinking text-heavy screens such as
 * Marathon's 640x320 terminal. Slower than SDL_BlitScaled; no blending or
 * colour key. */
int sdl_n64_blit_smooth(SDL_Surface *src, const SDL_Rect *sr, SDL_Surface *dst, const SDL_Rect *dr)
{
    cpu_uses(src); cpu_uses(dst);
    SDL_Rect s = sr ? *sr : (SDL_Rect){ 0, 0, src->w, src->h };
    SDL_Rect d = dr ? *dr : (SDL_Rect){ 0, 0, dst->w, dst->h };
    if (s.w <= 0 || s.h <= 0 || d.w <= 0 || d.h <= 0) return 0;
    const SDL_Rect *c = &dst->clip_rect;
    const SDL_PixelFormat *sf = src->format;
    Uint8 pr[256], pg[256], pb[256];
    if (sf->palette)
        for (int i = 0; i < 256; i++) {
            pr[i] = sf->palette->colors[i].r; pg[i] = sf->palette->colors[i].g; pb[i] = sf->palette->colors[i].b;
        }
    for (int y = 0; y < d.h; y++) {
        int dy = d.y + y;
        if (dy < c->y || dy >= c->y + c->h) continue;
        int y0 = s.y + y * s.h / d.h, y1 = s.y + (y + 1) * s.h / d.h;
        if (y1 <= y0) y1 = y0 + 1;
        for (int x = 0; x < d.w; x++) {
            int dx = d.x + x;
            if (dx < c->x || dx >= c->x + c->w) continue;
            int x0 = s.x + x * s.w / d.w, x1 = s.x + (x + 1) * s.w / d.w;
            if (x1 <= x0) x1 = x0 + 1;
            unsigned r = 0, g = 0, b = 0, n = 0;
            for (int yy = y0; yy < y1; yy++) {
                const Uint8 *row = (const Uint8 *)src->pixels + yy * src->pitch;
                for (int xx = x0; xx < x1; xx++, n++) {
                    if (sf->palette) { Uint8 i = row[xx]; r += pr[i]; g += pg[i]; b += pb[i]; }
                    else { Uint8 cr, cg, cb; SDL_GetRGB(get_px(src, xx, yy), sf, &cr, &cg, &cb); r += cr; g += cg; b += cb; }
                }
            }
            put_px(dst, dx, dy, SDL_MapRGB(dst->format, (Uint8)(r / n), (Uint8)(g / n), (Uint8)(b / n)));
        }
    }
    return 0;
}

int SDL_BlitScaled(SDL_Surface *src, const SDL_Rect *sr, SDL_Surface *dst, SDL_Rect *dr)
{
    cpu_uses(src); cpu_uses(dst);
    SDL_Rect s = sr ? *sr : (SDL_Rect){ 0, 0, src->w, src->h };
    SDL_Rect d = dr ? *dr : (SDL_Rect){ 0, 0, dst->w, dst->h };
    if (s.w == d.w && s.h == d.h) return SDL_UpperBlit(src, &s, dst, &d);
    if (d.w <= 0 || d.h <= 0 || s.w <= 0 || s.h <= 0) return 0;

    /* clip the destination; map each destination pixel back to a source pixel
     * (nearest neighbour), converting formats on the fly: no temporary buffers */
    const SDL_Rect *c = &dst->clip_rect;
    int x0 = d.x > c->x ? d.x : c->x, y0 = d.y > c->y ? d.y : c->y;
    int x1 = d.x + d.w < c->x + c->w ? d.x + d.w : c->x + c->w;
    int y1 = d.y + d.h < c->y + c->h ? d.y + d.h : c->y + c->h;
    if (dr) *dr = d;
    if (x1 <= x0 || y1 <= y0) return 0;

    const SDL_PixelFormat *sf = src->format, *df = dst->format;
    uint32_t xstep = ((uint32_t)s.w << 16) / (uint32_t)d.w, ystep = ((uint32_t)s.h << 16) / (uint32_t)d.h;

    /* fast path: 16-bit RGB565 → the N64's RGBA5551 framebuffer format */
    if (sf->BytesPerPixel == 2 && df->BytesPerPixel == 2 && sf->Gmask == 0x07E0 && df->Gmask == 0x07C0 && !src->has_colorkey) {
        for (int y = y0; y < y1; y++) {
            const Uint16 *srow = (const Uint16 *)((const Uint8 *)src->pixels + (s.y + (int)(((uint32_t)(y - d.y) * ystep) >> 16)) * src->pitch) + s.x;
            Uint16 *drow = (Uint16 *)((Uint8 *)dst->pixels + y * dst->pitch);
            uint32_t sx = (uint32_t)(x0 - d.x) * xstep;
            for (int x = x0; x < x1; x++, sx += xstep) {
                Uint16 p = srow[sx >> 16];
                drow[x] = (Uint16)((p & 0xFFC0) | ((p & 0x001F) << 1) | 1);
            }
        }
        return 0;
    }

    /* fast path: RGBA5551 → RGBA5551 (since the RDP renderer, all screen
     * surfaces: e.g. the 640x480 menus shrunk to the 320x240 framebuffer) */
    if (sf->BytesPerPixel == 2 && df->BytesPerPixel == 2 && sf->Gmask == 0x07C0 && df->Gmask == 0x07C0 &&
        sf->Rmask == df->Rmask && sf->Bmask == df->Bmask && !src->has_colorkey &&
        !(src->blend == SDL_BLENDMODE_BLEND && (sf->Amask || src->alpha_mod < 255))) {
        const Uint16 opaque = df->Amask ? (Uint16)df->Amask : 0;
        for (int y = y0; y < y1; y++) {
            const Uint16 *srow = (const Uint16 *)((const Uint8 *)src->pixels + (s.y + (int)(((uint32_t)(y - d.y) * ystep) >> 16)) * src->pitch) + s.x;
            Uint16 *drow = (Uint16 *)((Uint8 *)dst->pixels + y * dst->pitch);
            uint32_t sx = (uint32_t)(x0 - d.x) * xstep;
            if (xstep == 0x20000) {   /* exact 2:1, the usual case */
                const Uint16 *sp = srow + (sx >> 16);
                for (int x = x0; x < x1; x++, sp += 2) drow[x] = (Uint16)(*sp | opaque);
            } else
                for (int x = x0; x < x1; x++, sx += xstep) drow[x] = (Uint16)(srow[sx >> 16] | opaque);
        }
        return 0;
    }

    int same = sf->BytesPerPixel == df->BytesPerPixel && sf->Rmask == df->Rmask && sf->Gmask == df->Gmask &&
               sf->Bmask == df->Bmask && same_palette(sf, df);
    int blend = (src->blend == SDL_BLENDMODE_BLEND && (sf->Amask || src->alpha_mod < 255));
    Uint32 lut[256];
    int use_lut = sf->palette && !same;
    if (use_lut) palette_lut(src, df, lut);
    /* fast path: 8-bit palette → 16-bit (the half-resolution 3D view, every frame) */
    if (use_lut && sf->BytesPerPixel == 1 && df->BytesPerPixel == 2 && !src->has_colorkey && !blend) {
        Uint16 lut16[256];
        for (int i = 0; i < 256; i++) lut16[i] = (Uint16)lut[i];
        for (int y = y0; y < y1; y++) {
            const Uint8 *srow = (const Uint8 *)src->pixels + (s.y + (int)(((uint32_t)(y - d.y) * ystep) >> 16)) * src->pitch + s.x;
            Uint16 *drow = (Uint16 *)((Uint8 *)dst->pixels + y * dst->pitch);
            uint32_t sx = (uint32_t)(x0 - d.x) * xstep;
            for (int x = x0; x < x1; x++, sx += xstep) drow[x] = lut16[srow[sx >> 16]];
        }
        return 0;
    }
    for (int y = y0; y < y1; y++) {
        int syy = s.y + (int)(((uint32_t)(y - d.y) * ystep) >> 16);
        uint32_t sx = (uint32_t)(x0 - d.x) * xstep;
        for (int x = x0; x < x1; x++, sx += xstep) {
            Uint32 p = get_px(src, s.x + (int)(sx >> 16), syy);
            if (src->has_colorkey && p == src->colorkey) continue;
            if (same && !blend) { put_px(dst, x, y, p); continue; }
            if (use_lut && !blend) { put_px(dst, x, y, lut[p & 0xFF]); continue; }
            Uint8 r, g, b, a;
            SDL_GetRGBA(p, sf, &r, &g, &b, &a);
            if (blend) {
                unsigned alpha = (unsigned)a * src->alpha_mod / 255;
                if (!alpha) continue;
                Uint8 r0, g0, b0;
                SDL_GetRGB(get_px(dst, x, y), df, &r0, &g0, &b0);
                r = (Uint8)((r * alpha + r0 * (255 - alpha)) / 255);
                g = (Uint8)((g * alpha + g0 * (255 - alpha)) / 255);
                b = (Uint8)((b * alpha + b0 * (255 - alpha)) / 255);
                a = 255;
            }
            put_px(dst, x, y, SDL_MapRGBA(df, r, g, b, a));
        }
    }
    return 0;
}

int SDL_SoftStretch(SDL_Surface *src, const SDL_Rect *sr, SDL_Surface *dst, const SDL_Rect *dr)
{ SDL_Rect d = dr ? *dr : (SDL_Rect){ 0, 0, dst->w, dst->h }; return SDL_BlitScaled(src, sr, dst, &d); }
int SDL_SoftStretchLinear(SDL_Surface *src, const SDL_Rect *sr, SDL_Surface *dst, const SDL_Rect *dr)
{ return SDL_SoftStretch(src, sr, dst, dr); }   /* nearest-neighbour is fine at N64 resolution */

SDL_Surface *SDL_ConvertSurface(SDL_Surface *src, const SDL_PixelFormat *f, Uint32 flags)
{
    (void)flags;
    SDL_Surface *d = SDL_CreateRGBSurface(0, src->w, src->h, f->BitsPerPixel, f->Rmask, f->Gmask, f->Bmask, f->Amask);
    if (!d) return NULL;
    if (f->palette) SDL_SetPaletteColors(d->format->palette, f->palette->colors, 0, f->palette->ncolors);
    SDL_BlendMode b = src->blend; int ck = src->has_colorkey;
    src->blend = SDL_BLENDMODE_NONE; src->has_colorkey = 0;
    SDL_UpperBlit(src, NULL, d, NULL);
    src->blend = b; src->has_colorkey = ck;
    return d;
}
SDL_Surface *SDL_ConvertSurfaceFormat(SDL_Surface *src, Uint32 pf, Uint32 flags)
{
    SDL_PixelFormat *f = SDL_AllocFormat(pf);
    SDL_Surface *d = SDL_ConvertSurface(src, f, flags);
    SDL_FreeFormat(f);
    return d;
}

/* BMP: only needed for a few built-in images; 8/24/32-bit uncompressed. */
SDL_Surface *SDL_LoadBMP_RW(SDL_RWops *in, int freesrc)
{
    SDL_Surface *s = NULL;
    if (!in) return NULL;
    Uint8 h[54];
    if (SDL_RWread(in, h, 1, 54) != 54 || h[0] != 'B' || h[1] != 'M') { SDL_SetError("not a BMP"); goto done; }
    Uint32 off = h[10] | h[11] << 8 | h[12] << 16 | (Uint32)h[13] << 24;
    Uint32 hdr = h[14] | h[15] << 8 | h[16] << 16 | (Uint32)h[17] << 24;
    Sint32 w = (Sint32)(h[18] | h[19] << 8 | h[20] << 16 | (Uint32)h[21] << 24);
    Sint32 ht = (Sint32)(h[22] | h[23] << 8 | h[24] << 16 | (Uint32)h[25] << 24);
    int bpp = h[28] | h[29] << 8, comp = h[30];
    int flip = ht > 0; if (ht < 0) ht = -ht;
    if (comp != 0 || (bpp != 8 && bpp != 24 && bpp != 32)) { SDL_SetError("unsupported BMP"); goto done; }
    s = bpp == 8 ? SDL_CreateRGBSurface(0, w, ht, 8, 0, 0, 0, 0)
                 : SDL_CreateRGBSurface(0, w, ht, 32, 0x00FF0000, 0x0000FF00, 0x000000FF, bpp == 32 ? 0xFF000000 : 0);
    if (!s) goto done;
    if (bpp == 8) {
        SDL_RWseek(in, 14 + hdr, RW_SEEK_SET);
        for (int i = 0; i < 256; i++) {
            Uint8 q[4]; SDL_RWread(in, q, 1, 4);
            s->format->palette->colors[i] = (SDL_Color){ q[2], q[1], q[0], 255 };
        }
    }
    SDL_RWseek(in, off, RW_SEEK_SET);
    int rowbytes = ((w * bpp / 8) + 3) & ~3;
    Uint8 *row = malloc((size_t)rowbytes);
    for (int y = 0; y < ht; y++) {
        SDL_RWread(in, row, 1, (size_t)rowbytes);
        int ty = flip ? ht - 1 - y : y;
        for (int x = 0; x < w; x++) {
            if (bpp == 8) put_px(s, x, ty, row[x]);
            else {
                const Uint8 *p = row + x * (bpp / 8);
                Uint32 a = bpp == 32 ? p[3] : 0;
                put_px(s, x, ty, a << 24 | (Uint32)p[2] << 16 | (Uint32)p[1] << 8 | p[0]);
            }
        }
    }
    free(row);
done:
    if (freesrc) SDL_RWclose(in);
    return s;
}
int SDL_SaveBMP_RW(SDL_Surface *s, SDL_RWops *d, int freedst)
{
    (void)s;   /* screenshots are not supported on N64 */
    if (freedst && d) SDL_RWclose(d);
    return SDL_SetError("SDL_SaveBMP is not supported on N64");
}

/* =========================================================== video */
/* One window: a 16-bit surface the size of the N64 display. Aleph One draws
 * into it; SDL_UpdateWindowSurface / SDL_RenderPresent copy it to the
 * framebuffer libdragon is about to show. */
struct SDL_Window   { SDL_Surface *surface; int w, h; Uint32 flags; };
struct SDL_Renderer { SDL_Window *win; int lw, lh; Uint32 clear; };
struct SDL_Texture  { SDL_Surface *surf; Uint32 format; int access, w, h; };
static struct SDL_Window g_window;
static struct SDL_Renderer g_renderer;
static int g_display_w = 320, g_display_h = 240;

/* ---- diagnostics: on-screen status line and a hang watchdog ----
 * N64_DEBUG_OVERLAY (on by default for now) prints a frame counter and free
 * heap in the corner. The watchdog stops the game with libdragon's error screen
 * (which shows where the code is stuck) when it has neither drawn a frame nor
 * polled input for N64_WATCHDOG_MS. */
static int g_overlay_on;   /* defined below with the controller code; L toggles it while paused */
void n64_prof_frame(void) { n64_prof_fine = g_overlay_on >= 2; }   /* (called as each frame starts, screen.cpp) */
static uint32_t g_spr_shown[3];   /* debug overlay: streamed sprites per frame by size */
static uint32_t g_sprwin_shown[2];   /* sprite draws per frame: whose window misses the sprite, that repeat the one before */
static uint32_t g_fogstrips_shown;   /* strips the fog's cuts added, a frame (Rasterizer_N64.cpp: n64_fog_strips) */
static uint32_t g_vis_shown[5], g_visn_shown[2];   /* debug overlay: the visibility pass (RenderVisTree.cpp) */
#ifndef N64_DEBUG_OVERLAY
#define N64_DEBUG_OVERLAY 1
#endif
#ifndef N64_WATCHDOG_MS
#define N64_WATCHDOG_MS 8000
#endif
#ifndef N64_WATCHDOG_LOAD_MS
#define N64_WATCHDOG_LOAD_MS 45000   /* longest load (file reading, no frames) allowed */
#endif
static volatile uint32_t g_frames, g_last_alive_ms, g_last_io_ms;
/* RUMBLE (the user's wish: always on, whoever has a Rumble Pak in). The motor's only on or off: a hard one is
 * on all the time, a light one 60 ms on and 40 off (less than that, and a motor hardly starts). Run from alive(), which loading and fades call too: a
 * motor can't be left running where nobody reads the controllers */
extern int n64_player_port[8];   /* Misc/vbl.cpp */
extern int sdl_n64_in_game, sdl_n64_paused, sdl_n64_terminal_open;   /* (defined below) */
extern int n64_demo;   /* Misc/interface.cpp */
static uint32_t g_rum_until[4][2], g_rum_from[4];   /* light, hard; when the light one began */
static uint8_t g_rum_on, g_rum_any;   /* a bit per controller: the motor's on; still something to do */
static __attribute__((noinline)) void rumble_run(uint32_t now)
{
    g_rum_any = 0;
    for (int p = 0; p < 4; p++) {
        const int play = sdl_n64_in_game && !sdl_n64_paused, light = (int32_t) (g_rum_until[p][0] - now) > 0, hard = (int32_t) (g_rum_until[p][1] - now) > 0;
        const int want = play && (hard || (light && (now - g_rum_from[p]) % 100 < 60));
        if (play && (light || hard)) g_rum_any |= 1 << p;
        if (want == (g_rum_on >> p & 1) || (want && !joypad_get_rumble_supported(p))) continue;
        g_rum_on ^= 1 << p;
        joypad_set_rumble_active(p, want);
    }
    g_rum_any |= g_rum_on;
}
void n64_rumble(int player, int ms, int hard)   /* GameWorld: player.cpp, weapons.cpp, monsters.cpp */
{
    const int port = player >= 0 && player < 8 ? n64_player_port[player] : 4;   /* (4 and up: a computer player) */
    if (port < 0 || port > 3 || !sdl_n64_in_game || sdl_n64_paused || n64_demo) return;   /* (the menu's demo: its views go with controllers too) */
    const uint32_t now = (uint32_t) get_ticks_ms(), until = now + ms;
    if (!hard && (int32_t) (g_rum_until[port][0] - now) <= 0) g_rum_from[port] = now;
    if ((int32_t) (g_rum_until[port][!!hard] - now) <= 0 || (int32_t) (until - g_rum_until[port][!!hard]) > 0) g_rum_until[port][!!hard] = until;
    rumble_run(now);   /* (at once: by the next frame a short one would be over) */
}
/* the game's stopping for good (a crash, back to the EverDrive's menu): nobody's left to end one that's on. Without libdragon's queue, which needs interrupts */
static void rumble_kill(void)
{
    static const uint8_t off[32] __attribute__((aligned(16)));
    const int on = g_rum_on;
    g_rum_on = g_rum_any = 0;
    for (int p = 0; p < 4; p++) if (on >> p & 1) joybus_accessory_write(p, 0xC000, off);
}
static void alive(void) { g_last_alive_ms = g_last_io_ms = (uint32_t)get_ticks_ms(); if (g_rum_any) rumble_run(g_last_io_ms); }
static void io_alive(void) { g_last_io_ms = (uint32_t)get_ticks_ms(); if (g_rum_any) rumble_run(g_last_io_ms); }
void sdl_n64_load_alive(void) { io_alive(); }   /* long work while loading, no file read (Rasterizer_N64.cpp, build_wall) */
static void watchdog_cb(int ovfl)
{
    (void)ovfl;
    uint32_t now = (uint32_t)get_ticks_ms();
    uint32_t idle = now - g_last_alive_ms, io_idle = now - g_last_io_ms;
    if (io_idle > N64_WATCHDOG_MS)
        assertf(0, "Watchdog: no frame, input poll or file read for %u ms (frames so far: %u).\n"
                   "The backtrace below shows where the game was running.", (unsigned)io_idle, (unsigned)g_frames);
    if (idle > N64_WATCHDOG_LOAD_MS)
        assertf(0, "Watchdog: reading files but no frame or input poll for %u ms (frames so far: %u).\n"
                   "The backtrace below shows where the game was running.", (unsigned)idle, (unsigned)g_frames);
}

extern int n64_low_ram;   /* (main, below: no Expansion Pak) */
/* 8 MB: one block for the game's two 320x240 buffers and a terminal's 640x480
 * one (sdl_n64_terminal_screen): never needed together, so opening and closing
 * a terminal allocates nothing. memtrack_n64.c hands it to the display while
 * n64_screen_serve isn't -1. If a level needs the memory, all but the 320x240
 * part is given back, and its terminals are 320x240. */
#define LORES_FB (2 * 320 * 240 * 2)
#define TERM_FB (640 * 480 * 2)
extern uint8_t *n64_screen_block;
extern size_t n64_screen_block_size;
extern int n64_screen_serve;
void *__real_memalign(size_t align, size_t n);   /* (without memtrack's making room: unloading sounds) */
static void video_init(void)
{
#ifdef N64_HIRES
    g_display_w = 640; g_display_h = 480;
    display_init(RESOLUTION_640x480, DEPTH_16_BPP, 2, GAMMA_NONE, FILTERS_DISABLED);
#else
    /* 2 buffers: saves 150 KB. 4 MB: one (another 150 KB): the game's picture
     * is copied onto the one being shown, a frame's tear line at most */
    if (!n64_low_ram && !n64_screen_block) {
        n64_screen_block = __real_memalign(64, TERM_FB);
        n64_screen_block_size = TERM_FB;
        if (!n64_screen_block) {
            n64_screen_block = memalign(64, LORES_FB);
            n64_screen_block_size = LORES_FB;
        }
    }
    n64_screen_serve = 0;
    display_init(RESOLUTION_320x240, DEPTH_16_BPP, n64_low_ram ? 1 : 2, GAMMA_NONE, FILTERS_RESAMPLE);
    n64_screen_serve = -1;
#endif
}

/* The menus with the turning background run at 640x480 (8 MB only): its two
 * buffers (1.2 MB, against 300 KB) are there only while the menus are up.
 * g_window and the rest of the game keep thinking in 320x240; whatever draws
 * to the display takes a buffer from lores_get(), or copes with both sizes. */
static int g_menu_hires, g_menu_hires_no;   /* on; no memory for it (tried once a menu) */
static int g_term_hires, g_term_hires_no;   /* the same for a level's terminals (sdl_n64_terminal_screen) */
static surface_t *g_fb;   /* framebuffer being drawn this frame, or NULL */
/* display_close with interrupts off. It waits for the vertical blank and then checks that the
 * blank's interrupt has done its work; seen a few instructions too early, that check stopped the
 * game (once in some hundred starts, Ares). With them off libdragon does that work itself. */
static int g_paced;   /* (the display holds each picture for two of the TV's: pace_screen) */
static __attribute__((noinline)) void screen_close(void)   /* (in menu_hires it would outgrow its place: tools/layout_code.txt) */
{
    static int held;
    if (g_paced) { g_paced = 0; display_set_fps_limit(0); }   /* (the menus' screens run at 60) */
    if (!held) { held = 1; vi_init(); }   /* (one count of our own: the video never shuts down whole) */
    disable_interrupts();
    display_close();
    enable_interrupts();
    vi_close();   /* display_init counts itself in and nothing counts it out: past 127 the game stopped (8 MB: ~60 terminals) */
}
/* the screen block's terminal part, given back: the level itself needs the memory
 * (memtrack_n64.c), or has no terminals. 1 if there was any. (Shrinking leaves the
 * block, and the buffers on show in it, where they are.) */
int sdl_n64_terminal_unreserve(void)
{
    if (g_term_hires || !n64_screen_block || n64_screen_block_size <= LORES_FB) return 0;
    n64_screen_block_size = LORES_FB;
    n64_screen_block = realloc(n64_screen_block, LORES_FB);
    return 1;
}
/* ...and got again, if there's room. 1 if the screen was put up anew for it (now black) */
int sdl_n64_terminal_reserve(void)
{
#ifndef N64_HIRES
    if (n64_low_ram || g_term_hires || g_menu_hires || g_fb || n64_screen_block_size >= TERM_FB) return 0;
    heap_stats_t hs; sys_get_heap_stats(&hs);
    if (hs.free < TERM_FB + 128 * 1024) return 0;   /* (hopeless: trying would only unload every sound) */
    uint8_t *b = memalign(64, TERM_FB);
    if (!b) return 0;
    rspq_wait();
    screen_close();
    uint8_t *old = n64_screen_block;
    n64_screen_block = b; n64_screen_block_size = TERM_FB;   /* (first: free() leaves the block in use alone) */
    free(old);
    video_init();
    return 1;
#else
    return 0;
#endif
}
int sdl_n64_largest_free_kb(void);
static void spin_keep_none(void); static void spin_forget(void);
static void menu_hires(int on)
{
#ifndef N64_HIRES
    if (g_term_hires && !g_fb) {   /* a terminal's screen: gone as soon as anything else draws */
        rspq_wait();
        screen_close();
        g_term_hires = 0;
        video_init();
    }
    if (on == g_menu_hires || g_fb || (on && (n64_low_ram || g_menu_hires_no))) return;
    spin_keep_none();   /* (kept for the screens that go now) */
    if (on) {   /* the display stops the game if its buffers don't fit: see first (and that some is left over) */
        /* (this screen's own memory goes before that: after a game it's in the middle of what they need) */
        rspq_wait();   /* (the last frame drawn and handed over) */
        screen_close();
        void *old = n64_screen_block;
        n64_screen_block = NULL; n64_screen_block_size = 0;
        free(old);
        void *a = memalign(64, 640 * 480 * 2 + 256), *b = memalign(64, 640 * 480 * 2 + 256), *c = malloc(256 * 1024);
        const int fits = a && b && c;
        free(a); free(b); free(c);
        if (!fits) { debugf("menu: no room for 640x480 (largest free block %d KB)\n", sdl_n64_largest_free_kb()); g_menu_hires_no = 1; video_init(); return; }
    } else {
        rspq_wait();
        screen_close();
    }
    if (on)   /* (the menus' two buffers are the display's own) */
        display_init(RESOLUTION_640x480, DEPTH_16_BPP, 2, GAMMA_NONE, FILTERS_DISABLED);
    else video_init();
    g_menu_hires = on;
#else
    (void)on;
#endif
}
/* The game's clock on a 60 Hz TV: the TV's own pictures, two to a step of the game (vbl.cpp).
 * Timed by the console's clock (33 ms) it ran at 30.3 steps a second against the TV's 29.97:
 * they slid past each other, and every second or so a picture was up for one or three of the
 * TV's instead of two, a hitch when turning (the user's find). 0: another TV, or none yet */
static volatile uint32_t g_tv_pictures;
static void tv_picture(void *arg) { (void) arg; g_tv_pictures++; }
uint32_t sdl_n64_tv_pictures(void)
{
    static int on;
    static uint32_t last, last_us, missed;
    if (get_tv_type() == TV_PAL) return 0;
    const uint32_t us = (uint32_t) get_ticks_us();
    if (!on) { on = 1; vi_install_vblank_handler(tv_picture, NULL); last_us = us; }
    const uint32_t n = g_tv_pictures;
    if (n != last) { last = n; last_us = us; }
    else while (us - last_us > 50000) { missed++; last_us += 16683; }   /* (the video's off: the game mustn't stand still for it) */
    return n + missed + 1;
}
/* ...and in play no picture is up for less than two of the TV's: a quick one after a slow one
 * came a picture early (8 MB: with 4 MB's one screen there's nothing to hold back) */
static void pace_screen(void)
{
    const int on = sdl_n64_in_game && !sdl_n64_paused && !sdl_n64_terminal_open && !n64_low_ram && get_tv_type() != TV_PAL;
    if (on != g_paced) { g_paced = on; display_set_fps_limit(on ? 30 : 0); }
}
static surface_t *lores_get(void) { menu_hires(0); pace_screen(); return display_get(); }
/* the menus are done with (a level's about to load, src/menu_n64.cpp): its memory is wanted */
void sdl_n64_menu_screen_done(void)
{
    if (g_menu_hires) menu_hires(0);
    g_menu_hires_no = 0;
}

SDL_Window *SDL_CreateWindow(const char *t, int x, int y, int w, int h, Uint32 flags)
{
    (void)t; (void)x; (void)y; (void)w; (void)h;
    if (!g_video_up) { video_init(); g_video_up = 1; }
    /* The window surface is a view onto libdragon's current framebuffer
     * (window_target), not a separate copy: saves 150 KB and a copy per frame. */
    if (!g_window.surface) {
        static Uint16 placeholder;   /* non-NULL so no pixel buffer is allocated */
        g_window.surface = SDL_CreateRGBSurfaceFrom(&placeholder, g_display_w, g_display_h, 16, g_display_w * 2,
                                                    0xF800, 0x07C0, 0x003E, 0x0001);
        g_window.surface->pixels = NULL;   /* set per frame by window_target() */
    }
    g_window.w = g_display_w; g_window.h = g_display_h; g_window.flags = flags | SDL_WINDOW_SHOWN | SDL_WINDOW_INPUT_FOCUS;
    return &g_window;
}
void SDL_DestroyWindow(SDL_Window *w) { (void)w; }
void SDL_GetWindowSize(SDL_Window *w, int *x, int *y) { (void)w; if (x) *x = g_display_w; if (y) *y = g_display_h; }
void SDL_SetWindowSize(SDL_Window *w, int x, int y) { (void)w; (void)x; (void)y; }
void SDL_SetWindowPosition(SDL_Window *w, int x, int y) { (void)w; (void)x; (void)y; }
void SDL_SetWindowTitle(SDL_Window *w, const char *t) { (void)w; (void)t; }
int  SDL_SetWindowFullscreen(SDL_Window *w, Uint32 f) { (void)w; (void)f; return 0; }
Uint32 SDL_GetWindowFlags(SDL_Window *w) { return w ? w->flags : 0; }
Uint32 SDL_GetWindowID(SDL_Window *w) { (void)w; return 1; }
SDL_Window *SDL_GetWindowFromID(Uint32 id) { (void)id; return &g_window; }
void SDL_RaiseWindow(SDL_Window *w) { (void)w; }
void SDL_ShowWindow(SDL_Window *w) { (void)w; }
void SDL_HideWindow(SDL_Window *w) { (void)w; }
static int g_status_drawn;   /* the HUD is on this frame's picture already (SDL_RenderCopy) */
static SDL_Surface *window_target(SDL_Window *w)
{
    if (!w || !w->surface) return NULL;
    if (!g_fb) {
        g_fb = lores_get();
        w->surface->pixels = g_fb->buffer;
        w->surface->pitch = g_fb->stride;
    }
    return w->surface;
}
SDL_Surface *SDL_GetWindowSurface(SDL_Window *w) { return window_target(w); }
int SDL_GetNumVideoDisplays(void) { return 1; }
int SDL_GetDesktopDisplayMode(int i, SDL_DisplayMode *m)
{
    (void)i;
    m->format = SDL_PIXELFORMAT_RGBA5551; m->w = g_display_w; m->h = g_display_h;
    m->refresh_rate = get_tv_type() == TV_PAL ? 50 : 60; m->driverdata = NULL;
    return 0;
}

/* Status overlay (the HUD is off): shield bar bottom-left, oxygen bar above
 * it while not full, ammo bottom-right. Values come from weapons.cpp. */
extern int n64_status_get(int *energy, int *oxygen, int *loaded, int *spare, int *loaded2, int *spare2);
/* 1: also show cartridge I/O, sound loading and the sound-stall finder */
#ifndef N64_OVERLAY_DETAIL
#define N64_OVERLAY_DETAIL 0
#endif
static void shadow_text(surface_t *fb, int x, int y, const char *s, uint32_t c)
{
    graphics_set_color(graphics_make_color(0, 0, 0, 255), 0);
    graphics_draw_text(fb, x + 1, y + 1, s);
    graphics_set_color(c, 0);
    graphics_draw_text(fb, x, y, s);
}

/* Bank Gothic (the menus' font, baked by tools/bake_fonts.py as font 6,
 * rom:/fonts/f6_<size>.fnt, 4-bit coverage): the pause menu and the HUD's
 * text, blended onto the 16-bit screen with a shadow. y is the top of the
 * line, as with the 8x8 font. (The debug overlay keeps the 8x8 font.) */
typedef struct { int ascent, n; const uint8_t *table, *bits; } bg_font_t;
static bg_font_t g_bgf[17];
static uint8_t *g_bgf_data[17];
static const bg_font_t *bg_font(int size)
{
    if (size < 8) size = 8;
    if (size > 16) size = 16;
    bg_font_t *f = &g_bgf[size];
    if (f->table) return f;
    if (g_bgf_data[size] == (uint8_t *) 1) return NULL;   /* (missing: tried before) */
    char path[32]; snprintf(path, sizeof path, "rom:/fonts/f6_%d.fnt", size);
    FILE *fp = fopen(path, "rb");
    uint8_t *d = NULL; long len = 0;
    if (fp) { fseek(fp, 0, SEEK_END); len = ftell(fp); fseek(fp, 0, SEEK_SET);
              d = len > 10 ? malloc(len) : NULL;
              if (d && fread(d, 1, len, fp) != (size_t) len) { free(d); d = NULL; }
              fclose(fp); }
    if (!d || memcmp(d, "A1F4", 4)) { free(d); g_bgf_data[size] = (uint8_t *) 1; return NULL; }
    g_bgf_data[size] = d;
    f->ascent = d[5]; f->n = (d[8] << 8) | d[9];
    f->table = d + 10; f->bits = d + 10 + f->n * 12;
    return f;
}
static const uint8_t *bg_glyph(const bg_font_t *f, unsigned code)
{
    int lo = 0, hi = f->n - 1;
    while (lo <= hi) {
        const int mid = (lo + hi) / 2;
        const uint8_t *g = f->table + mid * 12;
        const unsigned c = (g[0] << 8) | g[1];
        if (c == code) return g;
        if (c < code) lo = mid + 1; else hi = mid - 1;
    }
    return NULL;
}
static int hud_text_w(const char *s, int size)
{
    const bg_font_t *f = bg_font(size);
    if (!f) return 8 * (int) strlen(s);
    int w = 0;
    for (; *s; s++) { const uint8_t *g = bg_glyph(f, (uint8_t) *s); if (g) w += g[6]; }
    return w;
}
static void bg_draw(surface_t *fb, const bg_font_t *f, int x, int y, const char *s, int r, int g5, int b)
{
    uint16_t *px = (uint16_t *) fb->buffer;
    const int pitch = fb->stride / 2, W = fb->width, H = fb->height;
    const int base = y + f->ascent;
    const uint16_t solid = (uint16_t) ((r << 11) | (g5 << 6) | (b << 1) | 1);
    for (; *s; s++) {
        const uint8_t *g = bg_glyph(f, (uint8_t) *s);
        if (!g) continue;
        const int xo = (int8_t) g[2], yo = (int8_t) g[3], w = g[4], h = g[5];
        const uint32_t off = ((uint32_t) g[8] << 24) | (g[9] << 16) | (g[10] << 8) | g[11];
        const uint8_t *bits = f->bits + off;
        for (int gy = 0; gy < h; gy++) {
            const int sy = base - yo + gy;
            if (sy < 0 || sy >= H) continue;
            for (int gx = 0; gx < w; gx++) {
                const int i = gy * w + gx;
                const int a = (i & 1) ? (bits[i >> 1] & 15) : (bits[i >> 1] >> 4);
                const int sx = x + xo + gx;
                if (!a || sx < 0 || sx >= W) continue;
                uint16_t *d = &px[sy * pitch + sx];
                if (a == 15) { *d = solid; continue; }   /* (most of a glyph: no blending) */
                const int dr = (*d >> 11) & 31, dg = (*d >> 6) & 31, db = (*d >> 1) & 31;
                *d = (uint16_t) (((dr + (r - dr) * a / 15) << 11) | ((dg + (g5 - dg) * a / 15) << 6) | ((db + (b - db) * a / 15) << 1) | 1);
            }
        }
        x += g[6];
    }
}
/* The HUD drawn by the RDP, over the game's picture once it's copied to the
 * screen (SDL_RenderCopy): the CPU only says what goes where, while the copy
 * is still going. (4 MB: onto the picture, before the copy. The one screen is
 * on show meanwhile, and the HUD would blink as the copy went over it.) The RDP reads these pictures later, but never after the
 * next view's Begin (Rasterizer_N64.cpp), so only what's freed while the HUD is being drawn
 * has to wait for it. Everything else (the pause menu, a picture that failed
 * to load) is still drawn by the CPU, which has to let the RDP finish first. */
static int n64_hud_rdp = 1;   /* draw test: 0, all by the CPU as before */
static int g_hud_rdp;         /* the RDP is drawing the HUD now (else: onto the surface, by the CPU) */
enum { HM_NONE, HM_FLAT, HM_TEX, HM_MASK };   /* a colour; a picture times a colour; a colour through a mask (I8) */
static int g_hud_mode;
static const void *g_hud_tex;   /* the picture in TMEM */
static void hud_mode(int m)
{
    if (g_hud_mode == m) return;
    if (g_hud_mode == HM_NONE) {
        rdpq_set_mode_standard();
        rdpq_mode_blender(RDPQ_BLENDER_MULTIPLY);
    }
    g_hud_mode = m;
    if (m == HM_FLAT) rdpq_mode_combiner(RDPQ_COMBINER_FLAT);
    else if (m == HM_TEX) rdpq_mode_combiner(RDPQ_COMBINER1((TEX0, 0, PRIM, 0), (0, 0, 0, TEX0)));
    else rdpq_mode_combiner(RDPQ_COMBINER1((0, 0, 0, PRIM), (0, 0, 0, TEX0)));
}
static int g_hud_cpu_drew;    /* the CPU drew some of it all the same */
static void hud_cpu_draws(void) { if (g_hud_rdp) { rspq_wait(); g_hud_cpu_drew = 1; } }   /* (what's underneath has to be there first) */
/* a graphics_make_color colour (16-bit, in its low half) as the RDP's */
static color_t hud_rgba(uint32_t c16)
{
    const int r = (c16 >> 11) & 31, g = (c16 >> 6) & 31, b = (c16 >> 1) & 31;
    return RGBA32(r << 3 | r >> 2, g << 3 | g >> 2, b << 3 | b >> 2, 255);
}
/* memory for a picture the RDP reads: rows a multiple of 8 bytes */
static void *hud_pic_alloc(int stride, int h) { return memalign(16, (size_t) stride * h); }
static void hud_pic_ready(const void *px, int stride, int h) { data_cache_hit_writeback(px, (unsigned long) stride * h); }
/* columns x0..x1, rows y0..y1 of a w x h picture, its top left corner at x, y */
static void hud_blit(int mode, color_t c, const void *px, tex_format_t fmt, int w, int h, int stride, int x, int y, int x0, int x1, int y0, int y1)
{
    if (x1 <= x0 || y1 <= y0) return;
    hud_mode(mode);
    rdpq_set_prim_color(c);
    surface_t t = surface_make((void *) px, fmt, w, h, stride);
    /* TMEM: 4 KB, 8 bytes at a time (32-bit pictures are kept as two halves) */
    const int row = fmt == FMT_RGBA32 ? (w * 2 + 7) / 8 * 16 : (TEX_FORMAT_PIX2BYTES(fmt, w) + 7) / 8 * 8;
    if (row * h > 4096) {   /* too big to load whole: in pieces */
        g_hud_tex = NULL;
        rdpq_tex_blit(&t, x + x0, y + y0, &(rdpq_blitparms_t){ .s0 = x0, .t0 = y0, .width = x1 - x0, .height = y1 - y0 });
        return;
    }
    if (g_hud_tex != px) { rdpq_tex_upload(TILE0, &t, NULL); g_hud_tex = px; }
    rdpq_texture_rectangle(TILE0, x + x0, y + y0, x + x1, y + y1, x0, y0);
}
static void hud_box(surface_t *fb, int x, int y, int w, int h, uint32_t c)
{
    if (!g_hud_rdp) { graphics_draw_box(fb, x, y, w, h, c); return; }
    if (w <= 0 || h <= 0) return;
    hud_mode(HM_FLAT);
    rdpq_set_prim_color(hud_rgba(c));
    rdpq_fill_rectangle(x, y, x + w, y + h);
}
/* HUD text, pre-rendered: each line, its shadow included, is drawn once
 * into a small picture of opacities (kept while the same text is shown), then
 * put on the screen each frame in one pass: no glyph lookups, and each pixel
 * read and written once rather than for the shadow and again for the text */
typedef struct { char s[48]; int size, room; int x0, y0, w, h; uint8_t *px; uint32_t used; int rdp, stride; } hud_cache_t;   /* rdp: px is a picture for the RDP (IA16: how much of the text's colour, how solid), else the CPU's */
extern int n64_hud_players(void);
enum { HUDC = 16 };   /* (split screen shows up to 11 different lines at once) */
static hud_cache_t g_hudc[HUDC];
static uint32_t g_hudc_frame;   /* the clock when this frame's HUD was begun: what's been used since, the RDP may not have drawn yet */
static uint32_t g_hudc_clock;
static int g_hud_room;   /* not 0: the next text squished to this width (a note that would reach a quarter view's motion sensor) */
static const hud_cache_t *hud_cached(const bg_font_t *f, const char *s, int size)
{
    const int room = g_hud_room;
    for (int i = 0; i < HUDC; i++)
        if (g_hudc[i].px && g_hudc[i].rdp == g_hud_rdp && g_hudc[i].size == size && g_hudc[i].room == room && !strcmp(g_hudc[i].s, s)) { g_hudc[i].used = ++g_hudc_clock; return &g_hudc[i]; }
    /* the extent: every glyph, and the shadow one pixel right and down */
    int x0 = 1 << 30, y0 = 1 << 30, x1 = -(1 << 30), y1 = -(1 << 30), x = 0;
    for (const char *q = s; *q; q++) {
        const uint8_t *g = bg_glyph(f, (uint8_t) *q);
        if (!g) continue;
        const int gx = x + (int8_t) g[2], gy = f->ascent - (int8_t) g[3];
        if (g[4] && g[5]) {
            if (gx < x0) x0 = gx;
            if (gy < y0) y0 = gy;
            if (gx + g[4] + 1 > x1) x1 = gx + g[4] + 1;
            if (gy + g[5] + 1 > y1) y1 = gy + g[5] + 1;
        }
        x += g[6];
    }
    if (x1 <= x0 || y1 <= y0) return NULL;
    int W = x1 - x0; const int H = y1 - y0;
    const int all = x;
    uint8_t *px = calloc((size_t) W * H, 1);
    if (!px) return NULL;
    x = 0;
    for (const char *q = s; *q; q++) {   /* low nibble: the text's opacity, high: the shadow's (0..15) */
        const uint8_t *g = bg_glyph(f, (uint8_t) *q);
        if (!g) continue;
        const int xo = (int8_t) g[2], yo = (int8_t) g[3], w = g[4], h = g[5];
        const uint32_t off = ((uint32_t) g[8] << 24) | (g[9] << 16) | (g[10] << 8) | g[11];
        const uint8_t *bits = f->bits + off;
        for (int gy = 0; gy < h; gy++)
            for (int gx = 0; gx < w; gx++) {
                const int i = gy * w + gx;
                const int a = (i & 1) ? (bits[i >> 1] & 15) : (bits[i >> 1] >> 4);
                if (!a) continue;
                const int cx = x + xo + gx - x0, cy = f->ascent - yo + gy - y0;
                uint8_t *m = &px[cy * W + cx];
                if ((*m & 15) < a) *m = (uint8_t) ((*m & 0xF0) | a);
                uint8_t *sh = &px[(cy + 1) * W + cx + 1];
                if ((*sh >> 4) < a) *sh = (uint8_t) ((*sh & 15) | (a << 4));
            }
        x += g[6];
    }
    if (room && room < all) {   /* narrower: each new column is the average of the old ones it covers, and its shadow one whole pixel off again */
        const int NW = W * room / all;
        for (int j = 0; j < H; j++) {   /* (in place: a new column never lies past the old ones it's made of) */
            uint8_t *const row = px + j * W;
            for (int i = 0; i < NW; i++) {
                const int from = i * W * 16 / NW, to = (i + 1) * W * 16 / NW;   /* (in sixteenths of a pixel) */
                int sum = 0;
                for (int k = from / 16; k * 16 < to && k < W; k++) sum += (row[k] & 15) * ((to < k * 16 + 16 ? to : k * 16 + 16) - (from > k * 16 ? from : k * 16));
                sum = sum * 5 / 4 / (to - from);   /* (a little stronger: thin strokes would fade) */
                row[i] = (uint8_t) (sum > 15 ? 15 : sum);
            }
        }
        for (int j = 1; j < H; j++) memmove(px + j * NW, px + j * W, NW);
        for (int j = H - 1; j > 0; j--) for (int i = NW - 1; i > 0; i--) px[j * NW + i] |= (uint8_t) ((px[(j - 1) * NW + i - 1] & 15) << 4);
        W = NW; x0 = x0 * room / all;
    }
    int stride = W;
    if (g_hud_rdp) {   /* the text over its shadow, as one picture: the shadow is the text's colour times 0 */
        stride = (W * 2 + 7) & ~7;
        uint8_t *t = hud_pic_alloc(stride, H);
        if (!t) { free(px); return NULL; }
        memset(t, 0, (size_t) stride * H);
        for (int j = 0; j < H; j++)
            for (int i = 0; i < W; i++) {
                const int a = px[j * W + i] & 15, sa = px[j * W + i] >> 4;
                const int solid = 255 - (15 - a) * (15 - sa) * 255 / 225, own = solid ? a * 17 * 255 / solid : 0;
                t[j * stride + i * 2] = (uint8_t) (own > 255 ? 255 : own);
                t[j * stride + i * 2 + 1] = (uint8_t) solid;
            }
        hud_pic_ready(t, stride, H);
        free(px);
        px = t;
    }
    int slot = 0;
    const int slots = n64_low_ram && n64_hud_players() < 3 ? HUDC / 2 : HUDC;   /* (4 MB: fewer kept, but four views have more on them at once) */
    for (int i = 0; i < slots; i++) {
        if (!g_hudc[i].px) { slot = i; break; }
        if (g_hudc[i].used < g_hudc[slot].used) slot = i;
    }
    hud_cache_t *c = &g_hudc[slot];
    if (c->px && c->rdp && g_hud_rdp && (int32_t) (c->used - g_hudc_frame) > 0) {   /* the RDP may still need it */
        rspq_wait();
        g_hudc_frame = g_hudc_clock;
    }
    if (g_hud_tex == c->px) g_hud_tex = NULL;   /* (another picture may get its address) */
    free(c->px);
    snprintf(c->s, sizeof c->s, "%s", s);
    c->size = size; c->room = room; c->x0 = x0; c->y0 = y0; c->w = W; c->h = H; c->px = px; c->used = ++g_hudc_clock;
    c->rdp = g_hud_rdp; c->stride = stride;
    return c;
}
static void hud_cached_draw(surface_t *fb, const hud_cache_t *c, int x, int y, uint16_t c16)
{
    if (c->rdp) { hud_blit(HM_TEX, hud_rgba(c16), c->px, FMT_IA16, c->w, c->h, c->stride, x + c->x0, y + c->y0, 0, c->w, 0, c->h); return; }
    uint16_t *px = (uint16_t *) fb->buffer;
    const int pitch = fb->stride / 2, W = fb->width, H = fb->height;
    const int r = (c16 >> 11) & 31, g5 = (c16 >> 6) & 31, b = (c16 >> 1) & 31;
    const uint16_t solid = (uint16_t) ((r << 11) | (g5 << 6) | (b << 1) | 1);
    for (int j = 0; j < c->h; j++) {
        const int sy = y + c->y0 + j;
        if (sy < 0 || sy >= H) continue;
        const uint8_t *m = c->px + j * c->w;
        uint16_t *row = px + sy * pitch;
        for (int i = 0; i < c->w; i++) {
            const int v = m[i];
            if (!v) continue;
            const int sx = x + c->x0 + i;
            if (sx < 0 || sx >= W) continue;
            const int a = v & 15, sa = v >> 4;
            if (a == 15) { row[sx] = solid; continue; }
            int dr = (row[sx] >> 11) & 31, dg = (row[sx] >> 6) & 31, db = (row[sx] >> 1) & 31;
            if (sa) { dr -= dr * sa / 15; dg -= dg * sa / 15; db -= db * sa / 15; }   /* the shadow: toward black */
            if (a) { dr += (r - dr) * a / 15; dg += (g5 - dg) * a / 15; db += (b - db) * a / 15; }
            row[sx] = (uint16_t) ((dr << 11) | (dg << 6) | (db << 1) | 1);
        }
    }
}
/* c: a graphics_make_color colour (16-bit, in its low half) */
static void hud_text(surface_t *fb, int x, int y, const char *s, uint32_t c, int size)
{
    const bg_font_t *f = bg_font(size);
    if (!f) { hud_cpu_draws(); shadow_text(fb, x, y, s, c); return; }
    if (strlen(s) < 48) {
        const hud_cache_t *hc = hud_cached(f, s, size);
        if (hc) { hud_cached_draw(fb, hc, x, y, (uint16_t) c); return; }
    }
    const uint16_t c16 = (uint16_t) c;
    hud_cpu_draws();
    bg_draw(fb, f, x + 1, y + 1, s, 0, 0, 0);
    bg_draw(fb, f, x, y, s, (c16 >> 11) & 31, (c16 >> 6) & 31, (c16 >> 1) & 31);
}
#define HUD_SIZE 13
#define HUD_GREEN graphics_make_color(0, 255, 0, 255)   /* the terminals' text colour (screen_drawing.cpp) */
extern int sdl_n64_paused;
extern int n64_cheat_god, n64_cheat_kill;
int n64_wireframe;   /* debug: polygon outlines only (Rasterizer_N64.cpp) */
/* the pause menu: RESUME / END GAME (D-pad or stick, A); L opens the hidden
 * debug menu (cheats, level select, wireframe...), B or L closes it */
int sdl_n64_pause_action;   /* shell.cpp: 1 resume, 2 end the game */
static int g_pause_sel, g_debug_open;
int sdl_n64_pause_owner;    /* whose pause menu: 0 controller 1's (RESUME / END GAME), 1-3 a co-op player's (RESUME / DROP OUT); shell.cpp */
int sdl_n64_leave_port;     /* (sdl_n64_pause_action 4) the controller that dropped out */
extern int n64_player_port[8];   /* Misc/vbl.cpp */
static void draw_debug_menu(surface_t *fb);
/* the draw test's entries that aren't an n64_rdp_test: 11 OLD DRAW
 * (all on the CPU, no queue, no cull: how it was before the RSP), 12 WALL CMP (as NORMAL; A compares the
 * overlay's walls, or every other time its floors and ceilings, with the CPU's), 14 NO QUEUE
 * (the overlay without the queue), 16 NO CULL (sprites also drawn for windows
 * that miss them: n64_spr_cull), 17 NO BLOCKS (the modes sent command by command, not
 * as recorded blocks: n64_mode_blocks), 18 OLD STRIPS (a sprite's texture set up again
 * for every strip: n64_spr_strips), 19 VIS OLD and 20 VIS BAD (the visibility pass where
 * the stack falls, or at its worst place, not a chosen one: n64_vis_place), 21 OLD LOADS (sprites
 * and sounds read in the middle of play as before: n64_new_loads), 22 OLD EXIT (drawn as NORMAL;
 * the end of a game reboots, as it always did: n64_old_exit), 23 BLACK FOG (the fog
 * black, not the sky's colour: n64_fog_black), 24 OLD SKY (the 8-bit skies, as with 4 MB,
 * instead of 8 MB's full-colour ones: n64_old_sky), 25 LONG FLOORS (long floors and walls not
 * cut in strips, as before, their textures wrapping: n64_long_cut), 26 RAYS (what's in view
 * found along a ray to every corner, as before, not by going once through each opening: n64_vis_openings), 27 HUD CPU (the HUD drawn by the CPU onto
 * the game's picture before the copy, as before: n64_hud_rdp), 28 SORT OLD (n64_sort_once,
 * RenderSortPoly.cpp), 29 CACHE OLD (n64_cache_all),
 * 30 OLD QUEUE (n64_dq_old, Rasterizer_N64.cpp), 31 WALK OLD (the tree walk without its
 * short cuts: n64_walk_new, Rasterizer_N64.cpp); 0: none of them.
 * NORMAL is the walls' corners and the fans'
 * triangles by our RSP overlay, the draws queued 64 at a time (Rasterizer_N64.cpp's n64_draw_queue):
 * 11.4 fps on the console where OLD DRAW had 9.6 */
static int g_dtest_ext;
extern int n64_old_sky;          /* RenderMain/shapes.cpp: draw test OLD SKY */
void n64_sky_swap(int old);      /* ...and the loaded skies read again (between frames; nothing with 4 MB) */
/* the draw tests in the menu's order, by number (the gaps: tests since removed) */
static const struct { int id; const char *name; } g_dtests[] = {
    { 0, "NORMAL" }, { 2, "NONE" }, { 3, "EMPTY" }, { 4, "NO SURF" }, { 5, "NO SPR" }, { 6, "NO SKY" },
    { 11, "OLD DRAW" }, { 12, "WALL CMP" }, { 14, "NO QUEUE" }, { 16, "NO CULL" }, { 17, "NO BLOCKS" }, { 18, "OLD STRIPS" },
    { 19, "VIS OLD" }, { 20, "VIS BAD" }, { 21, "OLD LOADS" }, { 22, "OLD EXIT" }, { 23, "BLACK FOG" }, { 24, "OLD SKY" },
    { 25, "LONG FLOORS" }, { 26, "RAYS" }, { 27, "HUD CPU" }, { 28, "SORT OLD" }, { 29, "CACHE OLD" },
    { 30, "OLD QUEUE" }, { 31, "WALK OLD" } };
enum { DTESTS = sizeof g_dtests / sizeof g_dtests[0] };
static int g_dtest_sel;   /* (which of them) */
/* n64_fan_rsp: Rasterizer_N64.cpp sends the fans through the overlay. A draw test
 * change while paused draws the frame once more (n64_redraw_once, interface.cpp) and asks for
 * a checksum of it (n64_view_crc_req; Rasterizer_N64.cpp's n64_rdp_sync answers in n64_view_crc),
 * so the two ways of drawing can be compared */
int n64_fan_rsp = 1;
int n64_wall_rsp = 1;   /* (RSP walls) Rasterizer_N64.cpp sends CI4 walls, floors and ceilings as wall commands (it also needs n64_fan_rsp) */
int n64_wall_cmp_req;   /* A in WALL CMP: the next view drawn also fills n64_wallcmp (rsp_surface_n64.h): 1 the walls, 2 the floors */
int n64_old_exit;      /* interface.cpp's finish_game: back to the menu by a reboot */
static uint32_t g_exit_t0, g_exit_ms;   /* going back to the menu: when it began (0: not now), how long the last one took */
static int g_exit_old;
int n64_redraw_once;
int n64_cache_all = 1;   /* the game's picture out of the CPU's cache by emptying the cache (0: draw test CACHE OLD, line by line through the picture) */
int n64_hud_on_pic;   /* the last game picture shown has the HUD on it (cleared when it's drawn again while paused: interface.cpp) */
int n64_view_crc_req;
uint32_t n64_view_crc;
/* how far in the HUD sits from an edge: the TV crops the screen's outer
 * edges (overscan), so those get the safe-zone margin; the edges between
 * split-screen views aren't cropped, so a small one */
#define SAFE_X 18
#define SAFE_Y 14
/* the debug overlay's top-left corner: further in than the safe zone, as the
 * user's CRT hid the fps figure's first digit at SAFE_X */
#define OV_X (SAFE_X + 12)
#define OV_Y (SAFE_Y + 4)
static int g_wcmp_open;               /* the RSP WALLS compare screen (B closes it) */
/* RSP WALLS compare: for each field of a corner, how far the overlay's value is from the CPU's.
 * Inside the safe zone like the debug overlay, lines at most 32 characters */
static void draw_wall_cmp(surface_t *fb)
{
    static const char *const names[8] = { "x", "y", "rgb", "a", "s", "t", "W", "1/W" };
    static const char *const why[8] = { "depth < 16", "den 0 / sign", "dmax/dmin>1024", "dmax range (P)", "x < 0", "n > 16", "s/t range", "other" };
    const n64_wallcmp_t *r = &n64_wallcmp;
    graphics_draw_box(fb, 0, 0, fb->width, fb->height, graphics_make_color(0, 0, 0, 255));
    uint32_t white = graphics_make_color(255, 255, 255, 255), on = graphics_make_color(80, 255, 80, 255);
    uint32_t off = graphics_make_color(255, 90, 90, 255), dim = graphics_make_color(170, 170, 170, 255);
    char line[48];
    int y = OV_Y;
    const int x = OV_X, dy = 9;
    shadow_text(fb, x, y, r->kind == 2 ? "RSP FLOORS compare  B: back" : "RSP WALLS compare   B: back", white); y += dy;
    if (r->state == 3) { shadow_text(fb, x, y, "no memory", off); return; }
    if (r->state != 2) { shadow_text(fb, x, y, "working...", white); return; }
    snprintf(line, sizeof line, "%s %d corners %d CPU %d", r->kind == 2 ? "floors" : "walls", r->walls, r->corners, r->fallbacks);
    shadow_text(fb, x, y, line, white); y += dy;
    if (r->walls_skipped) {   /* (past the buffer: not compared) */
        snprintf(line, sizeof line, "over the buffer: %d", r->walls_skipped);
        shadow_text(fb, x, y, line, off); y += dy;
    }
    for (int k = 0; k < 8; k++) {   /* the CPU-path walls, by reason */
        snprintf(line, sizeof line, " %-14s %5d", why[k], r->fb[k]);
        shadow_text(fb, x, y, line, k == 6 && r->fb[k] ? off : dim); y += dy;
    }
    shadow_text(fb, x, y, "3d: a may differ by 2 (fog)", dim); y += dy;
    shadow_text(fb, x, y, "field   max   >1  shifts", white); y += dy;
    for (int f = 0; f < 8; f++) {
        const int expected = 0;
        if (f == 4 || f == 5) snprintf(line, sizeof line, "%-5s %5lu %4d %6d", names[f], (unsigned long) r->max_diff[f], r->over1[f], r->shifts[f - 4]);
        else snprintf(line, sizeof line, "%-5s %5lu %4d", names[f], (unsigned long) r->max_diff[f], r->over1[f]);
        shadow_text(fb, x, y, line, expected ? dim : r->over1[f] ? off : on); y += dy;
    }
    for (int k = 0; k < 2; k++) {   /* W, 1/W: relative to the CPU's value */
        snprintf(line, sizeof line, "%-3s rel %lu  >2^-16: %d", names[6 + k], (unsigned long) r->max_rel[k], r->over_rel[k]);
        shadow_text(fb, x, y, line, r->over_rel[k] ? off : on); y += dy;
    }
    if (r->worst_wall >= 0) snprintf(line, sizeof line, "worst: wall %d corner %d", r->worst_wall, r->worst_corner);
    else snprintf(line, sizeof line, "worst: none over 1");
    shadow_text(fb, x, y, line, r->worst_wall >= 0 ? white : on);
}
/* the pause menu's rows: 0 RESUME, 1 CONTROLS (not in versus: movement is set in its
 * lobby and the rest in Options, as only controller 1 can pause there), 2 END GAME or DROP OUT.
 * CONTROLS' own, of whoever paused: 0 the movement, 1 INVERT LOOK, 2 BACK */
static int g_pause_controls;
extern int n64_dpad_move, n64_look_inverted;   /* (below: a bit per controller) */
void sdl_n64_dpad_toggle(int port); void sdl_n64_invert_toggle(int port);
extern int n64_hud_versus(void);   /* Misc/interface.cpp */
static int pause_rows(void) { return n64_hud_versus() ? 2 : 3; }   /* (CONTROLS has three too) */
static int pause_row(int i) { return i == 1 && n64_hud_versus() ? 2 : i; }
static void pause_pick(int port)   /* A, by whoever paused */
{
    if (g_pause_controls) {
        if (g_pause_sel == 0) sdl_n64_dpad_toggle(port);
        else if (g_pause_sel == 1) sdl_n64_invert_toggle(port);
        else g_pause_controls = 0, g_pause_sel = 1;
    }
    else if (pause_row(g_pause_sel) == 1) g_pause_controls = 1, g_pause_sel = 0;
    else { sdl_n64_pause_action = !g_pause_sel ? 1 : port ? 4 : 2; sdl_n64_leave_port = port; }
}
static void pause_back(void) { if (g_pause_controls) g_pause_controls = 0, g_pause_sel = 1; }   /* B */
/* its box (the user's design): see-through green over the game, a lime outline,
 * the top right corner cut off at a slant. The RDP blends it: the picture under
 * it is copied anew before each drawing, so it never darkens twice */
static void pause_box(surface_t *fb, int x, int y, int w, int h, int cut)
{
    rdpq_attach(fb, NULL);
    rdpq_set_mode_standard();
    rdpq_mode_combiner(RDPQ_COMBINER_FLAT);
    rdpq_mode_blender(RDPQ_BLENDER_MULTIPLY);
    rdpq_set_prim_color(RGBA32(0, 72, 8, 168));
    for (int i = 0; i < cut; i++) rdpq_fill_rectangle(x, y + i, x + w - cut + i, y + i + 1);
    rdpq_fill_rectangle(x, y + cut, x + w, y + h);
    rdpq_set_prim_color(RGBA32(0, 255, 0, 255));
    rdpq_fill_rectangle(x, y, x + w - cut, y + 1);
    for (int i = 0; i < cut; i++) rdpq_fill_rectangle(x + w - cut + i, y + i, x + w - cut + i + 1, y + i + 1);
    rdpq_fill_rectangle(x + w - 1, y + cut, x + w, y + h);
    rdpq_fill_rectangle(x, y + h - 1, x + w, y + h);
    rdpq_fill_rectangle(x, y, x + 1, y + h);
    /* the slant smoothed: the pixels either side of it, as far as a line 1.2 wide covers them */
    rdpq_set_prim_color(RGBA32(0, 255, 0, 92));
    for (int i = 1; i < cut; i++) rdpq_fill_rectangle(x + w - cut + i - 1, y + i, x + w - cut + i, y + i + 1);
    for (int i = 0; i < cut - 1; i++) rdpq_fill_rectangle(x + w - cut + i + 1, y + i, x + w - cut + i + 2, y + i + 1);
    rdpq_detach_wait();   /* (the words are the CPU's) */
}
extern int n64_hud_everyone(void);   /* Misc/interface.cpp */
extern int n64_hud_standing(int place, const char **name, int *kills, int *deaths, char *score, int len, int *side);
/* Versus: everyone's score below the choices, computer players too (the user's idea) */
static int pause_standings(void) { const int n = n64_hud_versus() ? n64_hud_everyone() : 0; return n > 8 ? 8 : n; }
#define PAUSE_W (n64_hud_versus() ? 240 : 196)
#define PAUSE_H (42 + 16 * pause_rows() + (pause_standings() ? 24 + 14 * pause_standings() : 0))
static void draw_pause_menu(surface_t *fb)
{
    if (g_debug_open) { draw_debug_menu(fb); return; }
    const int W = PAUSE_W, H = PAUSE_H, x = (fb->width - W) / 2, y = (fb->height - H) / 2;
    pause_box(fb, x, y, W, H, 18);
    const uint32_t white = graphics_make_color(255, 255, 255, 255), dim = graphics_make_color(96, 200, 96, 255);
    char title[16] = "PAUSED";
    if (sdl_n64_pause_owner) n64_player_label(sdl_n64_pause_owner, title, sizeof title, "PLAYER %d");   /* (by controller, everywhere) */
    hud_text(fb, x + (W - hud_text_w(title, 14)) / 2, y + 10, title, HUD_GREEN, 14);
    const int own = sdl_n64_pause_owner;
    const char *const items[3] = { g_pause_controls ? (n64_dpad_move >> own & 1 ? "D-PAD MOVEMENT" : "ANALOG MOVEMENT") : "RESUME",
        g_pause_controls ? (n64_look_inverted >> own & 1 ? "INVERT LOOK: ON" : "INVERT LOOK: OFF") : "CONTROLS",
        g_pause_controls ? "BACK" : own ? "DROP OUT" : "END GAME" };
    for (int i = 0; i < pause_rows(); i++) {
        const char *const item = items[pause_row(i)];
        const int ty = y + 34 + i * 16, tw = hud_text_w(item, 12);
        if (i == g_pause_sel) hud_text(fb, x + (W - tw) / 2 - 12, ty, ">", HUD_GREEN, 12);
        hud_text(fb, x + (W - tw) / 2, ty, item, i == g_pause_sel ? white : dim, 12);
    }
    const int n = pause_standings(), right[3] = { x + W - 118, x + W - 70, x + W - 14 };   /* (score, kills, deaths) */
    int ty = y + 40 + 16 * pause_rows();
    for (int i = 0; i < n; i++) {
        const char *name; int kills, deaths, side; char col[3][16];
        if (!n64_hud_standing(i, &name, &kills, &deaths, col[0], sizeof col[0], &side)) break;
        if (!i) {
            static const char *const head[3] = { "SCORE", "KILLS", "DEATHS" };
            for (int k = col[0][0] ? 0 : 1; k < 3; k++) hud_text(fb, right[k] - hud_text_w(head[k], 10), ty, head[k], HUD_GREEN, 10);
            ty += 14;
        }
        snprintf(col[1], sizeof col[1], "%d", kills); snprintf(col[2], sizeof col[2], "%d", deaths);
        const uint32_t ink = side < 0 ? (i ? dim : white) : side ? graphics_make_color(120, 170, 255, 255) : graphics_make_color(255, 110, 100, 255);
        hud_text(fb, x + 14, ty, name, ink, 11);
        for (int k = 0; k < 3; k++) hud_text(fb, right[k] - hud_text_w(col[k], 11), ty, col[k], ink, 11);
        ty += 14;
    }
}
static void draw_debug_menu(surface_t *fb)
{
    const int W = 200, H = 154, x = (fb->width - W) / 2, y = (fb->height - H) / 2;
    graphics_draw_box(fb, x - 1, y - 1, W + 2, H + 2, graphics_make_color(150, 150, 150, 255));
    graphics_draw_box(fb, x, y, W, H, graphics_make_color(0, 0, 0, 255));
    uint32_t white = graphics_make_color(255, 255, 255, 255);
    uint32_t on = graphics_make_color(80, 255, 80, 255), off = graphics_make_color(255, 90, 90, 255);
    shadow_text(fb, x + (W - 5 * 8) / 2, y + 6, "DEBUG", white);
    shadow_text(fb, x + 8, y + 22, "< God mode", white);
    shadow_text(fb, x + W - 8 - 3 * 8, y + 22, n64_cheat_god ? "ON" : "OFF", n64_cheat_god ? on : off);
    shadow_text(fb, x + 8, y + 36, "> Insta-kill", white);
    shadow_text(fb, x + W - 8 - 3 * 8, y + 36, n64_cheat_kill ? "ON" : "OFF", n64_cheat_kill ? on : off);
    shadow_text(fb, x + 8, y + 50, "R Level select", white);
    shadow_text(fb, x + 8, y + 64, "^ Wireframe", white);
    shadow_text(fb, x + W - 8 - 3 * 8, y + 64, n64_wireframe ? "ON" : "OFF", n64_wireframe ? on : off);
    extern int n64_aa;
    shadow_text(fb, x + 8, y + 78, "C^ Anti-alias", white);
    shadow_text(fb, x + W - 8 - 3 * 8, y + 78, n64_aa ? "ON" : "OFF", n64_aa ? on : off);
    shadow_text(fb, x + 8, y + 92, "Cv Overlay", white);
    shadow_text(fb, x + W - 8 - 3 * 8, y + 92, g_overlay_on == 2 ? "ALL" : g_overlay_on ? "FPS" : "OFF", g_overlay_on ? on : off);
    extern int n64_fog;   /* Rasterizer_N64.cpp: auto (3-4 players: MID reach, no fade), off, far, mid, near */
    static const char *const fog_names[5] = { "AUTO", "OFF", "FAR", "MID", "NEAR" };
    const char *fn = fog_names[n64_fog >= 0 && n64_fog < 5 ? n64_fog : 0];
    shadow_text(fb, x + 8, y + 106, "Stick<> Fog", white);
    shadow_text(fb, x + W - 8 - (int) strlen(fn) * 8, y + 106, fn, n64_fog != 1 ? on : off);
    const char *tn = g_dtests[g_dtest_sel].name;
    shadow_text(fb, x + 8, y + 120, "Stick^v Test", white);
    shadow_text(fb, x + W - 8 - (int) strlen(tn) * 8, y + 120, tn, g_dtest_sel ? off : on);
    {
        char crc[24];
        snprintf(crc, sizeof crc, "View CRC %08lX", (unsigned long) n64_view_crc);
        shadow_text(fb, x + 8, y + 134, crc, white);
        if (g_dtest_ext == 12) shadow_text(fb, x + 8, y + 144, "A: walls/floors", white);
        else if (g_exit_ms) {   /* (the last game's end: from END GAME, its fade out included, to the menu fading in) */
            snprintf(crc, sizeof crc, "%s %lu ms", g_exit_old ? "Exit, reboot" : "Exit", (unsigned long) g_exit_ms);
            shadow_text(fb, x + 8, y + 144, crc, white);
        }
    }
}

/* Z while paused: the memory report (as on the crash screen: biggest users by
 * the code that allocated them), to find what builds up */
static int g_mem_open;
static void draw_mem_report(surface_t *fb)
{
    static char report[2048];
    extern int memtrack_report(char *buf, int len);
    memtrack_report(report, sizeof report);
    graphics_draw_box(fb, 0, 0, fb->width, fb->height, graphics_make_color(0, 0, 0, 255));
    uint32_t c = graphics_make_color(220, 220, 220, 255);
    int y = 4;
    for (char *line = report; *line && y < fb->height - 8; y += 9) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        char buf[41];
        snprintf(buf, sizeof buf, "%s", line);
        shadow_text(fb, 2, y, buf, c);
        if (!nl) break;
        line = nl + 1;
    }
}

/* a Mac Roman string (the levels' names: curly quotes, an ellipsis) as plain
 * ASCII, for fonts without those characters; anything else left out */
static void mac_roman_ascii(const char *in, char *name, int size)
{
    const unsigned char *src = (const unsigned char *) in;
    int k = 0;
    for (; src && *src && k < size - 4; src++) {
        const unsigned char c = *src;
        if (c >= 0x20 && c < 0x7F) name[k++] = (char) c;
        else if (c == 0xD4 || c == 0xD5) name[k++] = '\'';
        else if (c == 0xD2 || c == 0xD3) name[k++] = '"';
        else if (c == 0xD0 || c == 0xD1) name[k++] = '-';
        else if (c == 0xCA) name[k++] = ' ';
        else if (c == 0xC9) { name[k++] = '.'; name[k++] = '.'; name[k++] = '.'; }
    }
    name[k] = 0;
}
/* level select (R while paused): the scenario's levels; A goes there */
extern int n64_level_count(void);                 /* game_wad.cpp */
extern const char *n64_level_name(int i);
extern int n64_level_number(int i);
int sdl_n64_goto_level = -1;   /* shell.cpp changes level to it */
static int g_lvl_open, g_lvl_sel, g_lvl_top;
#define LVL_ROWS 18
static void draw_level_select(surface_t *fb)
{
    const int W = 304, H = 32 + LVL_ROWS * 10, x = (fb->width - W) / 2, y = (fb->height - H) / 2;
    graphics_draw_box(fb, x - 1, y - 1, W + 2, H + 2, graphics_make_color(150, 150, 150, 255));
    graphics_draw_box(fb, x, y, W, H, graphics_make_color(0, 0, 0, 255));
    uint32_t white = graphics_make_color(255, 255, 255, 255), dim = graphics_make_color(170, 170, 170, 255);
    uint32_t hi = graphics_make_color(255, 220, 80, 255);
    shadow_text(fb, x + 8, y + 6, "LEVEL SELECT   A: go  B/R: back", white);
    const int n = n64_level_count();
    if (n <= 0) { shadow_text(fb, x + 8, y + 22, "No levels found", dim); return; }
    for (int r = 0; r < LVL_ROWS && g_lvl_top + r < n; r++) {
        const int i = g_lvl_top + r;
        char line[48], name[40];
        mac_roman_ascii(n64_level_name(i), name, sizeof name);
        snprintf(line, sizeof line, "%2d %s", n64_level_number(i) + 1, name);
        if (i == g_lvl_sel) graphics_draw_box(fb, x + 4, y + 20 + r * 10, W - 8, 10, graphics_make_color(60, 60, 120, 255));
        shadow_text(fb, x + 8, y + 21 + r * 10, line, i == g_lvl_sel ? hi : dim);
    }
}
/* on-screen messages (Aleph One's DisplayText), drawn with this frame */
static struct { short x, y; uint8_t r, g, b; char text[64]; } g_texts[12];
static int g_ntexts;
void sdl_n64_queue_text(int x, int y, const char *text, int r, int g, int b)
{
    if (g_ntexts >= 12 || !text) return;
    g_texts[g_ntexts].x = (short)x; g_texts[g_ntexts].y = (short)y;
    g_texts[g_ntexts].r = (uint8_t)r; g_texts[g_ntexts].g = (uint8_t)g; g_texts[g_ntexts].b = (uint8_t)b;
    snprintf(g_texts[g_ntexts].text, sizeof g_texts[0].text, "%s", text);
    g_ntexts++;
}
static void draw_queued_text(surface_t *fb)
{
    for (int i = 0; i < g_ntexts; i++)
        shadow_text(fb, g_texts[i].x, g_texts[i].y < 0 ? 0 : g_texts[i].y, g_texts[i].text,
                    graphics_make_color(g_texts[i].r, g_texts[i].g, g_texts[i].b, 255));
    g_ntexts = 0;
}
extern int n64_status_get_player(int index, int *energy, int *oxygen, int *loaded, int *spare, int *loaded2, int *spare2);
extern int n64_split_active;   /* screen.cpp: co-op split screen this frame */
static void draw_status_at(surface_t *fb, int index, int left, int right, int bottom);
extern int n64_low_ram;   /* (below, in main: no Expansion Pak) */
/* split screen (screen.cpp): players and versus scores (Misc/interface.cpp) */
extern int n64_hud_players(void);
extern int n64_colourblind;   /* Options (below) */
extern int n64_hud_everyone(void);   /* (the computer players too) */
extern int n64_hud_versus(void);
extern const char *n64_hud_level_name(void);
extern int n64_hud_score(int player, int *kills, int *deaths, char *score, int len);
extern int n64_hud_score_due(int player);   /* they've just defeated someone: how many steps ago, and 1; else 0 */
extern const char *n64_hud_pickup_note(int player, int full, int *age);   /* GameWorld/items.cpp: what they've just picked up, or NULL */
extern int n64_hud_ball_note(int player, const char **who, int *age);   /* GameWorld/items.cpp: who's just got the ball */
extern int n64_hud_death_note(int player, const char **who, int *age);   /* GameWorld/player.cpp */
extern const char *n64_hud_victim(int player);
extern int n64_infection_predators(void);   /* Predator: how many (0: not that game); infection_n64.cpp */
extern int n64_hud_team(int n, const char **name, char *score, int len);   /* team games: side 0 or 1 */
/* the spare quarter with 3 players in co-op: the level's name, word-wrapped,
 * in the middle of the quarter */
static void draw_level_name(surface_t *fb, int x0, int y0, int x1, int y1)
{
    hud_box(fb, x0, y0, x1 - x0, y1 - y0, graphics_make_color(0, 0, 0, 255));
    const char *name = n64_hud_level_name();
    const int maxw = (x1 - x0) - 2 * 18 - 4;   /* (inside the safe zone: SAFE_X) */
    char lines[6][48]; int nl = 0;
    char cur[48] = "";
    const char *p = name;
    while (*p && nl < 6) {
        while (*p == ' ') p++;
        if (!*p) break;
        char word[48]; int wl = 0;
        while (p[wl] && p[wl] != ' ' && wl < 47) { word[wl] = p[wl]; wl++; }
        word[wl] = 0; p += wl;
        char trial[96];
        snprintf(trial, sizeof trial, "%s%s%s", cur, cur[0] ? " " : "", word);
        if (cur[0] && hud_text_w(trial, HUD_SIZE) > maxw) {
            snprintf(lines[nl++], sizeof lines[0], "%s", cur);
            snprintf(cur, sizeof cur, "%s", word);
        } else snprintf(cur, sizeof cur, "%s", trial);
    }
    if (cur[0] && nl < 6) snprintf(lines[nl++], sizeof lines[0], "%s", cur);
    const int lh = 15, top = (y0 + y1) / 2 - nl * lh / 2;
    for (int i = 0; i < nl; i++)
        hud_text(fb, (x0 + x1) / 2 - hud_text_w(lines[i], HUD_SIZE) / 2, top + i * lh, lines[i], HUD_GREEN, HUD_SIZE);
}
static void draw_scores(surface_t *fb, int x0, int y0, int x1, int y1)
{   /* the spare quarter with 3 players: everyone's score */
    hud_box(fb, x0, y0, x1 - x0, y1 - y0, graphics_make_color(0, 0, 0, 255));
    char line[40];
    int y = y0 + 12;
    hud_text(fb, x0 + 8, y, "SCORES", HUD_GREEN, HUD_SIZE);
    y += 18;
    const char *side; char team_sc[16] = "";
    const int teams = n64_hud_team(0, &side, team_sc, sizeof team_sc);
    for (int i = 0; teams && i < 2; i++, y += 15) {   /* a team game: the two sides' */
        if (!n64_hud_team(i, &side, team_sc, sizeof team_sc)) continue;
        snprintf(line, sizeof line, "%s  %s", side, team_sc);
        hud_text(fb, x0 + 8, y, line, HUD_GREEN, HUD_SIZE);
    }
    for (int i = 0; !teams && i < n64_hud_everyone() && i < 4; i++, y += 15) {
        int k = 0, d = 0, which; const char *name; char sc[16] = "";   /* (the best first: with more than four, those) */
        if (!n64_hud_standing(i, &name, &k, &d, sc, sizeof sc, &which)) break;
        if (sc[0]) snprintf(line, sizeof line, "%s  %s", name, sc); else snprintf(line, sizeof line, "%s  %d", name, k);
        hud_text(fb, x0 + 8, y, line, HUD_GREEN, HUD_SIZE);
    }
}
/* The motion sensor, small, in the top right (single player): a darkened
 * disc with a green rim, a dot for you, and the game's own blips (Aleph
 * One's motion_sensor.cpp tracks them): aliens red, friends green, hostile
 * players yellow, their trails fading. Ahead is up. */
extern int n64_motion_sensor_blips(int *x, int *y, int *kind, int *age, int max, int *range);
extern int sdl_n64_map_open, sdl_n64_terminal_open, sdl_n64_in_game;   /* (defined below) */
extern int n64_map_over_view;   /* RenderOther/screen.cpp: the open map is the overlay */
static void draw_sensor_disc(surface_t *fb, int cx, int cy, int R, int n, const int *bx, const int *by, const int *bk, const int *ba, int range, int big);
int n64_mirror_on(void);   /* (below) */
/* (Mirror Mode: left and right the other way round. In between, not in the drawing: that's busy code, laid out by size) */
static __attribute__((noinline)) int sensor_blips(int *x, int *y, int *kind, int *age, int max, int *range)
{
    const int n = n64_motion_sensor_blips(x, y, kind, age, max, range);
    if (n64_mirror_on()) for (int i = 0; i < n; i++) x[i] = -x[i];
    return n;
}
static void draw_motion_sensor(surface_t *fb, int cx, int cy, int R)
{
    enum { MAXB = 72 };
    int bx[MAXB], by[MAXB], bk[MAXB], ba[MAXB], range = 32;
    const int n = sensor_blips(bx, by, bk, ba, MAXB, &range);
    draw_sensor_disc(fb, cx, cy, R, n, bx, by, bk, ba, range, 1);
}
/* split screen: a smaller one in each player's view, from that player's own
 * position (no trails: RenderOther/motion_sensor.cpp) */
extern int n64_motion_sensor_blips_for(int player, int *x, int *y, int *kind, int max, int *range);
extern int n64_player_map_open(int player), n64_player_map_full(int player);   /* RenderOther/screen.cpp (full: not the see-through one) */
static void draw_player_sensor(surface_t *fb, int player, int cx, int cy, int R)
{
    enum { MAXB = 72 };   /* (as single player: Perfect Motion Sensor shows every alien in range) */
    static const int ages[MAXB];   /* (all current: no trails) */
    int bx[MAXB], by[MAXB], bk[MAXB], range = 32;
    const int n = n64_motion_sensor_blips_for(player, bx, by, bk, MAXB, &range);
    if (n64_mirror_on()) for (int i = 0; i < n; i++) bx[i] = -bx[i];
    draw_sensor_disc(fb, cx, cy, R, n, bx, by, bk, ages, range, 0);
}
static int bar_load(void);
static const uint8_t *g_disc_rgba;   /* (below, with the bar: Hud.n64's disc) */
static int g_disc_w, g_disc_h;
static void bar_forget(void);
/* the disc from Hud.n64 (images/<game>/health/background.png), scaled to size x
 * size (each pixel the average of the ones it covers), ready to blend: how much
 * of the picture behind stays, 0-32, in the low byte, and over it the disc's own
 * colour, RGBA5551 already times its opacity. Made once per size */
static struct { int size; uint32_t *px; } g_discs[4];
/* ...for the RDP: how solid each pixel is (I8), all in the disc's average colour (it's black) */
static struct { int size; uint8_t *px; color_t c; } g_disc_pics[4];
static void discs_forget(void)
{
    for (int k = 0; k < 4; k++) {
        free(g_discs[k].px); g_discs[k].px = NULL;
        free(g_disc_pics[k].px); g_disc_pics[k].px = NULL;
    }
}
static const uint32_t *sensor_disc(int size)
{
#ifdef N64_GAME_M1
    return NULL;   /* (Marathon 1 keeps the plain circle: its picture is an old one) */
#endif
    if (!bar_load() || !g_disc_rgba || size <= 0 || size > 256) return NULL;
    int slot = 0;
    for (int k = 3; k >= 0; k--) {
        if (!g_discs[k].px) slot = k;
        else if (g_discs[k].size == size) return g_discs[k].px;
    }
    uint32_t *out = malloc((size_t) size * size * 4);
    if (!out) return NULL;
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++) {
            const int x0 = x * g_disc_w / size, x1 = (x + 1) * g_disc_w / size > x0 ? (x + 1) * g_disc_w / size : x0 + 1;
            const int y0 = y * g_disc_h / size, y1 = (y + 1) * g_disc_h / size > y0 ? (y + 1) * g_disc_h / size : y0 + 1;
            int c[3] = { 0, 0, 0 }, a = 0, n = 0;
            for (int yy = y0; yy < y1 && yy < g_disc_h; yy++)
                for (int xx = x0; xx < x1 && xx < g_disc_w; xx++) {
                    const uint8_t *p = g_disc_rgba + ((size_t) yy * g_disc_w + xx) * 4;
                    for (int k = 0; k < 3; k++) c[k] += p[k] * p[3];
                    a += p[3]; n++;
                }
            const int own = (a * 32 + n * 127) / (n * 255);   /* how much of the disc, 0-32 */
            uint32_t v = 0;
            for (int k = 0; k < 3; k++) v = (v << 5) | (uint32_t) (a ? (c[k] / a >> 3) * own / 32 : 0);
            out[y * size + x] = (((v << 1) | 1) << 8) | (uint32_t) (32 - own);
        }
    free(g_discs[slot].px);
    g_discs[slot].size = size; g_discs[slot].px = out;
    return out;
}
/* the disc for the RDP, -1: there's no picture. Its sizes are the three layouts'
 * (one, two, and three or four players), so none is thrown out while in use */
static int sensor_disc_pic(int size)
{
#ifdef N64_GAME_M1
    return -1;
#endif
    if (!bar_load() || !g_disc_rgba || size <= 0 || size > 64) return -1;
    int slot = -1;
    for (int k = 3; k >= 0; k--) {
        if (!g_disc_pics[k].px) slot = k;
        else if (g_disc_pics[k].size == size) return k;
    }
    if (slot < 0) return -1;
    const int stride = (size + 7) & ~7;
    uint8_t *out = hud_pic_alloc(stride, size);
    if (!out) return -1;
    memset(out, 0, (size_t) stride * size);
    uint32_t c[3] = { 0, 0, 0 }, all = 0;
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++) {   /* (the same average as sensor_disc's) */
            const int x0 = x * g_disc_w / size, x1 = (x + 1) * g_disc_w / size > x0 ? (x + 1) * g_disc_w / size : x0 + 1;
            const int y0 = y * g_disc_h / size, y1 = (y + 1) * g_disc_h / size > y0 ? (y + 1) * g_disc_h / size : y0 + 1;
            int a = 0, n = 0;
            for (int yy = y0; yy < y1 && yy < g_disc_h; yy++)
                for (int xx = x0; xx < x1 && xx < g_disc_w; xx++) {
                    const uint8_t *p = g_disc_rgba + ((size_t) yy * g_disc_w + xx) * 4;
                    for (int k = 0; k < 3; k++) c[k] += p[k] * p[3] / 255;
                    a += p[3]; all += p[3]; n++;
                }
            out[y * stride + x] = (uint8_t) (a / n);
        }
    hud_pic_ready(out, stride, size);
    all /= 255;
    if (!all) all = 1;
    g_disc_pics[slot].size = size; g_disc_pics[slot].px = out;
    g_disc_pics[slot].c = RGBA32(c[0] / all, c[1] / all, c[2] / all, 255);
    return slot;
}
/* a game has ended: the HUD's pictures and text given back (read again when next drawn) */
static void hud_forget(void)
{
    for (int i = 0; i < HUDC; i++) free(g_hudc[i].px);
    g_hud_tex = NULL;
    memset(g_hudc, 0, sizeof g_hudc);
    for (int i = 0; i < 17; i++) if (g_bgf_data[i] != (uint8_t *) 1) { free(g_bgf_data[i]); g_bgf_data[i] = NULL; }
    memset(g_bgf, 0, sizeof g_bgf);
    bar_forget();
    discs_forget();
}
/* ...or, on 4 MB, a level: the next one is about to need the room (Files/game_wad.cpp) */
void n64_hud_level_gone(void)
{
    rspq_wait();   /* (the last picture's HUD may still be being drawn) */
    hud_forget();
}
extern bool n64_sensor_blip_rgb(int kind, uint8_t *r, uint8_t *g, uint8_t *b);   /* ...and its blips' colours */
static void draw_sensor_disc(surface_t *fb, int cx, int cy, int R, int n, const int *bx, const int *by, const int *bk, const int *ba, int range, int big)
{
    if (n < 0 || TEX_FORMAT_BITDEPTH(surface_get_format(fb)) != 16) return;
    if (range <= 0) range = 32;
    const int D = 2 * R + 1;
    const int pic = g_hud_rdp ? sensor_disc_pic(D) : -1;
    if (pic >= 0) hud_blit(HM_MASK, g_disc_pics[pic].c, g_disc_pics[pic].px, FMT_I8, D, D, (D + 7) & ~7, cx - R, cy - R, 0, D, 0, D);
    else if (g_hud_rdp) {   /* no picture: black, half see-through, a row at a time (rows as wide as the last: with it) */
        hud_mode(HM_FLAT);
        rdpq_set_prim_color(RGBA32(0, 0, 0, 128));
        int x = 0, from = -R;
        for (int y = -R; y <= R + 1; y++) {
            int nx = -1;
            if (y <= R) for (nx = 0; (nx + 1) * (nx + 1) + y * y <= R * R; ) nx++;
            if (y > -R && nx != x) { rdpq_fill_rectangle(cx - x, cy + from, cx + x + 1, cy + y); from = y; }
            x = nx;
        }
    }
    const uint32_t *disc = g_hud_rdp ? NULL : sensor_disc(D);
    uint16_t *px = (uint16_t *)fb->buffer;
    const int pitch = fb->stride / 2, W = fb->width, H = fb->height;
    for (int y = -R; y <= R && !g_hud_rdp; y++) {
        const int yy = cy + y;
        if (yy < 0 || yy >= H) continue;
        for (int x = -R; x <= R; x++) {
            const int xx = cx + x;
            if (xx < 0 || xx >= W) continue;
            uint16_t *p = &px[yy * pitch + xx];
            if (disc) {   /* the picture, over what's behind (red and blue at once: they don't run into each other) */
                const uint32_t v = disc[(y + R) * D + x + R], k = v & 63;
                if (k == 32) continue;   /* (clear) */
                *p = (uint16_t) (((((*p & 0xF83E) * k >> 5 & 0xF83E) | ((*p & 0x07C0) * k >> 5 & 0x07C0)) + (v >> 8 & 0xFFFE)) | 1);
            }
            else if (x * x + y * y <= R * R)   /* no picture: black, half see-through */
                *p = (uint16_t)(((*p >> 1) & 0x7BDE) | 1);
        }
    }
    hud_box(fb, cx - 1, cy - 1, 2 + big, 2 + big, graphics_make_color(220, 255, 220, 255));   /* you */
    for (int i = 0; i < n; i++) {
        /* out to the rim. The game drops a monster by its quick guess at the distance, up to 11%
         * too long: at some angles that's 0.89 of the range. So 0.9 of it is the rim, and what's
         * past that sits on it (else the dots stopped short of the circle's edge) */
        const float bd = sqrtf((float) (bx[i] * bx[i] + by[i] * by[i])), rim = range * 0.9f;
        const float bs = (R - 1) / (bd > rim ? bd : rim);
        const int x = cx + (int) lroundf(bx[i] * bs), y = cy + (int) lroundf(by[i] * bs);
        const int f = 255 - ba[i] * 36;   /* older positions dimmer */
        /* the game's own blip colours (its blip sprites), else ours */
        uint8_t br, bgc, bb;
        if (n64_colourblind) {   /* blue, white and orange: told apart by everyone, and by how bright they are too */
            static const uint8_t k[3][3] = { { 255, 130, 0 }, { 70, 130, 255 }, { 255, 255, 255 } };
            br = k[bk[i] % 3][0]; bgc = k[bk[i] % 3][1]; bb = k[bk[i] % 3][2];
        }
        else if (!n64_sensor_blip_rgb(bk[i], &br, &bgc, &bb)) {
            if (bk[i] == 1) { br = 60; bgc = 230; bb = 60; }
            else if (bk[i] == 2) { br = 240; bgc = 220; bb = 40; }
            else { br = 240; bgc = 50; bb = 40; }   /* (and 3, an Infection zombie: red on everyone's, the user's wish; in Colourblind Mode orange) */
        }
        uint32_t c = graphics_make_color(br * f / 255, bgc * f / 255, bb * f / 255, 255);
        const int s = bk[i] == 6 ? 4 + big : ba[i] == 0 ? 2 + big : 1;   /* (small, as GoldenEye's: the user's wish; a pixel more with one view, also theirs; 6, New Game +'s stalker: big) */
        hud_box(fb, x - s / 2, y - s / 2, s, s, c);
    }
}

/* Show a screen the CPU drew into: its last writes may still be in the data
 * cache, where the video output can't see them (text drawn last over a
 * cleared screen came out with rows missing, flickering as the cache
 * emptied), so write them out first. */
static void fb_show(surface_t *fb)
{
    data_cache_hit_writeback(fb->buffer, (unsigned long) fb->stride * fb->height);
    display_show(fb);
}
static int hud_margin_l(int left) { return left == 0 ? SAFE_X : 8; }
static int hud_margin_r(surface_t *fb, int right) { return right >= fb->width ? SAFE_X : 8; }
static int hud_margin_t(int top) { return top == 0 ? SAFE_Y : 6; }
static int hud_margin_b(surface_t *fb, int bottom) { return bottom >= fb->height ? SAFE_Y : 6; }
static uint32_t g_hudp[2], g_hudp_shown[2];   /* debug overlay: the HUD's parts, us (bars + ammo, the motion sensor) */
/* L: auto-aim on or off, for two seconds at the top middle of that player's own
 * view (one line that changes, not a list of messages) */
static uint32_t g_aim_until[4]; static int g_aim_on[4];   /* (by controller: a player joining moves the views) */
void sdl_n64_autoaim_note(int player, int on)
{
    if (player < 0 || player > 3 || n64_player_port[player] > 3) return;
    g_aim_on[n64_player_port[player]] = on;
    g_aim_until[n64_player_port[player]] = (uint32_t) get_ticks_ms() + 2000;
}
extern int n64_unlock_note(void);   /* (below) a cheat just earned: its number, or -1 */
extern const char *const n64_cheat_names[];   /* src/menu_n64.cpp */
static __attribute__((noinline)) void draw_unlock_note(surface_t *fb, int n)
{
    const int k = n64_unlock_note();
    if (k < 0) return;
    /* the top middle, under the auto-aim line; 3-4 players: the middle, clear of their sensors */
    const int y = n >= 3 ? fb->height / 2 - 22 : hud_margin_t(0) + 20;
    static const char *const s = "CHEAT UNLOCKED";
    hud_text(fb, (fb->width - hud_text_w(s, HUD_SIZE)) / 2, y, s, HUD_GREEN, HUD_SIZE);
    hud_text(fb, (fb->width - hud_text_w(n64_cheat_names[k], HUD_SIZE)) / 2, y + 16, n64_cheat_names[k], HUD_GREEN, HUD_SIZE);
}
extern int n64_demo;   /* Misc/interface.cpp */
#define DEMO_GOLD graphics_make_color(232, 176, 24, 255)   /* (the menu's gold: the user's wish) */
extern const char *n64_player_name(int player);   /* GameWorld/player.cpp */
static void draw_autoaim_notes(surface_t *fb)
{
    const int n = n64_hud_players();
    if (!sdl_n64_in_game || sdl_n64_terminal_open || (n > 1 && !n64_split_active)) return;   /* (a terminal has the whole screen) */
    draw_unlock_note(fb, n);
    if (n64_demo && get_ticks_ms() % 1500 < 1000) {   /* the menu's demo: at the bottom middle, between the bars and the ammo */
        static const char *const s = "PRESS START";
        hud_text(fb, (fb->width - hud_text_w(s, HUD_SIZE)) / 2, fb->height - hud_margin_b(fb, fb->height) - HUD_SIZE, s,
                 DEMO_GOLD, HUD_SIZE);
    }
    for (int i = 0; i < n && i < 4; i++) {
        if ((int32_t) (g_aim_until[n64_player_port[i]] - (uint32_t) get_ticks_ms()) <= 0) continue;
        const int left = n >= 3 ? (i % 2) * (fb->width / 2) : 0, right = n >= 3 ? left + fb->width / 2 : fb->width;
        const int top = n >= 3 ? (i / 2) * (fb->height / 2) : i * (fb->height / 2);
        static const char *const k_note[4] = { "AUTO AIM OFF", "AUTO AIM ON", "HYPERVISION OFF", "HYPERVISION ON" };   /* (the last two: an Infection zombie's L) */
        const char *s = k_note[g_aim_on[n64_player_port[i]] & 3];
        const int w = hud_text_w(s, HUD_SIZE);
        int x = (left + right - w) / 2, y = top + hud_margin_t(top);
        if (n >= 3 && x + w > right - hud_margin_r(fb, right) - 28) {   /* a quarter's sensor is in the way: beside it, or under it */
            x = right - hud_margin_r(fb, right) - 28 - w;
            if (x < left + hud_margin_l(left)) { x = (left + right - w) / 2; y += 28; }
        }
        hud_text(fb, x, y, s, HUD_GREEN, HUD_SIZE);
    }
}
#define HUD_UNDER_NAME (HUD_SIZE + 8)   /* down from the first line, to clear a map's name */
extern const char *n64_gun_game_note(int player, int full, const char **second, int *age);   /* src/gun_game_n64.cpp */
/* a note in a quarter view, on one line: as it is, or squished to the room beside the motion sensor (the user's wish),
 * but no narrower than 65 %, where it's still easy to read. Else it goes on two */
static int note_fits(const char *s, int room, int *squish)
{
    const int w = hud_text_w(s, HUD_SIZE);
    *squish = w > room && w * 65 <= room * 100 ? room : 0;
    return w <= room || *squish;
}
extern int n64_new_game_plus_hud(int player, const char **words, int *age, const char **name);   /* src/new_game_plus_n64.cpp */
/* what a player has just done, top left of their view for a moment: the score after a kill in
 * versus, the weapon or power-up picked up, or who killed them. One at a time, the newest (the user's wish).
 * n: how many views */
static __attribute__((noinline)) void draw_player_notes(surface_t *fb, int player, int n, int left, int right, int top)
{
    if (!sdl_n64_in_game || sdl_n64_terminal_open) return;
    /* the menu's demo: which computer player this view is, all the time (the user's wish); the notes go under it */
    if (n64_demo) {
        char name[28];
        snprintf(name, sizeof name, "%s", n64_player_name(player));
        for (char *c = name; *c; c++) if (*c >= 'a' && *c <= 'z') *c -= 32;
        hud_text(fb, left + hud_margin_l(left), top + hud_margin_t(top), name, DEMO_GOLD, HUD_SIZE);
    }
    int age = 0, squish = 0;
    const int room = right - hud_margin_r(fb, right) - 28 - left - hud_margin_l(left);   /* (a quarter's: up to its sensor) */
    const char *s = n64_hud_pickup_note(player, n < 3, &age);
    const int versus = n64_hud_versus(), killed = versus ? n64_hud_score_due(player) : 0;
    char t[28]; static char kill[56];
    const char *who = NULL, *second = NULL; int died = 0;
    if (killed && (!s || killed - 1 < age)) {
        int k = 0, d = 0; char sc[16] = "";
        n64_hud_score(player, &k, &d, sc, sizeof sc);
        s = t; age = killed - 1;
        const char *const victim = n64_hud_victim(player);
        if (victim) {   /* who, and the score: KILLED PLAYER 1 [9] (the user's wish) */
            const int human = n >= 3 && !strncmp(victim, "Player ", 7);   /* (as KILLED BY's) */
            snprintf(kill, sizeof kill, "KILLED %s%s [%s]", human ? "P" : "", human ? victim + 7 : victim, sc);
            for (char *c = kill; *c; c++) if (*c >= 'a' && *c <= 'z') *c -= 32;
            s = kill;
            if (n >= 3 && !note_fits(kill, room, &squish)) kill[6] = 0, second = kill + 7;   /* (it'd reach a quarter's sensor: on two lines) */
        }
        else snprintf(t, sizeof t, "SCORE: %s", sc);
    }
    const int death = n64_hud_death_note(player, &who, &died);
    if (death && (!s || died <= age)) {
        second = NULL; squish = 0;
        const int human = n >= 3 && !strncmp(who, "Player ", 7);   /* (a quarter: P2, short; PLAYER 2 with room for it: the user's wish. A computer player by name) */
        snprintf(t, sizeof t, "%s%s", human ? "P" : "", human ? who + 7 : who);
        for (char *c = t; *c; c++) if (*c >= 'a' && *c <= 'z') *c -= 32;
        static char k[40];
        const char *const by = death == 3 ? "INFECTED BY" : "KILLED BY";
        const int hunters = n64_infection_predators();
        snprintf(k, sizeof k, "%s %s", by, t);
        if (death == 1) s = who;   /* (SUICIDE, or what the level did: CRUSHED...) */
        else if (death >= 10) { snprintf(k, sizeof k, hunters ? "PREDATOR IN %d" : "INFECTION IN %d", death - 10); s = k; }
        else if (death == 9) { snprintf(k, sizeof k, died < 0 ? "< WATCHING %s >" : "WATCHING %s", t); s = k; }
        else if (hunters && (death == 4 || death == 5)) s = death == 4 ? (hunters > 1 ? "YOU ARE A PREDATOR" : "YOU ARE THE PREDATOR") : hunters > 1 ? "TWO PREDATORS ARE HERE" : "THE PREDATOR IS HERE";
        else if (death > 3) s = death == 4 ? "YOU ARE THE ZOMBIE" : death == 5 ? "SOMEONE IS INFECTED" : death == 7 ? "YOU ARE THE FAT KID" : death == 8 ? "THE FAT KID IS HERE" : "LAST SURVIVOR";   /* (n64_infection_note) */
        else if (n < 3 || note_fits(k, room, &squish)) s = k;
        else s = by, second = t;   /* (it'd reach a quarter's sensor: on two lines) */
        if (death > 3 && death < 10 && n >= 3 && left + hud_margin_l(left) + hud_text_w(s, HUD_SIZE) > right - hud_margin_r(fb, right) - 28) {
            /* (Infection's: off the edge of a quarter, even) at the space nearest its middle */
            const int len = strlen(s); int cut = 0;
            for (int i = 1; i < len; i++) if (s[i] == ' ' && abs(2 * i - len) < abs(2 * cut - len)) cut = i;
            if (cut) { snprintf(k, sizeof k, "%s", s); k[cut] = 0; s = k; second = k + cut + 1; }
        }
    }
    /* who's just got the ball. KILLED BY stays before it: whoever did it often takes the ball at once */
    int got = 0;
    const int ball = death ? 0 : n64_hud_ball_note(player, &who, &got);
    if (ball && (!s || got <= age)) {
        static char b[40];
        const int human = n >= 3 && !strncmp(who, "Player ", 7);
        if (ball == 1) snprintf(b, sizeof b, "YOU HAVE"); else snprintf(b, sizeof b, "%s%s HAS", human ? "P" : "", human ? who + 7 : who);
        for (char *c = b; *c; c++) if (*c >= 'a' && *c <= 'z') *c -= 32;
        const int len = strlen(b);
        snprintf(b + len, sizeof b - len, " THE BALL");
        s = b; second = NULL; squish = 0;
        if (n >= 3 && !note_fits(b, room, &squish)) { b[len] = 0; second = b + len + 1; }   /* (it'd reach a quarter's sensor: on two lines) */
    }
    /* Gun Game: the gun they've just been given, or who's won */
    int gave = 0; const char *under = NULL;
    const char *const gun = n64_gun_game_note(player, n < 3, &under, &gave);
    if (gun && (!s || gave <= age)) s = gun, second = under, squish = 0;
    /* New Game +: what's become of a champion or the stalker; and with nothing else to say, the name of the one that's
     * after someone, in red (in the same line, and no health bar: the user's wish) */
    const char *words = NULL, *name = NULL; int said = 0, enemy = 0;
    if (n64_new_game_plus_hud(player, &words, &said, &name) && (!s || (words && said <= age))) {
        static char e[48];
        enemy = !words;
        snprintf(e, sizeof e, "%s", words ? words : name);
        s = e; second = NULL;
        if (!note_fits(e, n == 1 ? room - 24 : room - 4, &squish)) {   /* (one player's sensor is wider) on two lines, at the space nearest the middle */
            const int len = strlen(e); int cut = 0;
            for (int i = 1; i < len; i++) if (e[i] == ' ' && abs(2 * i - len) < abs(2 * cut - len)) cut = i;
            if (cut) e[cut] = 0, second = e + cut + 1;
        }
    }
    if (!s) return;
    const uint32_t colour = enemy ? graphics_make_color(255, 90, 60, 255) : HUD_GREEN;
    const int wide = squish ? squish : hud_text_w(s, HUD_SIZE), wide2 = second ? hud_text_w(second, HUD_SIZE) : 0;
    const int x = left + hud_margin_l(left), end = x + (wide2 > wide ? wide2 : wide), line = HUD_SIZE + 4, first = top + hud_margin_t(top) + (n64_demo ? line : 0);
    int y = first;
    if (n == 1 ? sdl_n64_map_open : n64_player_map_open(player)) {   /* its name's there */
        y += HUD_UNDER_NAME;
    }
    /* (clear of a quarter's sensor, or AUTO AIM's words) */
    else if (n >= 3 ? end > right - hud_margin_r(fb, right) - 28 : 0) y += 28;
    else if ((int32_t) (g_aim_until[n64_player_port[player]] - (uint32_t) get_ticks_ms()) > 0) y += line;
    if (second) hud_text(fb, x, y + line, second, colour, HUD_SIZE);
    g_hud_room = squish;
    hud_text(fb, x, y, s, colour, HUD_SIZE);
    g_hud_room = 0;
}
static void draw_status(surface_t *fb)
{
    g_hudc_frame = g_hudc_clock;
    draw_autoaim_notes(fb);
    uint32_t n64_h0 = (uint32_t) get_ticks_us();
    if (n64_split_active) {
        const int n = n64_hud_players();
        const int sensors = !sdl_n64_terminal_open && sdl_n64_in_game;   /* (and not over that player's map) */
        if (n >= 3) {   /* versus quarters: each player's in the bottom corners of theirs */
            const int hw = fb->width / 2, hh = fb->height / 2;
            for (int i = 0; i < n && i < 4; i++) {
                draw_status_at(fb, i, (i % 2) * hw, (i % 2) * hw + hw, (i / 2 + 1) * hh);
                if (sensors && !n64_player_map_full(i)) draw_player_sensor(fb, i, (i % 2) * hw + hw - hud_margin_r(fb, (i % 2) * hw + hw) - 12, (i / 2) * hh + hud_margin_t((i / 2) * hh) + 12, 12);
            }
            if (n == 3) {
                if (n64_hud_versus()) draw_scores(fb, hw, hh, fb->width, fb->height);
                else draw_level_name(fb, hw, hh, fb->width, fb->height);   /* co-op: no scores to keep */
            }
        } else {   /* each player's in the bottom corners of their half */
            draw_status_at(fb, 0, 0, fb->width, fb->height / 2);
            draw_status_at(fb, 1, 0, fb->width, fb->height);
            for (int i = 0; i < 2 && sensors; i++)
                if (!n64_player_map_full(i)) draw_player_sensor(fb, i, fb->width - hud_margin_r(fb, fb->width) - 15, i * (fb->height / 2) + hud_margin_t(i * (fb->height / 2)) + 15, 15);
        }
    } else {
        draw_status_at(fb, -1, 0, fb->width, fb->height);
        draw_player_notes(fb, 0, 1, 0, fb->width, 0);
        { const uint32_t now = (uint32_t) get_ticks_us(); g_hudp[0] += now - n64_h0; n64_h0 = now; }
        if ((!sdl_n64_map_open || n64_map_over_view) && !sdl_n64_terminal_open && sdl_n64_in_game) draw_motion_sensor(fb, fb->width - 18 - 24, 14 + 24, 24);   /* top right, inside the TV's overscan (~18 px in, 14 down) */
        g_hudp[1] += (uint32_t) get_ticks_us() - n64_h0;
    }
}
/* The shield / oxygen bar: one wide picture (tools/bake_hud.py, rom:/Hud.n64)
 * of brightness and opacity, coloured by a palette per colour (a palette
 * swap): column by column, the charge being used up, the full one under it,
 * or the empty shell. */
enum { BAR_RED, BAR_YELLOW, BAR_PURPLE, BAR_BLUE, BAR_EMPTY, BAR_COLOURS };
/* the weapons' ammo strips (Hud.n64's AMMO, tools/bake_hud.py's AMMO_STRIPS) */
enum { AMMO_PISTOL, AMMO_SHOTGUN, AMMO_RIFLE, AMMO_GRENADES, AMMO_ROCKETS, AMMO_GAUGE, AMMO_SMG, AMMO_STRIPS };
typedef struct { int w, h, vertical, nseg; int seg[32][2]; const uint8_t *full, *used; } ammo_strip;
static ammo_strip g_ammo[AMMO_STRIPS];
static const uint8_t *g_bar_bright, *g_bar_alpha;
static int g_bar_w, g_bar_h, g_bar_tried;
static uint8_t *g_barh_bright, *g_barh_alpha;   /* the half-size bar (3-4 players), baked from the source */
static int g_barh_w, g_barh_h;
static uint16_t g_bar_pal[BAR_COLOURS][256];
static uint8_t *g_bar_pic, *g_barh_pic;   /* the bars for the RDP (IA16: brightness, opacity), coloured as they're drawn; NULL: no memory, the CPU draws them */
static const uint8_t g_bar_tint[BAR_COLOURS][3] = { {235, 40, 30}, {245, 215, 50}, {200, 70, 240}, {40, 190, 200}, {70, 70, 78} };   /* (BAR_BLUE: the oxygen, teal as on the Mac) */
static uint8_t *bar_pic(const uint8_t *bright, const uint8_t *alpha, int w, int h)
{
    const int stride = (w * 2 + 7) & ~7;
    uint8_t *t = hud_pic_alloc(stride, h);
    if (!t) return NULL;
    memset(t, 0, (size_t) stride * h);
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) { t[j * stride + i * 2] = bright[j * w + i]; t[j * stride + i * 2 + 1] = alpha[j * w + i]; }
    hud_pic_ready(t, stride, h);
    return t;
}
extern int n64_level_arena_set(int on);   /* memtrack_n64.c */
static int bar_read(void);
static int bar_load(void)
{
    if (g_bar_tried) return g_bar_bright != NULL;
    g_bar_tried = 1;
    /* 4 MB: kept out of the level area (the bar is small enough to land there,
     * and would be freed under us at the next level) */
    const int was = n64_level_arena_set(0);
    const int ok = bar_read();
    n64_level_arena_set(was);
    return ok;
}
/* RGBA pictures (32-bit) are kept with rows of an even number of pixels: 8 bytes at a time, for the RDP */
#define HUD_PIX(w) (((w) + 1) & ~1)
static int hud_read_rgba(FILE *f, uint8_t *out, int w, int h)
{
    const int stride = HUD_PIX(w) * 4;
    memset(out, 0, (size_t) stride * h);
    for (int j = 0; j < h; j++) if (fread(out + j * stride, 1, (size_t) w * 4, f) != (size_t) w * 4) return 0;
    hud_pic_ready(out, stride, h);
    return 1;
}
static int bar_read(void)
{
    FILE *f = fopen("rom:/Hud.n64", "rb");
    if (!f) return 0;
    uint8_t hdr[8];
    if (fread(hdr, 1, 8, f) != 8 || memcmp(hdr, "N6HD", 4)) { fclose(f); return 0; }
    const int w = (hdr[4] << 8) | hdr[5], h = (hdr[6] << 8) | hdr[7];
    uint8_t *d = w > 0 && h > 0 ? malloc((size_t) w * h * 2) : NULL;
    if (!d || fread(d, 1, (size_t) w * h * 2, f) != (size_t) w * h * 2) { free(d); fclose(f); return 0; }
    uint8_t dh[8];   /* after the bar: the motion sensor's disc, the pistol's rounds */
    while (fread(dh, 1, 8, f) == 8) {
        const int dw = (dh[4] << 8) | dh[5], dhh = (dh[6] << 8) | dh[7];
        if (n64_low_ram && memcmp(dh, "BARH", 4)) break;   /* 4 MB: the bars only (about 1 KB); the ammo stays as numbers */
        if (!memcmp(dh, "AMMO", 4)) {   /* the weapons' ammo strips */
            for (int k = 0; k < dw && k < AMMO_STRIPS; k++) {
                uint8_t sh[6];
                if (fread(sh, 1, 6, f) != 6) break;
                ammo_strip *st = &g_ammo[k];
                st->w = (sh[0] << 8) | sh[1]; st->h = (sh[2] << 8) | sh[3]; st->vertical = sh[4]; st->nseg = sh[5];
                if (!st->w || !st->h) continue;
                for (int i = 0; i < st->nseg; i++) {
                    uint8_t sg[4];
                    if (fread(sg, 1, 4, f) != 4) break;
                    if (i < 32) { st->seg[i][0] = (sg[0] << 8) | sg[1]; st->seg[i][1] = (sg[2] << 8) | sg[3]; }
                }
                if (st->nseg > 32) st->nseg = 32;
                const size_t n = (size_t) HUD_PIX(st->w) * st->h * 4;
                uint8_t *dd = memalign(16, n * 2);
                if (!dd || !hud_read_rgba(f, dd, st->w, st->h) || !hud_read_rgba(f, dd + n, st->w, st->h)) { free(dd); st->w = 0; break; }
                st->full = dd; st->used = dd + n;
            }
            continue;
        }
        if (!memcmp(dh, "BARH", 4)) {   /* the half-size bar */
            uint8_t *dd = dw > 0 && dhh > 0 && dw <= 512 && dhh <= 64 ? malloc((size_t) dw * dhh * 2) : NULL;
            if (!dd || fread(dd, 1, (size_t) dw * dhh * 2, f) != (size_t) dw * dhh * 2) { free(dd); break; }
            g_barh_bright = dd; g_barh_alpha = dd + dw * dhh; g_barh_w = dw; g_barh_h = dhh;
            continue;
        }
        if (memcmp(dh, "CMPS", 4) || dw <= 0 || dhh <= 0 || dw > 256 || dhh > 256) break;
        uint8_t *dd = malloc((size_t) dw * dhh * 4);
        if (!dd || fread(dd, 1, (size_t) dw * dhh * 4, f) != (size_t) dw * dhh * 4) { free(dd); break; }
        g_disc_rgba = dd; g_disc_w = dw; g_disc_h = dhh;
    }
    fclose(f);
    g_bar_bright = d; g_bar_alpha = d + w * h; g_bar_w = w; g_bar_h = h;
    g_bar_pic = bar_pic(g_bar_bright, g_bar_alpha, w, h);
    if (g_barh_bright) g_barh_pic = bar_pic(g_barh_bright, g_barh_alpha, g_barh_w, g_barh_h);
    for (int c = 0; c < BAR_COLOURS; c++)
        for (int i = 0; i < 256; i++) {
            const int r = g_bar_tint[c][0] * i / 255, g = g_bar_tint[c][1] * i / 255, b = g_bar_tint[c][2] * i / 255;
            g_bar_pal[c][i] = (uint16_t) (((r >> 3) << 11) | ((g >> 3) << 6) | ((b >> 3) << 1) | 1);
        }
    return 1;
}
static void bar_forget(void)
{
    for (int k = 0; k < AMMO_STRIPS; k++) free((void *) g_ammo[k].full);
    memset(g_ammo, 0, sizeof g_ammo);
    free((void *) g_disc_rgba); g_disc_rgba = NULL;
    free(g_barh_bright); g_barh_bright = g_barh_alpha = NULL;
    free((void *) g_bar_bright); g_bar_bright = g_bar_alpha = NULL;
    free(g_bar_pic); free(g_barh_pic); g_bar_pic = g_barh_pic = NULL;
    g_bar_tried = 0;
}
/* at x, y: columns < split (of the full-size bar) in colour `fill`, the rest
 * in `rest`; half: the half-size bar (3-4 players' quarters), split scaled */
static void bar_draw(surface_t *fb, int x, int y, int split, int fill, int rest, int half)
{
    uint16_t *px = (uint16_t *) fb->buffer;
    const int pitch = fb->stride / 2, W = fb->width, H = fb->height;
    const uint8_t *bright = half ? g_barh_bright : g_bar_bright, *alpha = half ? g_barh_alpha : g_bar_alpha;
    const int bw = half ? g_barh_w : g_bar_w, bh = half ? g_barh_h : g_bar_h;
    if (half) split = split * bw / g_bar_w;
    if (g_hud_rdp) {
        const uint8_t *pic = half ? g_barh_pic : g_bar_pic;
        if (pic) {
            const uint8_t *f = g_bar_tint[fill], *r = g_bar_tint[rest];
            const int stride = (bw * 2 + 7) & ~7, s = split < 0 ? 0 : split > bw ? bw : split;
            hud_blit(HM_TEX, RGBA32(f[0], f[1], f[2], 255), pic, FMT_IA16, bw, bh, stride, x, y, 0, s, 0, bh);
            hud_blit(HM_TEX, RGBA32(r[0], r[1], r[2], 255), pic, FMT_IA16, bw, bh, stride, x, y, s, bw, 0, bh);
            return;
        }
        hud_cpu_draws();
    }
    for (int j = 0; j < bh; j++) {
        const int yy = y + j;
        if (yy < 0 || yy >= H) continue;
        for (int i = 0; i < bw; i++) {
            const int xx = x + i, a = alpha[j * bw + i];
            if (xx < 0 || xx >= W || a < 8) continue;
            const uint16_t c = g_bar_pal[i < split ? fill : rest][bright[j * bw + i]];
            uint16_t *d = &px[yy * pitch + xx];
            if (a >= 248) { *d = c; continue; }
            /* the soft edge: blended */
            const int dr = (*d >> 11) & 31, dg = (*d >> 6) & 31, db = (*d >> 1) & 31;
            const int cr = (c >> 11) & 31, cg = (c >> 6) & 31, cb = (c >> 1) & 31;
            *d = (uint16_t) (((dr + (cr - dr) * a / 255) << 11) | ((dg + (cg - dg) * a / 255) << 6) | ((db + (cb - db) * a / 255) << 1) | 1);
        }
    }
}

/* part of an RGBA picture, w x h: columns x0..x1, rows y0..y1 of it, blended; the whole's top left at x, y */
static void rgba_draw_part(surface_t *fb, int x, int y, const uint8_t *src, int w, int h, int x0, int x1, int y0, int y1)
{
    if (g_hud_rdp) { hud_blit(HM_TEX, RGBA32(255, 255, 255, 255), src, FMT_RGBA32, w, h, HUD_PIX(w) * 4, x, y, x0, x1, y0, y1); return; }
    uint16_t *px = (uint16_t *) fb->buffer;
    const int pitch = fb->stride / 2, W = fb->width, H = fb->height;
    for (int j = y0; j < y1; j++) {
        const int yy = y + j;
        if (yy < 0 || yy >= H) continue;
        for (int i = x0; i < x1; i++) {
            const uint8_t *p = src + ((size_t) j * HUD_PIX(w) + i) * 4;
            const int xx = x + i, a = p[3];
            if (xx < 0 || xx >= W || a < 8) continue;
            uint16_t *d = &px[yy * pitch + xx];
            const int dr = (*d >> 11) & 31, dg = (*d >> 6) & 31, db = (*d >> 1) & 31;
            const int cr = p[0] >> 3, cg = p[1] >> 3, cb = p[2] >> 3;
            *d = (uint16_t) (((dr + (cr - dr) * a / 255) << 11) | ((dg + (cg - dg) * a / 255) << 6) | ((db + (cb - db) * a / 255) << 1) | 1);
        }
    }
}
/* one trigger's ammo: its strip (the spent part dim, what's left bright: a
 * segment a round, or a share of them when the strip has fewer segments than
 * the magazine has rounds; a gauge fills from the bottom), then the spare
 * magazines as a number. Right edge at `right`, bottom at `bottom`; returns
 * the left edge. */
static int draw_ammo_rows(surface_t *fb, const ammo_strip *st, int right, int bottom, int magazine, int loaded, int spare, int rows);
static int draw_ammo_strip(surface_t *fb, const ammo_strip *st, int right, int bottom, int magazine, int loaded, int spare)
{
    return draw_ammo_rows(fb, st, right, bottom, magazine, loaded, spare, 1);
}
/* ...as `rows` rows of the strip stacked, filled row by row from the bottom,
 * so the top row empties first and the bottom row last (the assault rifle:
 * three rows for its 52 rounds); 1 row: as above */
#define AMMO_ROW_GAP 1
static int ammo_rows_height(const ammo_strip *st, int rows) { return rows * st->h + (rows - 1) * AMMO_ROW_GAP; }
static int draw_ammo_rows(surface_t *fb, const ammo_strip *st, int right, int bottom, int magazine, int loaded, int spare, int rows)
{
    if (rows < 1) rows = 1;
    char n[8];
    snprintf(n, sizeof n, "%d", spare < 0 ? 0 : spare);
    /* the strip at the right edge, the spare magazines' number to its left */
    const int x = right - st->w;
    int left = x;
    if (spare >= 0) {
        left = x - 3 - hud_text_w(n, HUD_SIZE);
        hud_text(fb, left, bottom - HUD_SIZE, n, HUD_GREEN, HUD_SIZE);
    }
    const int y = bottom - ammo_rows_height(st, rows) - 1;
    if (loaded < 0) loaded = 0;
    if (magazine < 1) magazine = 1;
    if (loaded > magazine) loaded = magazine;
    if (st->vertical) {   /* a gauge: the empty shell, then the full part from the bottom up */
        const int rows = (st->h * loaded + magazine - 1) / magazine;
        rgba_draw_part(fb, x, y, st->used, st->w, st->h, 0, st->w, 0, st->h);
        rgba_draw_part(fb, x, y, st->full, st->w, st->h, 0, st->w, st->h - rows, st->h);
    } else {
        const int total = st->nseg * rows;
        if (rows == 1 && magazine > st->nseg && magazine % st->nseg == 0) {
            /* several rounds a mark (the assault rifle: 52 rounds, 13 marks, so
             * 4 rows of rounds folded into one): a mark is a column of rounds,
             * the one being used up lit from the bottom by how many are left */
            const int per = magazine / st->nseg;
            for (int i = 0; i < st->nseg; i++) {
                int k = loaded - i * per;
                if (k < 0) k = 0;
                if (k > per) k = per;
                const int c0 = st->seg[i][0], c1 = st->seg[i][0] + st->seg[i][1];
                if (k < per) rgba_draw_part(fb, x, y, st->used, st->w, st->h, c0, c1, 0, st->h);
                if (k > 0) rgba_draw_part(fb, x, y, st->full, st->w, st->h, c0, c1, st->h - (st->h * k + per - 1) / per, st->h);
            }
            return left;
        }
        const int lit = total == magazine ? loaded : (loaded * total + magazine - 1) / magazine;   /* (a share: rounded up, so the last round shows) */
        for (int r = 0; r < rows; r++)
            for (int i = 0; i < st->nseg; i++)
                rgba_draw_part(fb, x, y + r * (st->h + AMMO_ROW_GAP), (rows - 1 - r) * st->nseg + i < lit ? st->full : st->used, st->w, st->h,
                               st->seg[i][0], st->seg[i][0] + st->seg[i][1], 0, st->h);
    }
    return left;
}
extern int n64_status_weapon(int index, int *magazine1, int *magazine2);   /* GameWorld/weapons.cpp */
/* which strip each trigger of a weapon uses (weapons.h order), -1: none */
static void ammo_strips_for(int weapon, int *s1, int *s2)
{
    *s1 = *s2 = -1;
    switch (weapon) {
    case 1: *s1 = *s2 = AMMO_PISTOL; break;                       /* pistol (two: one each) */
    case 2: *s1 = AMMO_GAUGE; break;                              /* fusion pistol */
    case 3: *s1 = AMMO_RIFLE; *s2 = AMMO_GRENADES; break;         /* assault rifle */
    case 4: *s1 = AMMO_ROCKETS; break;                            /* rocket launcher */
    case 5: *s1 = AMMO_GAUGE; break;                              /* flamethrower */
    case 6: *s1 = *s2 = AMMO_GAUGE; break;                        /* alien weapon */
    case 7: *s1 = *s2 = AMMO_SHOTGUN; break;                      /* shotgun (two: one each) */
    case 9: *s1 = AMMO_SMG; break;                                /* SMG (Infinity) */
    }
}

/* index -1: the local player; left..right, bottom: the area it's drawn in */
static void draw_status_at(surface_t *fb, int index, int left, int right, int bottom)
{
    int e, o, l1, s1, l2, s2;
    if (index < 0 ? !n64_status_get(&e, &o, &l1, &s1, &l2, &s2) : !n64_status_get_player(index, &e, &o, &l1, &s1, &l2, &s2)) return;
    if (index >= 0) {
        const int n = n64_hud_players();
        draw_player_notes(fb, index, n, left, right, (n >= 3 ? index / 2 : index) * (fb->height / 2));
    }
    if (e < 0) e = 0;
    if (e > 450) e = 450;
    const int OMAX = 6 * 60 * 30;   /* oxygen: 6 minutes' worth when full */
    if (bar_load()) {
        const int step = index >= 0 && n64_hud_players() >= 3 && g_barh_bright ? 1 : 0;   /* quarters: the half-size bar */
        const int bh = step ? g_barh_h : g_bar_h;
        const int x = left + hud_margin_l(left), y = bottom - hud_margin_b(fb, bottom) - bh;
        /* as Marathon's own HUD: the shields on top, the oxygen under them, always shown */
        /* shields: up to three charges of 150, red, then yellow, then purple */
        int lvl = e / 150, rem = e % 150;
        if (lvl == 3) { lvl = 2; rem = 150; }
        bar_draw(fb, x, y - bh - 2, rem * g_bar_w / 150, BAR_RED + lvl, lvl > 0 ? BAR_RED + lvl - 1 : BAR_EMPTY, step);
        if (o < 0) o = 0;
        if (o > OMAX) o = OMAX;
        bar_draw(fb, x, y, o * g_bar_w / OMAX, BAR_BLUE, BAR_EMPTY, step);
    } else {   /* (no Hud.n64) plain bars */
    const int W = 70, H = 3, x = left + hud_margin_l(left), y = bottom - hud_margin_b(fb, bottom) - H;
    static const uint8_t col[3][3] = { {220, 30, 30}, {240, 210, 40}, {190, 60, 230} };
    hud_box(fb, x - 1, y - 1, W + 2, H + 2, graphics_make_color(0, 0, 0, 255));
    int lvl = e / 150, rem = e % 150;
    if (lvl == 3) { lvl = 2; rem = 150; }
    if (lvl > 0) hud_box(fb, x, y, W, H, graphics_make_color(col[lvl - 1][0], col[lvl - 1][1], col[lvl - 1][2], 255));
    int fw = rem * W / 150;
    if (fw > 0) hud_box(fb, x, y, fw, H, graphics_make_color(col[lvl][0], col[lvl][1], col[lvl][2], 255));
    {   /* oxygen, always shown */
        if (o < 0) o = 0;
        if (o > OMAX) o = OMAX;
        int oy = y - 6;
        hud_box(fb, x - 1, oy - 1, W + 2, H + 2, graphics_make_color(0, 0, 0, 255));
        int ow = o * W / OMAX;
        if (ow > 0) hud_box(fb, x, oy, ow, H, graphics_make_color(60, 140, 255, 255));
    }
    }
    /* ammo: rounds in the weapon / spare magazines, per trigger */
    char a[32] = "", b[16];
    int n64_m1 = 0, n64_m2 = 0;
    const int n64_w = n64_status_weapon(index, &n64_m1, &n64_m2);
    const int raw_l1 = l1, raw_l2 = l2;   /* (the pictures of the shells go by these: rounds out of a magazine) */
    if (n64_w == 7) {   /* the shotgun: in shells, two a shot. Loaded counts pellets (a magazine is one shot's
                         * burst, 10), spare counts magazines (one shot each): one shot left reads 2 */
        const int m1 = n64_m1 > 0 ? n64_m1 : 1, m2 = n64_m2 > 0 ? n64_m2 : 1;
        if (l1 > 0) l1 = (l1 + m1 - 1) / m1 * 2;
        if (l2 > 0) l2 = (l2 + m2 - 1) / m2 * 2;
        if (s1 > 0) s1 *= 2;
        if (s2 > 0) s2 *= 2;
    }
    if (l1 >= 0 && l2 >= 0 && (n64_w == 1 || n64_w == 7)) {   /* two guns sharing their ammo (dual pistols 1, shotguns 7): left+right/spare */
        const int sp = s2 >= 0 ? s2 : s1;
        if (sp >= 0) snprintf(a, sizeof a, "%d+%d/%d", l1, l2, sp); else snprintf(a, sizeof a, "%d+%d", l1, l2);
    } else {
    if (l1 >= 0) { if (s1 >= 0) snprintf(a, sizeof a, "%d/%d", l1, s1); else snprintf(a, sizeof a, "%d", l1); }
    if (l2 >= 0) {
        if (s2 >= 0) snprintf(b, sizeof b, "%d/%d", l2, s2); else snprintf(b, sizeof b, "%d", l2);
        if (a[0]) strncat(a, "  ", sizeof a - strlen(a) - 1);
        strncat(a, b, sizeof a - strlen(a) - 1);
    }
    }
    int mag1 = 0, mag2 = 0, st1 = -1, st2 = -1;
    const int weapon = n64_status_weapon(index, &mag1, &mag2);
    if (weapon == 6) {   /* the alien weapon: no count, a message instead (words alone: the user's wish) */
        if (index >= 0 && n64_hud_players() >= 3) return;   /* (3-4 players: nothing there, the user's choice) */
        static const char msg[] = "ERROR 0xFDED";
        hud_text(fb, right - hud_margin_r(fb, right) - hud_text_w(msg, HUD_SIZE), bottom - hud_margin_b(fb, bottom) - HUD_SIZE, msg, HUD_GREEN, HUD_SIZE);
        return;
    }
    const int quarter = right - left <= fb->width / 2;   /* a split-screen quarter: the plain numbers (no room for pictures) */
    if (bar_load() && !quarter) ammo_strips_for(weapon, &st1, &st2);
    const ammo_strip *a1 = st1 >= 0 && g_ammo[st1].w ? &g_ammo[st1] : NULL;
    const ammo_strip *a2 = st2 >= 0 && g_ammo[st2].w ? &g_ammo[st2] : NULL;
    if (a1 && !a2) l2 = -1;   /* one picture (the fusion pistol's and the flamethrower's gauge): a second figure isn't shown */
    if (weapon == 7 && a1) { if (l1 >= 0) l1 = raw_l1; if (l2 >= 0) l2 = raw_l2; }   /* the shotgun's shells: as pictures, out of its magazine (the shell counts are for the numbers) */
    if (l1 >= 0 && a1 && (l2 < 0 || a2)) {   /* pictures of the ammo: the first figure on the left */
        const int r = right - hud_margin_r(fb, right), b = bottom - hud_margin_b(fb, bottom);
        if (st1 == AMMO_PISTOL && l2 >= 0) {   /* two pistols: the second one's (l1, weapons.cpp) over the first's (l2) */
            draw_ammo_strip(fb, a2, r, b, mag2, l2, s2);
            draw_ammo_strip(fb, a1, r, b - a2->h - 4, mag1, l1, -1);   /* (the magazines once: they share them) */
        } else
        if (st1 == AMMO_RIFLE && l2 >= 0) {   /* the assault rifle: its bullets, one row (a mark per 4 rounds), over the grenades */
            draw_ammo_strip(fb, a2, r, b, mag2, l2, s2);
            draw_ammo_strip(fb, a1, r, b - a2->h - 4, mag1, l1, s1);
        } else if (l2 >= 0) {   /* (two guns: l1 is the left one, l2 the right: weapons.cpp orders them so) */
            const int x = draw_ammo_strip(fb, a2, r, b, mag2, l2, s2);
            draw_ammo_strip(fb, a1, x - 10, b, mag1, l1, st1 == AMMO_SHOTGUN ? -1 : s1);   /* (two shotguns share their shells: shown once) */
        } else draw_ammo_strip(fb, a1, r, b, mag1, l1, s1);
    } else
    if (a[0]) hud_text(fb, right - hud_margin_r(fb, right) - hud_text_w(a, HUD_SIZE), bottom - hud_margin_b(fb, bottom) - HUD_SIZE, a, HUD_GREEN, HUD_SIZE);
}

/* Loading screen while a level loads (marathon2.cpp, shapes.cpp): drawn
 * straight to the TV's framebuffer, since nothing else draws then. title:
 * the level's name (NULL keeps the last one); permille: progress, 0-1000. */
/* The main menu's Options (interface.cpp): sound (stereo or mono) and
 * rendering (smooth: filtered textures, or sharp: point sampled) and the
 * screen flashes when hit or picking up (on or off). Drawn straight to the framebuffer, read
 * straight from the pad; kept in FlashRAM (one byte: 1 mono, 2 sharp, 4 no
 * flashes, then a bit per controller from 8: D-pad movement; so settings
 * saved before there was a choice keep them). And the
 * saved game erased, once it's been asked. */
extern int n64_audio_mono;   /* al-n64 */
int n64_render_sharp;        /* Rasterizer_N64.cpp */
int n64_no_flashes;          /* RenderOther/fades.cpp */
int n64_colourblind;         /* Options: the motion sensor's dots, and the suits Versus gives out (menu_n64.cpp) */
int n64_map_see_through;     /* RenderOther/screen.cpp: the map's lines over the view (D-left/right's second press): a bit per player */
int n64_dpad_move;           /* the pause menu's ANALOG / D-PAD MOVEMENT: a bit per controller that moves with the D-pad (pad_scheme) */
int n64_look_inverted;       /* CONTROLS, INVERT LOOK: a bit per controller (pad_scheme) */
extern int n64_music_volume, n64_effects_volume;   /* al-n64: Options, in quarters: 4 full, 0 off */
int n64_cheats;              /* n64_cheats.h: the main menu's Cheats, a bit each */
int n64_cheats_unlocked;     /* (likewise: all of them, by the boot screens' and the main menu's code) */
/* Which cheats can be turned on (n64_cheats.h). Fast Punch: the first level finished fast;
 * Unlimited Ammo: a score in Survival; the others: */
#ifdef N64_GAME_M2
/* by reading Marathon 2's secret terminals (level, its text), the last three giving two. (All Roads
 * Lead To Sol's is the one in the hidden room, not the one that ends the game) */
static const struct { uint8_t level, text; uint16_t cheats; } k_secret_terminals[6] = {
    { 9, 1, N64_CHEAT_MIRROR },                            /* Eat It, Vid Boi! */
    { 15, 1, N64_CHEAT_GRAVITY },                          /* For Carnage, Apply Within */
    { 20, 1, N64_CHEAT_TURBO },                            /* My Own Private Thermopylae */
    { 22, 1, N64_CHEAT_SENSOR | N64_CHEAT_DUAL },          /* Where the Twist Flops (under the lava) */
    { 24, 0, N64_CHEAT_ONE_PUNCH | N64_CHEAT_WEAPONS },    /* Requiem For a Cyborg */
    { 27, 1, N64_CHEAT_INVISIBLE | N64_CHEAT_GOD },        /* All Roads Lead To Sol */
};
#else
/* how many levels' worth each takes, in the menu's order; 0: not by levels */
static const uint8_t k_cheat_turn[N64_CHEAT_COUNT] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 0, 0 };
#endif
static int g_terminals_read;     /* a bit per secret terminal (kept in every game, set in Marathon 2) */
static uint32_t g_levels_done;   /* a bit per level finished */
static int g_survival_scored, g_first_fast, g_unlocks_unsaved;
static int g_survival_best;      /* Survival's best score */
static int g_unlock_notes;       /* cheats just earned, not said on the screen yet (draw_unlock_note) */
static void settings_save(void);
int n64_levels_finished(void) { return __builtin_popcount(g_levels_done); }
int n64_cheats_open(void)
{
    if (n64_cheats_unlocked) return (1 << N64_CHEAT_COUNT) - 1;
    int open = (g_survival_scored ? N64_CHEAT_AMMO : 0) | (g_first_fast ? N64_CHEAT_FAST_PUNCH : 0);
#ifdef N64_GAME_M2
    for (int i = 0; i < 6; i++) if (g_terminals_read >> i & 1) open |= k_secret_terminals[i].cheats;
#else
    const int turns = n64_levels_finished() / N64_CHEAT_LEVELS;
    for (int i = 0; i < N64_CHEAT_COUNT; i++) if (k_cheat_turn[i] && k_cheat_turn[i] <= turns) open |= 1 << i;
#endif
    return open;
}
/* a terminal's being opened (n64_terminal_opened, interface.cpp): is it a secret one. Said on the
 * screen once it's closed (draw_unlock_note) */
void n64_terminal_read(int level, int text)
{
#ifdef N64_GAME_M2
    for (int i = 0; i < 6; i++) {
        if (k_secret_terminals[i].level != level || k_secret_terminals[i].text != text || g_terminals_read >> i & 1) continue;
        const int before = n64_cheats_open();
        g_terminals_read |= 1 << i;
        g_unlock_notes |= n64_cheats_open() & ~before;
        settings_save();
    }
#endif
}
/* New Game + (src/new_game_plus_n64.cpp): once the last level's been finished, or with the
 * code (n64_boot_code_press). From the levels finished, so a game finished before there was one counts.
 * Never in a release for now (Makefile.n64's NEW_GAME_PLUS); a saved one still goes on there */
int n64_new_game_plus_open(void)
{
#if defined(N64_GAME_M2) && defined(N64_NEW_GAME_PLUS)
    return n64_cheats_unlocked || (g_levels_done >> 27 & 1);
#else
    return 0;
#endif
}
void n64_level_finished(int level, int seconds)
{
    const int fast = level == 0 && seconds <= N64_CHEAT_SECONDS && !g_first_fast;   /* (can be earned when it's finished again) */
    if (level < 0 || level > 31 || (g_levels_done >> level & 1 && !fast)) return;
    const int before = n64_cheats_open();
    g_levels_done |= 1u << level;
    g_first_fast |= fast;
    g_unlock_notes |= n64_cheats_open() & ~before;
    settings_save();
}
void n64_survival_scored(void)
{
    if (g_survival_scored) return;
    const int before = n64_cheats_open();
    g_survival_scored = g_unlocks_unsaved = 1;
    g_unlock_notes |= n64_cheats_open() & ~before;
}
/* the results screen: is it the best one yet (kept, if so); *best: the best there is, this one
 * included; the result's 2: the reward's been earned */
int n64_survival_result(int score, int *best)
{
    if (score > 0x7FFFFF) score = 0x7FFFFF;
    const int is_best = score > g_survival_best;
    if (is_best) { g_survival_best = score; settings_save(); }
    *best = g_survival_best;
    return is_best | (g_survival_scored ? 2 : 0);
}
void n64_unlocks_save(void) { if (g_unlocks_unsaved || n64_names_changed) settings_save(); }   /* (names: changed in the Versus lobby) */
/* for four seconds from when it's first drawn (a level's loading would hide it), one after another */
int n64_unlock_note(void)
{
    static uint32_t until;   /* 0: the next one hasn't been shown yet */
    extern void n64_options_sound(int what);
    if (!g_unlock_notes) return -1;
    const uint32_t now = (uint32_t) get_ticks_ms();
    if (!until) { until = (now + 4000) | 1; n64_options_sound(1); }
    else if ((int32_t) (until - now) <= 0) { g_unlock_notes &= g_unlock_notes - 1; until = 0; return -1; }
    return __builtin_ctz(g_unlock_notes);
}
/* Mirror Mode: the view and the map are drawn as always, then turned left to right
 * (n64_mirror_view, Rasterizer_N64.cpp). Here, what has to go with it: turning,
 * sidestepping and the motion sensor; SoundManager.cpp swaps the sounds. Always
 * in New Game +, whatever the cheat's set to; elsewhere the cheat, the one that counts in Versus
 * and Survival too (the user's choice: it's the same for everyone, and no help) */
extern int n64_new_game_plus_here(void);   /* src/new_game_plus_n64.cpp */
__attribute__((noinline)) int n64_mirror_on(void)
{
    return sdl_n64_in_game && ((n64_cheats & N64_CHEAT_MIRROR) || n64_new_game_plus_here());
}
extern int sdl_n64_settings_load(uint8_t *out, int n);         /* src/save_n64.c: kept in FlashRAM */
extern int sdl_n64_settings_store(const uint8_t *in, int n);
void sdl_n64_load_settings(void)
{
    uint8_t s[11 + N64_NAMES_BYTES];   /* (from 11: the players' names; 9: inverted look, a bit per controller, 10: how far the music and the effects are turned down, so that 0 is full; 1-4: the levels finished, 5: Survival's reward earned, and 2 the first level's, 6-8: its best score; 0 in what older builds saved) */
    if (sdl_n64_settings_load(s, sizeof s)) {
        n64_names_unpack(s + 11);
        n64_look_inverted = s[9] & 15; n64_music_volume = 4 - (s[10] & 7); n64_effects_volume = 4 - (s[10] >> 3 & 7);
        if (n64_music_volume < 0) n64_music_volume = 4;
        if (n64_effects_volume < 0) n64_effects_volume = 4;
        const int best = s[6] << 16 | s[7] << 8 | s[8];
        if (best > g_survival_best) g_survival_best = best;
        g_levels_done |= (uint32_t) s[1] << 24 | s[2] << 16 | s[3] << 8 | s[4]; g_survival_scored |= s[5] & 1; g_first_fast |= s[5] >> 1 & 1; g_terminals_read |= s[5] >> 2;   /* (and what the reboot kept) */
        n64_audio_mono = s[0] & 1; n64_render_sharp = (s[0] >> 1) & 1; n64_no_flashes = (s[0] >> 2) & 1; n64_dpad_move = (s[0] >> 3) & 15; n64_colourblind = s[0] >> 7;
    }
}
static void settings_save(void)
{
    uint8_t s[11 + N64_NAMES_BYTES] = { (uint8_t)((n64_audio_mono ? 1 : 0) | (n64_render_sharp ? 2 : 0) | (n64_no_flashes ? 4 : 0) | (n64_dpad_move & 15) << 3 | (n64_colourblind ? 128 : 0)),
        g_levels_done >> 24, g_levels_done >> 16 & 255, g_levels_done >> 8 & 255, g_levels_done & 255, g_survival_scored | g_first_fast << 1 | g_terminals_read << 2,
        g_survival_best >> 16 & 255, g_survival_best >> 8 & 255, g_survival_best & 255,
        n64_look_inverted & 15, (4 - n64_music_volume) | (4 - n64_effects_volume) << 3 };
    n64_names_pack(s + 11);
    n64_names_changed = g_unlocks_unsaved = !sdl_n64_settings_store(s, sizeof s);   /* (no memory for it just now: tried again when the game ends) */
}
void sdl_n64_dpad_toggle(int port)   /* the pause menu (Versus' lobby only switches it: menu_n64.cpp) */
{
    n64_dpad_move ^= 1 << port;
    settings_save();
}
void n64_settings_keep(void) { settings_save(); }
void sdl_n64_invert_toggle(int port)
{
    n64_look_inverted ^= 1 << port;
    settings_save();
}
void sdl_n64_poll_pads(void);
extern int n64_options_draw(int row, int mono, int music, int effects, int sharp, int flashes, int colourblind, int erase);   /* src/menu_n64.cpp */
extern int n64_controls_draw(int port, int row, int dpad, int invert);   /* rows: 0 the name, 1 movement, 2 invert look */
extern const char *const n64_erase_words[];   /* ...by erase: */
enum { ERASE_NOTHING, ERASE_READY, ERASE_NO, ERASE_YES, ERASE_DONE, ERASE_FAILED };   /* no saved game, there is one, asked (No or Yes picked), erased, couldn't be */
extern int sdl_n64_save_exists(void), sdl_n64_save_erase(void);   /* src/save_n64.c */
extern void n64_options_done(void);
extern void n64_options_sound(int what);
/* the menus' way of moving: 1 up, 2 down, 3 left, 4 right; the stick too, one step per push (it has to come back to the middle first) */
static int menu_push(int port, joypad_buttons_t pr)
{
    static uint8_t held[4];
    const joypad_inputs_t in = joypad_get_inputs(port);
    int push = 0;
    if (!held[port]) {
        if (in.stick_y > 40) push = 1; else if (in.stick_y < -40) push = 2;
        else if (in.stick_x > 40) push = 4; else if (in.stick_x < -40) push = 3;
        held[port] = push;
    } else if (in.stick_x < 25 && in.stick_x > -25 && in.stick_y < 25 && in.stick_y > -25) held[port] = 0;
    return pr.d_up || pr.c_up ? 1 : pr.d_down || pr.c_down ? 2 : pr.d_left || pr.c_left ? 3 : pr.d_right || pr.c_right ? 4 : push;
}
/* Options' words when the menu's pictures can't be had: `on` picked */
static void plain_screen(const char *title, const char *const *lines, int n, int on)
{
    surface_t *fb = lores_get();
    const int W = fb->width, y = fb->height / 2 - 60;
    graphics_fill_screen(fb, graphics_make_color(0, 0, 0, 255));
    for (int i = -1; i <= n; i++) {
        const char *const s = i < 0 ? title : i == n ? "Up/Down: Choose  A: Change  B: Back" : lines[i];
        graphics_set_color(i < 0 ? graphics_make_color(90, 230, 90, 255) : i == n ? graphics_make_color(170, 170, 170, 255) : i == on ? graphics_make_color(232, 176, 24, 255) : graphics_make_color(255, 255, 255, 255), 0);
        graphics_draw_text(fb, (W - 8 * (int) strlen(s)) / 2, y + i * 13 + (i < 0 ? -8 : i == n ? 8 : 0), s);
    }
    display_show(fb);
}
/* Options' CONTROLS: the page of whoever pressed A there, moved in with their controller (the first one can close it too) */
static __attribute__((noinline)) void controls_screen(int port)
{
    int row = 0, fancy = 1;
    for (;;) {
        sdl_n64_poll_pads();
        const joypad_buttons_t pr = joypad_get_buttons_pressed(port), first = joypad_get_buttons_pressed(JOYPAD_PORT_1);
        if (pr.b || pr.start || first.b || first.start) { n64_options_sound(3); break; }
        const int push = menu_push(port, pr);
        if ((push == 1 && row) || (push == 2 && row < 2)) { row += push == 1 ? -1 : 1; n64_options_sound(0); }
        else if (pr.a && !row) {
            n64_options_sound(1);
            if (fancy) n64_names_screen(port);
            sdl_n64_poll_pads();   /* (what closed it doesn't close this too) */
            continue;
        }
        else if (pr.a) {
            int *const bits = row == 2 ? &n64_look_inverted : &n64_dpad_move;
            *bits ^= 1 << port;   /* (kept as Options closes) */
            n64_options_sound(*bits >> port & 1 ? 1 : 2);
        }
        const int dpad = n64_dpad_move >> port & 1, invert = n64_look_inverted >> port & 1;
        if (fancy) fancy = n64_controls_draw(port, row, dpad, invert);
        if (!fancy && !g_fb) {
            char title[24]; snprintf(title, sizeof title, "PLAYER %d CONTROLS", port + 1);
            char name[24]; const char *const worn = n64_worn_name(port); snprintf(name, sizeof name, "Name: %s", worn ? worn : "None");
            const char *const lines[3] = { name, dpad ? "Movement: D-pad" : "Movement: Analog", invert ? "Invert look: On" : "Invert look: Off" };
            plain_screen(title, lines, 3, row);
        }
        alive();
        audio_pump();
        if (fancy != 1) wait_ms(16);
    }
}
void sdl_n64_preferences(void)
{
    const int was_mono = n64_audio_mono, was_sharp = n64_render_sharp, was_none = n64_no_flashes, was_colours = n64_colourblind,
        was_music = n64_music_volume, was_effects = n64_effects_volume, was_dpad = n64_dpad_move, was_invert = n64_look_inverted;
    enum { O_SOUND, O_MUSIC, O_EFFECTS, O_RENDERING, O_FLASHES, O_COLOURS, O_CONTROLS, O_ERASE };   /* (menu_n64.cpp draws them by number) */
    int row = 0;
    int fancy = 1, erase = sdl_n64_save_exists() ? ERASE_READY : ERASE_NOTHING;
    if (!g_pads_up) { joypad_init(); g_pads_up = 1; }
    for (;;) {
        sdl_n64_poll_pads();
        joypad_buttons_t pr = joypad_get_buttons_pressed(JOYPAD_PORT_1);
        const int asked = erase == ERASE_NO || erase == ERASE_YES;
        if (asked && (pr.b || pr.start)) { erase = ERASE_READY; n64_options_sound(2); pr.a = 0; }   /* (not erased, still in Options) */
        else if (pr.b || pr.start) { n64_options_sound(3); break; }
        const int push = menu_push(0, pr);
        if (push == 1 && row > 0) { row--; n64_options_sound(0); if (asked) { erase = ERASE_READY; pr.a = 0; } }
        if (push == 2 && row < O_ERASE) { row++; n64_options_sound(0); pr.a = 0; }
        if (row == O_CONTROLS) {   /* anybody's A: their own page */
            for (int p = 0; p < 4; p++) if (p ? joypad_is_connected(p) && joypad_get_buttons_pressed(p).a : pr.a) {
                n64_options_sound(1);
                controls_screen(p);
                sdl_n64_poll_pads();   /* (what closed it doesn't close Options too) */
                break;
            }
        }
        if (row == O_ERASE) {   /* A asks, with No picked: Yes takes a push to the side, then A */
            const int side = push >= 3;
            if (side && asked) { if (erase != ERASE_READY) { erase = erase == ERASE_NO ? ERASE_YES : ERASE_NO; n64_options_sound(0); } }   /* (first: an A with the push doesn't count) */
            else if (pr.a && (erase == ERASE_READY || erase == ERASE_FAILED)) { erase = ERASE_NO; n64_options_sound(1); }
            else if (pr.a && erase == ERASE_NO) { erase = ERASE_READY; n64_options_sound(2); }
            else if (pr.a && erase == ERASE_YES) { erase = sdl_n64_save_erase() ? ERASE_DONE : ERASE_FAILED; n64_options_sound(erase == ERASE_DONE ? 1 : 2); }
        } else if (pr.a && row != O_CONTROLS) {   /* (left and right don't: the user's choice) */
            int on;
            if (row == O_SOUND) on = n64_audio_mono = !n64_audio_mono;
            else if (row == O_MUSIC || row == O_EFFECTS) { int *const v = row == O_MUSIC ? &n64_music_volume : &n64_effects_volume; on = *v = *v ? *v - 1 : 4; }   /* (down a quarter, then off, then full again) */
            else if (row == O_RENDERING) on = n64_render_sharp = !n64_render_sharp;
            else if (row == O_COLOURS) on = n64_colourblind = !n64_colourblind;
            else on = !(n64_no_flashes = !n64_no_flashes);
            n64_options_sound(on ? 1 : 2);   /* (a switch's click: on, or off) */
        }
        if (fancy) fancy = n64_options_draw(row, n64_audio_mono, n64_music_volume, n64_effects_volume, n64_render_sharp, !n64_no_flashes, n64_colourblind, erase);   /* the menu's background and font (src/menu_n64.cpp): a frame each time round (it turns) */
        if (!fancy && !g_fb) {
            char l[8][40];
            const char *lines[8]; for (int i = 0; i < 8; i++) lines[i] = l[i];
            snprintf(l[O_SOUND], 40, "Sound: %s", n64_audio_mono ? "Mono" : "Stereo");
            snprintf(l[O_MUSIC], 40, "Music volume: %d%%", n64_music_volume * 25);
            snprintf(l[O_EFFECTS], 40, "Effects volume: %d%%", n64_effects_volume * 25);
            snprintf(l[O_RENDERING], 40, "Rendering: %s", n64_render_sharp ? "Sharp" : "Smooth");
            snprintf(l[O_FLASHES], 40, "Screen flashes: %s", n64_no_flashes ? "Off" : "On");
            snprintf(l[O_COLOURS], 40, "Colourblind mode: %s", n64_colourblind ? "On" : "Off");
            snprintf(l[O_CONTROLS], 40, "Controls: press A on yours");
            snprintf(l[O_ERASE], 40, "Clear save data: %s", n64_erase_words[erase]);
            plain_screen("OPTIONS", lines, 8, row);
        }
        alive();
        audio_pump();
        if (fancy != 1) wait_ms(16);   /* (1: a frame was drawn, and it waits for the screen itself: 60 a second, even) */
    }
    n64_options_done();
    if (n64_names_changed || n64_colourblind != was_colours || n64_audio_mono != was_mono || n64_music_volume != was_music || n64_effects_volume != was_effects || n64_dpad_move != was_dpad || n64_look_inverted != was_invert || n64_render_sharp != was_sharp || n64_no_flashes != was_none) settings_save();   /* remember them */
    /* don't let the presses that closed it reach the menu */
    joypad_poll();
    SDL_FlushEvents(0, 0xFFFFFFFF);
}
/* The main menu's Cheats: as Options, a row each (n64_cheats.h), but only kept
 * until the console is switched off (the user's choice) */
extern int n64_cheats_draw(int row, int cheats, int open);   /* src/menu_n64.cpp */
extern const char *const n64_cheat_names[N64_CHEAT_COUNT];
void sdl_n64_cheats_menu(void)
{
    const int open = n64_cheats_open();
    int row = 0, fancy = 1, stick_held = 1;   /* (the stick has to come back to the middle between steps) */
    if (!g_pads_up) { joypad_init(); g_pads_up = 1; }
    for (;;) {
        sdl_n64_poll_pads();
        const joypad_buttons_t pr = joypad_get_buttons_pressed(JOYPAD_PORT_1);
        if (pr.b || pr.start) { n64_options_sound(3); break; }
        const joypad_inputs_t in = joypad_get_inputs(JOYPAD_PORT_1);
        const int up = in.stick_y > 40, down = in.stick_y < -40;
        const int push = !stick_held;
        if (up || down) stick_held = 1;
        else if (in.stick_y < 25 && in.stick_y > -25) stick_held = 0;
        if ((pr.d_up || pr.c_up || (push && up)) && row > 0) { row--; n64_options_sound(0); }
        if ((pr.d_down || pr.c_down || (push && down)) && row < N64_CHEAT_COUNT - 1) { row++; n64_options_sound(0); }
        if (pr.a && !(open >> row & 1)) n64_options_sound(4);   /* (locked) */
        else if (pr.a) {
            n64_cheats ^= 1 << row;
            n64_options_sound(n64_cheats >> row & 1 ? 1 : 2);
        }
        if (fancy) fancy = n64_cheats_draw(row, n64_cheats, open);
        if (!fancy && !g_fb) {   /* (the menu's pictures can't be had: plain) */
            surface_t *fb = lores_get();
            graphics_fill_screen(fb, graphics_make_color(0, 0, 0, 255));
            for (int i = 0; i < N64_CHEAT_COUNT; i++) {
                char line[40];
                snprintf(line, sizeof line, "%c %-22s%s", i == row ? '>' : ' ', open >> i & 1 ? n64_cheat_names[i] : "???", !(open >> i & 1) ? "" : n64_cheats >> i & 1 ? "ON" : "OFF");
                graphics_set_color(i == row ? graphics_make_color(232, 176, 24, 255) : graphics_make_color(255, 255, 255, 255), 0);
                graphics_draw_text(fb, 48, 48 + i * 16, line);
            }
            if (!open) graphics_draw_text(fb, 48, 24, "NO CHEATS UNLOCKED YET");
            display_show(fb);
        }
        alive();
        audio_pump();
        if (fancy != 1) wait_ms(16);   /* (1: a frame was drawn, and it waits for the screen itself: 60 a second, even) */
    }
    n64_options_done();
    joypad_poll();   /* (as Options: the presses that closed it stay here) */
    SDL_FlushEvents(0, 0xFFFFFFFF);
}

/* The main menu's NEW GAME (interface.cpp), a screen after another (B: back one): which one, once New
 * Game + has been earned; alone or with others; who, each pressing Start on their controller; how hard
 * (the user's wishes). 0 the game as it is, 1 New Game +, -1 neither; the difficulty in
 * sdl_n64_difficulty, the game's own numbers; the others in sdl_n64_coop_ports. A choice fades to
 * black, as the lobby's */
extern int n64_new_game_draw(int row, int joined, int black);   /* src/menu_n64.cpp (row: 8 more for each screen) */
extern const char *const n64_difficulty_names[];
enum { DIFFICULTIES = 5, DIFFICULTY_NORMAL = 2 };
int sdl_n64_difficulty = DIFFICULTY_NORMAL;
int sdl_n64_coop_ports;   /* a bit per controller, 2-4 (begin_game joins them) */
int sdl_n64_new_game_menu(void)
{
    enum { WHICH, ALONE, WHO, HARD };
    static const int rows[] = { 2, 2, 1, DIFFICULTIES };
    const int both = n64_new_game_plus_open();
    int step = both ? WHICH : ALONE, row = 0, plus = 0, others = 0, joined = 1, fancy = 1, stick_held = 1, which = -2;
    if (!g_pads_up) { joypad_init(); g_pads_up = 1; }
    while (which == -2) {
        sdl_n64_poll_pads();
        const joypad_buttons_t pr = joypad_get_buttons_pressed(JOYPAD_PORT_1);
        const joypad_inputs_t in = joypad_get_inputs(JOYPAD_PORT_1);
        const int up = in.stick_y > 40, down = in.stick_y < -40;
        const int push = !stick_held;
        if (up || down) stick_held = 1;
        else if (in.stick_y < 25 && in.stick_y > -25) stick_held = 0;
        for (int p = 1; p < 4; p++) {   /* the others: in with Start or A, out with Start or B (or unplugged), as Versus */
            const joypad_buttons_t o = joypad_get_buttons_pressed((joypad_port_t)p);
            const int was = joined >> p & 1, here = joypad_is_connected((joypad_port_t)p);
            if (was ? !here || (step == WHO && (o.start || o.b)) : here && step == WHO && (o.start || o.a)) {
                joined ^= 1 << p;
                n64_options_sound(was ? 2 : 1);
            }
        }
        if (step == HARD && others && joined == 1) { step = WHO; row = 0; }   /* (the last of them was unplugged) */
        else if (pr.b) {
            n64_options_sound(3);
            if (step == HARD) { step = others ? WHO : ALONE; row = 0; }
            else if (step == WHO) { step = ALONE; row = 1; joined = 1; }
            else if (step == ALONE && both) { step = WHICH; row = !plus; }
            else which = -1;
        }
        else if (pr.a || pr.start) {
            n64_options_sound(step == WHO && joined == 1 ? 4 : 3);   /* (nobody else yet) */
            if (step == HARD) { sdl_n64_difficulty = row; which = plus; }
            else if (step == WHICH) { plus = !row; step = ALONE; row = 0; }   /* (NEW GAME+ is the first row) */
            else if (step == ALONE && row) { others = 1; step = WHO; row = 0; }
            else if (step == ALONE || joined > 1) { others = step == WHO; step = HARD; row = DIFFICULTY_NORMAL; }
        }
        else if ((pr.d_up || pr.c_up || (push && up)) && row > 0) { row--; n64_options_sound(0); }
        else if ((pr.d_down || pr.c_down || (push && down)) && row < rows[step] - 1) { row++; n64_options_sound(0); }
        if (fancy) fancy = n64_new_game_draw(row + step * 8, joined, 0);
        if (!fancy && !g_fb) {   /* (the menu's pictures can't be had: plain) */
            static const char *const names[2][2] = { { "NEW GAME+", "DEFAULT" }, { "SINGLE PLAYER", "MULTIPLAYER" } };
            surface_t *fb = lores_get();
            graphics_fill_screen(fb, graphics_make_color(0, 0, 0, 255));
            for (int i = 0; i < (step == WHO ? 4 : rows[step]); i++) {
                char line[32];
                const int lit = step == WHO ? joined >> i & 1 : i == row;
                if (step == WHO) snprintf(line, sizeof line, "PLAYER %d  %s", i + 1, lit ? "READY" : "PRESS START");
                else snprintf(line, sizeof line, "%s", step == HARD ? n64_difficulty_names[i] : names[step][i]);
                graphics_set_color(lit ? graphics_make_color(232, 176, 24, 255) : graphics_make_color(255, 255, 255, 255), 0);
                graphics_draw_text(fb, 48, 64 + i * 16, line);
            }
            display_show(fb);
        }
        alive();
        audio_pump();
        if (fancy != 1) wait_ms(16);   /* (1: a frame was drawn, and it waits for the screen itself: 60 a second, even) */
    }
    sdl_n64_coop_ports = which >= 0 && others ? joined & ~1 : 0;
    if (which >= 0 && fancy) for (int k = 1; k <= 8; k++) { n64_new_game_draw(row + step * 8, joined, k * 255 / 8); alive(); audio_pump(); }
    n64_options_done();
    joypad_poll();   /* (as Options: the presses that closed it stay here) */
    SDL_FlushEvents(0, 0xFFFFFFFF);
    return which;
}

/* A full-screen 8-bit picture (chapter screens): w x h pixels from pix (rows
 * stride bytes apart) through pal (RGBA5551), centred, at brightness level
 * (0 black .. 256 full); the rest of the screen black. */
void sdl_n64_show_ci8(const uint8_t *pix, int stride, int w, int h, const uint16_t *pal, int level)
{
    if (g_fb) return;
    surface_t *fb = lores_get();
    const int W = fb->width, H = fb->height;
    uint16_t lut[256];
    if (level < 0) level = 0;
    if (level > 256) level = 256;
    for (int k = 0; k < 256; k++) {
        const uint16_t c = pal[k];
        const int r = ((c >> 11) & 31) * level >> 8, g = ((c >> 6) & 31) * level >> 8, b = ((c >> 1) & 31) * level >> 8;
        lut[k] = (uint16_t)((r << 11) | (g << 6) | (b << 1) | 1);
    }
    if (w > W) w = W;
    if (h > H) h = H;
    const int dx = (W - w) / 2, dy = (H - h) / 2;
    for (int y = 0; y < H; y++) {
        uint16_t *d = (uint16_t *)((uint8_t *)fb->buffer + y * fb->stride);
        if (y < dy || y >= dy + h) { memset(d, 0, W * 2); continue; }
        const uint8_t *src = pix + (size_t)(y - dy) * stride;
        int x = 0;
        for (; x < dx; x++) d[x] = 0;
        for (int i = 0; i < w; i++) d[dx + i] = lut[src[i]];
        for (x = dx + w; x < W; x++) d[x] = 0;
    }
    display_show(fb);
    alive();
    audio_pump();
}

/* The same at 640x480, for the ending's text (8 MB): on returns whether the
 * screen's that size now. Drawn by the RDP (the CPU is too slow for that many
 * pixels while it scrolls): pix 8-byte aligned, stride a multiple of 8, both
 * it and pal written back from the cache by the caller. Done with both on return. */
int sdl_n64_big_screen(void)
{
    if (g_fb) return 0;
    menu_hires(1);
    return g_menu_hires;
}
void sdl_n64_show_big_ci8(const uint8_t *pix, int stride, int w, int h, const uint16_t *pal, int level)
{
    if (g_fb) return;
    spin_forget();
    surface_t *fb = display_get();
    const int black = level <= 0 ? 255 : level >= 256 ? 0 : 255 - level * 255 / 256;
    rdpq_attach(fb, NULL);
    rdpq_clear(RGBA32(0, 0, 0, 255));
    if (black < 255) {
        rdpq_set_mode_standard();
        rdpq_mode_combiner(RDPQ_COMBINER_TEX);
        rdpq_mode_tlut(TLUT_RGBA16);
        rdpq_tex_upload_tlut((uint16_t *) pal, 0, 256);
        surface_t s = surface_make((void *) pix, FMT_CI8, w, h, stride);
        rdpq_tex_blit(&s, (fb->width - w) / 2, (fb->height - h) / 2, NULL);
        if (black > 0) {
            rdpq_set_mode_standard();
            rdpq_mode_combiner(RDPQ_COMBINER_FLAT);
            rdpq_mode_blender(RDPQ_BLENDER_MULTIPLY);
            rdpq_mode_dithering(DITHER_SQUARE_SQUARE);
            rdpq_set_prim_color(RGBA32(0, 0, 0, black));
            rdpq_fill_rectangle(0, 0, fb->width, fb->height);
        }
    }
    rdpq_detach_wait();
    display_show(fb);
    alive();
    audio_pump();
}

/* The scrolling credits (src/menu_n64.cpp): the RDP copies a 320x240 RGBA16
 * background to the screen and blends text over it, each piece an 8-bit
 * coverage mask (rows a multiple of 8 bytes, 8-byte aligned, written back from
 * the cache by the caller) in one colour: no CPU blending. */
typedef struct { const uint8_t *mask; int x, y, w, h, stride; uint32_t rgb; int fine, behind; } sdl_n64_text_layer;   /* fine: the mask, and x and y, are for 640x480; behind: under the picture (sdl_n64_present_spin) */
/* one layer onto a screen `size` times 320x240 (the mask as it is if it's made for that size, else scaled, smoothed) */
static void blit_layer(const sdl_n64_text_layer *t, int size, int y0, int y1)   /* (only what's on lines y0 to y1: the scissor's there too) */
{
    const float k = t->fine ? size * 0.5f : (float) size;
    rdpq_mode_filter(k == 1.f ? FILTER_POINT : FILTER_BILINEAR);
    surface_t m = surface_make((void *)t->mask, FMT_I8, t->w, t->h, t->stride);
    if (t->y * k >= y1 || (t->y + t->h) * k <= y0) return;
    if (k == 1.f) {
        const int a = y0 > t->y ? y0 - t->y : 0, b = y1 < t->y + t->h ? y1 - t->y : t->h;
        rdpq_tex_blit(&m, t->x, t->y + a, &(rdpq_blitparms_t){ .t0 = a, .height = b - a });
    }
    else rdpq_tex_blit(&m, t->x * k, t->y * k, &(rdpq_blitparms_t){ .scale_x = k, .scale_y = k, .filtering = true });
}
static void beam_wait(void);   /* (below, by the pause menu) */
void sdl_n64_present_layers(const uint16_t *bg, int bg_pitch, const sdl_n64_text_layer *l, int n, int black)
{
    if (g_fb) return;
    spin_forget();
    surface_t *fb = display_get();   /* (at the size it is: no switching between two menu screens) */
    const int size = fb->width / 320;
    data_cache_hit_writeback(bg, (unsigned long)bg_pitch * 240);
    if (n64_low_ram) beam_wait();
    rdpq_attach(fb, NULL);
    surface_t bgs = surface_make((void *)bg, FMT_RGBA16, 320, 240, bg_pitch);
    if (n64_low_ram && size == 1 && n == 0 && black > 0) {
        /* 4 MB draws on the picture being shown: copied at full brightness first, with
         * the black over it after, the title flickered on the console as it faded. Darkened
         * as it's copied (the same colours, dithered the same way), each pixel's written once */
        const int k = black > 255 ? 0 : 255 - black;
        rdpq_set_mode_standard();
        rdpq_mode_combiner(RDPQ_COMBINER_TEX_FLAT);
        rdpq_mode_dithering(DITHER_SQUARE_SQUARE);
        rdpq_set_prim_color(RGBA32(k, k, k, 255));
        rdpq_tex_blit(&bgs, 0, 0, NULL);
        black = 0;
    } else if (size == 1) { rdpq_set_mode_copy(false); rdpq_tex_blit(&bgs, 0, 0, NULL); }
    else { rdpq_set_mode_standard(); rdpq_mode_combiner(RDPQ_COMBINER_TEX); rdpq_tex_blit(&bgs, 0, 0, &(rdpq_blitparms_t){ .scale_x = size, .scale_y = size }); }
    rdpq_set_mode_standard();
    rdpq_mode_combiner(RDPQ_COMBINER1((0, 0, 0, PRIM), (0, 0, 0, TEX0)));   /* the colour, the mask as alpha */
    rdpq_mode_blender(RDPQ_BLENDER_MULTIPLY);
    for (int i = 0; i < n; i++) {
        const sdl_n64_text_layer *t = &l[i];
        if (t->w <= 0 || t->h <= 0) continue;
        rdpq_set_prim_color(RGBA32((t->rgb >> 16) & 255, (t->rgb >> 8) & 255, t->rgb & 255, 255));
        blit_layer(t, size, 0, 240 * size);
    }
    if (black > 0) {   /* fading in: black over everything, `black` (0-255) opaque */
        rdpq_set_mode_standard();
        rdpq_mode_combiner(RDPQ_COMBINER_FLAT);
        rdpq_mode_blender(RDPQ_BLENDER_MULTIPLY);
        rdpq_mode_dithering(DITHER_SQUARE_SQUARE);   /* the 16-bit screen's 32 levels: dithered, no visible steps */
        rdpq_set_prim_color(RGBA32(0, 0, 0, black > 255 ? 255 : black));
        rdpq_fill_rectangle(0, 0, fb->width, fb->height);
    }
    rdpq_detach_show();
    alive();
    audio_pump();
}

extern int sdl_n64_credits_open;
/* The main menu with its background turning (src/menu_n64.cpp): the RDP
 * draws the picture (w x h, 8-bit through tlut) turned by `angle` about the
 * screen's centre (spin_background), then the title (RGBA, 8 bits each) over
 * it, then the text layers, as sdl_n64_present_layers. art: the picture's
 * pixels to one of 320x240's; 2: it's for 640x480, which the screen's
 * switched to if there's memory (else it's drawn half size). tk, ik: 320x240
 * pixels to one of the title's, of img's. No pix: on black.
 * 4 MB: there's one screen buffer, on show, where the words would blink as the
 * background went over them: drawn in g_spin_buf, then copied (as the game's picture is) */
static uint16_t *g_spin_buf;
void sdl_n64_spin_buffer(uint16_t *px) { g_spin_buf = px; }
static void spin_layers(const sdl_n64_text_layer *l, int n, int size, int behind, int y0, int y1)   /* (those behind the picture, or the others) */
{
    rdpq_set_mode_standard();
    rdpq_mode_combiner(RDPQ_COMBINER1((0, 0, 0, PRIM), (TEX0, 0, PRIM, 0)));   /* the colour, the mask (times the layer's opacity) as alpha */
    rdpq_mode_blender(RDPQ_BLENDER_MULTIPLY);
    for (int i = 0; i < n; i++) {
        const sdl_n64_text_layer *t = &l[i];
        if (t->w <= 0 || t->h <= 0 || !t->behind != !behind) continue;
        rdpq_set_prim_color(RGBA32((t->rgb >> 16) & 255, (t->rgb >> 8) & 255, t->rgb & 255, 255 - ((t->rgb >> 24) & 255)));   /* (the top byte: how see-through, 0 solid) */
        blit_layer(t, size, y0, y1);
    }
}
/* The turning background, in 56x31 pieces (each loaded with a row and column more, for
 * the smoothing at its edges: 2 KB, all the texture memory a palette leaves). Each piece is
 * two shapes, cut across at the height of a side corner, not two triangles cut corner to
 * corner: every line of it's drawn once, as long as it can be. The RDP's time goes on
 * starting lines more than on pixels (console, 640x480: 26 ms, was over 40 with 32x32
 * pieces and rdpq's own triangles; the CPU's 10, was 31). Only linear texture coordinates,
 * the same for every piece, so the commands are made here */
typedef struct { float dsx, dsy, cx, cy, hu, hv; } spin_map;   /* the screen to the picture: how far a pixel right, down goes; the centres */
static void spin_shape(const spin_map *m, int major_left, float yh, float ym, float yl, float xh, float dh, float xm, float dm, float xl, float dl)
{
    #define FX(v) ((uint32_t) (int32_t) ((v) * 65536.f))
    const float fy = floorf(yh), x = xh + (fy - yh) * dh, xmid = xm + (fy - yh) * dm;   /* (the RDP starts at the top of the line) */
    const float s0 = m->hu + (x - m->cx) * m->dsx + (fy - m->cy) * m->dsy, t0 = m->hv - (x - m->cx) * m->dsy + (fy - m->cy) * m->dsx;
    const uint32_t s = FX(s0 * 32), t = FX(t0 * 32), sx = FX(m->dsx * 32), tx = FX(-m->dsy * 32), sy = FX(m->dsy * 32), ty = FX(m->dsx * 32),
        se = FX((m->dsy + m->dsx * dh) * 32), te = FX((m->dsx - m->dsy * dh) * 32);
    rspq_write_t w = rspq_write_begin(RDPQ_OVL_ID, 0x0A, 24);   /* TRI_TEX */
    #define A(v) rspq_write_arg(&w, v)
    #define WHOLE(a, b) A(((a) & 0xFFFF0000) | (b) >> 16)
    #define FRACT(a, b) A((a) << 16 | ((b) & 0xFFFF))
    A((uint32_t) major_left << 23 | ((uint32_t) (int32_t) (yl * 4) & 0x3FFF));
    A(((uint32_t) (int32_t) (ym * 4) & 0x3FFF) << 16 | ((uint32_t) (int32_t) (yh * 4) & 0x3FFF));
    A(FX(xl)); A(FX(dl)); A(FX(x)); A(FX(dh)); A(FX(xmid)); A(FX(dm));
    WHOLE(s, t); A(0); WHOLE(sx, tx); A(0); FRACT(s, t); A(0); FRACT(sx, tx); A(0);
    WHOLE(se, te); A(0); WHOLE(sy, ty); A(0); FRACT(se, te); A(0); FRACT(sy, ty); A(0);
    rspq_write_end(&w);
    #undef FRACT
    #undef WHOLE
    #undef A
    #undef FX
}
static float spin_slope(const float *x, const float *y, int a, int b) { return y[b] > y[a] ? (x[b] - x[a]) / (y[b] - y[a]) : 0.f; }
static void spin_piece(const spin_map *m, const float *x, const float *y)   /* corners clockwise, heights in quarter lines */
{
    int t = 0;
    for (int k = 1; k < 4; k++) if (y[k] < y[t] || (y[k] == y[t] && x[k] < x[t])) t = k;
    const int r = (t + 1) & 3, b = (t + 2) & 3, l = (t + 3) & 3;
    const float tr = spin_slope(x, y, t, r), tl = spin_slope(x, y, t, l), rb = spin_slope(x, y, r, b), lb = spin_slope(x, y, l, b);
    if (y[l] <= y[r]) {
        if (y[r] > y[t]) spin_shape(m, 0, y[t], y[l], y[r], x[t], tr, x[t], tl, x[l], lb);
        if (y[b] > y[r]) spin_shape(m, 1, y[r], y[b], y[b], x[l] + (y[r] - y[l]) * lb, lb, x[r], rb, x[b], 0);
    } else {
        if (y[l] > y[t]) spin_shape(m, 1, y[t], y[r], y[l], x[t], tl, x[t], tr, x[r], rb);
        if (y[b] > y[l]) spin_shape(m, 0, y[l], y[b], y[b], x[r] + (y[l] - y[r]) * rb, rb, x[l], lb, x[b], 0);
    }
}
/* what of it falls on lines b0 to b1 (more than that's drawn: the scissor cuts it) of the W x H screen attached */
static void spin_background(const uint8_t *pix, const uint16_t *tlut, int w, int h, float scale, float angle, int W, int H, int b0, int b1)
{
    rdpq_set_mode_standard();
    rdpq_mode_combiner(RDPQ_COMBINER_TEX);
    rdpq_mode_filter(FILTER_BILINEAR);
    rdpq_mode_tlut(TLUT_RGBA16);
    rdpq_tex_upload_tlut((uint16_t *) tlut, 0, 256);
    surface_t s = surface_make((void *) pix, FMT_CI8, w, h, w);
    rdpq_set_texture_image(&s);
    rdpq_set_tile(TILE0, FMT_CI8, 0, 64, NULL);
    const float ca = cosf(angle), sa = sinf(angle), c = ca * scale, sn = sa * scale;
    const spin_map m = { ca / scale, sa / scale, W * 0.5f, H * 0.5f, w * 0.5f, h * 0.5f };
    const float far = 34 * scale;   /* (a piece's corner from its centre: 32) */
    for (int v0 = 0; v0 < h; v0 += 31)
        for (int u0 = 0; u0 < w; u0 += 56) {
            const int u1 = u0 + 56 < w ? u0 + 56 : w, v1 = v0 + 31 < h ? v0 + 31 : h;
            /* (well off the strip, by its centre: most are, and working out their corners took the CPU longer than drawing the rest) */
            const float mu = u0 + 28 - m.hu, mv = v0 + 15.5f - m.hv, mx = m.cx + mu * c - mv * sn, my = m.cy + mu * sn + mv * c;
            if (my < b0 - far || my > b1 + far || mx < -far || mx > W + far) continue;
            const int us[4] = { u0, u1, u1, u0 }, vs[4] = { v0, v0, v1, v1 };
            float x[4], y[4], x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
            for (int k = 0; k < 4; k++) {
                const float du = us[k] - m.hu, dv = vs[k] - m.hv;
                x[k] = m.cx + du * c - dv * sn; y[k] = floorf((m.cy + du * sn + dv * c) * 4) * 0.25f;
                if (x[k] < x0) x0 = x[k]; if (x[k] > x1) x1 = x[k];
                if (y[k] < y0) y0 = y[k]; if (y[k] > y1) y1 = y[k];
            }
            if (x1 < 0 || x0 > W || y1 < b0 || y0 > b1) continue;   /* (off the screen, or the strip) */
            rdpq_load_tile(TILE0, u0, v0, u1 + 1 < w ? u1 + 1 : w, v1 + 1 < h ? v1 + 1 : h);
            spin_piece(&m, x, y);
            rdpq_sync_tile(); rdpq_sync_load();   /* (rdpq doesn't see these shapes, so it doesn't add them) */
        }
    rdpq_sync_pipe();
}
/* The credits and the turning menus at 60 fps (8 MB, 640x480; 20 to 25 before): the background turns so slowly that a
 * whole new one each frame isn't needed. A finished one is kept (600 KB, only while they're
 * open, and in the menus only if there's plenty of memory), a fifth of it drawn again each frame (an eighth at first: seen to jump; a quarter: the console was late in the lobby), and only what isn't it any more is copied to
 * the screen: that strip, and where the words were. Then the words. Console: about 13 ms */
enum { SPIN_LINES = 480 / 5, SPIN_BANDS = 8, MENU_KEEP_SPARE_KB = 700 };
static uint16_t *g_spin_kept;
static struct { void *fb; int16_t lo[160], hi[160]; } g_spin_dirt[3];   /* each screen buffer, by 3 lines: from, to */
static void spin_dirty(int i, int x0, int y0, int x1, int y1)
{
    if (x0 < 0) x0 = 0; if (x1 > 640) x1 = 640; if (y0 < 0) y0 = 0; if (y1 > 480) y1 = 480;
    if (x1 <= x0 || y1 <= y0) return;
    x0 &= ~3; x1 = (x1 + 3) & ~3;
    for (int k = y0 / 3; k <= (y1 - 1) / 3; k++) {
        if (x0 < g_spin_dirt[i].lo[k]) g_spin_dirt[i].lo[k] = x0;
        if (x1 > g_spin_dirt[i].hi[k]) g_spin_dirt[i].hi[k] = x1;
    }
}
static void spin_strip(const uint8_t *pix, const uint16_t *tlut, int w, int h, float angle, int y0, int y1)
{
    surface_t kept = surface_make(g_spin_kept, FMT_RGBA16, 640, 480, 640 * 2);
    rdpq_attach(&kept, NULL);
    rdpq_set_scissor(0, y0, 640, y1);
    spin_background(pix, tlut, w, h, 1.f, angle, 640, 480, y0, y1);
    rdpq_detach();
    for (int i = 0; i < 3; i++) if (g_spin_dirt[i].fb) spin_dirty(i, 0, y0, 640, y1);
}
/* something else was drawn on the screens: all of them to restore */
static void spin_forget(void) { memset(g_spin_dirt, 0, sizeof g_spin_dirt); }
int sdl_n64_spin_kept(void) { return g_spin_kept != NULL; }
void sdl_n64_spin_done(void) { spin_keep_none(); }   /* (src/menu_n64.cpp: the menu's memory is wanted) */
static void spin_keep_none(void)
{
    if (!g_spin_kept) return;
    rspq_wait();
    free(g_spin_kept); g_spin_kept = NULL;
}
static int spin_keep(const uint8_t *pix, const uint16_t *tlut, int w, int h, float angle)   /* 0: not here, or no room; else SPIN_LINES more of it are done again */
{
    static int line, wait;
    if (g_spin_kept) {
        const int to = line + SPIN_LINES < 480 ? line + SPIN_LINES : 480;
        spin_strip(pix, tlut, w, h, angle, line, to);
        line = to % 480;
        return 1;
    }
    if (!sdl_n64_credits_open && wait > 0) { wait--; return 0; }   /* (looking for room takes time: not every frame) */
    wait = 60;
    /* (the credits' lines are read as they come in: room for those. The menus: for Versus's pictures and a sound or two) */
    if (sdl_n64_largest_free_kb() < 600 + (sdl_n64_credits_open ? 256 : MENU_KEEP_SPARE_KB)) return 0;
    if (!(g_spin_kept = memalign(64, 640 * 480 * 2))) return 0;
    data_cache_hit_writeback_invalidate(g_spin_kept, 640 * 480 * 2);
    memset(g_spin_dirt, 0, sizeof g_spin_dirt);
    spin_strip(pix, tlut, w, h, angle, 0, 480);
    line = 0;
    return 1;
}
/* what each screen buffer has over the background: while that's the same (the main menu, nothing picked
 * anew), only the lines whose background changed are done again, words and title too. All of
 * them each frame was over a 60th of a second on the console every so often (title 4.7 ms, words 2.5, putting back what's under them 4.8) */
enum { SPIN_OVER = 64 };
static struct { uint32_t sum; int same, n; int16_t r[SPIN_OVER][4]; } g_spin_over[3];
static void spin_over(int i, int x0, int y0, int x1, int y1)
{
    if (g_spin_over[i].n == SPIN_OVER) { x0 = y0 = 0; x1 = 640; y1 = 480; g_spin_over[i].n--; }   /* (too many: all of it) */
    int16_t *r = g_spin_over[i].r[g_spin_over[i].n++];
    r[0] = x0 < 0 ? 0 : x0; r[1] = y0 < 0 ? 0 : y0; r[2] = x1 > 640 ? 640 : x1; r[3] = y1 > 480 ? 480 : y1;
}
static uint32_t spin_sum(uint32_t h, const void *p, int bytes)
{
    typedef uint32_t __attribute__((may_alias)) any_word;   /* (floats and pointers too) */
    const any_word *w = p;
    for (int k = 0; k < bytes / 4; k++) h = (h ^ w[k]) * 16777619u;
    return h;
}
static int spin_screen(void *fb)   /* which of the screen buffers it is */
{
    int i = 0;
    while (i < 2 && g_spin_dirt[i].fb && g_spin_dirt[i].fb != fb) i++;
    if (g_spin_dirt[i].fb != fb) {   /* (not seen yet: all of it) */
        g_spin_dirt[i].fb = fb;
        for (int k = 0; k < 160; k++) { g_spin_dirt[i].lo[k] = 0; g_spin_dirt[i].hi[k] = 640; }
        g_spin_over[i].same = g_spin_over[i].n = 0;
    }
    return i;
}
static void spin_restore(int i)   /* the screen attached is the kept background again */
{
    surface_t kept = surface_make(g_spin_kept, FMT_RGBA16, 640, 480, 640 * 2);
    rdpq_set_mode_copy(false);
    rdpq_set_texture_image(&kept);
    rdpq_set_tile(TILE0, FMT_RGBA16, 0, 640 * 2, NULL);
    for (int k = 0; k < 160; k++) {
        const int lo = g_spin_dirt[i].lo[k], hi = g_spin_dirt[i].hi[k], y = k * 3;
        if (hi > lo) { rdpq_load_tile(TILE0, lo, y, hi, y + 3); rdpq_texture_rectangle(TILE0, lo, y, hi, y + 3, lo, y); }
        g_spin_dirt[i].lo[k] = 640; g_spin_dirt[i].hi[k] = 0;
    }
}
int sdl_n64_spin_title_clear;   /* (src/menu_n64.cpp) how see-through the title is, 0-255: fading in */
static void spin_title(const uint8_t *title, float tx, float ty, int tw, int th, float tk, int size, int y0, int y1)   /* the title, its glow see-through */
{
    if (ty * size >= y1 || (ty + th * tk) * size <= y0) return;
    rdpq_set_mode_standard();
    rdpq_mode_combiner(RDPQ_COMBINER1((0, 0, 0, TEX0), (TEX0, 0, PRIM, 0)));
    rdpq_set_prim_color(RGBA32(255, 255, 255, 255 - sdl_n64_spin_title_clear));
    rdpq_mode_blender(RDPQ_BLENDER_MULTIPLY);
    surface_t ts = surface_make((void *) title, FMT_RGBA32, tw, th, tw * 4);
    const float k = tk * size;
    if (k == 1.f) {
        const int y = (int) (ty * size), a = y0 > y ? y0 - y : 0, b = y1 < y + th ? y1 - y : th;
        if (b > a) rdpq_tex_blit(&ts, tx * size, ty * size + a, &(rdpq_blitparms_t){ .t0 = a, .height = b - a });
    } else {
        /* in pieces 128 wide: with .filtering, rdpq_tex_blit loads strips that overlap by a row, and
         * never ends if fewer than 3 rows fit the texture memory (RGBA32: wider than 340) */
        rdpq_mode_filter(FILTER_BILINEAR);
        for (int s0 = 0; s0 < tw; s0 += 128)
            rdpq_tex_blit(&ts, tx * size + s0 * k, ty * size, &(rdpq_blitparms_t){ .s0 = s0, .width = tw - s0 < 128 ? tw - s0 : 128,
                          .scale_x = k, .scale_y = k, .filtering = true });
    }
}
int sdl_n64_spin_words;   /* (src/menu_n64.cpp) not 0: a screen without the title, the same words and picture while this is the same */
static void spin_picture(const uint16_t *img, int ix, int iy, int iw, int ih, int istride, float k, int size, int y0, int y1)   /* a picture (the lobby's map preview, or all of them), as it is; not where its alpha bit's clear */
{
    surface_t is = surface_make((void *) img, FMT_RGBA16, iw, ih, istride);
    if (iy * size >= y1 || iy * size + ih * k <= y0) return;
    if (k == 1.f) {
        const int y = iy * size, a = y0 > y ? y0 - y : 0, b = y1 < y + ih ? y1 - y : ih;
        rdpq_set_mode_copy(true);
        if (b > a) rdpq_tex_blit(&is, ix * size, y + a, &(rdpq_blitparms_t){ .t0 = a, .height = b - a });
    } else {
        rdpq_set_mode_standard();
        rdpq_mode_combiner(RDPQ_COMBINER_TEX);
        rdpq_mode_filter(FILTER_BILINEAR);
        rdpq_mode_alphacompare(128);
        rdpq_tex_blit(&is, ix * size, iy * size, &(rdpq_blitparms_t){ .scale_x = k, .scale_y = k, .filtering = true });
    }
}
void sdl_n64_present_spin(const uint8_t *pix, const uint16_t *tlut, int w, int h, int art, float angle,
                          const uint8_t *title, float tx, float ty, int tw, int th, float tk,
                          const sdl_n64_text_layer *l, int n,
                          const uint16_t *img, int ix, int iy, int iw, int ih, int istride, float ik, int black)
{
    if (g_fb) return;
    menu_hires(art == 2);
    const int keep = pix && art == 2 && g_menu_hires && spin_keep(pix, tlut, w, h, angle);
    if (!keep) spin_keep_none();
    surface_t back = surface_make(g_spin_buf, FMT_RGBA16, 320, 240, 320 * 2);
    if (g_spin_buf) data_cache_hit_writeback_invalidate(g_spin_buf, 320 * 240 * 2);   /* (the CPU may have drawn there since) */
    surface_t *fb = g_spin_buf ? &back : display_get();
    const int W = fb->width, H = fb->height, size = W / 320;
    const float scale = (float) size / art;   /* the art to the screen */
    int part = 0, bands = 1, band[SPIN_BANDS][2] = { { 0, H } };   /* part: only these lines of it are drawn again (g_spin_over) */
    rdpq_attach(fb, NULL);
    if (!pix) rdpq_clear(RGBA32(0, 0, 0, 255));
    else if (keep) {
        const int i = spin_screen(fb->buffer);
        /* (only with the title, the main menu, or when it's said that the words are the same: other screens write new ones in the same place) */
        uint32_t sum = 2166136261u;
        const float at[3] = { tx, ty, tk };
        const uint32_t what[5] = { (uint32_t) sdl_n64_spin_words, (uint32_t) (uintptr_t) title, (uint32_t) tw, (uint32_t) th, (uint32_t) n };
        sum = spin_sum(spin_sum(spin_sum(sum, at, sizeof at), what, sizeof what), l, n * (int) sizeof *l);
        const int plain = (sdl_n64_spin_words || (title && !img)) && black <= 0;
        part = plain && g_spin_over[i].same && g_spin_over[i].sum == sum;
        if (part) {
            bands = 0;
            for (int k = 0; k < 160; k++) if (g_spin_dirt[i].hi[k] > g_spin_dirt[i].lo[k]) {
                if (bands && band[bands - 1][1] == k * 3) band[bands - 1][1] += 3;
                else if (bands < SPIN_BANDS) { band[bands][0] = k * 3; band[bands++][1] = k * 3 + 3; }
            }
        } else {
            for (int k = 0; k < g_spin_over[i].n; k++) { const int16_t *o = g_spin_over[i].r[k]; spin_dirty(i, o[0], o[1], o[2], o[3]); }
            g_spin_over[i].n = 0; g_spin_over[i].same = plain; g_spin_over[i].sum = sum;
            if (title) spin_over(i, (int) (tx * 2) - 1, (int) (ty * 2) - 1, (int) ((tx + tw * tk) * 2) + 2, (int) ((ty + th * tk) * 2) + 2);
            for (int k = 0; k < n; k++) {
                const int u = l[k].fine ? 1 : 2;
                spin_over(i, l[k].x * u - 1, l[k].y * u - 1, (l[k].x + l[k].w) * u + 2, (l[k].y + l[k].h) * u + 2);
            }
            if (img) spin_over(i, ix * 2 - 1, iy * 2 - 1, (int) (ix * 2 + iw * ik * 2) + 2, (int) (iy * 2 + ih * ik * 2) + 2);
            if (black > 0) spin_over(i, 0, 0, 640, 480);
        }
        spin_restore(i);
    }
    else spin_background(pix, tlut, w, h, scale, angle, W, H, 0, H);
    for (int b = 0; b < bands; b++) {
        const int y0 = band[b][0], y1 = band[b][1];
        if (part) rdpq_set_scissor(0, y0, W, y1);
        if (title && tw > 0 && th > 0) spin_title(title, tx, ty, tw, th, tk, size, y0, y1);
        spin_layers(l, n, size, 1, y0, y1);
        if (part && img && iw > 0 && ih > 0) spin_picture(img, ix, iy, iw, ih, istride, ik * size, size, y0, y1);
        if (part) spin_layers(l, n, size, 0, y0, y1);
    }
    if (part) rdpq_set_scissor(0, 0, W, H);
    if (!part && img && iw > 0 && ih > 0) spin_picture(img, ix, iy, iw, ih, istride, ik * size, size, 0, H);
    if (!part) spin_layers(l, n, size, 0, 0, H);
    if (black > 0) {   /* fading: black over everything */
        rdpq_set_mode_standard();
        rdpq_mode_combiner(RDPQ_COMBINER_FLAT);
        rdpq_mode_blender(RDPQ_BLENDER_MULTIPLY);
        rdpq_mode_dithering(DITHER_SQUARE_SQUARE);
        rdpq_set_prim_color(RGBA32(0, 0, 0, black > 255 ? 255 : black));
        rdpq_fill_rectangle(0, 0, W, H);
    }
    if (g_spin_buf) {
        rdpq_detach_wait();
        fb = display_get();
        rdpq_attach(fb, NULL);
        rdpq_set_mode_copy(false);
        rdpq_tex_blit(&back, 0, 0, NULL);
        rdpq_detach_wait();   /* (the buffer, the pictures and the words are the caller's again) */
        display_show(fb);
    } else
        rdpq_detach_show();
    alive();
    audio_pump();
}

/* Terminals at 640x480 in a level (8 MB): one framebuffer (600 KB), drawn when
 * the page changes, in the same memory as the game's two 320x240 ones
 * (n64_screen_block). Those come back (menu_hires) when anything else draws to
 * the screen: the level's next frame, the pause menu, a loading screen. */
static int terminal_memory(void)
{
#ifdef N64_HIRES
    return 0;
#else
    if (n64_screen_block_size >= TERM_FB) return 1;
    /* (given up for the level: again, if there's room now) */
    void *b = malloc(128 * 1024);
    if (b) sdl_n64_terminal_reserve();
    free(b);
    return n64_screen_block_size >= TERM_FB;
#endif
}
/* a terminal's being opened: will it get the 640x480 screen? (its layout depends on it) */
int sdl_n64_terminal_fits(void)
{
    if (n64_low_ram) return 0;
    g_term_hires_no = !g_term_hires && !terminal_memory();
    return !g_term_hires_no;
}
/* puts that screen up (0: it can't be) */
int sdl_n64_terminal_screen(void)
{
    if (n64_low_ram || sdl_n64_paused || g_term_hires_no) return 0;
    if (g_term_hires) return 1;
    if (g_fb) return 0;
    if (!terminal_memory()) { g_term_hires_no = 1; return 0; }
    rspq_wait();
    screen_close();
    g_term_hires = 1;   /* (first: the block can't be shrunk from here on) */
    n64_screen_serve = 0;
    display_init(RESOLUTION_640x480, DEPTH_16_BPP, 1, GAMMA_NONE, FILTERS_DISABLED);
    n64_screen_serve = -1;
    g_menu_hires = 0;
    return 1;
}
/* the open terminal has to be drawn again: its screen isn't up, or is in the pause menu's way */
int sdl_n64_terminal_redraw(void)
{
    return sdl_n64_paused ? g_term_hires : !g_term_hires && !g_term_hires_no;
}
/* The page (w x h of an 8-bit surface) in the middle of the screen, and its
 * picture, with its own colours, at px, py in it. The picture's place is left
 * out of the page: there's one framebuffer, on show, and it would blink. */
int sdl_n64_present_terminal(SDL_Surface *page, int w, int h, const uint8_t *pict, const uint16_t *pict_pal, int px, int py, int pw, int ph, int ppitch)
{
    static uint16_t tlut[256] __attribute__((aligned(16)));
    if (!page || !page->format->palette || !sdl_n64_terminal_screen()) return 0;
    for (int i = 0; i < 256; i++) {
        const SDL_Color c = page->format->palette->colors[i];
        tlut[i] = color_to_packed16(RGBA32(c.r, c.g, c.b, 255));
    }
    data_cache_hit_writeback(tlut, sizeof tlut);
    data_cache_hit_writeback(page->pixels, (unsigned long) page->pitch * h);
    surface_t *fb = display_get();
    const int W = fb->width, H = fb->height, x0 = (W - w) / 2, y0 = (H - h) / 2;
    if (!pict || px < 0 || py < 0 || px + pw > w || py + ph > h) { pict = NULL; px = py = pw = ph = 0; }
    rdpq_attach(fb, NULL);
    rdpq_set_mode_fill(RGBA32(0, 0, 0, 255));   /* the border */
    rdpq_fill_rectangle(0, 0, W, y0);
    rdpq_fill_rectangle(0, y0 + h, W, H);
    rdpq_fill_rectangle(0, y0, x0, y0 + h);
    rdpq_fill_rectangle(x0 + w, y0, W, y0 + h);
    rdpq_set_mode_standard();
    rdpq_mode_combiner(RDPQ_COMBINER_TEX);
    rdpq_mode_tlut(TLUT_RGBA16);
    rdpq_tex_upload_tlut(tlut, 0, 256);
    surface_t s = surface_make(page->pixels, FMT_CI8, w, h, page->pitch);
    const int part[4][4] = { { 0, 0, w, py }, { 0, py, px, ph }, { px + pw, py, w - px - pw, ph }, { 0, py + ph, w, h - py - ph } };
    for (int i = 0; i < 4; i++) {
        const int *r = part[i];
        if (r[2] > 0 && r[3] > 0)
            rdpq_tex_blit(&s, x0 + r[0], y0 + r[1], &(rdpq_blitparms_t){ .s0 = r[0], .t0 = r[1], .width = r[2], .height = r[3] });
    }
    if (pict) {
        data_cache_hit_writeback(pict, (unsigned long) ppitch * ph);
        data_cache_hit_writeback(pict_pal, 512);
        rdpq_tex_upload_tlut((uint16_t *) pict_pal, 0, 256);
        surface_t p = surface_make((void *) pict, FMT_CI8, pw, ph, ppitch);
        rdpq_tex_blit(&p, x0 + px, y0 + py, NULL);
    }
    rdpq_detach_wait();   /* (the page and the TLUTs are drawn into again) */
    display_show(fb);
    g_frames++;
    alive();
    audio_pump();
    return 1;
}

/* reads the controllers now (for screens with their own loop: the versus lobby) */
static void everdrive_listen(void);
__attribute__((noinline)) void sdl_n64_poll_pads(void)
{
    if (!g_pads_up) { joypad_init(); g_pads_up = 1; }
    everdrive_listen();   /* (the screens with their own loop: a ROM can be sent from them too) */
    joypad_poll();
}

/* A plain screen of text lines (the end of a versus match: a level's memory is
 * still in use then, so no menu pictures), in the pause menu's box and colours:
 * the first line its title, the gold ones white. As large as fits */
int sdl_n64_text_logo;   /* 1: the menus' faint logo behind it (a match's results: the user's wish) */
extern void n64_faint_logo_on(uint16_t *px, int stride, int w, int h);   /* src/menu_n64.cpp */
void sdl_n64_text_screen(const char *const *lines, const int *gold, int n)
{
    if (g_fb) return;
    surface_t *fb = lores_get();
    graphics_fill_screen(fb, graphics_make_color(0, 0, 0, 255));
    if (sdl_n64_text_logo) n64_faint_logo_on(fb->buffer, fb->stride / 2, fb->width, fb->height);
    data_cache_hit_writeback_invalidate(fb->buffer, (unsigned long) fb->stride * fb->height);   /* (the RDP draws the box over it) */
    while (n > 0 && !lines[n - 1][0]) n--;   /* (no empty lines at its foot) */
    int size = 13, w;
    do {
        size--; w = 0;
        for (int i = 0; i < n; i++) { const int lw = hud_text_w(lines[i], size); if (lw > w) w = lw; }
    } while (size > 8 && w > 256);
    const int step = n > 12 ? 13 : 14, W = w + 40 < 196 ? 196 : (w + 41) & ~1, H = n * step + 18, x = (fb->width - W) / 2, y = (fb->height - H) / 2;
    pause_box(fb, x, y, W, H, 18);
    for (int i = 0; i < n; i++)
        hud_text(fb, (fb->width - hud_text_w(lines[i], size)) / 2, y + 9 + i * step, lines[i],
                 !i ? HUD_GREEN : gold[i] ? graphics_make_color(255, 255, 255, 255) : graphics_make_color(96, 200, 96, 255), size);
    fb_show(fb);
    alive();
    audio_pump();
}

extern const uint8_t *n64_loading_logo(int *w, int *h);   /* src/menu_n64.cpp: the 3D logo, as a coverage mask */
/* start: a level's loading begins (drawn whole, at once); else its progress */
void sdl_n64_loading(int start, int permille)
{
    static uint32_t last_ms;
    if (start) last_ms = 0;
    uint32_t now = (uint32_t)get_ticks_ms();
    if (permille < 1000 && last_ms && now - last_ms < 60) return;   /* a few redraws a second is plenty */
    last_ms = now;
    if (g_fb) return;   /* a frame is being drawn: leave it alone */
    if (permille < 0) permille = 0;
    if (permille > 1000) permille = 1000;
    surface_t *fb = lores_get();
    const int W = fb->width, H = fb->height;
#ifdef N64_GAME_INF
    enum { LR = 168, LG = 168, LB = 168 };   /* Infinity: its logo's grey (menu_n64.cpp, k_logo) */
#elif defined N64_GAME_M1
    enum { LR = 0, LG = 107, LB = 231 };     /* Marathon 1: its blue */
#else
    enum { LR = 0, LG = 255, LB = 0 };       /* the terminals' green (as the HUD) */
#endif
    uint32_t bright = graphics_make_color(LR, LG, LB, 255), dim = graphics_make_color(LR * 100 / 255, LG * 100 / 255, LB * 100 / 255, 255);
    const int bw = 200, bh = 8, bx = (W - bw) / 2, fill = bw * permille / 1000;
    static int drawn_y = -1;   /* where the last whole drawing put the bar */
    if (start) drawn_y = -1;
    if (n64_low_ram && drawn_y > 0 && TEX_FORMAT_BITDEPTH(surface_get_format(fb)) == 16) {
        /* 4 MB: one display buffer, so this draws on the picture being shown,
         * and blanking it to draw it all again flickered. While the loading
         * screen is still up (the bar's frame is there: nothing else has been
         * drawn since), only the bar changes, without clearing it first. */
        const uint16_t *edge = (const uint16_t *)((const uint8_t *)fb->buffer + (size_t)(drawn_y - 1) * fb->stride) + bx - 1;
        int same = 0;
        while (same < bw + 2 && edge[same] == (uint16_t)dim) same++;
        if (same == bw + 2) {
            if (fill > 0) graphics_draw_box(fb, bx, drawn_y, fill, bh, bright);
            if (fill < bw) graphics_draw_box(fb, bx + fill, drawn_y, bw - fill, bh, graphics_make_color(0, 0, 0, 255));
            fb_show(fb);
            alive();
            audio_pump();
            return;
        }
    }
    graphics_fill_screen(fb, graphics_make_color(0, 0, 0, 255));
    /* the Marathon logo above it all, in the same colour, its edges smoothed
     * (blended onto the black: the coverage scales the colour) */
    int lw = 0, lh = 0, oy = 0;
    const uint8_t *logo = n64_loading_logo(&lw, &lh);
    if (logo && lw <= W) {
        oy = (lh + 14) / 2;                                   /* everything moves down to make room */
        const int lx = (W - lw) / 2, ly = H / 2 - 19 + oy - 14 - lh;
        const int bits = TEX_FORMAT_BITDEPTH(surface_get_format(fb));
        uint32_t level[256];
        for (int c = 0; c < 256; c++) level[c] = graphics_make_color(LR * c / 255, LG * c / 255, LB * c / 255, 255);
        for (int y = 0; y < lh; y++) {
            if (ly + y < 0 || ly + y >= H) continue;
            const uint8_t *m = logo + (size_t)y * lw;
            uint8_t *row = (uint8_t *)fb->buffer + (size_t)(ly + y) * fb->stride;
            for (int x = 0; x < lw; x++) {
                if (!m[x]) continue;
                if (bits == 16) ((uint16_t *)row)[lx + x] = (uint16_t)level[m[x]];
                else ((uint32_t *)row)[lx + x] = level[m[x]];
            }
        }
    }
    /* in Bank Gothic, the menus' font */
    const char *word = "LOADING";
    hud_text(fb, (W - hud_text_w(word, 14)) / 2, H / 2 - 21 + oy, word, bright, 14);
    const int by = H / 2 + 1 + oy;
    graphics_draw_box(fb, bx - 1, by - 1, bw + 2, bh + 2, dim);
    graphics_draw_box(fb, bx, by, bw, bh, graphics_make_color(0, 0, 0, 255));
    if (fill > 0) graphics_draw_box(fb, bx, by, fill, bh, bright);
    drawn_y = by;
    fb_show(fb);
    alive();
    audio_pump();
}

/* Sampling profiler (debug overlay): about 1000 times a second a timer
 * interrupt notes where the CPU was (the interrupted instruction), in 256-byte
 * buckets of the program's code. The busiest buckets are shown with their
 * share of the samples; their addresses are looked up in the ELF afterwards
 * (mips64-elf-addr2line -f -e marathon2.elf 0x80xxxxxx). Counted while not
 * paused; started over on resuming. */
#define PROF_SHIFT 8
extern char __text_start[], __text_end[];
extern void *interrupt_exception_frame;
static uint16_t *g_samp, *g_samp_ra;   /* (g_samp_ra: who called memset/memcpy/strncpy, when the sample is in them) */
static uint32_t g_samp_n, g_samp_out, g_samp_lib;
static int g_samp_buckets;
static void samp_cb(int ovfl)
{
    (void) ovfl;
    if (!g_samp || sdl_n64_paused || !interrupt_exception_frame) return;
    const uint32_t epc = *(volatile uint32_t *) ((char *) interrupt_exception_frame + 312);   /* (inthandler.S: STACK_EPC) */
    const uint32_t b = (epc - (uint32_t) __text_start) >> PROF_SHIFT;
    if (b < (uint32_t) g_samp_buckets) { if (g_samp[b] < 0xFFFF) g_samp[b]++; g_samp_n++; }
    else g_samp_out++;
    if ((epc - (uint32_t) memset < 0x11c || epc - (uint32_t) memcpy < 0x370 || epc - (uint32_t) strncpy < 0x21c) && g_samp_ra) {
        const uint32_t ra = *(volatile uint32_t *) ((char *) interrupt_exception_frame + 284);   /* (gpr 31, low word) */
        const uint32_t rb = (ra - (uint32_t) __text_start) >> PROF_SHIFT;
        if (rb < (uint32_t) g_samp_buckets && g_samp_ra[rb] < 0xFFFF) { g_samp_ra[rb]++; g_samp_lib++; }
    }
}
static void samp_reset(void) { if (g_samp) memset(g_samp, 0, g_samp_buckets * 2); if (g_samp_ra) memset(g_samp_ra, 0, g_samp_buckets * 2); g_samp_n = g_samp_out = g_samp_lib = 0; }
static void samp_start(void)
{
    if (g_samp) return;
    g_samp_buckets = (int) (((uint32_t) __text_end - (uint32_t) __text_start) >> PROF_SHIFT) + 1;
    g_samp = calloc(g_samp_buckets, 2);
    g_samp_ra = calloc(g_samp_buckets, 2);
    if (g_samp) new_timer(TICKS_FROM_US(997), TF_CONTINUOUS, samp_cb);
}
static uint32_t g_pp[4], g_pp_shown[4], g_postp_shown[4];   /* the present, us: waiting for the last frame (its flip, overlay included), the HUD, the copy; the overlay drawing */
static uint32_t g_rdp_copy_cyc[2], g_rdp_copy_shown[2];   /* the frame copy: RDP clock, pipeline busy (cycles; shown in us) */
static uint32_t g_rr_shown[6];   /* overlay: the tree walk outside the drawing calls (RenderRasterize.cpp) */
static uint32_t g_rdp_wait_shown, g_rast_shown, g_rast_n_shown, g_stage_shown[8], g_view_shown, g_pre_shown, g_post_shown, g_mix_shown, g_tlut_shown[2], g_cat_shown[4], g_catn_shown[4], g_rdpc_shown[4], g_rdpcyc_shown[4], g_sprp_shown[4], g_hdr_shown, g_logic_shown[8], g_path_shown[3];   /* overlay, per frame: RDP wait, N64 drawing calls (us), how many */
static int update_window_now(SDL_Window *w);
extern void n64_rdp_sync_c(void);   /* Rasterizer_N64.cpp: the RDP done with the views */
int SDL_UpdateWindowSurface(SDL_Window *w)
{
    return update_window_now(w);
}
#if N64_DEBUG_OVERLAY
/* the debug overlay: drawn on the game's picture before it's copied, when
 * there is one (cached memory: the text's pixel writes to the framebuffer
 * itself, uncached, cost ~10 ms a frame on the console), else on the screen */
static int g_overlay_drawn;
/* the overlay's "hit" line: see where it's printed. Measured from one drawing of the overlay to the next */
static uint32_t g_hit_shown[6];
static void hit_frame(uint32_t avg_us)
{
    extern uint32_t n64_spr_load_us, n64_snd_load_us;
    static uint32_t last_us, start_us, worst[6], was[4];
    const uint32_t now = (uint32_t) get_ticks_us();
    const uint32_t at[4] = { g_prof_total[N64_PROF_RENDER], g_prof_total[N64_PROF_LOGIC], n64_spr_load_us, n64_snd_load_us };
    if (sdl_n64_paused) { last_us = 0; memset(worst, 0, sizeof worst); return; }   /* (the numbers stay; a new 5 s after it) */
    if (last_us) {
        const uint32_t d = now - last_us;
        if (avg_us && d > avg_us + avg_us / 2) worst[1]++;
        if (d / 1000 > worst[0]) { worst[0] = d / 1000; for (int k = 0; k < 4; k++) worst[2 + k] = at[k] - was[k]; }
        if (now - start_us >= 5000000) { memcpy(g_hit_shown, worst, sizeof worst); memset(worst, 0, sizeof worst); start_us = now; }
    } else start_us = now;
    last_us = now; memcpy(was, at, sizeof was);
}
extern void n64_where_text(char *out, int size);   /* survival_n64.cpp */
/* the overlay's figures to the PC as well (send.bat log; the emulator's log in Ares), once a second:
 * all of them, also those the screen only has at ALL (some of these are only timed then) */
extern void n64_usb_where(char *out, int size);   /* survival_n64.cpp */
static char g_ov_send_buf[1000];
static int g_ov_send;   /* bytes in it, 0: not due */
static uint32_t g_ov_send_us, g_ov_send_wait;
static __attribute__((noinline)) void ov_send_begin(uint32_t now)
{
    if (g_ov_send_wait && (int32_t) (now - g_ov_send_wait) < 0) return;
    g_ov_send_wait = 0;
    char where[96]; n64_usb_where(where, sizeof where);
    g_ov_send = snprintf(g_ov_send_buf, sizeof g_ov_send_buf, "OV%d %s usb%u", g_overlay_on, where, (unsigned) g_ov_send_us);
}
static __attribute__((noinline)) void ov_line(surface_t *fb, int shown, int y, const char *line)
{
    if (shown) graphics_draw_text(fb, OV_X, OV_Y + y, line);
    if (g_ov_send && g_ov_send + strlen(line) + 5 < sizeof g_ov_send_buf) g_ov_send += sprintf(g_ov_send_buf + g_ov_send, " | %s", line);
}
static __attribute__((noinline)) void ov_send_end(void)
{
    const uint32_t t0 = (uint32_t) get_ticks_us();
    debugf("%s\n", g_ov_send_buf);
    g_ov_send = 0; g_ov_send_us = (uint32_t) get_ticks_us() - t0;
    if (usb_timedout()) g_ov_send_wait = (get_ticks_ms() + 60000) | 1;   /* (nobody reads at the other end: that took 0.1 s, not again for a minute) */
}
static void draw_overlay(surface_t *ovfb)
{
    const uint32_t n64_ov0 = (uint32_t) get_ticks_us();
    if (g_overlay_on)
    {
        /* frames per second, measured over each second */
        static uint32_t fps_start_ms, fps_frames, fps_shown;
        uint32_t now = get_ticks_ms();
        /* paused: the numbers stay as they were (the pause screen's own frames would skew them); on
         * resuming, what was counted while paused is thrown away (the numbers read 0 for a second) */
        static int ov_discard;
        if (g_overlay_on >= 2) samp_start();
        if (sdl_n64_paused) { fps_frames = 0; fps_start_ms = now; ov_discard = 1; }
        else fps_frames++;
        if (!sdl_n64_paused && (ov_discard || now - fps_start_ms >= 1000)) {
            if (ov_discard) { fps_frames = 0x40000000; samp_reset(); }   /* (every average comes out 0) */
            else { fps_shown = fps_frames * 10000 / (now - fps_start_ms);   /* tenths */ ov_send_begin(now); }
            ov_discard = 0;
            g_io_shown[0] = g_io_calls; g_io_shown[1] = g_io_bytes / 1024; g_io_shown[2] = g_io_fetches;
            memcpy(g_io_top_shown, g_io_top, sizeof g_io_top_shown);
            g_io_calls = g_io_bytes = g_io_fetches = g_io_top_bytes = 0; g_io_top[0] = 0; g_io_epoch++;
            g_snd_shown[0] = g_snd_loads; g_snd_shown[1] = g_snd_evicts; g_snd_last_shown = g_snd_last;
            g_snd_loads = g_snd_evicts = 0;
            for (int i = 0; i < N64_PROF_COUNT; i++) {        /* average per frame, in microseconds */
                g_prof_shown[i] = g_prof[i] / fps_frames;
                g_prof[i] = 0;
            }
            { extern uint32_t n64_rdp_wait_us, n64_rast_us, n64_rast_n;
              g_rdp_wait_shown = n64_rdp_wait_us / fps_frames; n64_rdp_wait_us = 0;
              g_rast_shown = n64_rast_us / fps_frames; g_rast_n_shown = n64_rast_n / fps_frames; n64_rast_us = n64_rast_n = 0;
              extern uint32_t n64_stage_us[8], n64_tlut_us, n64_tlut_n, n64_view_us, n64_prev_us, n64_post_us;
              g_view_shown = n64_view_us / fps_frames; g_pre_shown = n64_prev_us / fps_frames; g_post_shown = n64_post_us / fps_frames;
              n64_view_us = n64_prev_us = n64_post_us = 0;
              extern uint32_t n64_mix_us; g_mix_shown = n64_mix_us / fps_frames; n64_mix_us = 0;
              extern uint32_t n64_vis_us[5], n64_vis_n[2];
              for (int k = 0; k < 5; k++) { g_vis_shown[k] = n64_vis_us[k] / fps_frames; n64_vis_us[k] = 0; }
              for (int k = 0; k < 2; k++) { g_visn_shown[k] = n64_vis_n[k] / fps_frames; n64_vis_n[k] = 0; }
              extern uint32_t n64_spr_used[3];
              for (int k = 0; k < 3; k++) { g_spr_shown[k] = n64_spr_used[k] / fps_frames; n64_spr_used[k] = 0; }
              extern uint32_t n64_fog_strips; g_fogstrips_shown = n64_fog_strips / fps_frames; n64_fog_strips = 0;
              extern uint32_t n64_spr_win[2];
              for (int k = 0; k < 2; k++) { g_sprwin_shown[k] = n64_spr_win[k] / fps_frames; n64_spr_win[k] = 0; }
              extern uint32_t n64_cat_us[4], n64_cat_n[4];
              extern uint32_t n64_rr_us[6];
              for (int k = 0; k < 6; k++) { g_rr_shown[k] = n64_rr_us[k] / fps_frames; n64_rr_us[k] = 0; }
              extern uint32_t n64_logic_us[8];
              for (int k = 0; k < 8; k++) { g_logic_shown[k] = n64_logic_us[k] / fps_frames; n64_logic_us[k] = 0; }
              extern uint32_t n64_path_calls, n64_path_full, n64_flood_nodes;
              g_path_shown[0] = n64_path_calls / fps_frames; g_path_shown[1] = n64_path_full / fps_frames; g_path_shown[2] = n64_flood_nodes / fps_frames;
              n64_path_calls = n64_path_full = n64_flood_nodes = 0;
              { extern uint32_t n64_spr_us[4]; for (int k = 0; k < 4; k++) { g_sprp_shown[k] = n64_spr_us[k] / fps_frames; n64_spr_us[k] = 0; } }
              extern uint32_t n64_rdp_cyc[4], n64_part_us[4], n64_hdr_ticks;
              { extern uint32_t n64_post_part[8]; for (int k = 0; k < 4; k++) { g_postp_shown[k] = n64_post_part[k] / fps_frames; n64_post_part[k] = 0; g_pp_shown[k] = g_pp[k] / fps_frames; g_pp[k] = 0; }
                for (int k = 0; k < 2; k++) { g_hudp_shown[k] = g_hudp[k] / fps_frames; g_hudp[k] = 0; } }
              for (int k = 0; k < 2; k++) { g_rdp_copy_shown[k] = (uint32_t) ((uint64_t) g_rdp_copy_cyc[k] * 2 / 125 / fps_frames); g_rdp_copy_cyc[k] = 0; }
              for (int k = 0; k < 4; k++) { g_rdpc_shown[k] = n64_part_us[k] / fps_frames; g_rdpcyc_shown[k] = (uint32_t) ((uint64_t) n64_rdp_cyc[k] * 2 / 125 / fps_frames); n64_part_us[k] = 0; n64_rdp_cyc[k] = 0; }   /* (cycles at 62.5 MHz to us) */
              g_hdr_shown = (uint32_t) ((uint64_t) n64_hdr_ticks * 8 / 375 / fps_frames); n64_hdr_ticks = 0;   /* (the CPU count register: 46.875 MHz) */
              for (int k = 0; k < 4; k++) { g_cat_shown[k] = n64_cat_us[k] / fps_frames; g_catn_shown[k] = n64_cat_n[k] / fps_frames; n64_cat_us[k] = n64_cat_n[k] = 0; }
              for (int k = 0; k < 8; k++) { g_stage_shown[k] = n64_stage_us[k] / fps_frames; n64_stage_us[k] = 0; }
              g_tlut_shown[0] = n64_tlut_us / fps_frames; g_tlut_shown[1] = n64_tlut_n / fps_frames; n64_tlut_us = n64_tlut_n = 0; }
            fps_frames = 0; fps_start_ms = now;
        }
        hit_frame(fps_shown ? 10000000 / fps_shown : 0);
        heap_stats_t hs; sys_get_heap_stats(&hs);
        char line[48];
        /* fps, free memory */
        extern int n64_draw_queue;   /* (tagged when not the normal way: the draw tests above) */
        extern int n64_spr_cull, n64_mode_blocks, n64_spr_strips, n64_vis_place, n64_new_loads, n64_fog_black, n64_long_cut, n64_vis_openings, n64_sort_once, n64_dq_old, n64_walk_new;
        const char *dtag = !n64_wall_rsp ? " OLD" : !n64_draw_queue ? " NQ" : !n64_spr_cull ? " NC" : !n64_mode_blocks ? " NB" : !n64_spr_strips ? " OS" : !n64_vis_place ? " VO" : n64_vis_place == 2 ? " VB" : !n64_new_loads ? " OL" : n64_old_exit ? " OX" : n64_fog_black ? " BF" : n64_old_sky ? " SK" : !n64_long_cut ? " LF" : !n64_vis_openings ? " RY" : !n64_hud_rdp ? " HC" : !n64_sort_once ? " SO" : !n64_cache_all ? " CO" : n64_dq_old == 1 ? " OQ" : !n64_walk_new ? " WO" : "";
        char fogs[16] = "";   /* (surfaces a frame the fog's cuts added, all views together) */
        if (g_fogstrips_shown) snprintf(fogs, sizeof fogs, " fog+%u", (unsigned) g_fogstrips_shown);
        if (g_overlay_on == 1) snprintf(line, sizeof line, "%u.%ufps %dK free%s%s", (unsigned)(fps_shown / 10), (unsigned)(fps_shown % 10), hs.free / 1024, dtag, fogs);
        else snprintf(line, sizeof line, "%u.%ufps %dK%s%s", (unsigned)(fps_shown / 10), (unsigned)(fps_shown % 10), hs.free / 1024, dtag, fogs);
        graphics_set_color(graphics_make_color(255, 255, 0, 255), graphics_make_color(0, 0, 0, 255));
        ov_line(ovfb, 1, 0, line);
        if (g_overlay_on == 1) { n64_where_text(line, sizeof line); if (*line) graphics_draw_text(ovfb, OV_X, OV_Y + 10, line); }   /* (speed test: where player 1 stands) */
        /* ms per frame: Render, Logic (monsters, physics), Audio mixing, Present (copy and flip) */
        #define MS10(i) (unsigned)(g_prof_shown[i] / 100)
        snprintf(line, sizeof line, "R%u.%u L%u.%u A%u.%u P%u.%u",
                 MS10(0) / 10, MS10(0) % 10, MS10(1) / 10, MS10(1) % 10,
                 MS10(2) / 10, MS10(2) % 10, MS10(3) / 10, MS10(3) % 10);
        #undef MS10
        ov_line(ovfb, g_overlay_on >= 2, 10, line);
        /* inside R (ms): visibility, objects, the tree walk (drawing included),
         * the drawing itself, and the wait for the RDP after the views */
        #define US10(v) (unsigned)((v) / 1000), (unsigned)((v) / 100 % 10)
        snprintf(line, sizeof line, "v%u.%u o%u.%u t%u.%u d%u.%u w%u.%u",
                 US10(g_stage_shown[0]), US10(g_stage_shown[2]), US10(g_stage_shown[3]),
                 US10(g_rast_shown), US10(g_post_shown));
        ov_line(ovfb, g_overlay_on >= 2, 20, line);
        /* the drawing by kind (ms/count): walls, floors+ceilings, sky, sprites */
        snprintf(line, sizeof line, "W%u.%u/%u F%u.%u/%u S%u.%u/%u O%u.%u/%u",
                 US10(g_cat_shown[0]), (unsigned)g_catn_shown[0], US10(g_cat_shown[1]), (unsigned)g_catn_shown[1],
                 US10(g_cat_shown[2]), (unsigned)g_catn_shown[2], US10(g_cat_shown[3]), (unsigned)g_catn_shown[3]);
        #undef US10
        ov_line(ovfb, g_overlay_on >= 2, 30, line);
        /* streamed sprites per frame by the copy drawn: full size, halved (in RAM), quarter; all
         * sprite draws whose window misses the sprite (cut), and that repeat the one before (rep) */
        { snprintf(line, sizeof line, "spr F%u H%u Q%u cut%u rep%u", (unsigned)g_spr_shown[0], (unsigned)g_spr_shown[1],
                   (unsigned)g_spr_shown[2], (unsigned)g_sprwin_shown[0], (unsigned)g_sprwin_shown[1]);
          ov_line(ovfb, g_overlay_on >= 2, 40, line); }
        /* the visibility pass, ms a frame: setup, casting rays (r: all of it,
         * n: following them through polygons, c: clipping), the rest; rays and
         * polygons a frame */
        { const uint32_t rest = g_vis_shown[4] > g_vis_shown[0] + g_vis_shown[1] ? g_vis_shown[4] - g_vis_shown[0] - g_vis_shown[1] : 0;
          #define VUS(v) (unsigned)((v) / 1000), (unsigned)((v) / 100 % 10)
          snprintf(line, sizeof line, "vis r%u.%u n%u.%u c%u.%u x%u.%u %u/%u",   /* (setup, always ~0.1, left out: the line fits the safe zone) */
                   VUS(g_vis_shown[1]), VUS(g_vis_shown[2]), VUS(g_vis_shown[3]), VUS(rest),
                   (unsigned)g_visn_shown[0], (unsigned)g_visn_shown[1]);
          #undef VUS
          ov_line(ovfb, g_overlay_on >= 2, 50, line); }
        /* walls and floors, ms a frame: setup (corner maths), mode + texture and
         * colour table, triangles, glow pass; colour tables made (ms/count), h the RSP walls' header (inside s)
         * (the RDP's own counters are kept in g_rdpcyc_shown: Ares doesn't run them) */
        #define US10(v) (unsigned)((v) / 1000), (unsigned)((v) / 100 % 10)
        if (n64_wall_rsp)   /* (h in place of the colour tables: both don't fit) */
            snprintf(line, sizeof line, "prt s%u.%u m%u.%u t%u.%u g%u.%u h%u.%u",
                     US10(g_rdpc_shown[0]), US10(g_rdpc_shown[1]), US10(g_rdpc_shown[2]), US10(g_rdpc_shown[3]), US10(g_hdr_shown));
        else
            snprintf(line, sizeof line, "prt s%u.%u m%u.%u t%u.%u g%u.%u tl%u.%u/%u",
                     US10(g_rdpc_shown[0]), US10(g_rdpc_shown[1]), US10(g_rdpc_shown[2]), US10(g_rdpc_shown[3]),
                     US10(g_tlut_shown[0]), (unsigned)g_tlut_shown[1]);
        #undef US10
        ov_line(ovfb, g_overlay_on >= 2, 60, line);
        /* sprites, ms a frame: finding them (copy, texture), colour tables,
         * glow tables, strips (texture loads and rectangles) */
        #define US10(v) (unsigned)((v) / 1000), (unsigned)((v) / 100 % 10)
        snprintf(line, sizeof line, "sp f%u.%u c%u.%u g%u.%u s%u.%u",
                 US10(g_sprp_shown[0]), US10(g_sprp_shown[1]), US10(g_sprp_shown[2]), US10(g_sprp_shown[3]));
        #undef US10
        ov_line(ovfb, g_overlay_on >= 2, 70, line);
        /* the RDP's own counters (real hardware only: Ares leaves them at 0),
         * ms a frame: k its clock, c reading commands, p drawing pixels, t
         * loading textures. k well above the rest: the RDP waits for commands,
         * so the RSP (or the CPU) is what's behind */
        #define US10(v) (unsigned)((v) / 1000), (unsigned)((v) / 100 % 10)
        snprintf(line, sizeof line, "rdp k%u.%u c%u.%u p%u.%u t%u.%u",
                 US10(g_rdpcyc_shown[0]), US10(g_rdpcyc_shown[1]), US10(g_rdpcyc_shown[2]), US10(g_rdpcyc_shown[3]));
        ov_line(ovfb, g_overlay_on >= 2, 80, line);
        /* the tree walk outside the drawing calls, ms a frame: c clipping, f floors/ceilings (corner
         * transform, projection, setting up the polygon), w walls (the same), o objects (sprite
         * set-up), n the node loop (building each node's surfaces and windows), r the tree walk's
         * remainder (t - d - all of those: the loop over nodes, timer cost), z the rest of R outside
         * v, t and o (sorting, setting up the rasterizer, clearing the frame, the weapon, the end) */
        { const uint32_t ftot = g_rr_shown[0], wtot = g_rr_shown[1], otot = g_rr_shown[2], cf = g_rr_shown[3], cw = g_rr_shown[4], ntot = g_rr_shown[5];
          const uint32_t nn = ntot > ftot + wtot + otot ? ntot - ftot - wtot - otot : 0;
          const uint32_t tt = g_stage_shown[3] > g_rast_shown ? g_stage_shown[3] - g_rast_shown : 0;
          const uint32_t rr = tt > ntot ? tt - ntot : 0;
          const uint32_t zz = g_stage_shown[1] + g_stage_shown[4] + g_stage_shown[5] + g_stage_shown[6] + g_stage_shown[7];
          snprintf(line, sizeof line, "rr c%u.%u f%u.%u w%u.%u o%u.%u n%u.%u z%u.%u",   /* (r left out: it reads 0.0, and the line has to fit) */
                   US10(cf + cw), US10(ftot > cf ? ftot - cf : 0), US10(wtot > cw ? wtot - cw : 0), US10(otot), US10(nn), US10(zz));
          (void) rr;
          ov_line(ovfb, g_overlay_on >= 2, 90, line); }
        /* after the view (ms): sync + crosshairs, text, HUD/terminal, the present; inside the present:
         * waiting for the last frame (its flip and this overlay included), the HUD, the copy; drawing this overlay */
        snprintf(line, sizeof line, "pst s%u.%u t%u.%u h%u.%u u%u.%u",
                 US10(g_postp_shown[0]), US10(g_postp_shown[1]), US10(g_postp_shown[2]), US10(g_postp_shown[3]));
        ov_line(ovfb, g_overlay_on >= 2, 100, line);
        snprintf(line, sizeof line, "prs w%u.%u h%u.%u c%u.%u o%u.%u",
                 US10(g_pp_shown[0]), US10(g_pp_shown[1]), US10(g_pp_shown[2]), US10(g_pp_shown[3]));
        ov_line(ovfb, g_overlay_on >= 2, 110, line);
        /* stutter: the longest frame of the last full 5 seconds (ms), how many took over 1.5 times the
         * average, and in that longest one: render, logic, sprites read in, sounds loaded (partly inside R and L) */
        snprintf(line, sizeof line, "hit %u x%u R%u L%u sp%u.%u sn%u", (unsigned)g_hit_shown[0], (unsigned)g_hit_shown[1],
                 (unsigned)(g_hit_shown[2] / 1000), (unsigned)(g_hit_shown[3] / 1000), US10(g_hit_shown[4]), (unsigned)(g_hit_shown[5] / 1000));
        ov_line(ovfb, 1, g_overlay_on >= 2 ? 120 : 20, line);
        if (g_overlay_on >= 2 && g_samp && g_samp_n) {   /* the profiler's busiest code: address (less 0x80), tenths of a percent */
            int top[12]; uint32_t topc[12]; int nt = 0;
            for (int b = 0; b < g_samp_buckets; b++) {
                const uint32_t c = g_samp[b];
                if (!c || (nt == 12 && c <= topc[11])) continue;
                int k = nt < 12 ? nt++ : 11;
                while (k > 0 && topc[k - 1] < c) { top[k] = top[k - 1]; topc[k] = topc[k - 1]; k--; }
                top[k] = b; topc[k] = c;
            }
            snprintf(line, sizeof line, "pc %lu samples", (unsigned long) g_samp_n);
            ov_line(ovfb, 1, 130, line);
            for (int r = 0; r < 4; r++) {
                char *q = line; *q = 0;
                for (int c = 0; c < 3; c++) {
                    const int k = r * 3 + c;
                    if (k >= nt) break;
                    const uint32_t a = ((uint32_t) __text_start + ((uint32_t) top[k] << PROF_SHIFT)) & 0xFFFFFF;
                    q += sprintf(q, "%06lx:%-3lu ", (unsigned long) a, (unsigned long) (topc[k] * 1000 / g_samp_n));
                }
                ov_line(ovfb, 1, 140 + r * 10, line);
            }
            if (g_samp_ra && g_samp_lib) {   /* memset/memcpy/strncpy's callers: address, tenths of a percent of all samples */
                int tb[3] = { -1, -1, -1 }; uint32_t tc[3] = { 0, 0, 0 };
                for (int b = 0; b < g_samp_buckets; b++) {
                    const uint32_t c = g_samp_ra[b];
                    if (c <= tc[2]) continue;
                    int k = 2;
                    while (k > 0 && tc[k - 1] < c) { tb[k] = tb[k - 1]; tc[k] = tc[k - 1]; k--; }
                    tb[k] = b; tc[k] = c;
                }
                char *q = line; q += sprintf(q, "lib<");
                for (int k = 0; k < 3 && tb[k] >= 0; k++)
                    q += sprintf(q, "%06lx:%lu ", (unsigned long) (((uint32_t) __text_start + ((uint32_t) tb[k] << PROF_SHIFT)) & 0xFFFFFF), (unsigned long) (tc[k] * 1000 / g_samp_n));
                ov_line(ovfb, 1, 180, line);
            }
        }
        #undef US10
        /* cartridge I/O per second: read calls, KB, fetches from the cartridge, busiest file */
        snprintf(line, sizeof line, "io/s %u rd %uK %u dma %s", (unsigned)g_io_shown[0], (unsigned)g_io_shown[1],
                 (unsigned)g_io_shown[2], g_io_top_shown);
        if (N64_OVERLAY_DETAIL) graphics_draw_text(ovfb, OV_X, OV_Y + 20, line);
        snprintf(line, sizeof line, "snd/s %u loads %u evict last #%d", (unsigned)g_snd_shown[0], (unsigned)g_snd_shown[1], g_snd_last_shown);
        if (N64_OVERLAY_DETAIL) graphics_draw_text(ovfb, OV_X, OV_Y + 30, line);
        if (N64_OVERLAY_DETAIL && g_gap_ms) {   /* worst frame gap in the last 5 s: total, then R L A P I and other, in ms */
            snprintf(line, sizeof line, "gap%u R%u L%u A%u P%u I%u D%u F%u M%u o%u", (unsigned)g_gap_ms,
                     (unsigned)g_gap_split[0], (unsigned)g_gap_split[1],
                     (unsigned)g_gap_split[N64_PROF_AUDIO], (unsigned)g_gap_split[N64_PROF_PRESENT], (unsigned)g_gap_split[N64_PROF_IO],
                     (unsigned)g_gap_split[N64_PROF_DECODE], (unsigned)g_gap_split[N64_PROF_FADE], (unsigned)g_gap_split[N64_PROF_MUSIC],
                     (unsigned)g_gap_split[N64_PROF_COUNT]);
            graphics_draw_text(ovfb, OV_X, OV_Y + 40, line);
            {   /* the slowest input event (SDL type, hex) and sound load (index) lately */
                char sl[40]; snprintf(sl, sizeof sl, "slow ev %lx %lums snd #%ld %lums", (unsigned long)n64_slow_event[0], (unsigned long)n64_slow_event[1],
                                     (long)(int32_t)n64_slow_sound[0], (unsigned long)n64_slow_sound[1]);
                graphics_draw_text(ovfb, OV_X, OV_Y + 70, sl);
            }
            {   /* the markers, on two rows */
                char a[40]; snprintf(a, sizeof a, "%.38s", g_gap_marks);
                graphics_draw_text(ovfb, OV_X, OV_Y + 50, a);
                if (strlen(g_gap_marks) > 38) graphics_draw_text(ovfb, OV_X, OV_Y + 60, g_gap_marks + 38);
            }
        }
    }
    if (g_ov_send) ov_send_end();
    g_pp[3] += (uint32_t) get_ticks_us() - n64_ov0;
}
#endif
static int g_fb_shown;   /* the RDP shows this one by itself (SDL_RenderCopy): nothing more goes on it */
static void show_drawn(void *fb) { display_show(fb); }   /* (from the RDP's interrupt) */
static int update_window_now(SDL_Window *w)
{
    if (!w || !w->surface) return -1;
    if (!g_fb) return 0;   /* nothing drawn since the last present */
    g_frames++;
    alive();
    if (g_fb_shown) {
        g_fb_shown = g_status_drawn = g_lvl_open = g_mem_open = g_wcmp_open = 0;
#if N64_DEBUG_OVERLAY
        g_overlay_drawn = 0;
#endif
        g_fb = NULL;
        w->surface->pixels = NULL;
        audio_pump();
        return 0;
    }
    if (!g_status_drawn && sdl_n64_in_game) draw_status(g_fb);   /* (drawn on the game's picture already, when it was copied) */
    g_status_drawn = 0;
    draw_queued_text(g_fb);
    if (sdl_n64_paused) { if (g_wcmp_open) draw_wall_cmp(g_fb); else if (g_mem_open) draw_mem_report(g_fb); else if (g_lvl_open) draw_level_select(g_fb); else draw_pause_menu(g_fb); }
    else g_lvl_open = g_mem_open = g_wcmp_open = 0;
#if N64_DEBUG_OVERLAY
    if (!g_overlay_drawn) draw_overlay(g_fb);
    g_overlay_drawn = 0;
#endif
    display_show(g_fb);
    g_fb = NULL;
    w->surface->pixels = NULL;
    audio_pump();   /* menus and fades present frames from long, blocking sequences */
    return 0;
}

SDL_Renderer *SDL_CreateRenderer(SDL_Window *w, int i, Uint32 f)
{ (void)i; (void)f; g_renderer.win = w; g_renderer.lw = g_display_w; g_renderer.lh = g_display_h; return &g_renderer; }
void SDL_DestroyRenderer(SDL_Renderer *r) { (void)r; }
int SDL_RenderSetLogicalSize(SDL_Renderer *r, int w, int h) { r->lw = w; r->lh = h; return 0; }
void SDL_RenderGetLogicalSize(SDL_Renderer *r, int *w, int *h) { if (w) *w = r->lw; if (h) *h = r->lh; }
int SDL_GetRendererOutputSize(SDL_Renderer *r, int *w, int *h) { (void)r; if (w) *w = g_display_w; if (h) *h = g_display_h; return 0; }
int SDL_SetRenderDrawColor(SDL_Renderer *r, Uint8 cr, Uint8 cg, Uint8 cb, Uint8 ca)
{ r->clear = SDL_MapRGBA(r->win->surface->format, cr, cg, cb, ca); return 0; }
/* (the game clears before copying its whole frame over it: on the N64 that
 * was the CPU filling the uncached framebuffer, 2.5 ms a frame for nothing.
 * The copy that follows covers it all, so it's skipped; a frame that doesn't
 * cover the screen would show the last one's edges instead of black) */
int SDL_RenderClear(SDL_Renderer *r) { (void)r; return 0; }
/* Textures normally hold a copy of the game's frame. To save RAM (a 640x480
 * 32-bit frame is 1.2 MB) a full-texture update just points at the caller's
 * pixels, which Aleph One keeps alive (it is the main_surface buffer). */
SDL_Texture *SDL_CreateTexture(SDL_Renderer *r, Uint32 pf, int access, int w, int h)
{
    (void)r;
    SDL_Texture *t = calloc(1, sizeof *t);
    /* the game's screen texture mirrors main_surface, which screen.cpp makes
     * 16-bit on the N64 (A1_SCREEN_BUFFER_FORMAT) */
    if (pf == SDL_PIXELFORMAT_ARGB8888 || pf == SDL_PIXELFORMAT_RGBA8888 || pf == SDL_PIXELFORMAT_BGRA8888)
#ifdef N64_RDP
        pf = SDL_PIXELFORMAT_RGBA5551;   /* the RDP draws main_surface in the framebuffer's format */
#else
        pf = SDL_PIXELFORMAT_RGB565;
#endif
    t->format = pf; t->access = access; t->w = w; t->h = h;
    return t;
}
void SDL_DestroyTexture(SDL_Texture *t) { if (t) { SDL_FreeSurface(t->surf); free(t); } }
int SDL_UpdateTexture(SDL_Texture *t, const SDL_Rect *rect, const void *px, int pitch)
{
    int full = !rect || (rect->x == 0 && rect->y == 0 && rect->w == t->w && rect->h == t->h);
    if (full) {
        if (!t->surf || t->surf->pixels != px || t->surf->pitch != pitch) {
            SDL_FreeSurface(t->surf);
            SDL_PixelFormat *f = SDL_AllocFormat(t->format);
            /* RGBA5551 without its alpha mask: main_surface's alpha bit isn't
             * meaningful (the RDP writes coverage there), so no blending */
            Uint32 amask = t->format == SDL_PIXELFORMAT_RGBA5551 ? 0 : f->Amask;
            t->surf = SDL_CreateRGBSurfaceFrom((void *)px, t->w, t->h, f->BitsPerPixel, pitch,
                                               f->Rmask, f->Gmask, f->Bmask, amask);
            SDL_FreeFormat(f);
        }
        return 0;
    }
    /* partial update: needs our own copy */
    if (!t->surf || (t->surf->flags & SDL_PREALLOC)) {
        SDL_FreeSurface(t->surf);
        t->surf = SDL_CreateRGBSurfaceWithFormat(0, t->w, t->h, 0, t->format);
        if (!t->surf) return -1;
    }
    int bpp = t->surf->format->BytesPerPixel;
    for (int y = 0; y < rect->h; y++)
        memcpy((Uint8 *)t->surf->pixels + (rect->y + y) * t->surf->pitch + rect->x * bpp,
               (const Uint8 *)px + y * pitch, (size_t)rect->w * bpp);
    return 0;
}
int SDL_QueryTexture(SDL_Texture *t, Uint32 *f, int *a, int *w, int *h)
{ if (f) *f = t->format; if (a) *a = t->access; if (w) *w = t->w; if (h) *h = t->h; return 0; }
/* what the CPU drew on the game's picture, out to memory (and out of the cache) */
static void pic_out(SDL_Surface *ss)
{
    if (n64_cache_all) data_cache_writeback_invalidate_all();
    else data_cache_hit_writeback_invalidate(ss->pixels, (unsigned long)ss->pitch * ss->h);
}
/* the HUD onto the picture the RDP is drawing to; returns how long it took, us (counted as the HUD's) */
static uint32_t draw_status_rdp(surface_t *to)
{
    const uint32_t t0 = (uint32_t) get_ticks_us();
    g_hud_mode = HM_NONE; g_hud_tex = NULL; g_hud_cpu_drew = 0;
    g_hud_rdp = 1;
    draw_status(to);
    g_hud_rdp = 0;
    const uint32_t took = (uint32_t) get_ticks_us() - t0;
    g_pp[1] += took;
    return took;
}
/* 4 MB draws on the picture being shown: wait until the TV is between two pictures
 * (the copy that follows, ~3 ms, then stays ahead of it all the way down), or the
 * title's fades showed the old brightness and the new one at once. Not in play:
 * it would cost up to a 60th of a second a frame */
static __attribute__((noinline)) void beam_wait(void)
{
    if (!(*(volatile uint32_t *) 0xA4400000 & 3)) return;   /* (no picture yet: the first frames after power on. The beam stands still, vi_wait_vblank never came back) */
    const uint32_t t0 = (uint32_t) get_ticks_us();
    while ((*(volatile uint32_t *) 0xA4400010 & 0x3FF) >= 0x20 && (uint32_t) get_ticks_us() - t0 < 20000) {}   /* (half lines; the picture starts at 0x25) */
}
/* 4 MB, paused: is the screen already as it should be? The one screen is on show
 * while it's drawn, so the pause menu blinked as the game's picture was copied
 * over it again and again. Nothing moves while paused: drawn again only when
 * something the menus (draw_pause_menu and the others) show has changed */
/* 4 MB: the pause menu alone, after a move in it. Put together off the screen and
 * then copied there in one go: the game's picture copied over the menu first, and
 * the menu drawn again on top, was a blink at every move. 0: no room for it */
static __attribute__((noinline)) int pause_menu_over(const surface_t *pic)
{
    const int W = PAUSE_W, H = PAUSE_H, x = (pic->width - W) / 2, y = (pic->height - H) / 2, pitch = (W * 2 + 7) & ~7;
    uint8_t *px = memalign(64, (size_t) pitch * H);   /* (64: the RDP draws on it) */
    if (!px) return 0;
    data_cache_hit_invalidate(px, (unsigned long) pitch * H);
    for (int i = 0; i < H; i++) memcpy(px + i * pitch, (const uint8_t *) pic->buffer + (y + i) * pic->stride + x * 2, W * 2);
    data_cache_hit_writeback_invalidate(px, (unsigned long) pitch * H);
    surface_t box = surface_make(px, FMT_RGBA16, W, H, pitch);
    draw_pause_menu(&box);
    data_cache_hit_writeback_invalidate(px, (unsigned long) pitch * H);   /* (the words are the CPU's) */
    surface_t *fb = display_get();
    beam_wait();
    rdpq_attach(fb, NULL);
    rdpq_set_mode_copy(false);
    rdpq_tex_blit(&box, x, y, NULL);
    rdpq_detach_wait();
    display_show(fb);
    free(px);
    return 1;
}
static __attribute__((noinline)) int paused_screen_same(const SDL_Surface *ss)
{
    static int last[22], valid;
    if (!n64_low_ram || !sdl_n64_in_game || !sdl_n64_paused || sdl_n64_terminal_open) { valid = 0; return 0; }
    extern int n64_aa, n64_fog;
    const int now[22] = { g_pause_sel, sdl_n64_pause_owner, g_debug_open, g_wcmp_open, g_mem_open, g_lvl_open, g_lvl_sel, g_lvl_top,
        n64_cheat_god, n64_cheat_kill, n64_wireframe, n64_aa, g_overlay_on, n64_fog, g_dtest_sel, g_dtest_ext,
        (int) n64_view_crc, (int) g_exit_ms, n64_wallcmp.state, n64_wallcmp.kind, n64_dpad_move | n64_look_inverted << 4 | g_pause_controls << 8, 0 };
    int same = valid && n64_hud_on_pic && !g_ntexts && !memcmp(last, now, sizeof now);   /* (HUD not on it: a newly drawn picture) */
    if (!same && valid && n64_hud_on_pic && !g_ntexts && !g_debug_open && !g_wcmp_open && !g_mem_open && !g_lvl_open &&
        !memcmp(last + 1, now + 1, 19 * sizeof now[0])) {   /* (only the row chosen, or CONTROLS: the first and the last) */
        const surface_t pic = surface_make(ss->pixels, FMT_RGBA16, ss->w, ss->h, ss->pitch);
        same = pause_menu_over(&pic);
    }
    memcpy(last, now, sizeof now);
    valid = !g_ntexts;   /* (a message goes away by itself: drawn again after it) */
    return same;
}
int SDL_RenderCopy(SDL_Renderer *r, SDL_Texture *t, const SDL_Rect *src, const SDL_Rect *dst)
{
    if (!t || !t->surf) return 0;
    unsigned pt, pin; n64_prof_begin(&pt, &pin);
    SDL_Rect d = dst ? *dst : (SDL_Rect){ 0, 0, r->lw, r->lh };
    if (r->lw != g_display_w || r->lh != g_display_h) {   /* logical size → display size */
        d.x = d.x * g_display_w / r->lw; d.w = d.w * g_display_w / r->lw;
        d.y = d.y * g_display_h / r->lh; d.h = d.h * g_display_h / r->lh;
    }
    /* the common case, the game's 320x240 16-bit frame onto the whole screen:
     * the RDP copies it (copy mode, a few pixels a clock) instead of the CPU */
    SDL_Surface *ss = t->surf;
    if (!src && ss->format->BytesPerPixel == 2 && ss->w == g_display_w && ss->h == g_display_h &&
        d.x == 0 && d.y == 0 && d.w == g_display_w && d.h == g_display_h &&
        ((uintptr_t)ss->pixels & 7) == 0 && (ss->pitch & 7) == 0) {
        if (g_menu_hires && !sdl_n64_in_game && !g_fb) {   /* a still menu picture while the 640x480 screen is up: doubled (no switching back and forth) */
            spin_forget();
            g_fb = display_get();
            r->win->surface->pixels = g_fb->buffer; r->win->surface->pitch = g_fb->stride;
            data_cache_hit_writeback(ss->pixels, (unsigned long)ss->pitch * ss->h);
            surface_t still = surface_make(ss->pixels, FMT_RGBA16, ss->w, ss->h, ss->pitch);
            rdpq_attach(g_fb, NULL);
            rdpq_set_mode_standard(); rdpq_mode_combiner(RDPQ_COMBINER_TEX);
            rdpq_tex_blit(&still, 0, 0, &(rdpq_blitparms_t){ .scale_x = 2, .scale_y = 2 });
            rdpq_detach_wait();
            n64_prof_end(N64_PROF_PRESENT, pt, pin);
            return 0;
        }
        if (!g_fb && paused_screen_same(ss)) {   /* (no frame begun: SDL_RenderPresent has nothing to show) */
            alive();
            audio_pump();
            n64_prof_end(N64_PROF_PRESENT, pt, pin);
            return 0;
        }
        g_frame_pic = ss->pixels;
        /* nothing for the CPU to draw on this one: the RDP finishes the view, copies it, draws the
         * HUD and shows it, all by itself (n64_view_sent, Rasterizer_N64.cpp) */
        const int alone = n64_frame_open && n64_hud_rdp && !g_overlay_on && !g_ntexts && sdl_n64_in_game && !sdl_n64_paused && !sdl_n64_terminal_open;
        if (!alone) n64_rdp_sync_c();
        uint32_t n64_pp = (uint32_t) get_ticks_us();
        window_target(r->win);   /* waits for a free framebuffer */
        { const uint32_t now = (uint32_t) get_ticks_us(); g_pp[0] += now - n64_pp; n64_pp = now; }
        int by_rdp = 0;
        if (!sdl_n64_in_game) n64_hud_on_pic = 0;
        if (sdl_n64_in_game) {
            /* the HUD onto the game's picture before it's copied: that's cached
             * memory, where the HUD's blending (read, mix, write each pixel) is
             * quick; on the framebuffer afterwards every read went to RAM */
            surface_t pic = surface_make(ss->pixels, FMT_RGBA16, ss->w, ss->h, ss->pitch);
            /* (paused, the same picture is shown again and again, interface.cpp: the HUD's on
             * it already, and its see-through parts, blended again each time, went solid) */
            const int is_on = n64_hud_on_pic && sdl_n64_paused && !sdl_n64_terminal_open;
            by_rdp = n64_hud_rdp && !is_on;   /* (below, with the copy) */
            if (!is_on && !by_rdp) draw_status(&pic);
            n64_hud_on_pic = !by_rdp || n64_low_ram;   /* (8 MB: it goes on the screen, the picture stays without it) */
            g_status_drawn = 1;
#if N64_DEBUG_OVERLAY
            if (!sdl_n64_paused) { draw_overlay(&pic); g_overlay_drawn = 1; }   /* (paused: over the pause menu, as before) */
#endif
        }
        { const uint32_t now = (uint32_t) get_ticks_us(); g_pp[1] += now - n64_pp; n64_pp = now; }
        surface_t from = surface_make(ss->pixels, FMT_RGBA16, ss->w, ss->h, ss->pitch);
        if (by_rdp && n64_low_ram) {
            /* (and out of the cache: the RDP is about to change it) */
            pic_out(ss);
            rdpq_attach(&from, NULL);
            n64_pp += draw_status_rdp(&from);
            rdpq_detach();
            if (g_hud_cpu_drew) { rspq_wait(); pic_out(ss); }
        } else pic_out(ss);   /* anything the CPU drew */
        if (n64_low_ram && !sdl_n64_in_game) beam_wait();
        rdpq_attach(g_fb, NULL);
        rdpq_set_mode_copy(false);
        rdpq_tex_blit(&from, 0, 0, NULL);
        if (by_rdp && !n64_low_ram) {
            rspq_flush();   /* the copy starts now, and the HUD is worked out meanwhile */
            n64_pp += draw_status_rdp(g_fb);
        }
        if (alone) { rdpq_detach_cb(show_drawn, g_fb); g_fb_shown = 1; }
        else rdpq_detach_wait();      /* the CPU draws text on top next */
        g_pp[2] += (uint32_t) get_ticks_us() - n64_pp;
        if (!alone) {   /* the overlay: the copy's own share of the RDP's counters (then cleared, so
                                 * Rasterizer_N64.cpp's reading at the next frame's end is the views alone) */
            volatile uint32_t *dpc = (volatile uint32_t *) 0xA4100000;
            g_rdp_copy_cyc[0] += dpc[4] & 0xFFFFFF; g_rdp_copy_cyc[1] += dpc[6] & 0xFFFFFF;
            dpc[3] = 0x40 | 0x80 | 0x100 | 0x200;
        }
        n64_prof_end(N64_PROF_PRESENT, pt, pin);
        return 0;
    }
    int ret = SDL_BlitScaled(t->surf, src, window_target(r->win), &d);   /* waits for a free framebuffer */
    n64_prof_end(N64_PROF_PRESENT, pt, pin);
    return ret;
}
void SDL_RenderPresent(SDL_Renderer *r) { SDL_UpdateWindowSurface(r->win); }

int SDL_ShowCursor(int t) { (void)t; return 0; }
int SDL_SetRelativeMouseMode(SDL_bool e) { (void)e; return 0; }
void SDL_WarpMouseInWindow(SDL_Window *w, int x, int y) { (void)w; (void)x; (void)y; }
Uint32 SDL_GetMouseState(int *x, int *y) { if (x) *x = 0; if (y) *y = 0; return 0; }
int SDL_ShowSimpleMessageBox(Uint32 f, const char *t, const char *m, SDL_Window *w)
{ (void)f; (void)w; debugf("[%s] %s\n", t ? t : "", m ? m : ""); return 0; }

/* =========================================================== keyboard (none) */
static Uint8 g_keys[SDL_NUM_SCANCODES];
const Uint8 *SDL_GetKeyboardState(int *n) { if (n) *n = SDL_NUM_SCANCODES; return g_keys; }
SDL_Keymod SDL_GetModState(void) { return KMOD_NONE; }
void SDL_SetModState(SDL_Keymod m) { (void)m; }
SDL_Scancode SDL_GetScancodeFromKey(SDL_Keycode k) { return (k & SDLK_SCANCODE_MASK) ? (SDL_Scancode)(k & ~SDLK_SCANCODE_MASK) : SDL_SCANCODE_UNKNOWN; }
SDL_Keycode SDL_GetKeyFromScancode(SDL_Scancode sc) { return SDL_SCANCODE_TO_KEYCODE(sc); }
const char *SDL_GetScancodeName(SDL_Scancode sc) { (void)sc; return ""; }
const char *SDL_GetKeyName(SDL_Keycode k) { (void)k; return ""; }
SDL_Keycode SDL_GetKeyFromName(const char *n) { (void)n; return SDLK_UNKNOWN; }
static int g_text_input;
void SDL_StartTextInput(void) { g_text_input = 1; }
void SDL_StopTextInput(void) { g_text_input = 0; }
SDL_bool SDL_IsTextInputActive(void) { return g_text_input ? SDL_TRUE : SDL_FALSE; }

/* =========================================================== N64 pads */
/*
 * Each connected pad is one SDL game controller. Mapping:
 *   stick → left stick       C buttons → right stick (look / strafe)
 *   A, B → A, B              Z → right trigger (primary fire)
 *   L, R → shoulders         Start → Start     D-pad → D-pad
 * Aleph One's Controls dialog then binds these like any gamepad.
 */
struct SDL_Joystick { int port; };
struct SDL_GameController { SDL_Joystick joy; };
static struct SDL_GameController g_ctrl[JOYPAD_PORT_COUNT];
static Sint16 g_axis[JOYPAD_PORT_COUNT][SDL_CONTROLLER_AXIS_MAX];
static Uint8  g_btn[JOYPAD_PORT_COUNT][SDL_CONTROLLER_BUTTON_MAX];
static int    g_connected[JOYPAD_PORT_COUNT];
static uint32_t g_pad_events;   /* controller events queued (status line) */
static int    g_ctrl_events = 1;

int SDL_NumJoysticks(void)
{
    if (!g_pads_up) { joypad_init(); g_pads_up = 1; }
    int n = 0;
    JOYPAD_PORT_FOREACH(p) if (joypad_is_connected(p)) n = p + 1;
    return n;
}
SDL_Joystick *SDL_JoystickOpen(int i) { if (i < 0 || i >= JOYPAD_PORT_COUNT) return NULL; g_ctrl[i].joy.port = i; return &g_ctrl[i].joy; }
const char *SDL_JoystickName(SDL_Joystick *j) { (void)j; return "N64 Controller"; }
SDL_JoystickID SDL_JoystickInstanceID(SDL_Joystick *j) { return j ? j->port : -1; }
SDL_JoystickGUID SDL_JoystickGetGUID(SDL_Joystick *j) { SDL_JoystickGUID g = { { 0x64 } }; if (j) g.data[1] = (Uint8)j->port; return g; }
void SDL_JoystickGetGUIDString(SDL_JoystickGUID g, char *out, int cb)
{ static const char hex[] = "0123456789abcdef"; int i = 0; for (; i < 16 && 2 * i + 2 < cb; i++) { out[2 * i] = hex[g.data[i] >> 4]; out[2 * i + 1] = hex[g.data[i] & 15]; } out[2 * i] = 0; }
SDL_bool SDL_IsGameController(int i) { return (i >= 0 && i < JOYPAD_PORT_COUNT) ? SDL_TRUE : SDL_FALSE; }
SDL_GameController *SDL_GameControllerOpen(int i) { if (!SDL_IsGameController(i)) return NULL; g_ctrl[i].joy.port = i; return &g_ctrl[i]; }
void SDL_GameControllerClose(SDL_GameController *c) { (void)c; }
SDL_Joystick *SDL_GameControllerGetJoystick(SDL_GameController *c) { return c ? &c->joy : NULL; }
int SDL_GameControllerEventState(int s) { if (s >= 0) g_ctrl_events = s; return g_ctrl_events; }
Sint16 SDL_GameControllerGetAxis(SDL_GameController *c, SDL_GameControllerAxis a) { return (c && a >= 0 && a < SDL_CONTROLLER_AXIS_MAX) ? g_axis[c->joy.port][a] : 0; }
Uint8 SDL_GameControllerGetButton(SDL_GameController *c, SDL_GameControllerButton b) { return (c && b >= 0 && b < SDL_CONTROLLER_BUTTON_MAX) ? g_btn[c->joy.port][b] : 0; }

/* =========================================================== event queue */
#define EVQ 128
static SDL_Event g_q[EVQ];
static int g_qh, g_qt;
static Uint8 g_ev_disabled[8];   /* coarse per-category disable flags, by type >> 9 */

static int ev_slot(Uint32 t) { return (int)((t >> 9) & 7); }
int SDL_PushEvent(SDL_Event *e)
{
    if (g_ev_disabled[ev_slot(e->type)]) return 0;
    int n = (g_qt + 1) % EVQ;
    if (n == g_qh) return SDL_SetError("event queue full");
    g_q[g_qt] = *e; g_qt = n;
    return 1;
}
Uint8 SDL_EventState(Uint32 type, int state)
{
    Uint8 was = g_ev_disabled[ev_slot(type)] ? SDL_DISABLE : SDL_ENABLE;
    if (state == SDL_DISABLE) g_ev_disabled[ev_slot(type)] = 1;
    else if (state == SDL_ENABLE) g_ev_disabled[ev_slot(type)] = 0;
    return was;
}

/* Analog movement: how far the stick is pushed (0-1) along the move and
 * sidestep directions; physics.cpp scales the player's top speed by these.
 * The axes themselves are reported at full deflection past a small deadzone,
 * so Aleph One (which treats movement as keys, pressed past half deflection)
 * moves at all. */
float n64_analog_forward = 1.0f, n64_analog_side = 1.0f;
int sdl_n64_map_open = 0;
int sdl_n64_terminal_open = 0;   /* set by screen.cpp: the stick pages through the terminal */
int sdl_n64_credits_open = 0;    /* set by interface.cpp: the stick sets the credits' scroll speed (no presses) */
int sdl_n64_in_game = 0;         /* set by shell.cpp: a level is being played (not menus) */
int sdl_n64_paused = 0;      /* set by interface.cpp (pause_game / resume_game) */
/* testing cheats, toggled in the pause menu: D-pad left = god mode, right = instant kill */
#ifdef N64_CHEATS
int n64_cheat_god = 1, n64_cheat_kill = 1;
#else
int n64_cheat_god = 0, n64_cheat_kill = 0;
#endif
int n64_autoaim_toggle_req;   /* L pressed in a level: vbl.cpp toggles player 1's auto-aim */
static int g_overlay_on = 0; /* debug overlay (debug menu, C-down): 0 off, 1 fps only, 2 everything */   /* set by screen.cpp: D-pad up/down zoom the map instead of looking */
#define MOVE_DEADZONE 8
#define MOVE_FULL     72
static float move_amount(int v)
{
    int a = v < 0 ? -v : v;
    if (a <= MOVE_DEADZONE) return 0.0f;
    float f = (float)(a - MOVE_DEADZONE) / (MOVE_FULL - MOVE_DEADZONE);
    return f > 1.0f ? 1.0f : f < 0.15f ? 0.15f : f;
}
static Sint16 move_axis(int v)
{
    return (Sint16)(v > MOVE_DEADZONE ? 32767 : v < -MOVE_DEADZONE ? -32767 : 0);
}

static Sint16 stick_to_axis(int v)
{
    /* turning: N64 sticks reach about ±85 (full throw taken as 80), with a
     * small dead zone and a curve, slow near the middle for fine aiming and
     * full speed at the edge: 0.25x + 0.75x³ */
    const int dz = 4;
    int m = v < 0 ? -v : v;
    if (m <= dz) return 0;
    float x = (float)(m - dz) / (float)(80 - dz);
    if (x > 1.f) x = 1.f;
    float y = x * (0.25f + 0.75f * x * x);
    int a = (int)(y * 32767.f);
    return (Sint16)(v < 0 ? -a : a);
}

static void push_axis(int port, int axis, Sint16 v)
{
    if (g_axis[port][axis] == v) return;
    g_axis[port][axis] = v;
    if (!g_ctrl_events) return;
    SDL_Event e; memset(&e, 0, sizeof e);
    e.type = SDL_CONTROLLERAXISMOTION; e.caxis.timestamp = SDL_GetTicks();
    e.caxis.which = port; e.caxis.axis = (Uint8)axis; e.caxis.value = v;
    SDL_PushEvent(&e);
}
static void push_button(int port, int btn, int down)
{
    /* paused: any button press resumes the game (shell.cpp), so only Start
     * gets through; the pause menu's own buttons (cheats, L) are read directly */
    if (sdl_n64_paused && btn != SDL_CONTROLLER_BUTTON_START) down = 0;
    if (g_btn[port][btn] == (Uint8)down) return;
    g_btn[port][btn] = (Uint8)down;
    if (!g_ctrl_events) return;
    SDL_Event e; memset(&e, 0, sizeof e);
    e.type = down ? SDL_CONTROLLERBUTTONDOWN : SDL_CONTROLLERBUTTONUP;
    e.cbutton.timestamp = SDL_GetTicks();
    e.cbutton.which = port; e.cbutton.button = (Uint8)btn; e.cbutton.state = down ? SDL_PRESSED : SDL_RELEASED;
    if (SDL_PushEvent(&e) > 0) g_pad_events++;
}

static void audio_pump(void);
/* Start held on controller 1 right now (reads the pad directly, so it works
 * during loading and fades when events aren't being processed). */
int sdl_n64_start_held(void)
{
    if (!g_pads_up) { joypad_init(); g_pads_up = 1; }
    joypad_poll();
    return joypad_is_connected(JOYPAD_PORT_1) && joypad_get_inputs(JOYPAD_PORT_1).btn.start;
}

/* status-line helper: port-1 connection, pressed buttons, controller events sent */
int sdl_n64_pad_debug(char *buf, int len)
{
    if (!g_pads_up) return snprintf(buf, len, "nopad");
    char b[16]; int n = 0;
    if (g_btn[0][SDL_CONTROLLER_BUTTON_A]) b[n++] = 'A';
    if (g_btn[0][SDL_CONTROLLER_BUTTON_B]) b[n++] = 'B';
    if (g_btn[0][SDL_CONTROLLER_BUTTON_START]) b[n++] = 'S';
    if (g_btn[0][SDL_CONTROLLER_BUTTON_DPAD_UP]) b[n++] = '^';
    if (g_btn[0][SDL_CONTROLLER_BUTTON_DPAD_DOWN]) b[n++] = 'v';
    if (g_axis[0][SDL_CONTROLLER_AXIS_LEFTX] || g_axis[0][SDL_CONTROLLER_AXIS_LEFTY]) b[n++] = '*';
    b[n] = 0;
    return snprintf(buf, len, "P1:%s %s e%u", g_connected[0] ? "on" : "off", n ? b : "-", (unsigned)g_pad_events);
}

/* co-op drop-in: bit p set when controller p+1 (2-4) presses Start during a game (shell.cpp joins it) */
int sdl_n64_p2_join_request = 0;
/* a controller's state for co-op: 1 if connected; buttons as N64_PAD_* bits,
 * stick -85..85 (up is positive) */
enum { N64_PAD_A = 1, N64_PAD_B = 2, N64_PAD_Z = 4, N64_PAD_START = 8, N64_PAD_DU = 16, N64_PAD_DD = 32,
       N64_PAD_DL = 64, N64_PAD_DR = 128, N64_PAD_L = 256, N64_PAD_R = 512, N64_PAD_CU = 1024,
       N64_PAD_CD = 2048, N64_PAD_CL = 4096, N64_PAD_CR = 8192 };
/* D-PAD MOVEMENT (each controller's own choice: the pause menu, versus' lobby):
 * the left hand on the D-pad, the right on the stick. While playing, the D-pad
 * moves and sidesteps, the stick turns and looks up and down, the C buttons
 * are the map's (the D-pad's jobs), Z fires, L is the alternate fire and R
 * switches auto-aim. Everything after this reads the pad as always, but for
 * the look, which is the stick's own amount (sdl_n64_stick_look) */
static int8_t g_stick_look[4];
extern int n64_port_in_terminal(int port);   /* Misc/vbl.cpp */
static __attribute__((noinline)) joypad_inputs_t pad_mirrored(int port, joypad_inputs_t in)
{
    const joypad_buttons_t b = in.btn;
    in.stick_x = in.stick_x < -127 ? 127 : -in.stick_x;
    in.btn.c_left = b.c_right; in.btn.c_right = b.c_left;
    (void) port;   /* (the triggers stay as they are: the held weapons aren't turned) */
    return in;
}
static joypad_inputs_t pad_scheme(int port, joypad_inputs_t in)
{
    if (port < 0 || port > 3) return in;
    g_stick_look[port] = 0;
    if (!sdl_n64_in_game || sdl_n64_paused || (port == 0 ? sdl_n64_terminal_open : n64_port_in_terminal(port))) return in;
    const int mirror = n64_mirror_on(), invert = n64_look_inverted >> port & 1;
    if (invert) { const int up = in.btn.c_up; in.btn.c_up = in.btn.c_down; in.btn.c_down = up; }   /* INVERT LOOK: C-up looks down */
    if (!(n64_dpad_move >> port & 1)) return mirror ? pad_mirrored(port, in) : in;
    const joypad_buttons_t b = in.btn;
    /* (a wider dead zone than turning's: turning mustn't tilt the view) */
    const int y = in.stick_y;
    g_stick_look[port] = (int8_t)(y > 12 ? y - 8 : y < -12 ? y + 8 : 0);
    in.stick_y = b.d_up ? 80 : b.d_down ? -80 : 0;
    in.btn.c_left = b.d_left; in.btn.c_right = b.d_right; in.btn.c_up = in.btn.c_down = 0;
    if (invert) g_stick_look[port] = -g_stick_look[port];
    in.btn.d_up = invert ? b.c_down : b.c_up; in.btn.d_down = invert ? b.c_up : b.c_down;   /* (the map's zoom: not the look) */
    in.btn.d_left = b.c_left; in.btn.d_right = b.c_right;
    in.btn.r = b.z; in.btn.z = b.l; in.btn.l = b.r;
    return mirror ? pad_mirrored(port, in) : in;
}
float sdl_n64_stick_look(int port)   /* -1..1, up is positive (0 when the C buttons look); after sdl_n64_pad_state */
{
    return (float)stick_to_axis(g_stick_look[port & 3]) / 32767.f;
}
int sdl_n64_pad_state(int port, uint32_t *buttons, int *sx, int *sy)
{
    if (!g_pads_up || port < 0 || port > 3 || !joypad_is_connected(port)) { *buttons = 0; *sx = *sy = 0; return 0; }
    const joypad_inputs_t in = pad_scheme(port, joypad_get_inputs(port));
    uint32_t b = 0;
    if (in.btn.a) b |= N64_PAD_A;       if (in.btn.b) b |= N64_PAD_B;       if (in.btn.z) b |= N64_PAD_Z;
    if (in.btn.start) b |= N64_PAD_START;
    if (in.btn.d_up) b |= N64_PAD_DU;   if (in.btn.d_down) b |= N64_PAD_DD;
    if (in.btn.d_left) b |= N64_PAD_DL; if (in.btn.d_right) b |= N64_PAD_DR;
    if (in.btn.l) b |= N64_PAD_L;       if (in.btn.r) b |= N64_PAD_R;
    if (in.btn.c_up) b |= N64_PAD_CU;   if (in.btn.c_down) b |= N64_PAD_CD;
    if (in.btn.c_left) b |= N64_PAD_CL; if (in.btn.c_right) b |= N64_PAD_CR;
    *buttons = b; *sx = in.stick_x; *sy = in.stick_y;
    return 1;
}
/* the turning curve (stick_to_axis) for co-op's player 2: -1..1 */
float sdl_n64_turn_curve(int v)
{
    return (float)stick_to_axis(v) / 32767.f;
}

static void everdrive_listen(void);
void SDL_PumpEvents(void)
{
    alive();
    audio_pump();
    if (!g_pads_up) return;
    everdrive_listen();
    joypad_poll();
    if (!sdl_n64_paused) sdl_n64_pause_owner = g_pause_sel = g_pause_controls = 0;
    JOYPAD_PORT_FOREACH(port) {
        int conn = joypad_is_connected(port);
        if (port != JOYPAD_PORT_1) {
            /* co-op: only controller 1 goes through Aleph One's input (its axes
             * are shared by every controller); controller 2 is read directly
             * (sdl_n64_pad_state), and its Start asks to join */
            g_connected[port] = conn;
            {   /* controllers 2-4 */
                static int prev_start[4], prev_pa[4], prev_pb[4], prev_step[4];
                const joypad_inputs_t pin = joypad_get_inputs(port);
                int st = conn && pin.btn.start;
                /* their own pause menu (co-op): RESUME / CONTROLS / DROP OUT, by this controller. Controller 1's Start closes it too */
                const int pa = conn && pin.btn.a, pstep = !conn ? 0 : pin.btn.d_up || pin.stick_y > 40 ? -1 : pin.btn.d_down || pin.stick_y < -40 ? 1 : 0;
                if (sdl_n64_paused && sdl_n64_pause_owner == (int) port) {
                    if (pstep && !prev_step[port]) g_pause_sel = (g_pause_sel + pstep + pause_rows()) % pause_rows();
                    if (st && !prev_start[port]) sdl_n64_pause_action = 1;
                    else if (pa && !prev_pa[port]) pause_pick(port);
                    else if (conn && pin.btn.b && !prev_pb[port]) pause_back();
                }
                prev_pb[port] = conn && pin.btn.b; prev_pa[port] = pa; prev_step[port] = pstep;
                if (st && !prev_start[port] && sdl_n64_in_game && !sdl_n64_paused) sdl_n64_p2_join_request |= 1 << port;
                prev_start[port] = st;
            }
            continue;
        }
        if (conn != g_connected[port]) {
            g_connected[port] = conn;
            SDL_Event e; memset(&e, 0, sizeof e);
            e.type = conn ? SDL_JOYDEVICEADDED : SDL_JOYDEVICEREMOVED;
            e.jdevice.which = port;
            SDL_PushEvent(&e);
        }
        if (!conn) continue;
        joypad_inputs_t in = pad_scheme(port, joypad_get_inputs(port));
        /* N64 layout, onto Aleph One's default pad bindings (preferences.cpp):
         *   stick X     turn             (RIGHTX)      stick Y   move (LEFTY)
         *   C-left/rt   sidestep left/right (LEFTX, full speed)
         *   B           tap: next weapon; hold: previous weapon (RIGHT/LEFTSHOULDER)
         *   Z           fire             (TRIGGERRIGHT) R        alternate fire (TRIGGERLEFT)
         *   A           action           (A)
         *   D-pad up/dn look up/down     (RIGHTY); with the map open, zoom in/out (DPAD_UP/DOWN)
         *   D-pad       any press opens the map; with it open, up/dn zoom, left or right (or B) closes it
         *   C-down      run / swim up    (LEFTSTICK)   C-up      overhead map (X)
         *   Start       pause            L          unused */
        /* in a terminal the stick only pages (D-pad presses, below): its
         * turn/move axes would also page and play sounds there */
        const int stick_live = !sdl_n64_terminal_open && sdl_n64_in_game;   /* menus: it steps the highlight instead */
        push_axis(port, SDL_CONTROLLER_AXIS_RIGHTX, !stick_live ? 0 : stick_to_axis(in.stick_x));
        push_axis(port, SDL_CONTROLLER_AXIS_LEFTY, stick_live ? move_axis(-in.stick_y) : 0);   /* SDL: down is positive */
        push_axis(port, SDL_CONTROLLER_AXIS_LEFTX, (Sint16)(!stick_live ? 0 : in.btn.c_left ? -32767 : in.btn.c_right ? 32767 : 0));
        if (port == 0) {
            n64_analog_forward = move_amount(in.stick_y);
            n64_analog_side = 1.0f;   /* sidestepping is on the C buttons: full speed */
        }
        /* B: a tap is the next weapon, holding it (a third of a second) the
         * previous one. Each is sent as a short press (100 ms: long enough
         * for the game's input, read 30 times a second, to see it) */
        /* a B press that left a terminal (B there: its abort key, below) isn't a weapon switch */
        static int b_from_terminal[4];
        if (port < 4) {
            if (sdl_n64_terminal_open && in.btn.b) b_from_terminal[port] = 1;
            else if (!in.btn.b) b_from_terminal[port] = 0;
        }
        static uint32_t r_down_ms[4], next_until[4], prev_until[4];
        static int r_held[4], r_used[4];
        if (port < 4) {
            const uint32_t now_ms = (uint32_t)get_ticks_ms();
            const int r_live = stick_live && !sdl_n64_paused;
            if (r_live && in.btn.b) {
                if (!r_held[port]) { r_held[port] = 1; r_used[port] = 0; r_down_ms[port] = now_ms; }
                if (port == 0 && sdl_n64_map_open) r_used[port] = 1;   /* B closes the map (below): no weapon switch */
                if (b_from_terminal[port]) r_used[port] = 1;          /* ...nor when it just left a terminal */
                else if (!r_used[port] && now_ms - r_down_ms[port] >= 333) { r_used[port] = 1; prev_until[port] = now_ms + 100; }
            } else {
                if (r_held[port] && !r_used[port] && r_live) next_until[port] = now_ms + 100;
                r_held[port] = 0;
            }
            push_button(port, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, (int32_t)(next_until[port] - now_ms) > 0);
            push_button(port, SDL_CONTROLLER_BUTTON_LEFTSHOULDER, (int32_t)(prev_until[port] - now_ms) > 0);
        }
        /* D-pad up/down look up/down only in gameplay; in menus, the map
         * and terminals they're button presses (highlight, zoom, paging) */
        const int menus = !sdl_n64_in_game;
        int look = !menus && (!sdl_n64_map_open || n64_map_over_view) && !sdl_n64_terminal_open;   /* (the overlay map: the game goes on under it) */
        /* looking up/down with the D-pad accelerates: it starts at 10% speed
         * (a tap is a small adjustment) and reaches full speed after holding
         * it for half a second (smoothly: 10% + 90% of t²) */
        static uint32_t look_since[4];
        static int look_dir[4];
        Sint16 look_v = 0;
        if (port < 4) {
            const int dir = !look ? 0 : in.btn.c_down ? 1 : in.btn.c_up ? -1 : 0;   /* C-up/down look */
            const uint32_t now_ms = (uint32_t)get_ticks_ms();
            if (dir != look_dir[port]) { look_dir[port] = dir; look_since[port] = now_ms; }
            if (dir) {
                float t = (float)(now_ms - look_since[port]) / 500.f;
                if (t > 1.f) t = 1.f;
                look_v = (Sint16)(dir * (int)(32767.f * (0.10f + 0.90f * t * t)));
            }
            if (look && g_stick_look[port]) look_v = stick_to_axis(-g_stick_look[port]);   /* (D-PAD MOVEMENT: the stick looks) */
        }
        push_axis(port, SDL_CONTROLLER_AXIS_RIGHTY, look_v);
        /* map open: D-pad up/down are Aleph One's map zoom in/out keys;
         * terminal open: they page back/forward, and so does the stick
         * (one page per push: the terminal reads presses, not the axis) */
        static int stick_page[4];
        if ((sdl_n64_terminal_open || (menus && !sdl_n64_credits_open)) && port < 4) {
            int y = in.stick_y;
            if (stick_page[port] == 0) stick_page[port] = y > 40 ? 1 : y < -40 ? -1 : 0;
            else if (y < 25 && y > -25) stick_page[port] = 0;
        } else if (port < 4) stick_page[port] = 0;
        int sp = port < 4 ? stick_page[port] : 0;
        /* in a level with that player's map closed, any D-pad press opens
         * it; that press is then held back (no zoom, no glance) until the
         * D-pad is let go */
        static int dpad_map[4];
        const int dpad = in.btn.d_up || in.btn.d_down || in.btn.d_left || in.btn.d_right;
        const int map_shut = port < 4 && !n64_player_map_open(port);
        if (port < 4) {
            if (!dpad) dpad_map[port] = 0;
            else if (!dpad_map[port] && map_shut && sdl_n64_in_game && !sdl_n64_terminal_open && !sdl_n64_paused) dpad_map[port] = 1;
        }
        const int dpad_held = port < 4 && dpad_map[port];
        push_button(port, SDL_CONTROLLER_BUTTON_DPAD_UP, ((!look || n64_map_over_view) && !dpad_held && in.btn.d_up) || sp > 0);
        push_button(port, SDL_CONTROLLER_BUTTON_DPAD_DOWN, ((!look || n64_map_over_view) && !dpad_held && in.btn.d_down) || sp < 0);
        /* R fires, Z is the alternate fire (Aleph One's primary trigger is
         * bound to the right trigger axis, the secondary to the left) */
        push_axis(port, SDL_CONTROLLER_AXIS_TRIGGERRIGHT, (Sint16)(in.btn.r ? 32767 : 0));
        push_axis(port, SDL_CONTROLLER_AXIS_TRIGGERLEFT, (Sint16)(in.btn.z ? 32767 : 0));
        push_button(port, SDL_CONTROLLER_BUTTON_A, in.btn.a);
        /* B in a terminal: leave it (the terminal's abort key); elsewhere B is
         * the weapon switch (below), and the press that left the terminal
         * isn't one */
        push_button(port, SDL_CONTROLLER_BUTTON_B, port == 0 && (sdl_n64_terminal_open || sdl_n64_credits_open) && in.btn.b);   /* (the credits: B leaves them) */
        push_button(port, SDL_CONTROLLER_BUTTON_START, in.btn.start);
        /* in a level: A (held) swims as well as being the action button
         * (player.cpp: not while it's working a door, switch or terminal),
         * D-left and D-right close the map while it's open; elsewhere the
         * D-pad is the D-pad (menus, terminals) */
        const int play = sdl_n64_in_game && !sdl_n64_terminal_open;
        /* closed, the map, the map's lines over the game, closed (players 2-4: vbl.cpp).
         * The press that changes to the lines isn't passed on (it would close it) */
        static int lr_was, lr_used;
        const int lr = in.btn.d_left || in.btn.d_right;
        if (port == 0) {
            if (!lr) lr_used = 0;
            if (map_shut && !n64_port_in_terminal(0)) n64_map_see_through &= ~1;   /* (it opens as the full map each time; a terminal only puts it away meanwhile) */
            else if (lr && !lr_was && !dpad_held && play && !sdl_n64_paused && !(n64_map_see_through & 1)) { n64_map_see_through |= 1; lr_used = 1; }
            lr_was = lr;
        }
        push_button(port, SDL_CONTROLLER_BUTTON_LEFTSTICK, look && in.btn.a);
        /* (B with the map open closes it, like D-left and D-right) */
        push_button(port, SDL_CONTROLLER_BUTTON_X, play && (dpad_held || (lr && !map_shut && !(port == 0 && lr_used)) || (port == 0 && sdl_n64_map_open && in.btn.b)));
        push_button(port, SDL_CONTROLLER_BUTTON_DPAD_LEFT, !play && !dpad_held && in.btn.d_left);
        push_button(port, SDL_CONTROLLER_BUTTON_DPAD_RIGHT, !play && in.btn.d_right);
        if (port == 0) {   /* L while paused: debug overlay on/off */
            static int prev_l, prev_cd, menu_hold;   /* menu_hold: the stick is pushed (2: since before the menu opened, nothing until let go) */
            static int prev_dl, prev_dr, prev_dd, prev_du, prev_r, prev_a, prev_b, prev_z, prev_cu, was_paused;
            if (was_paused != sdl_n64_paused) {   /* what's held as it's paused or goes on isn't a new press (D-PAD MOVEMENT's buttons change places there) */
                was_paused = sdl_n64_paused;
                prev_dl = in.btn.d_left; prev_dr = in.btn.d_right; prev_dd = in.btn.d_down; prev_du = in.btn.d_up;
                prev_cu = in.btn.c_up; prev_cd = in.btn.c_down; prev_z = in.btn.z;
                prev_r = in.btn.r; prev_a = in.btn.a; prev_b = in.btn.b; prev_l = in.btn.l;
                menu_hold = 2;
            }
            if (!sdl_n64_paused) { g_debug_open = 0; }
            /* L while paused: the debug menu (not over the level list or memory report). In no build
             * since 2026-12-31 (the user's wish); -DN64_DEBUG_MENU brings it back to look into something */
#ifdef N64_DEBUG_MENU
            if (sdl_n64_paused && !sdl_n64_pause_owner && !g_lvl_open && !g_mem_open && in.btn.l && !prev_l) g_debug_open = !g_debug_open;
#endif
            /* L in a level: auto-aim on/off (vbl.cpp); nothing in the menus */
            if (!sdl_n64_paused && sdl_n64_in_game && in.btn.l && !prev_l) n64_autoaim_toggle_req = 1;
            static int lvl_hold;
            if (sdl_n64_paused && g_lvl_open) {   /* the level list */
                const int n = n64_level_count();
                int step = 0;
                if (in.btn.d_up && !prev_du) step = -1;
                if (in.btn.d_down && !prev_dd) step = 1;
                if (in.stick_y > 40 || in.stick_y < -40) {   /* stick: a step, then repeats (by time: input is read more or less often) */
                    static uint32_t lvl_since, lvl_last;
                    const uint32_t now = get_ticks_ms();
                    if (lvl_hold == 0) { lvl_since = lvl_last = now; step = in.stick_y > 0 ? -1 : 1; }
                    else if (now - lvl_since > 350 && now - lvl_last > 90) { lvl_last = now; step = in.stick_y > 0 ? -1 : 1; }
                    lvl_hold = 1;
                } else lvl_hold = 0;
                if (step && n > 0) {
                    g_lvl_sel = (g_lvl_sel + step + n) % n;
                    if (g_lvl_sel < g_lvl_top) g_lvl_top = g_lvl_sel;
                    if (g_lvl_sel >= g_lvl_top + LVL_ROWS) g_lvl_top = g_lvl_sel - LVL_ROWS + 1;
                }
                if (in.btn.a && !prev_a && n > 0) { sdl_n64_goto_level = n64_level_number(g_lvl_sel); g_lvl_open = 0; }
                if ((in.btn.b && !prev_b) || (in.btn.r && !prev_r)) g_lvl_open = 0;
            } else if (sdl_n64_paused && !g_debug_open && !g_mem_open && !sdl_n64_pause_owner) {   /* RESUME / CONTROLS / END GAME */
                int step = 0;
                if (in.btn.d_up && !prev_du) step = -1;
                if (in.btn.d_down && !prev_dd) step = 1;
                if (in.stick_y > 40 || in.stick_y < -40) {   /* (by time, as the level list) */
                    static uint32_t menu_since, menu_last;
                    const uint32_t now = get_ticks_ms();
                    if (menu_hold == 0) { menu_since = menu_last = now; step = in.stick_y > 0 ? -1 : 1; }
                    else if (menu_hold == 1 && now - menu_since > 350 && now - menu_last > 200) { menu_last = now; step = in.stick_y > 0 ? -1 : 1; }
                    if (menu_hold != 2) menu_hold = 1;
                } else menu_hold = 0;
                if (step) g_pause_sel = (g_pause_sel + step + pause_rows()) % pause_rows();
                if (in.btn.a && !prev_a) pause_pick(0);
                else if (in.btn.b && !prev_b) pause_back();
            } else if (g_debug_open && g_wcmp_open) {   /* the walls' compare */
                if (in.btn.b && !prev_b) g_wcmp_open = 0;
            } else if (g_debug_open) {
                if (in.btn.b && !prev_b) g_debug_open = 0;
                {   /* the stick, left or right: the fog's reach (one step a push) */
                    static int fog_held;
                    extern int n64_fog;
                    if (in.stick_x > 50 || in.stick_x < -50) {
                        if (!fog_held) n64_fog = (n64_fog + (in.stick_x > 0 ? 1 : 4)) % 5;
                        fog_held = 1;
                    } else if (in.stick_x > -20 && in.stick_x < 20) fog_held = 0;
                }
                {   /* the stick, up or down: the draw test (where the drawing time goes: the CPU or the RDP) */
                    static int test_held;
                    extern int n64_rdp_test;
                    if (in.stick_y > 50 || in.stick_y < -50) {
                        if (!test_held) {
                            g_dtest_sel = (g_dtest_sel + (in.stick_y < 0 ? 1 : DTESTS - 1)) % DTESTS;
                            const int t = g_dtests[g_dtest_sel].id;
                            n64_rdp_test = t >= 10 ? 0 : t;
                            g_dtest_ext = t >= 10 ? t : 0;
                            n64_fan_rsp = n64_wall_rsp = t != 11;
                            { extern int n64_draw_queue; n64_draw_queue = t == 11 || t == 14 ? 0 : 64; }
                            { extern int n64_spr_cull; n64_spr_cull = t != 11 && t != 16; }
                            { extern int n64_mode_blocks; n64_mode_blocks = t != 11 && t != 17; }
                            { extern int n64_spr_strips; n64_spr_strips = t != 11 && t != 18; }
                            { extern int n64_vis_place; n64_vis_place = t == 19 ? 0 : t == 20 ? 2 : 1; }
                            { extern int n64_vis_openings; n64_vis_openings = t != 26; }
                            n64_hud_rdp = t != 27;
                            { extern int n64_sort_once; n64_sort_once = t != 28; }
                            n64_cache_all = t != 29;
                            { extern int n64_dq_old; n64_dq_old = t == 30; }
                            { extern int n64_walk_new; n64_walk_new = t != 31; }
                            { extern int n64_new_loads; n64_new_loads = t != 21; }
                            n64_old_exit = t == 22;
                            { extern int n64_fog_cut, n64_fog_black; n64_fog_cut = t != 11; n64_fog_black = t == 23; }
                            { extern int n64_long_cut; n64_long_cut = t != 11 && t != 25; }
                            if ((t == 24) != n64_old_sky) n64_sky_swap(t == 24);
                            if (sdl_n64_paused) { n64_redraw_once = 1; n64_view_crc_req = 1; }
                        }
                        test_held = 1;
                    } else if (in.stick_y > -20 && in.stick_y < 20) test_held = 0;
                }
                if (in.btn.c_down && !prev_cd) g_overlay_on = (g_overlay_on + 1) % 3;   /* off, fps only, everything */
                if (in.btn.a && !prev_a) {
                    if (g_dtest_ext == 12) {   /* WALL CMP selected: draw the frame once more, with both ways of working the corners out */
                        n64_wall_cmp_req = n64_wallcmp.kind == 1 ? 2 : 1; n64_wallcmp.state = 1;   /* (walls, then floors, by turns) */ n64_redraw_once = 1; g_wcmp_open = 1;
                    }
                }
                if (sdl_n64_paused && in.btn.d_left && !prev_dl) n64_cheat_god = !n64_cheat_god;
                if (sdl_n64_paused && in.btn.d_right && !prev_dr) n64_cheat_kill = !n64_cheat_kill;
                if (sdl_n64_paused && in.btn.r && !prev_r) g_lvl_open = 1;
                if (sdl_n64_paused && in.btn.d_up && !prev_du) n64_wireframe = !n64_wireframe;   /* debug: outlines only (Rasterizer_N64.cpp) */
            }
            prev_dl = in.btn.d_left; prev_dr = in.btn.d_right; prev_dd = in.btn.d_down; prev_du = in.btn.d_up;
            if (sdl_n64_paused && (g_debug_open || g_mem_open) && in.btn.z && !prev_z) g_mem_open = !g_mem_open;
            if (sdl_n64_paused && g_debug_open && !g_lvl_open && in.btn.c_up && !prev_cu) { extern int n64_aa; n64_aa = !n64_aa; }
            prev_cu = in.btn.c_up; prev_cd = in.btn.c_down;
            prev_r = in.btn.r; prev_a = in.btn.a; prev_b = in.btn.b; prev_z = in.btn.z;
            prev_l = in.btn.l;
        }
    }
}

int SDL_PollEvent(SDL_Event *e)
{
    audio_pump();
    if (g_qh == g_qt) SDL_PumpEvents();
    if (g_qh == g_qt) return 0;
    if (e) *e = g_q[g_qh];
    g_qh = (g_qh + 1) % EVQ;
    return 1;
}
int SDL_WaitEventTimeout(SDL_Event *e, int timeout)
{
    Uint32 until = SDL_GetTicks() + (Uint32)(timeout < 0 ? 0 : timeout);
    do {
        if (SDL_PollEvent(e)) return 1;
        wait_ms(1);
    } while ((Sint32)(until - SDL_GetTicks()) > 0);
    return 0;
}
void SDL_FlushEvents(Uint32 lo, Uint32 hi)
{
    SDL_Event keep[EVQ]; int n = 0;
    while (g_qh != g_qt) { SDL_Event e = g_q[g_qh]; g_qh = (g_qh + 1) % EVQ; if (e.type < lo || e.type > hi) keep[n++] = e; }
    for (int i = 0; i < n; i++) SDL_PushEvent(&keep[i]);
}
void SDL_FlushEvent(Uint32 t) { SDL_FlushEvents(t, t); }
void SDL_FilterEvents(SDL_EventFilter f, void *u)
{
    SDL_Event keep[EVQ]; int n = 0;
    while (g_qh != g_qt) { SDL_Event e = g_q[g_qh]; g_qh = (g_qh + 1) % EVQ; if (f(u, &e)) keep[n++] = e; }
    for (int i = 0; i < n; i++) SDL_PushEvent(&keep[i]);
}

/* =========================================================== audio */
/* Legacy SDL callback audio on libdragon's AI. The callback is run from
 * SDL_PumpEvents (once per frame or more), never from an interrupt, so the
 * game's mixer (al-n64) needs no locking. 160 ms of buffering covers frames
 * where the game is busy. Output is always 16-bit stereo. */
static SDL_AudioStatus g_audio = SDL_AUDIO_STOPPED;
static SDL_AudioSpec   g_aspec;
static void audio_pump(void)
{
    static int busy;   /* the mixer reads music files, and file reads pump audio */
    if (g_audio != SDL_AUDIO_PLAYING || sdl_n64_paused) g_last_present_us = 0;   /* paused: not a stall */
    if (busy || g_audio != SDL_AUDIO_PLAYING || !g_aspec.callback) return;
    {   /* stall finder: longest recent time without an audio top-up */
        uint32_t now_us = (uint32_t)get_ticks_us(), gap_us = now_us - g_last_present_us;
        uint32_t now_ms = now_us / 1000;
        if (g_last_present_us && gap_us > 100000 && (gap_us / 1000 >= g_gap_ms || now_ms - g_gap_at_ms > 5000)) {
            uint32_t acc = 0;
            for (int i = 0; i < N64_PROF_COUNT; i++) {
                g_gap_split[i] = (g_prof_total[i] - g_prof_at_present[i]) / 1000;
                acc += g_gap_split[i];
            }
            g_gap_ms = gap_us / 1000;
            g_gap_split[N64_PROF_COUNT] = g_gap_ms > acc ? g_gap_ms - acc : 0;   /* not in any bucket */
            g_gap_at_ms = now_ms;
            /* markers in the gap: letter + tens of ms since the gap began; the
             * one just before it first (marked '<'): the step between that
             * marker and the next is where the time went */
            int n = 0, first = g_nmarks;
            for (int i = 0; i < g_nmarks; i++) if ((int32_t)(g_marks[i].us - g_last_present_us) >= 0) { first = i; break; }
            if (first > 0) n += snprintf(g_gap_marks, sizeof g_gap_marks, "<%c ", g_marks[first - 1].c);
            for (int i = first; i < g_nmarks && n < (int)sizeof g_gap_marks - 5; i++) {
                n += snprintf(g_gap_marks + n, sizeof g_gap_marks - n, "%c%u", g_marks[i].c,
                              (unsigned)((g_marks[i].us - g_last_present_us) / 10000));
            }
            g_gap_marks[n] = 0;
        }
        g_last_present_us = now_us;
        memcpy(g_prof_at_present, g_prof_total, sizeof g_prof_at_present);
    }
    busy = 1;
    unsigned t, inner; n64_prof_begin(&t, &inner);
    int len = audio_get_buffer_length();          /* stereo frames */
    while (audio_can_write()) {
        short *b = audio_write_begin();
        g_aspec.callback(g_aspec.userdata, (Uint8 *)b, len * 4);
        { extern void n64_audio_rsp_poll(int16_t *out, int frames); n64_audio_rsp_poll(b, len); }   /* al-n64: the RSP's mix, if it mixes */
        audio_write_end();
    }
    n64_prof_end(N64_PROF_AUDIO, t, inner);
    busy = 0;
}
void sdl_n64_audio_pump(void) { audio_pump(); }
void sdl_n64_idle(void) { alive(); audio_pump(); }   /* a still screen waiting for a button (menu_n64.cpp's results) */
/* the biggest block malloc could give now (to 4 KB). Asked of the real one: ours unloads sounds to make room */
int sdl_n64_heap_free_kb(void);
int sdl_n64_largest_free_kb(void)
{
    extern void *__real_malloc(size_t); extern void __real_free(void *);
    int lo = 0, hi = sdl_n64_heap_free_kb() / 4 + 1;   /* (4 KB units: lo fits, hi doesn't) */
    while (hi - lo > 1) {
        const int mid = (lo + hi) / 2;
        void *p = __real_malloc((size_t) mid * 4096);
        if (p) { __real_free(p); lo = mid; } else hi = mid;
    }
    return lo * 4;
}
/* n bytes at the far end of the biggest free piece, 16-byte aligned (NULL: it doesn't
 * fit): for something big that goes before what's allocated after it does. From the
 * near end, those would be left behind it, in the middle of the memory it gives back */
void *sdl_n64_alloc_high(size_t n)
{
    extern void *__real_malloc(size_t); extern void __real_free(void *);
    const size_t most = (size_t) sdl_n64_largest_free_kb() * 1024, all = n + 1024;   /* (the headers, the alignment) */
    if (most < all) return NULL;
    void *before = most - all >= 1024 ? __real_malloc(most - all) : NULL;
    void *p = memalign(16, n);
    __real_free(before);
    return p;
}
/* a game has ended and the menu comes back without a reboot (interface.cpp): what's here as after one.
 * (The draw test, overlay, fog and anti-alias stay as they were set: only a reboot loses those) */
void sdl_n64_new_session(void)
{
    sdl_n64_in_game = 0;   /* (the main loop sets it too, but the menu is drawn first) */
    sdl_n64_map_open = sdl_n64_terminal_open = 0;
    sdl_n64_goto_level = -1;
    sdl_n64_p2_join_request = 0;
    hud_forget();
#ifndef N64_CHEATS
    n64_cheat_god = n64_cheat_kill = 0;
#endif
    n64_wireframe = n64_autoaim_toggle_req = 0;
    SDL_FlushEvents(0, 0xFFFFFFFF);   /* (a button pressed during the fade isn't the menu's) */
}
/* Both ways of leaving are timed alike: a reboot starts the CPU's counter again from 0, so the
 * time up to it goes with the boot note. (The counter wraps after 91 s: longer than either) */
void sdl_n64_exit_start(void)
{
    g_exit_t0 = C0_COUNT() | 1; g_exit_old = 0;
    sdl_n64_in_game = 0;   /* no HUD from here (it was drawn over the black screen until the menu came) */
}
void sdl_n64_exit_done(void)
{
    if (!g_exit_t0) return;
    g_exit_ms = (C0_COUNT() - g_exit_t0) / (46875000 / 1000);
    g_exit_t0 = 0;
    debugf("exit: %lu ms%s\n", (unsigned long) g_exit_ms, g_exit_old ? " (reboot)" : "");
}
int sdl_n64_heap_free_kb(void) { heap_stats_t hs; sys_get_heap_stats(&hs); return hs.free / 1024; }
int SDL_OpenAudio(SDL_AudioSpec *d, SDL_AudioSpec *o)
{
    int freq = d->freq > 0 ? d->freq : 22050;
    /* 300 ms of buffering: frames can be slow, and audio is refilled from the
     * game's thread (frames, input polls, file reads), not from an interrupt */
    audio_init(freq, AUDIO_INIT_LATENCY_MS(300));
    { extern void n64_audio_mixer_init(void); n64_audio_mixer_init(); }   /* al-n64: libdragon's mixer, while the audio queue is empty (it resizes the buffers) */
    g_aspec = *d;
    g_aspec.freq = audio_get_frequency();
    g_aspec.format = AUDIO_S16SYS;
    g_aspec.channels = 2;
    g_aspec.silence = 0;
    g_aspec.samples = (Uint16)audio_get_buffer_length();
    g_aspec.size = g_aspec.samples * 4u;
    if (o) *o = g_aspec;
    g_audio = SDL_AUDIO_PAUSED;
    return 0;
}
void SDL_CloseAudio(void) { if (g_audio != SDL_AUDIO_STOPPED) audio_close(); g_audio = SDL_AUDIO_STOPPED; }
void SDL_PauseAudio(int p) { if (g_audio != SDL_AUDIO_STOPPED) g_audio = p ? SDL_AUDIO_PAUSED : SDL_AUDIO_PLAYING; }
void SDL_LockAudio(void) {}
void SDL_UnlockAudio(void) {}
SDL_AudioStatus SDL_GetAudioStatus(void) { return g_audio; }

/* =========================================================== fatal errors */
/* Called by Aleph One's halt/vhalt/assert/fatal alerts (csalerts_sdl.cpp). */
/* ---- Reboot: back to a freshly booted game ----
 * When a game ends, everything is thrown away and the ROM boots again (as the
 * reset button does): no leftovers, no memory in pieces. The console can't
 * press its own reset button, so this does what its boot ROM does before
 * handing over: everything stopped, the ROM's boot code (IPL3) copied into
 * the RSP's memory, the registers it expects set, and a jump there. IPL3
 * clears all memory but the first 1 KB, where a note says where to go. */
#define BOOT_NOTE_MAGIC 0x4D32524Eu   /* "M2RN" */
#define BOOT_NOTE ((volatile uint32_t *) 0xA00003F0)   /* magic, note, ~note */
#define BOOT_NOTE_CHEATS (*(volatile uint32_t *) 0xA00003EC)   /* the cheats' unlocking: 1 by the code, 2 by Survival, 4 by a fast first level... */
#define BOOT_NOTE_LEVELS (*(volatile uint32_t *) 0xA00003E8)   /* ...and the levels finished (a cartridge may not be able to save) */
#define BOOT_NOTE_BEST (*(volatile uint32_t *) 0xA00003E4)   /* ...and Survival's best score */
#define BOOT_NOTE_EXIT (*(volatile uint32_t *) 0xA00003FC)   /* how long leaving the game had taken by then (sdl_n64_exit_start) */
static int g_boot_note = -1;
/* read once, first thing (and cleared: a real reset then starts as usual) */
static void boot_note_read(void)
{
    g_boot_note = 0;
    if (BOOT_NOTE[0] == BOOT_NOTE_MAGIC && BOOT_NOTE[2] == ~BOOT_NOTE[1]) {
        g_boot_note = (int) BOOT_NOTE[1];
        n64_cheats_unlocked = BOOT_NOTE_CHEATS & 1; g_survival_scored = BOOT_NOTE_CHEATS >> 1 & 1; g_first_fast = BOOT_NOTE_CHEATS >> 2 & 1; g_terminals_read = BOOT_NOTE_CHEATS >> 3 & 63;
        g_levels_done = BOOT_NOTE_LEVELS; g_survival_best = (int) BOOT_NOTE_BEST;
        g_exit_t0 = -BOOT_NOTE_EXIT; g_exit_old = 1;
    }
    BOOT_NOTE[0] = BOOT_NOTE[1] = BOOT_NOTE[2] = BOOT_NOTE_CHEATS = 0;
}
/* interface.cpp: 0 a normal boot (the intro); 1 the main menu; 2 the versus lobby;
 * 3 the ending, 4 Survival's game over (what they show in the bits above the low 8) */
int sdl_n64_boot_note(void) { if (g_boot_note < 0) boot_note_read(); return g_boot_note; }

/* everything stopped, before other boot code is started */
static bool g_crashed;   /* on libdragon's crash screen (__wrap_joypad_read_n64_inputs) */
static void machine_stop(void)
{
    rumble_kill();
    if (!g_crashed) rspq_wait();                    /* the RSP and RDP done (after a crash they may never be) */
    disable_interrupts();
    *(volatile uint32_t *) 0xA4500008 = 0;         /* AI_CONTROL: audio DMA off */
    *(volatile uint32_t *) 0xA4400000 = 0;         /* VI_CTRL: video off (blank) */
    *(volatile uint32_t *) 0xA4040010 = 0x2;       /* SP_STATUS: halt the RSP */
    while (!(*(volatile uint32_t *) 0xA4040010 & 0x1)) {}
    while (*(volatile uint32_t *) 0xA4040018 & 0x1) {}   /* SP DMA idle */
    while (*(volatile uint32_t *) 0xA4600010 & 0x3) {}   /* PI DMA / IO idle */
    *(volatile uint32_t *) 0xA430000C = 0x555;     /* MI_MASK: every interrupt off */
    *(volatile uint32_t *) 0xA4040010 = 0x8;       /* clear pending: SP, */
    *(volatile uint32_t *) 0xA4400010 = 0;         /* VI, */
    *(volatile uint32_t *) 0xA450000C = 0;         /* AI, */
    *(volatile uint32_t *) 0xA4600010 = 0x2;       /* PI */
}

void sdl_n64_reboot(int note)
{
    machine_stop();
    BOOT_NOTE_EXIT = g_exit_t0 ? C0_COUNT() - g_exit_t0 : 0;
    BOOT_NOTE_CHEATS = (n64_cheats_unlocked ? 1 : 0) | (g_survival_scored ? 2 : 0) | (g_first_fast ? 4 : 0) | g_terminals_read << 3; BOOT_NOTE_LEVELS = g_levels_done; BOOT_NOTE_BEST = (uint32_t) g_survival_best;
    BOOT_NOTE[1] = (uint32_t) note; BOOT_NOTE[2] = ~(uint32_t) note; BOOT_NOTE[0] = BOOT_NOTE_MAGIC;
    data_cache_writeback_invalidate_all();         /* nothing dirty left to land on the new program */
    inst_cache_invalidate_all();
    /* the boot code, ROM 0x40-0xFFF, into DMEM, as the boot ROM copies it */
    for (uint32_t a = 0x40; a < 0x1000; a += 4)
        *(volatile uint32_t *) (0xA4000000 + a) = io_read(0x10000000 + a);
    /* what the boot ROM leaves in the registers. libdragon's IPL3 doesn't keep
     * these in low memory (its boot information goes in DMEM), so the TV type
     * is the one this boot started with: a stale value there made the reboot
     * think the console was PAL, so sound came out ~2% low (and on a real
     * NTSC console the picture's timings would be wrong too) */
    const uint32_t tvtype = (uint32_t) get_tv_type();   /* 0 PAL, 1 NTSC, 2 MPAL: the boot ROM's codes */
    register uint32_t r_romtype asm("s3") = 0;      /* a cartridge */
    register uint32_t r_tvtype  asm("s4") = tvtype;
    register uint32_t r_reset   asm("s5") = 1;     /* a warm boot: memory is already set up */
    register uint32_t r_seed    asm("s6") = 0x3F;
    register uint32_t r_version asm("s7") = 0;
    __asm__ volatile(
        ".set push\n.set noreorder\n"
        "lui $t3, 0xA400\n"
        "ori $t3, $t3, 0x0040\n"
        "lui $sp, 0xA400\n"
        "jr $t3\n"
        "ori $sp, $sp, 0x1FF0\n"
        ".set pop\n"
        :: "r"(r_romtype), "r"(r_tvtype), "r"(r_reset), "r"(r_seed), "r"(r_version) : "memory");
    for (;;) {}
}

/* ---- Back to the EverDrive X7's menu ----
 * The cart shows the console either the game's ROM or a boot ROM of its own, the
 * one that starts its menu; a bit in a register chooses (Krikzz's ed64-x-pub,
 * bios.c). So: the boot ROM switched in, and a reboot as above, as at power on.
 * Its boot code is the common 6102 one: that wants its own number in s6, the
 * memory's size left in low memory, and the bus at the speed the console starts at. */
#define ED_USB_CFG 0x1F800004u
#define ED_USB_DAT 0x1F800400u
#define ED_SYS_CFG 0x1F808000u   /* bit 0: the boot ROM in the game's place */
#define ED_KEY     0x1F808004u
extern int __boot_memsize;   /* libdragon */
static int g_real_memsize;   /* (boot_as_4mb changes libdragon's) */
static __attribute__((noinline, cold)) void everdrive_menu(void)
{
    machine_stop();
    if (g_crashed) C0_WRITE_STATUS(C0_STATUS() & ~7u);   /* (out of the exception it's in: the menu would never get an interrupt) */
    const uint32_t tvtype = (uint32_t) get_tv_type(), mem = (uint32_t) (g_real_memsize ? g_real_memsize : __boot_memsize);
    io_write(ED_KEY, 0xAA55);
    io_write(ED_SYS_CFG, 1);
    *(volatile uint32_t *) 0xA4600014 = 0x40; *(volatile uint32_t *) 0xA4600018 = 0x12;   /* PI_BSD_DOM1: latency, pulse, */
    *(volatile uint32_t *) 0xA460001C = 0x07; *(volatile uint32_t *) 0xA4600020 = 0x03;   /* page, release */
    data_cache_writeback_invalidate_all();
    inst_cache_invalidate_all();
    for (uint32_t a = 0; a < 0x1000; a += 4)
        *(volatile uint32_t *) (0xA4000000 + a) = io_read(0x10000000 + a);
    volatile uint32_t *low = (volatile uint32_t *) 0xA0000300;
    low[0] = tvtype; low[1] = 0; low[2] = 0xB0000000; low[3] = 0; low[5] = 0; low[6] = mem;
    BOOT_NOTE[0] = mem;
    register uint32_t r_romtype asm("s3") = 0;
    register uint32_t r_tvtype  asm("s4") = tvtype;
    register uint32_t r_reset   asm("s5") = 0;     /* as at power on */
    register uint32_t r_seed    asm("s6") = 0x3F;
    register uint32_t r_version asm("s7") = 0;
    __asm__ volatile(
        ".set push\n.set noreorder\n"
        "lui $t3, 0xA400\n"
        "ori $t3, $t3, 0x0040\n"
        "lui $ra, 0xA400\n"
        "ori $ra, $ra, 0x1550\n"
        "lui $sp, 0xA400\n"
        "jr $t3\n"
        "ori $sp, $sp, 0x1FF0\n"
        ".set pop\n"
        :: "r"(r_romtype), "r"(r_tvtype), "r"(r_reset), "r"(r_seed), "r"(r_version) : "memory");
    for (;;) {}
}
/* What the PC sends over the USB (n64-port/tools/everdrive_menu.ps1, for send.bat),
 * in pieces of 16 bytes: only the request to go back to the menu is acted on. */
static __attribute__((noinline, cold)) void everdrive_read(void)
{
    static const char want[] = "M2N64 GOTO MENU!";
    for (int n = 0; n < 32 && (io_read(ED_USB_CFG) & 0x1400) == 0x1000; n++) {   /* connected, and something's there */
        io_write(ED_USB_CFG, 0xC600 | (512 - 16));                /* 16 bytes, to the end of its buffer */
        const uint32_t t0 = C0_COUNT();
        while (io_read(ED_USB_CFG) & 0x200)
            if (C0_COUNT() - t0 > TICKS_FROM_MS(5)) { io_write(ED_USB_CFG, 0xC400); return; }
        uint32_t got[4];
        for (int i = 0; i < 4; i++) got[i] = io_read(ED_USB_DAT + 512 - 16 + i * 4);
        if (!memcmp(got, want, 16)) everdrive_menu();
    }
}
static __attribute__((noinline)) void everdrive_listen(void)
{
    static uint32_t last;
    const uint32_t now = (uint32_t) get_ticks_ms();
    if (now - last < 250) return;
    last = now;
    if (usb_getcart() == CART_EVERDRIVE) everdrive_read();
}
/* libdragon's crash screen reads the controllers over and over while it waits,
 * and only it calls this (--wrap in Makefile.n64): it listens too, so a crashed
 * game can be sent back to the EverDrive's menu without turning the N64 off. */
extern joypad_inputs_t __real_joypad_read_n64_inputs(joypad_port_t port);
joypad_inputs_t __wrap_joypad_read_n64_inputs(joypad_port_t port)
{
    static uint32_t last;
    if (g_rum_on) rumble_kill();
    if (port == JOYPAD_PORT_1 && C0_COUNT() - last > TICKS_FROM_MS(250)) {
        g_crashed = true;
        if (usb_getcart() == CART_EVERDRIVE) everdrive_read();
        last = C0_COUNT();
    }
    return __real_joypad_read_n64_inputs(port);
}

void sdl_n64_fatal(const char *message)
{
    static char report[1024];
    extern int memtrack_report(char *buf, int len);
    static char failure[160];
    extern int memtrack_failure(char *buf, int len);
    memtrack_report(report, sizeof report);
    memtrack_failure(failure, sizeof failure);
    heap_stats_t hs; sys_get_heap_stats(&hs);
    assertf(0, "Aleph One fatal error:\n%s\n%s\nheap: %d KB used, %d KB free\n%s",
            message ? message : "(no message)", failure, hs.used / 1024, hs.free / 1024, report);
}

/* =========================================================== entry point */
#undef main
extern int SDL_main(int argc, char *argv[]);
/* no Expansion Pak (4 MB): smaller caches, the menu streamed, low-detail
 * sprites only, Survival with fewer paths (src/soundpool_n64.c, menu_n64.cpp,
 * RenderMain/shapes.cpp, Rasterizer_N64.cpp, GameWorld/dynamic_limits.cpp) */
int n64_low_ram;
/* A flashcart's menu can leave its picture on. Nothing here touches the video
 * until video_init, after the SD card and the pools: until then the TV showed
 * that picture's memory as this program wrote over it (a flash of colour on the
 * console, none in Ares). Blanked as libdragon does it (vi.c): the sync stays on,
 * so the TV keeps its lock. display_init sets all of these again. */
static void video_blank_at_boot(void)
{
    volatile uint32_t *vi = (volatile uint32_t *) 0xA4400000;
    if (!(vi[0] & 3)) return;                      /* VI_CTRL: off already */
    const uint32_t t0 = C0_COUNT();                /* (between two frames, but never waiting long for it) */
    while ((vi[4] & ~1u) > 10 && C0_COUNT() - t0 < TICKS_PER_SECOND / 25) {}
    vi[9] = 0;                                     /* VI_H_VIDEO: no picture across */
    vi[0] |= 0x300;                                /* VI_CTRL: and no smoothing, which reads memory for it */
}
/* send.bat 4: a ROM sent with a 4 in a header byte nothing else uses (0x38) runs as without the
 * Expansion Pak on a console that has it: the memory's size is changed before the heap is made */
static __attribute__((constructor(101))) void boot_as_4mb(void)
{
    g_real_memsize = __boot_memsize;
    if (io_read(0xB0000038) >> 24 == '4' && __boot_memsize > 0x400000) __boot_memsize = 0x400000;
}
/* The queue the CPU leaves the RSP and the RDP their work in: libdragon's is two halves of 2 KB,
 * and with both full the CPU stood waiting in the middle of a view, then again at its end
 * (console, laggy Survival spot: 5 ms a frame). 16 KB halves on 8 MB, 4 KB on 4 MB. Its size is
 * only in its record, which starts as below (checked: another libdragon keeps its own queue).
 * A bigger half is handed over later: flush_queue (Rasterizer_N64.cpp) wakes the RSP itself */
typedef struct { uint32_t *halves[2]; int words, at; } n64_rsp_queue;
extern n64_rsp_queue *rspq_ctx;
extern void rspq_next_buffer(void);
static __attribute__((noinline)) void rsp_queue_grow(void)
{
    n64_rsp_queue *const q = rspq_ctx;
    const int bytes = n64_low_ram ? 4096 : 16384;
    if (q->words != 0x200 || (q->at & ~1) || (uint32_t) q->halves[0] >> 29 != 5 || (uint32_t) q->halves[1] >> 29 != 5) { debugf("RSP queue: not as expected, left as it is\n"); return; }
    uint32_t *const a = malloc_uncached(bytes), *const b = malloc_uncached(bytes);
    if (!a || !b) { if (a) free_uncached(a); if (b) free_uncached(b); return; }
    rspq_wait();
    const int on = q->at;
    uint32_t *const was[2] = { q->halves[0], q->halves[1] };
    q->halves[1 - on] = a;
    q->words = bytes / 4;
    rspq_next_buffer();   /* onto a (cleared by that) */
    rspq_wait();
    q->halves[on] = b;
    free_uncached(was[0]); free_uncached(was[1]);
}
/* That queue is cleared before each use, 36 KB a frame, 8 bytes at a time straight to memory:
 * 3 ms on the console. Through the cache instead, a line at a time (told it's about to be
 * written whole, so it isn't read first): about half that */
void *__real_memset(void *to, int c, size_t n);
void *__wrap_memset(void *to, int c, size_t n)
{
    if ((uint32_t) to >> 23 != 0xA0000000u >> 23 || c || n < 512 || (((uint32_t) to | n) & 15)) return __real_memset(to, c, n);
    uint8_t *k = (uint8_t *) ((uint32_t) to & ~0x20000000u), *const e = k + n;
    for (; k < e; k += 16) asm volatile("cache 0x0D, 0(%0)\n\tsd $0, 0(%0)\n\tsd $0, 8(%0)\n\tcache 0x15, 0(%0)" : : "r"(k) : "memory");
    return to;
}
int main(void)
{
    video_blank_at_boot();
    boot_note_read();          /* (before anything can write low memory) */
    n64_low_ram = !is_memory_expanded();
    { extern void n64_small_blocks_start(void); n64_small_blocks_start(); }
    files_start();
    debug_init_isviewer();     /* printf/debugf go to the emulator log... */
    debug_init_usblog();       /* ...or to a SummerCart64/EverDrive over USB */
    /* (without the Expansion Pak the game runs in its 4 MB mode: n64_low_ram) */
    {
        heap_stats_t hs; sys_get_heap_stats(&hs);
        debugf("aleph-n64: RAM %d MB, heap %d KB total, %d KB used at boot\n",
               get_memory_size() / (1024 * 1024), hs.total / 1024, hs.used / 1024);
    }
    dfs_init(DFS_DEFAULT_LOCATION);   /* game data at rom:/ */
    alive();
    timer_init();
    new_timer(TIMER_TICKS(1000000), TF_CONTINUOUS, watchdog_cb);
#ifdef N64_SD_SAVES
    debug_init_sdfs("sd:/", -1);      /* saves and preferences on the flashcart SD card */
#endif
    /* No data-directory argument: cspaths_n64.cpp points Aleph One at rom:/ */
    char arg0[] = "alephone";
    char *argv[] = { arg0, NULL };
    rspq_init();   /* the RSP command queue and the RDP, for the RDP renderer (Rasterizer_N64.cpp) */
    rsp_queue_grow();
    rdpq_init();
    rsp_surface_init();   /* our own RSP overlay (src/rsp_marathon.S), after rdpq has started */
    { extern void n64_pools_init(void); n64_pools_init(); }   /* before any level: see src/soundpool_n64.c */
    sdl_n64_load_settings();   /* stereo/mono, kept in FlashRAM */
    int code = SDL_main(1, argv);
    /* Aleph One only returns from main when it quits or fails; say which. */
    static char msg[64];
    snprintf(msg, sizeof msg, "The game exited (code %d).", code);
    sdl_n64_fatal(msg);
    return code;
}
