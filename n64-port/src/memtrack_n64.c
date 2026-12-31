/*
 * Allocation tracker for the N64 build (debugging aid).
 *
 * malloc/calloc/realloc/memalign/free are wrapped at link time
 * (-Wl,--wrap=..., see Makefile.n64). Every live allocation of 1 KB or more is
 * kept in a hash table with a short backtrace. memtrack_report() groups them
 * by call site and lists the sites holding the most memory, plus what's left
 * in smaller blocks. Addresses map to functions with mips64-elf-addr2line.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <malloc.h>
#include <backtrace.h>
#include <n64sys.h>

#define TRACK_MIN   1024
#define TRACK_SLOTS 512           /* power of two (some 150 to 250 in use; 1024 took 24 KB, that level 28 needs on 4 MB) */
#define TRACK_DEPTH 4

typedef struct { void *ptr; uint32_t size; void *bt[TRACK_DEPTH]; } track_t;
static track_t g_track[TRACK_SLOTS];
static int g_busy;
static uint32_t g_overflow;       /* tracked-size allocations that didn't fit */
static size_t g_last_failed;
static void *g_fail_bt[6];
static int g_fail_depth;
unsigned memtrack_last_failed_size(void) { return (unsigned)g_last_failed; }
static void note_failure(size_t n)
{
    g_last_failed = n;
    if (!g_busy) { g_busy = 1; g_fail_depth = backtrace(g_fail_bt, 6); g_busy = 0; }
}
/* "N bytes from a b c ..." for the last failed allocation, or "" if none. */
int memtrack_failure(char *buf, int len)
{
    if (!g_last_failed) { if (len) buf[0] = 0; return 0; }
    int o = snprintf(buf, len, "last failed alloc: %u bytes from", (unsigned)g_last_failed);
    for (int i = 1; i < g_fail_depth && o < len; i++)
        o += snprintf(buf + o, len - o, " %08lx", (unsigned long)(uintptr_t)g_fail_bt[i]);
    return o;
}

void *__real_malloc(size_t);
void *__real_calloc(size_t, size_t);
void *__real_realloc(void *, size_t);
void *__real_memalign(size_t, size_t);
void __real_free(void *);

static unsigned slot_of(void *p) { return ((uintptr_t)p >> 3) * 2654435761u >> 22 & (TRACK_SLOTS - 1); }

/* Freed entries leave tombstones so later entries stay reachable. Left alone they
 * fill the table, and then every free() - also of the small blocks that are never
 * tracked - walks all the slots: game logic got slower with every level load.
 * Now small blocks skip the lookup, and the table is cleaned up once a quarter of
 * it is tombstones. */
static int g_tombs;
static void track_rehash(void)
{
    for (int i = 0; i < TRACK_SLOTS; i++) if (g_track[i].ptr == (void *)1) g_track[i].ptr = 0;
    g_tombs = 0;
    for (int moved = 1; moved; ) {        /* move entries cut off from their home slot back into reach */
        moved = 0;
        for (int i = 0; i < TRACK_SLOTS; i++) {
            if (!g_track[i].ptr) continue;
            for (unsigned j = slot_of(g_track[i].ptr); (int)j != i; j = (j + 1) & (TRACK_SLOTS - 1))
                if (!g_track[j].ptr) { g_track[j] = g_track[i]; g_track[i].ptr = 0; moved = 1; break; }
        }
    }
}

