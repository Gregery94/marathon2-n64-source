/* Saved games on the cartridge's FlashRAM (128 KB), for the N64 build.
 *
 * Aleph One writes and reads its saved game as an ordinary file. Paths that
 * start with "save:" (the save slot, see preprocess_map_sdl.cpp) are routed
 * here by SDL_RWFromFile: written into memory, then compressed and stored in
 * FlashRAM when the file is closed; read back by decompressing into memory.
 *
 * FlashRAM layout: a 16-byte header ('A1S1', uncompressed size, compressed
 * size, checksum of the compressed bytes), then the compressed save.
 * Compression: LZ77 with a 64 KB window. Groups of 8 items, each group led by
 * a flag byte (bit set = match); a literal is 1 byte, a match is 3 bytes
 * (16-bit distance, then length - 4, so 4 to 259 bytes). */
#include <libdragon.h>
#include <flashram.h>
#include <stdlib.h>
#include <malloc.h>
#include <string.h>
#include "SDL.h"

#define HDR 16
#define SETTINGS_SIZE 16384   /* the last erase sector holds the settings, apart from the save */
#define MIN_MATCH 4
#define MAX_MATCH 259
#define WINDOW 65535
extern int n64_low_ram;   /* 4 MB: a smaller hash table (16 KB): room for more compressed output */
#define HASH_BITS (n64_low_ram ? 12 : 13)
#define BLOCK 512     /* written data is kept in blocks: growing it never copies. Small, as a few changed
                        * bytes keep a whole one and all-zero ones aren't kept (at 4 KB, Infinity's
                        * Aye Mak Sicur ran out of memory on 4 MB) */
#define OBLOCK 16384  /* compressed output: one FlashRAM erase sector a chunk */

static int g_flash = -1;   /* -1 unknown, 0 absent, else total size */
static int g_last_ok = 0;
static unsigned g_last_kb = 0;

static int flash_size(void)
{
    if (g_flash < 0) {
        flashram_info_t info;
        g_flash = flashram_init(NULL, &info) ? (int)info.total_size : 0;
    }
    return g_flash;
}

static uint32_t checksum(const uint8_t *p, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}
static uint32_t rd32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static void wr32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }

/* ---- written data: a list of blocks ---- */
typedef struct {
    uint8_t **blk; int nblk;
    size_t len, pos;
    int writing;
    uint8_t *data;   /* reading: the whole save, decompressed */
    int shared;      /* reading: blk belongs to the cache below */
    int failed;      /* writing: a block couldn't be had: never store a partial save */
} savefile_t;

/* Memory lent while a save is written (sdl_n64_save_lend): the terminal's
 * buffers, reserved for the level and idle then. Blocks come from here first,
 * so saving doesn't depend on what's free. */
/* (lent 2, 4 MB: memory for compressing once the save is written: the
 * hash table and the compressed chunks) */
static struct { uint8_t *p; size_t n, used; } g_lent[3];
void sdl_n64_save_lend(int i, void *p, size_t n)
{
    if (i < 0 || i > 2) return;
    g_lent[i].p = p; g_lent[i].n = p ? n : 0; g_lent[i].used = 0;
}
static uint8_t *lent_block(void)
{
    for (int i = 0; i < 2; i++)
        if (g_lent[i].p && g_lent[i].used + BLOCK <= g_lent[i].n) {
            uint8_t *b = g_lent[i].p + g_lent[i].used;
            g_lent[i].used += BLOCK;
            memset(b, 0, BLOCK);
            return b;
        }
    return NULL;
}
static void *lent2_take(size_t n)
{
    n = (n + 15) & ~(size_t)15;
    if (!g_lent[2].p || g_lent[2].used + n > g_lent[2].n) return NULL;
    void *b = g_lent[2].p + g_lent[2].used;
    g_lent[2].used += n;
    return b;
}
static int is_lent(const uint8_t *b)
{
    for (int i = 0; i < 3; i++)
        if (g_lent[i].p && b >= g_lent[i].p && b < g_lent[i].p + g_lent[i].n) return 1;
    return 0;
}
static void free_block(uint8_t *b) { if (!is_lent(b)) free(b); }

/* A load opens the save about ten times: keep it unpacked between opens.
 * Freed by sdl_n64_save_cache_free (before a level's graphics load) and
 * whenever a save is written. */
