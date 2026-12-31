/*
 * Reserved memory pools for the N64 build.
 *
 * Anything allocated in the middle of play stays where it lands, and when a
 * level ends and its graphics (~2.5 MB) are freed, those leftovers split the
 * freed space into pieces too small for the next level's graphics. So the
 * things that come and go during play get blocks of their own, reserved
 * before the first level loads:
 *
 *   sound data   512 KB  Aleph One's SoundData vectors (SoundFile.h), 1-60 KB each
 *   fonts         72 KB  baked bitmap fonts (sdl2-n64/src/ttf_n64.c)
 *   AL buffers   132 KB  the mixer's 4 KB streaming buffers (al-n64/src/al_n64.c):
 *                        33 fixed slots (8 channels x 4 + 1), so they can't fragment
 *
 * The variable-size pools use a first-fit free list that merges neighbours on
 * free. When the sound pool is full the sound cache is emptied
 * (n64_low_memory) and the allocation retried; any pool falls back to malloc
 * when it can't fit a request. Blocks outside a pool are freed with free().
 */
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <malloc.h>

#define ALIGN 16
/* without the Expansion Pak (4 MB: sdl2-n64's n64_low_ram) a smaller sound cache:
 * sounds are read from the cartridge again more often */
extern int n64_low_ram;
/* 4 MB: 64 KB, reserved at startup: sounds load into it, the least recently
 * played unloaded when it's full, so they don't scatter holes through the
 * heap (only a sound bigger than all of it goes there) */
#define SOUND_POOL_SIZE (n64_low_ram ? 64 * 1024 : 512 * 1024)
typedef struct blk { uint32_t size; uint32_t used; struct blk *next; uint32_t pad; } blk_t;  /* 16 bytes */
typedef struct { uint8_t *base; size_t size; blk_t *first; } pool_t;

extern size_t n64_low_memory(size_t n);

static void pool_init(pool_t *p, size_t size)
{
    p->base = memalign(ALIGN, size);
    if (!p->base) return;
    p->size = size;
    p->first = (blk_t *)p->base;
    p->first->size = (uint32_t)(size - sizeof(blk_t));
    p->first->used = 0;
    p->first->next = NULL;
}

static void *pool_take(pool_t *p, size_t n)
{
    n = (n + ALIGN - 1) & ~(size_t)(ALIGN - 1);
    for (blk_t *b = p->first; b; b = b->next) {
        if (b->used || b->size < n) continue;
        if (b->size >= n + sizeof(blk_t) + 64) {           /* split */
            blk_t *rest = (blk_t *)((uint8_t *)(b + 1) + n);
            rest->size = (uint32_t)(b->size - n - sizeof(blk_t));
            rest->used = 0;
            rest->next = b->next;
            b->next = rest;
            b->size = (uint32_t)n;
        }
        b->used = 1;
        return b + 1;
    }
    return NULL;
}

static int pool_has(const pool_t *p, const void *ptr)
{
    return p->base && (const uint8_t *)ptr >= p->base && (const uint8_t *)ptr < p->base + p->size;
}

static void pool_give(pool_t *p, void *ptr)
{
    ((blk_t *)ptr - 1)->used = 0;
    for (blk_t *c = p->first; c; c = c->next) {     /* merge free neighbours (address order) */
        if (c->used) continue;
        while (c->next && !c->next->used) {
            c->size += (uint32_t)sizeof(blk_t) + c->next->size;
            c->next = c->next->next;
        }
    }
}

/* ------------------------------------------------------------ sound data */
static pool_t g_sound;
void *n64_sound_alloc(size_t n)
{
    if (!g_sound.base) pool_init(&g_sound, SOUND_POOL_SIZE);
    if (!n) n = 1;
    void *ptr = g_sound.base ? pool_take(&g_sound, n) : NULL;
    while (!ptr && g_sound.base && n64_low_memory(n))   /* unload least recently played sounds until it fits */
        ptr = pool_take(&g_sound, n);
    /* 4 MB: still no room, every sound in memory playing: cut off the least
     * important one (SoundManager.cpp), unload it, and try again */
    extern int n64_steal_sound(void);
    for (int tries = 0; !ptr && n64_low_ram && g_sound.base && tries < 8 && n64_steal_sound(); tries++) {
        ptr = pool_take(&g_sound, n);
        while (!ptr && n64_low_memory(n)) ptr = pool_take(&g_sound, n);
    }
    return ptr ? ptr : malloc(n);
}
void n64_sound_free(void *ptr)
{
    if (!ptr) return;
    if (pool_has(&g_sound, ptr)) pool_give(&g_sound, ptr); else free(ptr);
}

/* ------------------------------------------------------------ fonts */
static pool_t g_font;
void *n64_font_alloc(size_t n)
{
    if (!g_font.base) pool_init(&g_font, n64_low_ram ? 40 * 1024 : 72 * 1024);
    if (!n) n = 1;
    void *ptr = g_font.base ? pool_take(&g_font, n) : NULL;
    return ptr ? ptr : malloc(n);
}
void n64_font_free(void *ptr)
{
    if (!ptr) return;
    if (pool_has(&g_font, ptr)) pool_give(&g_font, ptr); else free(ptr);
}

/* ------------------------------------------------------------ AL buffers */
#define AL_SLOT  4096
#define AL_SLOTS 33
#define AL_SLOTS_NOW (n64_low_ram ? 8 : AL_SLOTS)	/* 4 MB: fewer reserved; the rest from the heap */
static uint8_t *g_al;
static uint8_t g_al_used[AL_SLOTS];
void *n64_albuf_alloc(size_t n)
{
    if (!g_al) g_al = memalign(ALIGN, AL_SLOT * AL_SLOTS_NOW);
    if (g_al && n <= AL_SLOT)
        for (int i = 0; i < AL_SLOTS_NOW; i++)
            if (!g_al_used[i]) { g_al_used[i] = 1; return g_al + i * AL_SLOT; }
    return malloc(n ? n : 1);
}
void n64_albuf_free(void *ptr)
{
    if (!ptr) return;
    if (g_al && (uint8_t *)ptr >= g_al && (uint8_t *)ptr < g_al + AL_SLOT * AL_SLOTS_NOW)
        g_al_used[((uint8_t *)ptr - g_al) / AL_SLOT] = 0;
    else
        free(ptr);
}
size_t n64_albuf_slot_size(void) { return AL_SLOT; }

/* Reserve all pools now (called at startup, before any level loads). */
void n64_pools_init(void)
{
    if (!g_sound.base) pool_init(&g_sound, SOUND_POOL_SIZE);
    if (!g_font.base) pool_init(&g_font, n64_low_ram ? 40 * 1024 : 72 * 1024);
    if (!g_al) g_al = memalign(ALIGN, AL_SLOT * AL_SLOTS_NOW);
}