static void track_add(void *p, size_t size)
{
    if (!p || size < TRACK_MIN || g_busy) return;
    unsigned i = slot_of(p);
    for (int k = 0; k < TRACK_SLOTS; k++, i = (i + 1) & (TRACK_SLOTS - 1)) {
        if (!g_track[i].ptr || g_track[i].ptr == (void *)1) {
            if (g_track[i].ptr) g_tombs--;
            void *bt[TRACK_DEPTH + 2] = { 0 };
            g_busy = 1;
            int n = backtrace(bt, TRACK_DEPTH + 2);
            g_busy = 0;
            g_track[i].ptr = p; g_track[i].size = (uint32_t)size;
            for (int d = 0; d < TRACK_DEPTH; d++) g_track[i].bt[d] = (d + 2 < n) ? bt[d + 2] : 0;
            return;
        }
    }
    g_overflow++;
}
static void track_forget(void *p)
{
    unsigned i = slot_of(p);
    for (int k = 0; k < TRACK_SLOTS; k++, i = (i + 1) & (TRACK_SLOTS - 1)) {
        if (g_track[i].ptr == p) {
            g_track[i].ptr = (void *)1;   /* tombstone */
            if (++g_tombs > TRACK_SLOTS / 4) track_rehash();
            return;
        }
        if (!g_track[i].ptr) return;
    }
}
static void track_del(void *p)   /* (while it's still allocated: its size is asked) */
{
    if (p && malloc_usable_size(p) >= TRACK_MIN) track_forget(p);   /* (smaller: never tracked) */
}

/* When a large allocation fails, n64_low_memory() (SoundManager.cpp) unloads
 * the least recently played cached sound, and the allocation is retried, until
 * it fits or the cache is empty. Small allocations are
 * never retried, so the cache's own bookkeeping can't be cleared under it. */
#define RETRY_MIN 8192
extern size_t n64_low_memory(size_t n);
extern int sdl_n64_terminal_unreserve(void);   /* 8 MB: the screen block's part for 640x480 terminals (sdl_n64.c), after the sounds */
static int g_in_low_memory;
static int low_memory(size_t n)
{
    extern int n64_low_ram;   /* 4 MB: from 4 KB (the heap's gaps are small there) */
    if (g_in_low_memory) return 0;
    g_in_low_memory = 1;
    size_t freed = n < (n64_low_ram ? 4096 : RETRY_MIN) ? 0 : n64_low_memory(n);
    if (!freed) freed = sdl_n64_terminal_unreserve();
    g_in_low_memory = 0;
    return freed != 0;
}

/* ---- the level area (4 MB): small blocks made while a level's graphics
 * sets load (their frame and colour tables, each picture's record, the
 * texture index's entries: n64_level_arena_set around that, shapes.cpp)
 * are packed end to end in 16 KB pieces instead of scattered through the
 * heap. They all live as long as the level's graphics, so they're never
 * freed one by one (free() leaves them), only all together when the next
 * graphics load starts (n64_level_arena_reset). Each has an 8-byte header
 * with its size, for realloc. */
#define LA_MAX   1024          /* bigger blocks (raw pictures, big tables) still go to the heap */
#define LA_PIECE (16 * 1024)
#define LA_PIECES 160
static uint8_t *g_la_piece[LA_PIECES];
static int g_la_n;
static size_t g_la_used;        /* in the last piece */
static int g_la_on;
static void *g_la_lo = (void *)~(uintptr_t)0, *g_la_hi = 0;   /* (quick test before the list) */
int n64_level_arena_set(int on) { int was = g_la_on; g_la_on = on; return was; }
static int la_has(const void *p)
{
    if (!g_la_n || p < g_la_lo || p >= g_la_hi) return 0;
    for (int i = 0; i < g_la_n; i++)
        if ((const uint8_t *)p >= g_la_piece[i] && (const uint8_t *)p < g_la_piece[i] + LA_PIECE) return 1;
    return 0;
}
static void *la_alloc(size_t n, size_t align)
{
    if (align < 8) align = 8;
    for (int tries = 0; tries < 2; tries++) {
        if (g_la_n) {
            uintptr_t base = (uintptr_t)g_la_piece[g_la_n - 1];
            uintptr_t at = (base + g_la_used + 8 + align - 1) & ~(uintptr_t)(align - 1);
            if (at + n <= base + LA_PIECE) {
                ((uint32_t *)at)[-1] = (uint32_t)n;
                g_la_used = at + n - base;
                return (void *)at;
            }
        }
        if (g_la_n == LA_PIECES) return NULL;
        uint8_t *piece = __real_memalign(16, LA_PIECE);
        while (!piece && low_memory(LA_PIECE)) piece = __real_memalign(16, LA_PIECE);
        if (!piece) return NULL;
        g_la_piece[g_la_n++] = piece; g_la_used = 0;
        if ((void *)piece < g_la_lo) g_la_lo = piece;
        if ((void *)(piece + LA_PIECE) > g_la_hi) g_la_hi = piece + LA_PIECE;
    }
    return NULL;
}
void n64_level_arena_reset(void)
{
    for (int i = 0; i < g_la_n; i++) __real_free(g_la_piece[i]);
    g_la_n = 0; g_la_used = 0;
    g_la_lo = (void *)~(uintptr_t)0; g_la_hi = 0;
}
unsigned n64_level_arena_kb(void) { return (unsigned)(g_la_n * (LA_PIECE / 1024)); }