static uint8_t **g_cache_blk; static int g_cache_nblk; static size_t g_cache_len;
void sdl_n64_save_cache_free(void)
{
    for (int i = 0; i < g_cache_nblk; i++) free(g_cache_blk[i]);
    free(g_cache_blk);
    g_cache_blk = NULL; g_cache_nblk = 0; g_cache_len = 0;
}

#define BYTE(f, i) ((f)->blk[(i) / BLOCK][(i) % BLOCK])
/* reading a save being written: a block never written to (NULL) is all
 * zeros. Most of a save is: the level's own data XORed with the map file's
 * (unchanged parts come out 0), so on 4 MB it isn't kept at all */
static inline uint8_t byte_r(const savefile_t *f, size_t i)
{
    const uint8_t *b = f->blk[i / BLOCK];
    return b ? b[i % BLOCK] : 0;
}

/* ---- compression over the blocks ---- */
/* compressed output: 16 KB chunks (one FlashRAM erase sector each), so no
 * large allocation is needed in a fragmented heap */
typedef struct { uint8_t *c[8]; size_t cap; int fail; } out_t;
static inline void put(out_t *o, size_t at, uint8_t v)
{
    if (at >= o->cap) { o->fail = 1; return; }
    uint8_t **c = &o->c[at / OBLOCK];
    if (!*c && !(*c = lent2_take(OBLOCK)) && !(*c = malloc(OBLOCK))) { o->fail = 1; return; }
    (*c)[at % OBLOCK] = v;
}
static size_t compress_blocks(savefile_t *f, out_t *out, size_t start, size_t cap)
{
    const size_t n = f->len;
    int32_t *head = lent2_take(sizeof(int32_t) << HASH_BITS);
    if (!head) head = malloc(sizeof(int32_t) << HASH_BITS);
    if (!head) return 0;
    for (int i = 0; i < (1 << HASH_BITS); i++) head[i] = -1;
    size_t o = start, i = 0;
    while (i < n) {
        if (o + 1 + 8 * 3 > cap || out->fail) { free_block((uint8_t *)head); return 0; }
        size_t flag_at = o++;
        uint8_t flags = 0;
        for (int k = 0; k < 8 && i < n; k++) {
            size_t best_len = 0, best_dist = 0;
            if (i + MIN_MATCH <= n) {
                uint32_t h = ((byte_r(f, i) << 16) ^ (byte_r(f, i + 1) << 8) ^ byte_r(f, i + 2) ^ (byte_r(f, i + 3) << 4)) * 2654435761u >> (32 - HASH_BITS);
                int32_t cand = head[h];
                head[h] = (int32_t)i;
                if (cand >= 0 && i - (size_t)cand <= WINDOW) {
                    size_t l = 0, lim = n - i < MAX_MATCH ? n - i : MAX_MATCH;
                    while (l < lim && byte_r(f, (size_t)cand + l) == byte_r(f, i + l)) l++;
                    if (l >= MIN_MATCH) { best_len = l; best_dist = i - (size_t)cand; }
                }
            }
            if (best_len) {
                flags |= 1 << k;
                put(out, o++, (uint8_t)(best_dist >> 8)); put(out, o++, (uint8_t)(best_dist & 255)); put(out, o++, (uint8_t)(best_len - MIN_MATCH));
                /* index the skipped positions too, for later matches */
                for (size_t j = i + 1; j < i + best_len && j + MIN_MATCH <= n; j++) {
                    uint32_t h = ((byte_r(f, j) << 16) ^ (byte_r(f, j + 1) << 8) ^ byte_r(f, j + 2) ^ (byte_r(f, j + 3) << 4)) * 2654435761u >> (32 - HASH_BITS);
                    head[h] = (int32_t)j;
                }
                i += best_len;
            } else {
                put(out, o++, byte_r(f, i));   /* BYTE uses its index twice: no i++ inside */
                i++;
            }
        }
        put(out, flag_at, flags);
    }
    free_block((uint8_t *)head);
    return out->fail ? 0 : o - start;
}

/* into the file's blocks: no single large allocation (the game reads the
 * save into one of its own, and memory is fragmented by then). A block of
 * zeros isn't kept (byte_r, sv_read): most of a save is, and Infinity's
 * biggest are 600 KB */
static int block_begin(savefile_t *f, size_t o)
{
    return o % BLOCK || f->blk[o / BLOCK] || (f->blk[o / BLOCK] = malloc(BLOCK));
}
static void block_end(savefile_t *f, size_t o, size_t raw)   /* o: the next byte */
{
    if (!o || (o % BLOCK && o != raw)) return;
    const size_t k = (o - 1) / BLOCK, n = o - k * BLOCK;
    const uint8_t *b = f->blk[k];
    size_t z = 0;
    while (z < n && !b[z]) z++;
    if (z == n) { free(f->blk[k]); f->blk[k] = NULL; }
}
static int decompress(const uint8_t *in, size_t n, savefile_t *f, size_t raw)
{
    size_t i = 0, o = 0;
    while (i < n && o < raw) {
        uint8_t flags = in[i++];
        for (int k = 0; k < 8 && i < n && o < raw; k++) {
            if (flags & (1 << k)) {
                if (i + 3 > n) return 0;
                size_t d = ((size_t)in[i] << 8) | in[i + 1], l = (size_t)in[i + 2] + MIN_MATCH;
                i += 3;
                if (!d || d > o || o + l > raw) return 0;
                for (size_t j = 0; j < l; j++) {
                    if (!block_begin(f, o)) return 0;
                    BYTE(f, o) = byte_r(f, o - d);
                    block_end(f, ++o, raw);
                }
            } else {
                if (!block_begin(f, o)) return 0;
                BYTE(f, o) = in[i];
                i++;
                block_end(f, ++o, raw);
            }
        }
    }
    return o == raw;
}
static int alloc_blocks(savefile_t *f, size_t len)
{
    int nb = (int)((len + BLOCK - 1) / BLOCK);
    f->blk = calloc(nb ? nb : 1, sizeof *f->blk);
    if (!f->blk) return 0;
    f->nblk = nb;   /* (each made as it's reached: block_begin) */
    return 1;
}

/* ---- the slot ---- */
int sdl_n64_save_exists(void)
{
    if (flash_size() <= HDR) return 0;
    uint8_t h[HDR];
    flashram_read(h, 0, HDR);
    return memcmp(h, "A1S1", 4) == 0 && rd32(h + 8) > 0 && rd32(h + 8) <= (uint32_t)flash_size() - HDR - SETTINGS_SIZE;
}
/* Options' CLEAR SAVE DATA: its first sector, the header's, erased is enough
 * (Continue goes grey). The whole sector, from our own buffer: for a part of one
 * libdragon stops the game if it can't have 16 KB, and writes the old save back;
 * the settings, in a sector of their own, stay. 1: there's no saved game now */
int sdl_n64_save_erase(void)
{
    if (!sdl_n64_save_exists()) return 1;
    sdl_n64_save_cache_free();   /* (else it could still be loaded from there) */
    uint8_t *blank = memalign(16, OBLOCK);
    if (!blank) return 0;
    memset(blank, 0xFF, OBLOCK);   /* (as erased: nothing to program after) */
    const int ok = flashram_write(blank, 0, OBLOCK) >= 0;
    free(blank);
    return ok && !sdl_n64_save_exists();
}
/* result of the last save: 1 stored, 0 failed; size in KB once compressed */
int sdl_n64_save_last_result(unsigned *kb) { if (kb) *kb = g_last_kb; return g_last_ok; }

/* last save's failure: 1 no save memory, 2 nothing written, 3 out of
 * memory, 4 too big, 5 FlashRAM write failed */
static int g_last_err = 0;
int sdl_n64_save_last_error(void) { return g_last_err; }