/* 8 MB: the screen's memory (sdl_n64.c, video_init). While the display starts
 * (n64_screen_serve: how much it has taken, else -1) its framebuffers come from
 * here, and its free() of them leaves the block alone. With the display closed
 * it's open again: libdragon's crash screen closes it and asks for its own. */
#define SCREEN_FB_MIN (320 * 240 * 2)
uint8_t *n64_screen_block;
extern int n64_low_ram;   /* sdl_n64.c: no Expansion Pak */
size_t n64_screen_block_size;
int n64_screen_serve = -1;
static int g_screen_fbs;   /* framebuffers in it */

/* ---- the smallest blocks (8 MB; Infinity and Marathon 1, 4 MB too): file names, open files and the like
 * outlive a game, and each stayed where it was made, somewhere in the biggest free
 * piece. After a few games nothing there was 150 KB long, and the menu stopped for
 * want of its picture. (8 MB: once a terminal had been read, the menu after the next
 * game had no two pieces of 600 KB, and came up at 320x240: 4 MB free, cut up by some
 * fifty of these.) They come from one place now, taken when the game starts:
 * 1 KB pages, each cut into blocks of one size. Full: the heap, as before. */
#ifdef N64_GAME_M1
#define SM_MAX 208     /* (its blocks of 96 to 200 bytes did the same after some ten levels; up to 1 KB, they filled it. 4 MB: 80) */
#define SM_PAGES 512   /* (Marathon 1 filled 224 in its first game, and its menu came up at 320x240 after most) */
#else
#define SM_MAX 80
#define SM_PAGES 224   /* (8 MB: Marathon 2 used 163 after six games with terminals) */
#endif
static int g_sm_pages;
static uint8_t *g_sm;
static uint8_t g_sm_size[SM_PAGES];   /* each page's blocks, in 16 bytes (0: not used yet) */
static void *g_sm_free[SM_MAX / 16 + 1];
static inline int sm_has(const void *p) { return g_sm && (uintptr_t)p - (uintptr_t)g_sm < (uintptr_t)g_sm_pages * 1024; }
static inline size_t sm_size(const void *p) { return g_sm_size[((uintptr_t)p - (uintptr_t)g_sm) >> 10] * 16; }
void n64_small_blocks_start(void)   /* (main, first thing: so they're at the front) */
{
#ifdef N64_GAME_M2
    if (n64_low_ram) return;   /* (there the game starts again when the menu wouldn't fit: interface.cpp) */
#endif
    g_sm_pages = n64_low_ram ? 32 : SM_PAGES;
    if (!(g_sm = __real_memalign(16, (size_t)g_sm_pages * 1024))) g_sm_pages = 0;
}
static int g_sm_next;   /* (the first page not used yet) */
static void *sm_alloc(size_t n)
{
    if (!g_sm || !n || n > SM_MAX || (n > 80 && n64_low_ram)) return NULL;
    const int c = (int)((n + 15) / 16);
    if (!g_sm_free[c]) {
        if (g_sm_next == g_sm_pages) return NULL;
        uint8_t *page = g_sm + 1024 * g_sm_next;
        g_sm_size[g_sm_next++] = (uint8_t)c;
        for (int at = 0; at + c * 16 <= 1024; at += c * 16) { *(void **)(page + at) = g_sm_free[c]; g_sm_free[c] = page + at; }
    }
    void *p = g_sm_free[c];
    g_sm_free[c] = *(void **)p;
    return p;
}
static void sm_put(void *p) { const size_t c = sm_size(p) / 16; *(void **)p = g_sm_free[c]; g_sm_free[c] = p; }