static int commit(savefile_t *f)
{
    g_last_ok = 0; g_last_kb = 0;
    int total = flash_size();
    if (total <= HDR + SETTINGS_SIZE) { g_last_err = 1; return -1; }
    if (!f->len) { g_last_err = 2; return -1; }
    out_t out;
    memset(&out, 0, sizeof out);
    out.cap = (size_t)total - SETTINGS_SIZE;   /* header included */
    size_t c = compress_blocks(f, &out, HDR, out.cap);
    int r = -1;
    if (!c) {
        g_last_err = 4;   /* ran out of room in the slot... */
        /* ...or a chunk allocation failed */
        if (out.fail) {
            size_t have = 0;
            for (int k = 0; k < 8; k++) if (out.c[k]) have += OBLOCK;
            g_last_err = have >= out.cap ? 4 : 3;
        }
        if (g_last_err == 4) g_last_kb = (unsigned)(f->len / 1024);
    } else {
        /* the header goes in front of the data (chunk 0 exists: data starts there) */
        uint8_t h[HDR];
        memcpy(h, "A1S1", 4);
        wr32(h + 4, (uint32_t)f->len); wr32(h + 8, (uint32_t)c);
        /* checksum of the compressed bytes, across chunks */
        uint32_t sum = 2166136261u;
        for (size_t k = 0; k < c; k++) sum = (sum ^ out.c[(HDR + k) / OBLOCK][(HDR + k) % OBLOCK]) * 16777619u;
        wr32(h + 12, sum);
        memcpy(out.c[0], h, HDR);
        size_t total_len = (HDR + c + 1) & ~(size_t)1;
        r = 0;
        for (size_t at = 0; at < total_len; at += OBLOCK) {
            size_t n = total_len - at < OBLOCK ? total_len - at : OBLOCK;
            /* a part sector: the rest of it read in behind the data, so the
             * whole sector is written from our chunk (libdragon would want a
             * 16 KB buffer of its own for that, which 4 MB may not have) */
            if (n < OBLOCK && at + OBLOCK <= (size_t)total) {
                flashram_read(out.c[at / OBLOCK] + n, at + n, OBLOCK - n);
                n = OBLOCK;
            }
            if (flashram_write(out.c[at / OBLOCK], at, n) < 0) { r = -1; break; }
        }
        if (r == 0) { g_last_ok = 1; g_last_kb = (unsigned)((total_len + 1023) / 1024); g_last_err = 0; }
        else g_last_err = 5;
    }
    for (int k = 0; k < 8; k++) free_block(out.c[k]);
    return r;
}

static Sint64 sv_size(SDL_RWops *c) { return (Sint64)((savefile_t *)c->hidden.unknown.data1)->len; }
static Sint64 sv_seek(SDL_RWops *c, Sint64 off, int whence)
{
    savefile_t *f = c->hidden.unknown.data1;
    Sint64 p = whence == RW_SEEK_SET ? off : whence == RW_SEEK_CUR ? (Sint64)f->pos + off : (Sint64)f->len + off;
    if (p < 0) return -1;
    f->pos = (size_t)p;
    return p;
}
static size_t sv_read(SDL_RWops *c, void *ptr, size_t size, size_t maxnum)
{
    savefile_t *f = c->hidden.unknown.data1;
    if (!size || f->pos >= f->len) return 0;
    size_t n = (f->len - f->pos) / size;
    if (n > maxnum) n = maxnum;
    for (size_t done = 0, total = n * size; done < total; ) {
        size_t at = f->pos + done, run = BLOCK - at % BLOCK;
        if (run > total - done) run = total - done;
        if (f->blk[at / BLOCK]) memcpy((uint8_t *)ptr + done, &BYTE(f, at), run);
        else memset((uint8_t *)ptr + done, 0, run);
        done += run;
    }
    f->pos += n * size;
    return n;
}
static size_t sv_write(SDL_RWops *c, const void *ptr, size_t size, size_t num)
{
    savefile_t *f = c->hidden.unknown.data1;
    if (!f->writing || f->failed) return 0;
    size_t bytes = size * num, end = f->pos + bytes;
    while ((size_t)f->nblk * BLOCK < end) {
        if (f->nblk % 128 == 0) {
            uint8_t **nb = realloc(f->blk, (f->nblk + 128) * sizeof *nb);
            if (!nb) { f->failed = 1; return 0; }
            f->blk = nb;
        }
        f->blk[f->nblk++] = NULL;   /* made when something other than zeros goes in */
    }
    for (size_t i = 0; i < bytes; ) {
        const size_t at = f->pos + i, k = at / BLOCK;
        size_t run = BLOCK - at % BLOCK;
        if (run > bytes - i) run = bytes - i;
        const uint8_t *src = (const uint8_t *)ptr + i;
        if (!f->blk[k]) {
            size_t z = 0;
            while (z < run && !src[z]) z++;
            if (z == run) { i += run; continue; }   /* zeros into a block not made yet: it reads as zeros */
            uint8_t *b = lent_block();
            if (!b) b = calloc(1, BLOCK);
            if (!b) { f->failed = 1; return 0; }
            f->blk[k] = b;
        }
        memcpy(f->blk[k] + at % BLOCK, src, run);
        i += run;
    }
    f->pos = end;
    if (end > f->len) f->len = end;
    return num;
}
static int sv_close(SDL_RWops *c)
{
    savefile_t *f = c->hidden.unknown.data1;
    int r = 0;
    if (f->writing && f->failed) {   /* part of it is missing: keep the old save */
        g_last_ok = 0; g_last_kb = 0; g_last_err = 3; r = -1;
    } else if (f->writing && f->len) r = commit(f);
    if (!f->shared) {
        for (int i = 0; i < f->nblk; i++) free_block(f->blk[i]);
        free(f->blk);
    }
    free(f->data); free(f);
    SDL_FreeRW(c);
    return r;
}

unsigned n64_save_open_ms, n64_save_opens;   /* load timing: reading the saved game */
SDL_RWops *sdl_n64_save_open(const char *mode)
{
    const uint32_t t0 = get_ticks_ms();
    savefile_t *f = calloc(1, sizeof *f);
    if (!f) return NULL;
    if (strpbrk(mode, "wa")) {
        if (flash_size() <= HDR) { free(f); SDL_SetError("no save memory"); return NULL; }
        f->writing = 1;
        for (int i = 0; i < 3; i++) g_lent[i].used = 0;   /* (a save tried again: what the first try took is free) */
        sdl_n64_save_cache_free();   /* about to change */
    } else if (g_cache_blk) {
        f->blk = g_cache_blk; f->nblk = g_cache_nblk; f->len = g_cache_len; f->shared = 1;
    } else {
        if (!sdl_n64_save_exists()) { free(f); SDL_SetError("no saved game"); return NULL; }
        uint8_t h[HDR];
        flashram_read(h, 0, HDR);
        size_t raw = rd32(h + 4), comp = rd32(h + 8);
        uint8_t *cbuf = malloc((comp + 1) & ~(size_t)1);
        int ok = cbuf && alloc_blocks(f, raw);
        if (ok) {
            flashram_read(cbuf, HDR, (comp + 1) & ~(size_t)1);
            ok = checksum(cbuf, comp) == rd32(h + 12) && decompress(cbuf, comp, f, raw);
        }
        free(cbuf);
        if (!ok) {
            for (int i = 0; i < f->nblk; i++) free(f->blk[i]);
            free(f->blk); free(f);
            SDL_SetError("could not read the saved game");
            return NULL;
        }
        f->len = raw;
        g_cache_blk = f->blk; g_cache_nblk = f->nblk; g_cache_len = raw; f->shared = 1;
        n64_save_open_ms += get_ticks_ms() - t0;
        n64_save_opens++;
    }
    SDL_RWops *c = SDL_AllocRW();
    c->size = sv_size; c->seek = sv_seek; c->read = sv_read; c->write = sv_write; c->close = sv_close;
    c->hidden.unknown.data1 = f;
    return c;
}

/* ---- settings, in the last sector: 'A1PF', then one byte per setting ---- */
int sdl_n64_settings_load(uint8_t *out, int n)
{
    int total = flash_size();
    if (total <= SETTINGS_SIZE) return 0;
    uint8_t buf[256] __attribute__((aligned(16)));
    if (n > (int)sizeof buf - 4) n = (int)sizeof buf - 4;
    flashram_read(buf, (size_t)total - SETTINGS_SIZE, sizeof buf);
    if (memcmp(buf, "A1PF", 4)) return 0;
    memcpy(out, buf + 4, (size_t)n);
    return 1;
}
int sdl_n64_settings_store(const uint8_t *in, int n)
{
    int total = flash_size();
    if (total <= SETTINGS_SIZE) return 0;
    /* the whole sector, from our own buffer: for a part of one libdragon takes 16 KB
     * itself, and stops the game if there isn't any (4 MB, at a level's end) */
    uint8_t *buf = memalign(16, SETTINGS_SIZE);
    if (!buf) return 0;
    memset(buf, 0, SETTINGS_SIZE);
    memcpy(buf, "A1PF", 4);
    if (n > 252) n = 252;   /* (what sdl_n64_settings_load reads) */
    memcpy(buf + 4, in, (size_t)n);
    const int ok = flashram_write(buf, (size_t)total - SETTINGS_SIZE, SETTINGS_SIZE) >= 0;
    free(buf);
    return ok;
}