void *__wrap_malloc(size_t n)
{
    if (g_la_on && n && n <= LA_MAX) { void *q = la_alloc(n, 8); if (q) return q; }
    void *p = sm_alloc(n);
    if (p) return p;
    p = __real_malloc(n);
    while (!p && n && low_memory(n)) p = __real_malloc(n);
    if (!p && n) note_failure(n);
    track_add(p, n); return p;
}
void *__wrap_calloc(size_t a, size_t b)
{
    if (g_la_on && a * b && a * b <= LA_MAX) { void *q = la_alloc(a * b, 8); if (q) { memset(q, 0, a * b); return q; } }
    void *p = sm_alloc(a * b);
    if (p) return memset(p, 0, a * b);
    p = __real_calloc(a, b);
    while (!p && a * b && low_memory(a * b)) p = __real_calloc(a, b);
    if (!p && a * b) note_failure(a * b);
    track_add(p, a * b); return p;
}
/* memalign looks for more than it needs (room to move up to an aligned place), so a big
 * picture couldn't go back into the hole the same picture had left, exactly its size and
 * aligned already: on 4 MB the menu after a game had two such holes, 150 KB each, and
 * stopped for want of 150 KB. malloc takes the smallest piece that fits: kept if it's aligned */
static void *exact_hole(size_t al, size_t n)
{
    if (n < 32768) return NULL;
    void *p = __real_malloc(n);
#ifndef N64_GAME_M2
    /* not aligned, but the hole may be a few bytes bigger, enough to move up in: the
     * bytes before are taken on their own, then what's left again (seen: a hole of
     * 150 KB and 88 bytes, 8 too few for memalign) */
    const size_t up = p ? -(uintptr_t) p & (al - 1) : 0;
    if (up >= 16) {   /* (a block of its own is 16 at least) */
        __real_free(p);
        void *q = __real_malloc(n + up);
        if (q == p) {   /* (cut to the bytes before: the rest is free again, and starts aligned) */
            q = __real_realloc(q, up - 8);
            void *r = q == p ? __real_malloc(n) : NULL;
            __real_free(q);
            if (r && !((uintptr_t) r & (al - 1))) return r;
            __real_free(r);
        } else __real_free(q);
        return NULL;
    }
#endif
    if (p && ((uintptr_t) p & (al - 1))) { __real_free(p); p = NULL; }
    return p;
}
void *__wrap_memalign(size_t al, size_t n)
{
    if (n64_screen_serve >= 0 && n64_screen_block && n >= SCREEN_FB_MIN && n64_screen_serve + n <= n64_screen_block_size) {
        void *q = n64_screen_block + n64_screen_serve;
        n64_screen_serve += n;
        g_screen_fbs++;
        return q;
    }
    if (g_la_on && n && n <= LA_MAX && al <= 16) { void *q = la_alloc(n, al); if (q) return q; }
    void *p = n64_low_ram ? exact_hole(al, n) : NULL;
    if (!p) p = __real_memalign(al, n);
    if (!p && !n64_low_ram) p = exact_hole(al, n);
    while (!p && n && low_memory(n)) p = __real_memalign(al, n);
    if (!p && n) note_failure(n);
    track_add(p, n); return p;
}
void *__wrap_realloc(void *old, size_t n)
{
    if (old && la_has(old)) {   /* (from the level area: moved, the old one left) */
        void *q = n ? __wrap_malloc(n) : NULL;
        if (q) { size_t o = ((uint32_t *)old)[-1]; memcpy(q, old, o < n ? o : n); }
        return q;
    }
    if (!old) return __wrap_malloc(n);
    if (sm_has(old)) {
        const size_t o = sm_size(old);
        if (n && n <= o) return old;
        void *q = n ? __wrap_malloc(n) : NULL;
        if (q) memcpy(q, old, o);
        if (q || !n) sm_put(old);
        return q;
    }
    /* asked before it moves: afterwards the old block is free, and what's there may be anything
     * (it stopped a 4 MB game in the middle of saving) */
    const int tracked = malloc_usable_size(old) >= TRACK_MIN;
    void *p = __real_realloc(old, n);
    while (!p && n && low_memory(n)) p = __real_realloc(old, n);
    if (!p && n) note_failure(n);
    if (p || n == 0) { if (tracked) track_forget(old); track_add(p, n); }
    return p;
}
void __wrap_free(void *p)
{
    if (!p || la_has(p)) return;
    if ((uintptr_t)p - (uintptr_t)n64_screen_block < n64_screen_block_size) {   /* a framebuffer in the screen's block */
        if (--g_screen_fbs == 0) n64_screen_serve = 0;
        return;
    }
    if (sm_has(p)) { sm_put(p); return; }
    track_del(p); __real_free(p);
}

/* Groups live tracked blocks by call site (the first three frames) and lists
 * the sites holding the most memory. */
int memtrack_report(char *buf, int len)
{
    enum { MAXSITES = 64 };
    static struct { void *bt[3]; uint32_t bytes, count, largest; } site[MAXSITES];
    int nsites = 0, used = 0;
    uint32_t tracked = 0, blocks = 0;
    memset(site, 0, sizeof site);
    for (int i = 0; i < TRACK_SLOTS; i++) {
        track_t *t = &g_track[i];
        if (!t->ptr || t->ptr == (void *)1) continue;
        tracked += t->size; blocks++;
        int s = 0;
        for (; s < nsites; s++)
            if (site[s].bt[0] == t->bt[0] && site[s].bt[1] == t->bt[1] && site[s].bt[2] == t->bt[2]) break;
        if (s == nsites) {
            if (nsites == MAXSITES) continue;
            memcpy(site[s].bt, t->bt, sizeof site[s].bt); nsites++;
        }
        site[s].bytes += t->size; site[s].count++;
        if (t->size > site[s].largest) site[s].largest = t->size;
    }
    heap_stats_t hs; sys_get_heap_stats(&hs);
    used += snprintf(buf + used, len - used, ">=1KB: %u KB in %u blocks%s; smaller: ~%d KB (level area %u KB)\n",
                     (unsigned)(tracked / 1024), (unsigned)blocks, g_overflow ? " (table full)" : "",
                     hs.used / 1024 - (int)(tracked / 1024), (unsigned)(g_la_n * (LA_PIECE / 1024)));
    /* two columns: size, count, then the 2nd and 3rd frames (the 1st is
     * nearly always malloc's own caller: operator new, surface_new...) */
    for (int k = 0; k < 24 && used < len - 1; k++) {
        int best = -1;
        for (int s = 0; s < nsites; s++) if (site[s].bytes && (best < 0 || site[s].bytes > site[best].bytes)) best = s;
        if (best < 0) break;
        used += snprintf(buf + used, len - used, "%4uK%-3u %06lx %06lx%s",
                         (unsigned)(site[best].bytes / 1024), (unsigned)site[best].count,
                         (unsigned long)site[best].bt[1] & 0xffffff, (unsigned long)site[best].bt[2] & 0xffffff,
                         (k & 1) ? "\n" : "  ");
        site[best].bytes = 0;
    }
    return used;
}
