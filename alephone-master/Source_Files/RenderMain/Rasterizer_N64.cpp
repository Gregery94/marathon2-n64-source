/*
 * N64 RDP rasterizer: see Rasterizer_N64.h.
 */
#include "cseries.h"

#if defined(A1_N64) && defined(N64_RDP)

#include "Rasterizer_N64.h"
#include "render.h"
#include "scottish_textures.h"
#include "textures.h"
#include "collection_definition.h"
#include "world.h"
#include "map.h"
#include "screen.h"
#include "shell.h"	// screen_mode_data (its gamma)
#include "fades.h"	// get_actual_gamma_adjust (the sky's own colours)
#include "ViewControl.h"
#include <unordered_map>
#include <algorithm>
#include <vector>
#include "SDL.h"
#include <cmath>
#include <cstring>
#include <malloc.h>

extern "C" {
#include <n64sys.h>
#include <surface.h>
#include <rdpq.h>
#include <rdpq_mode.h>
#include <rdpq_tex.h>
#include <rdpq_tri.h>
#include <rdpq_attach.h>
#include <rdpq_rect.h>
#include <dma.h>
#include <dragonfs.h>
#include "n64_fine_yaw.h"
}
#include "rsp_surface_n64.h"

extern SDL_Surface *world_pixels;            // its palette is the current world colour table
extern SDL_Surface *n64_main_surface();      // screen.cpp: the 16-bit screen surface we draw into
extern short number_of_shading_tables;
#include "n64_infection.h"
extern void n64_fade_apply(struct color_table *ct);	// fades.cpp

/* --------------------------------------------------------------- textures */

#define WALL_TEX 32      // walls and floors: WALL_TEX x WALL_TEX, 16 colours (CI4)
#define WALL_TEX_HI 64   // control panels (switches, terminals, rechargers): sharper

extern "C" { uint32_t n64_rdp_wait_us, n64_rast_us, n64_rast_n, n64_tlut_us, n64_tlut_n; }	// debug overlay: RDP wait; time in this file's drawing calls (both part of R), and how many
extern "C" int n64_low_ram;	// sdl2-n64: no Expansion Pak
extern "C" void sdl_n64_load_alive(void);	// sdl2-n64: tells the watchdog a load is still going
extern "C" int sdl_n64_terminal_unreserve(void);	// sdl2-n64: the 640x480 terminal screen's memory, given up
extern "C" { uint32_t n64_cat_us[4], n64_cat_n[4], n64_rdp_cyc[4], n64_part_us[4], n64_hdr_ticks; int n64_rdp_test; }	// draw test (pause menu): 0 normal, 2 nothing sent to the RDP, 3 no commands at all, 4-6 as 2 without walls+floors / sprites / sky at all	// by kind: 0 walls, 1 floors/ceilings, 2 sky, 3 sprites
static int g_cat;
struct N64RastTimer { uint32_t t0; N64RastTimer(int c) : t0(n64_fine_us()) { g_cat = c; }
	~N64RastTimer() { uint32_t d = n64_fine_us() - t0; n64_rast_us += d; n64_rast_n++; n64_cat_us[g_cat] += d; n64_cat_n[g_cat]++; } };

// A texture's record: ~50 bytes (it was ~120 with the lookups kept in it,
// now in TexMemo below; with its slot in a hash map, ~140, times ~1,500 a
// level). Records sit in blocks of 128 (stable addresses); a picture finds
// its own through its number, kept in its bitmap_definition's unused field
// (find_tex).
struct N64Tex {
	uint8 *pixels = nullptr;   // 16-byte aligned, written back from the cache
	int16 w = 0, h = 0, stride = 0;
	bool ci4 = false;          // CI4 wall/floor texture (else CI8 sprite, index 0 transparent)
	bool rgba = false;         // full-colour 64x64 control panel: RGBA5551, 65x65 in rows of 68, alpha = glowing
	bool alpha = false;        // CI4: entry 0 is see-through (windows, grates)
	bool landscape = false;    // CI8 sky panorama, row by row (no transparency)
	bool borrowed = false;     // pixels are the shapes collection's own (a full-size sky): not ours to free
	bool quarter_ram = false;  // kept at a quarter of the original size (Survival's aliens: n64_sprite_quarter)
	bool stream_only = false;  // 4 MB: no copy in RAM: its quarter-size one streams from rom:/Sprites.n64s while drawn
	int8 hs = 1, vs = 1;       // landscape: how much smaller than the original it is
	uint8 idx[16] = {0};       // CI4: the palette colour each of the 16 entries stands for
	uint16_t *tlut = nullptr;  // rgba at full size (128x128): 8-bit, these 256 RGBA5551 colours (alpha = glowing). landscape: a full-colour sky's own
	mutable rspq_block_t *upload = nullptr;   // CI4: its texture upload, recorded once and replayed (bind)
	short stream_c = -1, stream_b = -1;       // a halved sprite with a full-size copy to stream (collection, bitmap)
	const bitmap_definition *owner = nullptr; // the picture it's for (find_tex checks it); none: a free slot
};
// The lookups' last answers for textures drawn lately (they were in every
// record): get_tlut's colour tables (0: lit, 1: its glow pass), and a
// sprite's strips with glowing pixels (bit k: strip k of glow_strip rows),
// for the lights glow_table/glow_dark. A small table by the texture's
// address; one pushed out just works them out again.
struct TexMemo {
	const N64Tex *t = nullptr;
	const void *memo_table[2] = { nullptr, nullptr }, *memo_dark[2] = { nullptr, nullptr };
	uint16_t *memo_tl[2] = { nullptr, nullptr };
	uint32_t memo_gen[2] = { 0, 0 };
	const void *glow_table = nullptr, *glow_dark = nullptr;
	int glow_strip = 0;
	uint64_t glow_mask = 0;
};
static TexMemo g_tex_memo[256];
static inline void tex_memo_forget(const N64Tex *t)	// (a record reused for other pixels: a streamed frame)
{
	TexMemo &m = g_tex_memo[(((uintptr_t) t >> 4) ^ ((uintptr_t) t >> 12)) & 255];
	if (m.t == t) m = TexMemo();
}
static TexMemo &tex_memo(const N64Tex *t)
{
	TexMemo &m = g_tex_memo[(((uintptr_t) t >> 4) ^ ((uintptr_t) t >> 12)) & 255];
	if (m.t != t) { m = TexMemo(); m.t = t; }
	return m;
}
// 4 MB: a level's textures packed end to end in big blocks (32 KB, or one
// texture's size if bigger), all given back together when the level's
// graphics go (n64_rdp_textures_clear): thousands of small textures no
// longer leave holes all over memory. A texture freed alone (rare: one
// replaced) just stays until then. With 8 MB: each its own block, as before.
extern "C" int n64_level_arena_set(int on);	// src/memtrack_n64.c
static std::vector<uint8 *> g_tex_chunks;
static std::vector<size_t> g_tex_chunk_size;
int n64_tex_failed;	// textures that found no room this level (shapes.cpp says so)
static uint8 *g_tex_cur = nullptr;
static size_t g_tex_left = 0;
#define N64_TEX_CHUNK (32 * 1024)
static void *n64_tex_alloc(size_t n)
{
	if (!n64_low_ram) return memalign(16, n);
	n = (n + 15) & ~(size_t) 15;
	if (n > g_tex_left) {
		// a 32 KB block, or smaller ones when memory is in pieces (level 3
		// found no 32 KB gap: its walls were left without textures)
		size_t cs = n > N64_TEX_CHUNK ? n : N64_TEX_CHUNK;
		uint8 *c = (uint8 *) memalign(16, cs);
		while (!c && cs > n) {	// (down to what's asked for: the small gaps are all that's left on level 28)
			cs = cs / 2 > n ? cs / 2 : n;
			c = (uint8 *) memalign(16, cs);
		}
		if (!c) { n64_tex_failed++; return nullptr; }
		if (g_tex_chunks.capacity() < 512) {	// (room for every block, made once, outside the level area)
			const int was = n64_level_arena_set(0);
			g_tex_chunks.reserve(512); g_tex_chunk_size.reserve(512);
			n64_level_arena_set(was);
		}
		g_tex_chunks.push_back(c);
		g_tex_chunk_size.push_back(cs);
		g_tex_cur = c; g_tex_left = cs;
	}
	void *p = g_tex_cur;
	g_tex_cur += n; g_tex_left -= n;
	return p;
}
static void n64_tex_free(void *p)
{
	if (!p) return;
	if (n64_low_ram) {
		for (size_t i = 0; i < g_tex_chunks.size(); i++)
			if ((uint8 *) p >= g_tex_chunks[i] && (uint8 *) p < g_tex_chunks[i] + g_tex_chunk_size[i]) return;	// (in a block: freed with it)
	}
	free(p);
}
static void n64_tex_chunks_free()
{
	for (uint8 *c : g_tex_chunks) free(c);
	g_tex_chunks.clear(); g_tex_chunk_size.clear();
	g_tex_cur = nullptr; g_tex_left = 0;
}
static void free_tex(N64Tex &t)
{
	if (t.upload) { rspq_wait(); rspq_block_free(t.upload); t.upload = nullptr; }	// the RSP may still be using it
	if (!t.borrowed) n64_tex_free(t.pixels);
	n64_tex_free(t.tlut);
}
// The records: blocks of 128, a free list, and each picture's record number
// (+1) in its bitmap_definition's unused[0..1] (0: none). No search: the
// number is checked against the record's owner, so a stale one (a picture
// freed and its memory reused) is just not found.
#define TEX_BLOCK 32	// (1.7 KB: 128 were 6.6 KB in one piece, which level 28 on 4 MB didn't have left, with 68 KB free)
static std::vector<N64Tex *> g_tex_blocks;
static std::vector<uint32> g_tex_free;
static uint32 g_tex_count;	// slots made
static uint32_t g_tex_gen = 1;	// (bumped when records go: kept for anything that remembered one)
static inline N64Tex &tex_slot(uint32 i) { return g_tex_blocks[i / TEX_BLOCK][i % TEX_BLOCK]; }
static inline uint32 tex_id_of(const bitmap_definition *b)
{
	return ((uint32) (uint16) b->unused[0] << 16) | (uint16) b->unused[1];
}
static inline void tex_id_set(const bitmap_definition *b, uint32 id)
{
	bitmap_definition *w = const_cast<bitmap_definition *>(b);
	w->unused[0] = (int16) (id >> 16); w->unused[1] = (int16) (id & 0xFFFF);
}
static N64Tex *tex_lookup(const bitmap_definition *b)
{
	if (!b) return nullptr;
	const uint32 id = tex_id_of(b);
	if (!id || id > g_tex_count) return nullptr;
	N64Tex &t = tex_slot(id - 1);
	return t.owner == b ? &t : nullptr;
}
static void free_tex(N64Tex &t);
static void tex_erase(const bitmap_definition *b)
{
	N64Tex *t = tex_lookup(b);
	if (!t) return;
	free_tex(*t);
	const uint32 id = tex_id_of(b);
	*t = N64Tex();
	g_tex_free.push_back(id - 1);
	tex_id_set(b, 0);
	g_tex_gen++;
}
static void tex_put(const bitmap_definition *b, const N64Tex &v)
{
	tex_erase(b);
	uint32 i;
	if (!g_tex_free.empty()) { i = g_tex_free.back(); g_tex_free.pop_back(); }
	else {
		if (g_tex_count % TEX_BLOCK == 0) {
			const int was = n64_level_arena_set(0);	// (not in the level area: given back in n64_rdp_textures_clear)
			g_tex_blocks.push_back(new N64Tex[TEX_BLOCK]);
			n64_level_arena_set(was);
		}
		i = g_tex_count++;
	}
	N64Tex &t = tex_slot(i);
	t = v; t.owner = b;
	tex_id_set(b, i + 1);
}
static void tex_clear_all()
{
	for (uint32 i = 0; i < g_tex_count; i++) { N64Tex &t = tex_slot(i); if (t.owner) free_tex(t); }
	for (N64Tex *blk : g_tex_blocks) delete[] blk;
	std::vector<N64Tex *>().swap(g_tex_blocks);
	std::vector<uint32>().swap(g_tex_free);
	g_tex_count = 0; g_tex_gen++;
	for (auto &m : g_tex_memo) m = TexMemo();
}

static void sprite_stream_flush();
struct sky_memo;
static void sky_memo_clear();
// Fog (debug menu: off, far, mid, near): beyond its reach the visibility pass
// stops (RenderVisTree.cpp); towards it, walls, floors and sprites fade to
// the average of the sky's horizon rows, and that colour is in place of the
// sky, which isn't drawn. (n64_fog_black: all of it black.)
extern "C" { int n64_fog = 0; extern int n64_wireframe; }
// n64_fog: 0 AUTO (the default: Versus with 3 or 4 players, each view in a quarter of the
// screen, gets MID fog on the slow maps: the fade, no sky, nothing drawn past its reach;
// 1 or 2 players, and co-op, see everything), 1 OFF, 2-4 FAR/MID/NEAR with the fade
extern int n64_view_w;	// screen.cpp: a quarter's width while one is drawn (0: none)
static inline bool fog_fades() { return n64_fog == 0 || (n64_fog >= 2 && n64_fog <= 4); }	// (AUTO fades too: n64_fog_reach is 0 outside quarters)
extern bool n64_survival_active;	// src/survival_n64.cpp
extern bool n64_versus_active;	// Misc/interface.cpp
extern "C" const char *n64_hud_level_name(void);	// Misc/interface.cpp
// Versus maps so small that MID's reach cuts off nothing (measured from 70 spots in
// each: under 1% of what's in view): fog would only darken them and hide the sky.
// And those fast enough without it (the user's choice: fog on slow maps only; all four
// players at one spot, every place, 4 ways: under 24 fps in at most 10% of the views):
// of Marathon 2's, only House of Pain (19%) and Mars Needs Women (22 fps for 19) keep it. Return to Waldo is slow, but slower with it (16 fps for 18 with eight players: big floors cut up)
static bool fog_useless_here()
{
	static const char *const small_maps[] = { "Mortal But Me", "Shangri-La", "Ok, honeybunny", "Lack of Vision",
		"Giant Flaming Pit of Lava", "5-D ", "No Disintegrations",
		"Flight of the Toolator", "16th Parallel", "One Hit Wonder", "Ok, Who Wants Some", "Return to Waldo",
		"Spline", "Mars Needs Women", "Melatonin", "Got The Itchies", "Fortress Lh",	// Infinity
		"Carnage Palace", "E equals MC", "Spiral Insanity", "What Goes Up", "need to see my I.D." };	// Marathon 1 (and its Mars Needs Women, 5-D space). Pieces of the names: no Mac apostrophes
	const char *name = n64_hud_level_name();
	if (!strcmp(name, "Thunderdome")) return true;	// (the whole name: Infinity's Beyond Thunderdome isn't measured)
	for (const char *m : small_maps) if (strstr(name, m)) return true;
	return false;
}
extern "C" int n64_fog_reach(void)
{
	static const int reach[5] = { 18 * WORLD_ONE, 0, 24 * WORLD_ONE, 18 * WORLD_ONE, 10 * WORLD_ONE };
	if (n64_wireframe || n64_fog < 0 || n64_fog > 4) return 0;
	if (n64_fog == 0 && n64_survival_active) return 0;	// AUTO in Survival: no fog, in quarters too (the user's choice; it was NEAR)
	if (n64_fog == 0 && n64_view_w <= 0) return 0;	// AUTO: quarters only
	// AUTO in co-op: no fog (the user's choice; it was NEAR with four). Mostly slower with it: the
	// levels' walls hide the distance anyway, and big surfaces are cut up where it fades
	if (n64_fog == 0 && !n64_versus_active) return 0;
	if (n64_fog == 0 && fog_useless_here()) return 0;	// AUTO: no speed gained, or fast enough (the user's choice)
	return reach[n64_fog];
}
extern "C" { int n64_fog_black = 0; }	// the fog is the level's sky colour (the user's choice, once worked out from the full-colour skies); 1: black (the draw test BLACK FOG, sdl_n64.c)
static bool g_fog;	// this view
static bool g_no_sky;	// this view: fog of any kind is on, so no sky (what isn't drawn shows black, or the fade's colour)
static float g_fog_start, g_fog_inv;	// fog = (distance - start) * inv, 0..1
static float g_fog_rgb[3];	// 0..1
static const void *g_fog_of_tex, *g_fog_of_table; static uint32_t g_fog_of_sig;
// each level's fog colour, baked from its sky when the ROM is built
// (tools/bake_fog.py: rom:/Fog.n64): {has a sky, r, g, b} by level number, for
// the 8-bit skies and then for the full-colour ones 8 MB shows instead
extern "C" { extern int n64_old_sky, n64_low_ram; }	// shapes.cpp (draw test OLD SKY); sdl_n64.c
static uint8_t (*g_fog_table)[4]; static int g_fog_levels = -1;
extern "C" int n64_current_level(void);	// interface.cpp
extern bool n64_survival_active;	// src/survival_n64.cpp: its maps are in their own file (FogS.n64)
static bool fog_from_table(int level)
{
	static int which = -1;	// the table read: 0 the game's maps, 1 Survival's
	if (which != (n64_survival_active ? 1 : 0)) {
		which = n64_survival_active ? 1 : 0;
		free(g_fog_table); g_fog_table = nullptr; g_fog_levels = -1;
	}
	if (g_fog_levels < 0) {	// read once
		g_fog_levels = 0;
		if (FILE *f = fopen(which ? "rom:/FogS.n64" : "rom:/Fog.n64", "rb")) {
			uint8_t h[6];
			if (fread(h, 1, 6, f) == 6 && !memcmp(h, "N6FG", 4)) {
				const int n = (h[4] << 8) | h[5];
				g_fog_table = (uint8_t (*)[4]) malloc(2 * n * 4);
				if (g_fog_table && fread(g_fog_table, 4, 2 * n, f) == (size_t) (2 * n)) g_fog_levels = n;
			}
			fclose(f);
		}
	}
	if (level < 0 || level >= g_fog_levels) return false;
	const uint8_t *e = g_fog_table[level + (n64_low_ram || n64_old_sky ? 0 : g_fog_levels)];
	for (int k = 0; k < 3; k++) g_fog_rgb[k] = e[1 + k] / 255.0f;
	return true;
}
// how much of a surface at this distance (across the floor, from the viewer)
// still shows: the shade alpha the blender's fog uses (1 none, 0 all fog)
static inline float fog_keep(float dist)
{
	float f = (dist - g_fog_start) * g_fog_inv;
	return f <= 0 ? 1.0f : f >= 1 ? 0.0f : 1.0f - f;
}
static void tlut_cache_reset();
// the texture index's bucket table: made big enough up front, outside the
// level area (4 MB), so it's never one of the level area's blocks (only its
// entries are, and they go when it's emptied)
void n64_rdp_tex_index_ready()
{
	// (nothing to do now: the records need no table)
}
void n64_rdp_textures_clear()
{
	sky_memo_clear();	// (it points into the old level's textures and lights)
	tlut_cache_reset();	// (waits for the RDP, which may still be drawing from them; their colour tables go too)
	sprite_stream_flush();	// (the level's collections are being replaced)
	tex_clear_all();
	n64_tex_chunks_free();	// (4 MB: the blocks they were packed in)
	n64_tex_failed = 0;
}

/* ------------------------------------------------- full-size sprite frames */

// Sprites are kept at half size (all of a level's enemies at full size don't
// fit in RAM); tools/bake_sprites.py stores every one at full size in
// rom:/Sprites.n64s too, uncompressed, laid out as the textures here are. The
// frames being drawn are copied from the cartridge by DMA into a cache (no
// decoding: just their colours mapped to the level's palette once they're
// in); until a frame's copy is in, its halved one is drawn. The cache is a
// ring: new frames go after the last, replacing the oldest. Reads start and
// finish at the end of a frame (End), when the RDP has finished with every
// texture, so nothing it's drawing is ever overwritten.
const uint8 *n64_collection_remap(short collection);	// shapes.cpp: collection colour -> level palette
enum { SPRITE_CACHE_MAX = 384 * 1024, SPRITE_CACHE_MIN = 64 * 1024,
       SPRITE_RESERVE = 384 * 1024,   // memory left free for the rest of the level
       SPRITE_READ_PER_FRAME = 48 * 1024 };
struct SpriteFrame { uint32 off; uint16 w, h, stride; };
struct SpriteEntry { N64Tex tex; uint32 at = 0, len = 0; uint64_t ticket = 0; bool ready = false; uint32 used = 0; };	// used: 8 MB, the frame it was last drawn in
// key -> frame, in one sorted table: some thousand of them, each in a small block of its own,
// took twice the memory and left it in pieces (4 MB: level 28's graphics found no room on the
// console). Filled in one go (each key once), sorted when first looked at
struct SpriteIndex {
	struct Item { uint32 first; SpriteFrame second; };
	typedef const Item *iterator;
	std::vector<Item> v; bool sorted = true;
	SpriteFrame &operator[](uint32 key) { v.push_back({ key, {} }); sorted = false; return v.back().second; }
	iterator end() const { return v.data() + v.size(); }
	iterator find(uint32 key)
	{
		if (!sorted) { std::sort(v.begin(), v.end(), [](const Item &a, const Item &b) { return a.first < b.first; }); sorted = true; }
		iterator i = std::lower_bound(v.data(), v.data() + v.size(), key, [](const Item &a, uint32 k) { return a.first < k; });
		return i != end() && i->first == key ? i : end();
	}
	size_t count(uint32 key) { return find(key) != end(); }
	bool empty() const { return v.empty(); }
	void reserve(size_t n) { v.reserve(n); }
	void clear() { std::vector<Item>().swap(v); sorted = true; }
};
static SpriteIndex g_sp_index;	// (size << 24 | collection << 16 | bitmap); size 0: full, 1: quarter
static pi_addr_t g_sp_rom;
static bool g_sp_index_read;
static std::unordered_map<uint32, SpriteEntry> g_sp;
static uint8 *g_sp_arena;
static uint32 g_sp_size, g_sp_head;
static std::vector<uint32> g_sp_want;	// asked for while drawing this frame
extern "C" int n64_frame_open;	// (n64_view_sent, below)
void n64_rdp_sync();
static bool g_sp_lent;	// 4 MB: the cache lent to the terminal (n64_sprite_cache_lend)
static uint32 g_sp_frame = 1;	// counted at each frame's end (sprite_stream_update)
static std::unordered_map<uint32, uint32> g_sp_used;	// key -> the frame it was last drawn in

extern "C" { int n64_new_loads = 1; uint32_t n64_spr_load_us; }	// 0: draw test OLD LOADS (this cache and the sounds, as before); time spent here, for the overlay

// a frame just read, from its collection's colours to the level's (clear
// stays clear), eight pixels at a time: nearly half of a sprite is empty, and
// going byte by byte cost several ms in the frame a few big ones came in
static void sprite_remap(uint8 *p, uint32 len, const uint8 *remap)
{
	typedef uint64_t __attribute__((may_alias)) u64a;
	uint8 m[256];
	memcpy(m, remap, sizeof m);
	m[0] = 0;
	u64a *q = (u64a *) p, *const end = (u64a *) (p + len);	// (16-byte aligned, and so is len)
	for (; q < end; q++) {
		const uint64_t v = *q;
		if (!v) continue;
		const uint32 h = (uint32) (v >> 32), l = (uint32) v;
		const uint32 a = ((uint32) m[h >> 24] << 24) | ((uint32) m[(h >> 16) & 255] << 16) | ((uint32) m[(h >> 8) & 255] << 8) | m[h & 255];
		const uint32 b = ((uint32) m[l >> 24] << 24) | ((uint32) m[(l >> 16) & 255] << 16) | ((uint32) m[(l >> 8) & 255] << 8) | m[l & 255];
		*q = ((uint64_t) a << 32) | b;
	}
}

static void sprite_index_read()
{
	g_sp_index_read = true;
	SDL_RWops *f = SDL_RWFromFile("rom:/Sprites.n64s", "rb");
	if (!f) return;
	uint8 h[8];
	if (SDL_RWread(f, h, 1, 8) == 8 && !memcmp(h, "N6SP", 4)) {
		const int n = (h[4] << 8) | h[5];
		std::vector<uint8> e((size_t) n * 16);
		if (n && SDL_RWread(f, e.data(), 16, n) == (size_t) n)
			for (int i = 0; i < n; i++) {
				const uint8 *q = &e[(size_t) i * 16];
				const uint32 key = ((uint32) q[1] << 24) | ((uint32) q[0] << 16) | ((q[2] << 8) | q[3]);	// size, collection, bitmap
				g_sp_index[key] = { ((uint32) q[12] << 24) | ((uint32) q[13] << 16) | ((uint32) q[14] << 8) | q[15],
					(uint16) ((q[4] << 8) | q[5]), (uint16) ((q[6] << 8) | q[7]), (uint16) ((q[8] << 8) | q[9]) };
			}
	}
	SDL_RWclose(f);
	g_sp_rom = dfs_rom_addr("Sprites.n64s");
	if (!g_sp_rom) g_sp_rom = dfs_rom_addr("/Sprites.n64s");
	if (!g_sp_rom) g_sp_index.clear();
}

static void sprite_stream_flush()
{
	if (n64_frame_open) n64_rdp_sync();	// (the RDP may still be drawing from it)
	if (!g_sp.empty()) dma_wait();	// (reads still under way)
	g_sp.clear();
	g_sp_want.clear();
	g_sp_used.clear();
	if (n64_low_ram) { g_sp_head = 0; return; }	// (4 MB: the cache stays: n64_sprite_low_index made it, n64_sprite_stream_free gives it back)
	free(g_sp_arena); g_sp_arena = nullptr; g_sp_size = g_sp_head = 0;
}

// 4 MB: the level's sprites aren't kept in RAM at all: their quarter-size
// copies (tools/bake_sprites.py: 4x4-averaged, as a mipmap) stream from
// rom:/Sprites.n64s into a fixed cache while they're drawn. Called as a
// level's graphics start loading (shapes.cpp), with the sets that will be
// loaded: the index of their quarter-size frames, and the cache
enum { SPRITE_CACHE_LOW = 112 * 1024,	// (80 KB, and 32 KB more for the closest monsters' half-size frames)
       SPRITE_CACHE_LOW_MP = 160 * 1024 };	// (Versus)
// the size streamed: quarter (1), pickups and the weapons in hand half (2: tools/bake_sprites.py)
static inline uint32 low_kind(int collection) { return (collection == _collection_items || collection == _collection_weapons_in_hand) ? 2 : 1; }	// (pickups, weapons in hand: half)
void n64_sprite_low_index(const bool *loading, int players)
{
	if (!n64_low_ram) return;
	const int was = n64_level_arena_set(0);	// (none of this in the level area)
	sprite_stream_flush();
	g_sp_index.clear();
	g_sp_index_read = true;
	if (!g_sp_rom) {
		g_sp_rom = dfs_rom_addr("Sprites.n64s");
		if (!g_sp_rom) g_sp_rom = dfs_rom_addr("/Sprites.n64s");
	}
	SDL_RWops *f = g_sp_rom ? SDL_RWFromFile("rom:/Sprites.n64s", "rb") : nullptr;
	uint8 h[8];
	if (f && SDL_RWread(f, h, 1, 8) == 8 && !memcmp(h, "N6SP", 4)) {
		const int n = (h[4] << 8) | h[5];
		uint8 e[16 * 64];
		int wanted = 0;
		for (int pass = 0; pass < 2; pass++) {	// (count first: the index made once, its size known)
			SDL_RWseek(f, 8, RW_SEEK_SET);
			if (pass == 1) g_sp_index.reserve((size_t) wanted);
			for (int i = 0; i < n; i += 64) {
				const int k = n - i < 64 ? n - i : 64;
				if (SDL_RWread(f, e, 16, k) != (size_t) k) break;
				for (int j = 0; j < k; j++) {
					const uint8 *q = e + 16 * j;
					if (q[0] >= MAXIMUM_COLLECTIONS || !loading[q[0]]) continue;
					if (q[1] != low_kind(q[0]) && !(q[1] == 2 && low_kind(q[0]) == 1)) continue;	// (the size 4 MB streams, and monsters' half size for the closest)
					if (pass == 0) { wanted++; continue; }
					const uint32 key = ((uint32) q[1] << 24) | ((uint32) q[0] << 16) | ((q[2] << 8) | q[3]);
					g_sp_index[key] = { ((uint32) q[12] << 24) | ((uint32) q[13] << 16) | ((uint32) q[14] << 8) | q[15],
						(uint16) ((q[4] << 8) | q[5]), (uint16) ((q[6] << 8) | q[7]), (uint16) ((q[8] << 8) | q[9]) };
				}
			}
		}
	}
	if (f) SDL_RWclose(f);
	// (Versus: 2-4 views, each drawing its own sprites in the same frame: a
	// bigger cache. Made again when a game needs another size)
	uint32 want = players > 1 ? SPRITE_CACHE_LOW_MP : SPRITE_CACHE_LOW;
#ifdef N64_GAME_INF
	extern uint32 n64_map_max_count(int k);	// Files/game_wad.cpp: (Infinity) this level's own counts
	if (n64_map_max_count(3) > 580 && players <= 1) want = 68 * 1024;	// (Infinity's biggest maps: up to 300 KB more than Marathon 2's; not under 67 KB, a terminal sits in it)
#endif
#ifdef N64_GAME_M2
	// (Marathon 2's last level, by far the tightest: reached from the one before, there's enough
	// memory but in pieces, and the big cache took the biggest: the graphics after it didn't fit)
	if (!n64_versus_active && dynamic_world && dynamic_world->current_level_number == 27) want = (players > 1 ? 88 : 76) * 1024;	// (co-op too: 160)
#endif
	if (g_sp_arena && g_sp_size != want) { free(g_sp_arena); g_sp_arena = nullptr; g_sp_size = 0; }
	if (!g_sp_arena && !g_sp_index.empty()) {
		// (no piece that big, after a few games: a smaller cache, rather than none
		// and every sprite kept in RAM, which stopped the third game on Marathon 2's
		// last level. Not under 67 KB, a terminal sits in it)
		for (;; want -= 12 * 1024) {
			g_sp_arena = (uint8 *) memalign(16, want);
			if (g_sp_arena || want < 80 * 1024) break;
		}
		g_sp_size = g_sp_arena ? want : 0; g_sp_head = 0;
	}
	if (!g_sp_arena) g_sp_index.clear();	// (no cache: they're made from the shapes file as before)
	n64_level_arena_set(was);
}
// 4 MB: the sprite cache lent while nothing draws sprites (a terminal is
// open, a game is being saved, a chapter screen): the terminal's buffer
// sits in it instead of having its 66 KB of its own (screen.cpp). Emptied
// when lent and again when given back (its frames stream in again).
void *n64_sprite_cache_lend(size_t n)
{
	if (!n64_low_ram || !g_sp_arena || g_sp_lent || n > g_sp_size) return nullptr;
	sprite_stream_flush();
	g_sp_lent = true;
	return g_sp_arena;
}
void n64_sprite_cache_return()
{
	if (!g_sp_lent) return;
	g_sp_lent = false;
	sprite_stream_flush();
}
// 4 MB: whether this sprite streams (shapes.cpp then doesn't load its pixels)
bool n64_sprite_low_streams(short collection, short bitmap)
{
	return n64_low_ram && g_sp_arena && g_sp_index.count(((uint32) low_kind(collection) << 24) | ((uint32) collection << 16) | (uint16) bitmap);
}
// ...and its texture entry: no pixels, the quarter-size copy's size
bool n64_rdp_set_streamed_sprite(const bitmap_definition *b, short collection, short bitmap)
{
	auto fi = g_sp_index.find(((uint32) low_kind(collection) << 24) | ((uint32) collection << 16) | (uint16) bitmap);
	if (fi == g_sp_index.end()) return false;
	N64Tex t;
	t.w = fi->second.w; t.h = fi->second.h; t.stride = fi->second.stride;
	t.stream_c = collection; t.stream_b = bitmap; t.stream_only = true; t.quarter_ram = true;
	tex_put(b, t);
	return true;
}

// a level has loaded (marathon2.cpp): the cache, as big as the memory left allows
void n64_sprite_stream_level_ready()
{
	if (n64_low_ram) { sprite_stream_flush(); return; }	// (4 MB: no streamed copies: their index, ~100 KB, isn't even read)
	if (!g_sp_index_read) sprite_index_read();
	sprite_stream_flush();
	if (g_sp_index.empty()) return;
	if (n64_low_ram) return;	// (4 MB: low-detail sprites only, no cache for sharper ones)
	heap_stats_t hs; sys_get_heap_stats(&hs);
	// (sharp sprites come before a sharp terminal: its reserved screen goes if the cache would be cut short)
	if ((long) hs.free - SPRITE_RESERVE < SPRITE_CACHE_MAX && sdl_n64_terminal_unreserve()) sys_get_heap_stats(&hs);
	long size = (long) hs.free - SPRITE_RESERVE;
	if (size > SPRITE_CACHE_MAX) size = SPRITE_CACHE_MAX;
	extern bool n64_survival_active;	// Survival: a smaller cache for its aliens' half-size frames, from what's left
	if (n64_survival_active) { size = (long) hs.free - 96 * 1024; if (size > 160 * 1024) size = 160 * 1024; }
	size &= ~15L;
	const long least = n64_survival_active ? 32 * 1024 : SPRITE_CACHE_MIN;
	if (size < least) return;	// no room: halved sprites only
	// (late in a long game what's free is in pieces: a smaller cache then, not none for the whole level)
	for (; size >= least && !g_sp_arena; size -= 32 * 1024)
		if ((g_sp_arena = (uint8 *) memalign(16, (size_t) size))) { g_sp_size = (uint32) size; break; }
}

// the game has ended (interface.cpp): the cache's memory back, for the menu
void n64_sprite_stream_free()
{
	sprite_stream_flush();
	if (n64_low_ram) { g_sp_lent = false; free(g_sp_arena); g_sp_arena = nullptr; g_sp_size = g_sp_head = 0; g_sp_index.clear(); }
}

// shapes.cpp: this halved sprite has a full-size copy (if the index has it)
void n64_rdp_set_stream(const bitmap_definition *b, short collection, short bitmap)
{
	if (n64_low_ram) return;	// (4 MB: no full-size copies streamed)
	if (!g_sp_index_read) sprite_index_read();
	N64Tex *t = tex_lookup(b);
	if (!t) return;
	if (g_sp_index.count(((uint32) collection << 16) | (uint16) bitmap)) { t->stream_c = collection; t->stream_b = bitmap; }
}

// while drawing: the copy that suits the size it's drawn at (screen_h rows
// for the halved texture's t->h): full size when it's drawn bigger than the
// halved one, quarter size when well under it (far away: as a mipmap, no
// shimmer, and a quarter of the texture to load), else the halved one. A
// copy that isn't in yet is asked for, and the halved one drawn meanwhile.
// debug overlay: sprites drawn per size (0 full, 1 halved, 2 quarter), and the cache's size
extern "C" { uint32_t n64_spr_used[3]; uint32_t n64_spr_cache_kb(void); }
uint32_t n64_spr_cache_kb(void) { return g_sp_arena ? g_sp_size / 1024 : 0; }
// 4 MB: a streamed sprite's frame, read from the cartridge right away when
// it isn't in the cache (waiting for it: ~0.2-0.5 ms for a frame of a few
// KB), so it's drawn the frame it's first needed: asked for and drawn the
// next frame, a monster's new animation frames blinked out (flickered). The
// cache is a ring; a place is only reused by a frame not drawn in this frame
// (the RDP may still be reading those).
// The closest monsters, drawn big: their half-size frames, for the three
// drawn biggest (by height on screen) the frame before (a frame's sprites are
// drawn far to near, so "the first three" would be the farthest). Monsters
// with a half-size copy (tools/bake_sprites.py's SURVIVAL_ALIENS: most).
static float g_half_thr = 1e9f;	// this frame: drawn at least this tall
static float g_half_top[3];	// this frame's three tallest, for the next
static inline void half_note(float h)
{
	if (h > g_half_top[2]) {
		if (h > g_half_top[0]) { g_half_top[2] = g_half_top[1]; g_half_top[1] = g_half_top[0]; g_half_top[0] = h; }
		else if (h > g_half_top[1]) { g_half_top[2] = g_half_top[1]; g_half_top[1] = h; }
		else g_half_top[2] = h;
	}
}
static const N64Tex *sprite_low_fetch(const N64Tex *t, uint32 kind);
static const N64Tex *sprite_low_get(const N64Tex *t, float screen_h)
{
	if (g_sp_lent) return t;	// (lent: a terminal's in it. Not drawn)
	const uint32 kind = low_kind(t->stream_c);
	if (kind == 1 && screen_h > (float) t->h * 1.25f) {	// (drawn bigger than the quarter copy)
		half_note(screen_h);
		if (screen_h >= g_half_thr && g_sp_index.count((2u << 24) | ((uint32) t->stream_c << 16) | (uint16) t->stream_b)) {
			const N64Tex *r = sprite_low_fetch(t, 2);
			if (r != t) return r;	// (no room for the half-size frame: the quarter one)
		}
	}
	return sprite_low_fetch(t, kind);
}
static const N64Tex *sprite_low_fetch(const N64Tex *t, uint32 kind)
{
	const uint32 key = (kind << 24) | ((uint32) t->stream_c << 16) | (uint16) t->stream_b;
	auto it = g_sp.find(key);
	if (it != g_sp.end()) {
		SpriteEntry &e = it->second;
		if (!e.ready) {	// (asked for before: finish it now)
			dma_wait_finished(e.ticket);
			const uint8 *remap = n64_collection_remap(t->stream_c);
			uint8 *p = g_sp_arena + e.at;
			data_cache_hit_invalidate(p, e.len);
			for (uint32 i = 0; i < e.len; i++) if (p[i]) p[i] = remap[p[i]];
			data_cache_hit_writeback(p, e.len);
			e.ready = true;
		}
		g_sp_used[key] = g_sp_frame;
		return &e.tex;
	}
	auto fi = g_sp_index.find(key);
	if (fi == g_sp_index.end() || !g_sp_arena) return t;
	const uint32 len = ((uint32) fi->second.stride * fi->second.h + 15) & ~15u;
	if (len > g_sp_size / 2) return t;
	// where: at the ring's head if that's free of frames drawn in this frame
	// (the RDP may still read those), else the first place that is: the
	// start, or just after any frame (the head alone often landed among this
	// frame's: a monster was skipped, flickering)
	// (and of the frame before: the RDP can still be drawing that one while
	// this one is worked out, and a frame it was reading, overwritten, made
	// the weapon in hand flicker while the assault rifle fired)
	auto busy_at = [&](uint32 a, uint32 b) {
		for (auto &e : g_sp)
			if (e.second.at < b && a < e.second.at + e.second.len) {
				auto u = g_sp_used.find(e.first);
				if (!e.second.ready || (u != g_sp_used.end() && u->second + 1 >= g_sp_frame)) return true;
			}
		return false;
	};
	uint32 place = g_sp_head + len <= g_sp_size ? g_sp_head : 0;
	if (busy_at(place, place + len)) {
		place = ~0u;
		if (!busy_at(0, len)) place = 0;
		else
			for (auto &e : g_sp) {
				const uint32 a = e.second.at + e.second.len;
				if (a + len <= g_sp_size && !busy_at(a, a + len)) { place = a; break; }
			}
	}
	if (place == ~0u) {	// (all of it drawn in these two frames: wait for the RDP to finish what it has, then anywhere will do)
		rspq_wait();
		place = g_sp_head + len <= g_sp_size ? g_sp_head : 0;
	}
	g_sp_head = place;
	for (int tries = 0; tries < 1; tries++) {
		const uint32 a = g_sp_head, b = a + len;
		for (auto e = g_sp.begin(); e != g_sp.end(); )
			if (e->second.at < b && a < e->second.at + e->second.len) { g_sp_used.erase(e->first); e = g_sp.erase(e); } else ++e;
		SpriteEntry &s = g_sp[key];
		s.at = a; s.len = len;
		uint8 *p = g_sp_arena + a;
		data_cache_hit_writeback_invalidate(p, len);
		dma_read(p, g_sp_rom + fi->second.off, len);
		const uint8 *remap = n64_collection_remap(t->stream_c);
		for (uint32 i = 0; i < len; i++) if (p[i]) p[i] = remap[p[i]];
		data_cache_hit_writeback(p, len);
		s.tex.pixels = p; s.tex.w = fi->second.w; s.tex.h = fi->second.h; s.tex.stride = fi->second.stride;
		tex_memo_forget(&s.tex);
		s.tex.borrowed = true;
		s.ready = true;
		g_sp_head = b;
		g_sp_used[key] = g_sp_frame;
		return &s.tex;
	}
	return t;	// (no room this frame: not drawn)
}
static const N64Tex *sprite_pick_inner(const N64Tex *t, float screen_h);
static const N64Tex *sprite_pick(const N64Tex *t, float screen_h)
{
	const N64Tex *r = sprite_pick_inner(t, screen_h);
	if (t && t->stream_c >= 0) n64_spr_used[r == t ? 1 : r->h > t->h ? 0 : 2]++;
	return r;
}
static const N64Tex *sprite_pick_inner(const N64Tex *t, float screen_h)
{
	if (!t || t->stream_c < 0 || !g_sp_arena) return t;
	if (t->stream_only) return sprite_low_get(t, screen_h);	// 4 MB: its quarter-size copy (the closest monsters: half), read in now if it isn't in
	if (t->quarter_ram) {	// Survival's aliens: the quarter copy, or drawn any bigger, the half-size one streamed in
		if (screen_h <= (float) t->h) return t;
		const uint32 key = (2u << 24) | ((uint32) t->stream_c << 16) | (uint16) t->stream_b;
		if (!g_sp_index.count(key)) return t;
		auto it = g_sp.find(key);
		if (it != g_sp.end()) { it->second.used = g_sp_frame; return it->second.ready ? &it->second.tex : t; }
		if (g_sp_want.size() < 48 && std::find(g_sp_want.begin(), g_sp_want.end(), key) == g_sp_want.end()) g_sp_want.push_back(key);
		return t;
	}
	// (the weapons in hand: always full size. They're drawn at about the
	// halved copy's own size, but up close and in view all the time, so the
	// full one's extra detail, filtered down, shows)
	const uint32 kind = t->stream_c == _collection_weapons_in_hand ? 0 :
		screen_h > (float) t->h ? 0 : screen_h * 5.0f < (float) t->h * 3.0f ? 1 : 2;
	if (kind == 2) return t;
	const uint32 key = (kind << 24) | ((uint32) t->stream_c << 16) | (uint16) t->stream_b;
	if (kind == 1 && !g_sp_index.count(key)) return t;	// (no quarter copy: the weapons in hand)
	auto it = g_sp.find(key);
	if (it != g_sp.end()) { it->second.used = g_sp_frame; return it->second.ready ? &it->second.tex : t; }
	if (g_sp_want.size() < 48 && std::find(g_sp_want.begin(), g_sp_want.end(), key) == g_sp_want.end()) {
		if (t->stream_c == 1) g_sp_want.insert(g_sp_want.begin(), key);	// the weapons in hand: always in view, first
		else g_sp_want.push_back(key);
	}
	return t;
}

// a place in the ring for a new frame, from its head on: past reads still
// going, and past frames on screen now (drawn in the last two pictures).
// Those used to be overwritten when a room's sprites didn't all fit: read
// again the next frame, over others on screen, on and on, up to 48 KB a
// frame. Now what doesn't fit stays at half size. The weapon in hand,
// if it finds none, takes one whatever is there (any): the RDP is idle. ~0: none.
static uint32 sprite_place(uint32 len, bool any)
{
	uint32 a = g_sp_head;
	bool wrapped = false;
	for (;;) {
		if (a + len > g_sp_size) {
			if (wrapped) return ~0u;
			wrapped = true; a = 0;
		}
		uint32 next = 0;
		for (auto &e : g_sp) {
			const SpriteEntry &s = e.second;
			if (s.at < a + len && a < s.at + s.len && (!s.ready || (!any && s.used + 2 >= g_sp_frame)) && s.at + s.len > next) next = s.at + s.len;
		}
		if (!next) return a;
		a = next;
		if (wrapped && a >= g_sp_head) return ~0u;	// (all the way round)
	}
}

// end of a frame (the RDP is idle): finish reads that are in, start new ones
static void sprite_stream_update_inner();
static void sprite_stream_update()
{
	const uint32_t t0 = get_ticks_us();
	sprite_stream_update_inner();
	n64_spr_load_us += get_ticks_us() - t0;
}
static void sprite_stream_update_inner()
{
	g_sp_frame++;
	// (the closest monsters next frame: as tall as this frame's third tallest)
	g_half_thr = g_half_top[0] > 0 ? (g_half_top[2] > 0 ? g_half_top[2] : g_half_top[1] > 0 ? g_half_top[1] : g_half_top[0]) : 1e9f;
	g_half_top[0] = g_half_top[1] = g_half_top[2] = 0;
	if (g_sp_lent) { g_sp_want.clear(); return; }
	if (!g_sp_arena) { g_sp_want.clear(); return; }
	for (auto &e : g_sp) {
		SpriteEntry &s = e.second;
		if (s.ready || !dma_finished(s.ticket)) continue;
		const uint8 *remap = n64_collection_remap((short) ((e.first >> 16) & 0xFF));
		uint8 *p = g_sp_arena + s.at;
		data_cache_hit_invalidate(p, s.len);	// (written by DMA behind the cache)
		if (n64_new_loads) sprite_remap(p, s.len, remap);
		else for (uint32 i = 0; i < s.len; i++) if (p[i]) p[i] = remap[p[i]];
		data_cache_hit_writeback(p, s.len);
		s.ready = true;
		s.used = g_sp_frame;	// (asked for by the frame before: not replaced before it's been drawn)
	}
	uint32 budget = SPRITE_READ_PER_FRAME;
	for (uint32 key : g_sp_want) {
		if (g_sp.count(key)) continue;
		auto fi = g_sp_index.find(key);
		if (fi == g_sp_index.end()) continue;
		const uint32 len = ((uint32) fi->second.stride * fi->second.h + 15) & ~15u;
		if (len > g_sp_size / 2 || len > budget) continue;
		if (n64_new_loads) {
			uint32 place = sprite_place(len, false);
			if (place == ~0u && ((key >> 16) & 0xFF) == _collection_weapons_in_hand) place = sprite_place(len, true);
			if (place == ~0u) continue;
			g_sp_head = place;
		}
		if (g_sp_head + len > g_sp_size) g_sp_head = 0;	// wrap round
		const uint32 a = g_sp_head, b = a + len;
		bool blocked = false;	// a read still going into that space: wait for it
		for (auto &e : g_sp) if (!e.second.ready && e.second.at < b && a < e.second.at + e.second.len) { blocked = true; break; }
		if (blocked) break;
		for (auto it = g_sp.begin(); it != g_sp.end(); )	// replace whatever was there
			if (it->second.at < b && a < it->second.at + it->second.len) it = g_sp.erase(it); else ++it;
		SpriteEntry &s = g_sp[key];
		s.at = a; s.len = len;
		uint8 *p = g_sp_arena + a;
		data_cache_hit_writeback_invalidate(p, len);
		s.ticket = dma_read_async(p, g_sp_rom + fi->second.off, len);
		s.tex.pixels = p; s.tex.w = fi->second.w; s.tex.h = fi->second.h; s.tex.stride = fi->second.stride;
		tex_memo_forget(&s.tex);
		s.tex.borrowed = true;	// (the cache's: never freed on its own)
		g_sp_head = b;
		budget -= len;
	}
	g_sp_want.clear();
}

static const uint8 *bitmap_pixels(const bitmap_definition *b, int rows)
{
	return (const uint8 *) b + sizeof(bitmap_definition) + rows * sizeof(pixel8 *);
}

static inline int dist2(int r1, int g1, int b1, int r2, int g2, int b2)
{
	int dr = r1 - r2, dg = g1 - g2, db = b1 - b2;
	return dr * dr + dg * dg + db * db;
}

// Pixel values are positions in the level's shared palette (world_color_table)
// once update_color_environment has remapped the bitmaps: textures are built
// after that (shapes.cpp, n64_rdp_build_collections).
static inline int cr8(const color_table *ct, int i) { return ct->colors[i].red >> 8; }
static inline int cg8(const color_table *ct, int i) { return ct->colors[i].green >> 8; }
static inline int cb8(const color_table *ct, int i) { return ct->colors[i].blue >> 8; }

// N x N wall/floor texture (column order, N = 64 or 128) -> WALL_TEX x WALL_TEX,
// 16 colours. Each output texel averages a block of source texels; 16 colours
// are chosen by k-means and snapped to palette colours, so the shading tables
// (palette colour -> shaded palette colour) still apply.
struct WallScratch {
	int cr[WALL_TEX_HI * WALL_TEX_HI], cg[WALL_TEX_HI * WALL_TEX_HI], cb[WALL_TEX_HI * WALL_TEX_HI];
	uint8 assign[WALL_TEX_HI * WALL_TEX_HI];
	bool clear_[WALL_TEX_HI * WALL_TEX_HI];
};
static WallScratch *g_wall_scratch;
void n64_rdp_wall_scratch_free() { free(g_wall_scratch); g_wall_scratch = nullptr; }
static void build_wall(const bitmap_definition *b, const color_table *ct, N64Tex &t, int S)
{
	// (Marathon 1 has no prebuilt walls: a level's worth built here takes
	// longer than the watchdog waits without a file read)
	sdl_n64_load_alive();
	if (S > b->width) S = b->width;
	const int N = b->width, B = N / S, NT = S * S;
	const int ncolors = ct->color_count > 0 && ct->color_count <= 256 ? ct->color_count : 256;
	const uint8 *src = bitmap_pixels(b, N);
	// (working space, 56 KB: made only when a wall needs building here, which
	// the prebuilt ones mostly spare; given back when the level's textures are
	// done, n64_rdp_wall_scratch_free. It was static: 56 KB always held)
	if (!g_wall_scratch) g_wall_scratch = (WallScratch *) malloc(sizeof(WallScratch));
	if (!g_wall_scratch) return;
	int *cr = g_wall_scratch->cr, *cg = g_wall_scratch->cg, *cb = g_wall_scratch->cb;
	uint8 *assign = g_wall_scratch->assign;
	bool *clear_ = g_wall_scratch->clear_;
	int count[256] = {0};
	bool any_clear = false;
	// Colour 0 is see-through (as the CPU renderer treats it on see-through
	// walls): a block that's at least half colour 0 becomes see-through, and
	// the others average only their solid pixels.
	for (int tc = 0; tc < S; tc++)          // RDP t = source column
		for (int sr = 0; sr < S; sr++) {    // RDP s = position within the column
			int r = 0, g = 0, bl = 0, n = 0;
			for (int c = tc * B; c < tc * B + B; c++)
				for (int y = sr * B; y < sr * B + B; y++) {
					int i = src[c * N + y];
					if (i >= ncolors) i = 0;
					if (i == 0) continue;
					count[i]++; n++;
					r += cr8(ct, i); g += cg8(ct, i); bl += cb8(ct, i);
				}
			int k = tc * S + sr;
			clear_[k] = n * 2 < B * B;
			if (clear_[k]) any_clear = true;
			if (n == 0) n = 1;
			cr[k] = r / n; cg[k] = g / n; cb[k] = bl / n;
		}
	const int first = any_clear ? 1 : 0;   // slot 0 reserved for see-through
	t.alpha = any_clear;

	// starting centres: the most used palette colours
	int used[256], nused = 0;
	for (int i = 1; i < ncolors; i++) if (count[i]) used[nused++] = i;
	for (int a = 0; a < nused; a++)
		for (int b2 = a + 1; b2 < nused; b2++)
			if (count[used[b2]] > count[used[a]]) { int x = used[a]; used[a] = used[b2]; used[b2] = x; }
	int K = nused < 16 - first ? nused : 16 - first;
	if (K == 0) { K = 1; used[0] = 0; nused = 1; }
	int mr[16], mg[16], mb[16];
	for (int k = 0; k < K; k++) { mr[k] = cr8(ct, used[k]); mg[k] = cg8(ct, used[k]); mb[k] = cb8(ct, used[k]); }

	for (int iter = 0; iter < 4; iter++) {
		int sr_[16] = {0}, sg_[16] = {0}, sb_[16] = {0}, n_[16] = {0};
		for (int k = 0; k < NT; k++) {
			if (clear_[k]) continue;
			int best = 0, bd = 1 << 30;
			for (int c = 0; c < K; c++) { int d = dist2(cr[k], cg[k], cb[k], mr[c], mg[c], mb[c]); if (d < bd) { bd = d; best = c; } }
			sr_[best] += cr[k]; sg_[best] += cg[k]; sb_[best] += cb[k]; n_[best]++;
		}
		for (int c = 0; c < K; c++) if (n_[c]) { mr[c] = sr_[c] / n_[c]; mg[c] = sg_[c] / n_[c]; mb[c] = sb_[c] / n_[c]; }
	}
	// snap the centres to colours the texture uses
	int pr[16], pg[16], pb[16];
	for (int c = 0; c < K; c++) {
		int best = used[0], bd = 1 << 30;
		for (int u = 0; u < nused; u++) {
			int i = used[u];
			int d = dist2(mr[c], mg[c], mb[c], cr8(ct, i), cg8(ct, i), cb8(ct, i));
			if (d < bd) { bd = d; best = i; }
		}
		t.idx[first + c] = (uint8) best;
		pr[c] = cr8(ct, best); pg[c] = cg8(ct, best); pb[c] = cb8(ct, best);
	}
	if (first) t.idx[0] = 0;
	for (int c = first + K; c < 16; c++) t.idx[c] = t.idx[first];
	for (int k = 0; k < NT; k++) {
		if (clear_[k]) { assign[k] = 0; continue; }
		int best = 0, bd = 1 << 30;
		for (int c = 0; c < K; c++) { int d = dist2(cr[k], cg[k], cb[k], pr[c], pg[c], pb[c]); if (d < bd) { bd = d; best = c; } }
		assign[k] = (uint8) (first + best);
	}

	t.ci4 = true; t.w = S; t.h = S; t.stride = S / 2;
	t.pixels = (uint8 *) n64_tex_alloc( (size_t) t.stride * S);
	if (!t.pixels) return;
	for (int tc = 0; tc < S; tc++)
		for (int sr = 0; sr < S; sr += 2)
			t.pixels[tc * t.stride + sr / 2] = (uint8) ((assign[tc * S + sr] << 4) | assign[tc * S + sr + 1]);
	data_cache_hit_writeback(t.pixels, (unsigned long) t.stride * S);
}

// Sprite (RLE, usually column order) -> plain 8-bit image, row by row,
// index 0 transparent: as in the CPU renderer, colour 0 is see-through both
// outside and inside each column's run (gaps between arms and body, etc).
// Survival (shapes.cpp sets it while its aliens' sprites are built): only a
// quarter-size copy of each is kept in memory, half the halved one each way
// (11 kinds of alien at once don't fit otherwise); drawn any bigger, the
// full-size copy streams in from the cartridge (sprite_pick)
bool n64_sprite_quarter;
static void build_sprite_inner(const bitmap_definition *b, const color_table *ct, N64Tex &t);
// The quarter-size copy made straight from the RLE runs, with no full-size
// image in between (on 4 MB that temporary didn't fit beside the kept ones).
// Same pick as below: of each 2x2, the first solid pixel of top-left,
// top-right, bottom-left, bottom-right (written in reverse, so it wins)
int n64_sprite_shrink_shift = 1;	// shapes.cpp: 2 for 4 MB's pickups (stored full size: shrunk 4x each way)
static bool build_sprite_quarter_rle(const bitmap_definition *b, N64Tex &t)
{
	const int sh = n64_sprite_shrink_shift, m = (1 << sh) - 1;
	const bool column = (b->flags & _COLUMN_ORDER_BIT) != 0;
	const int rows = column ? b->width : b->height;
	const int Wf = b->width, Hf = b->height;
	if (b->bytes_per_row != NONE || Wf < 4 || Hf < 4 || Wf * Hf > 160 * 1024) return false;
	const int W = (Wf + m) >> sh, H = (Hf + m) >> sh, stride = (W + 7) & ~7;
	uint8 *qp = (uint8 *) n64_tex_alloc( (size_t) stride * H);
	if (!qp) return false;
	memset(qp, 0, (size_t) stride * H);
	for (int k = (1 << (2 * sh)) - 1; k >= 0; k--) {
		const uint8 *q = bitmap_pixels(b, rows);
		for (int j = 0; j < rows; j++) {
			int first = (int16) ((q[0] << 8) | q[1]), last = (int16) ((q[2] << 8) | q[3]);
			const uint8 *px = q + 4;
			for (int i = first; i < last; i++) {
				uint8 v = px[i - first];
				int x = column ? j : i, y = column ? i : j;
				if (!v || x < 0 || x >= Wf || y < 0 || y >= Hf || ((x & m) | ((y & m) << sh)) != k) continue;
				qp[(y >> sh) * stride + (x >> sh)] = v;
			}
			q += 4 + (last - first);
		}
	}
	data_cache_hit_writeback(qp, (unsigned long) stride * H);
	t.ci4 = false; t.pixels = qp; t.w = W; t.h = H; t.stride = stride; t.quarter_ram = true;
	return true;
}
static void build_sprite(const bitmap_definition *b, const color_table *ct, N64Tex &t)
{
	if (n64_sprite_quarter && build_sprite_quarter_rle(b, t)) return;
	build_sprite_inner(b, ct, t);
	if (!n64_sprite_quarter || !t.pixels || t.w < 4 || t.h < 4) return;
	const int W = (t.w + 1) / 2, H = (t.h + 1) / 2, stride = (W + 7) & ~7;
	uint8 *q = (uint8 *) n64_tex_alloc( (size_t) stride * H);
	if (!q) return;
	memset(q, 0, (size_t) stride * H);
	for (int y = 0; y < H; y++)
		for (int x = 0; x < W; x++) {	// each 2x2: its top-left pixel, or any solid one (thin parts survive)
			uint8 v = 0;
			for (int k = 0; k < 4 && !v; k++) {
				const int sx = 2 * x + (k & 1), sy = 2 * y + (k >> 1);
				if (sx < t.w && sy < t.h) v = t.pixels[sy * t.stride + sx];
			}
			q[y * stride + x] = v;
		}
	data_cache_hit_writeback(q, (unsigned long) stride * H);
	n64_tex_free(t.pixels);
	t.pixels = q; t.w = W; t.h = H; t.stride = stride; t.quarter_ram = true;
}
static void build_sprite_inner(const bitmap_definition *b, const color_table *ct, N64Tex &t)
{
	const bool column = (b->flags & _COLUMN_ORDER_BIT) != 0;
	const int rows = column ? b->width : b->height;
	const int W = b->width, H = b->height;
	const int ncolors = ct->color_count > 0 && ct->color_count <= 256 ? ct->color_count : 256;
	if (W <= 0 || H <= 0 || W * H > 160 * 1024) return;
	(void) ncolors;
	t.ci4 = false; t.w = W; t.h = H; t.stride = (W + 7) & ~7;
	t.pixels = (uint8 *) n64_tex_alloc( (size_t) t.stride * H);
	if (!t.pixels) return;
	memset(t.pixels, 0, (size_t) t.stride * H);
	const uint8 *q = bitmap_pixels(b, rows);
	if (b->bytes_per_row == NONE) {
		for (int j = 0; j < rows; j++) {
			int first = (int16) ((q[0] << 8) | q[1]), last = (int16) ((q[2] << 8) | q[3]);
			const uint8 *px = q + 4;
			for (int i = first; i < last; i++) {
				uint8 v = px[i - first];
				int x = column ? j : i, y = column ? i : j;
				if (x >= 0 && x < W && y >= 0 && y < H) t.pixels[y * t.stride + x] = v;
			}
			q += 4 + (last - first);
		}
	} else {
		const int len = column ? H : W;
		for (int j = 0; j < rows; j++)
			for (int i = 0; i < len; i++) {
				int x = column ? j : i, y = column ? i : j;
				uint8 v = q[j * b->bytes_per_row + i];
				t.pixels[y * t.stride + x] = v;
			}
	}
	data_cache_hit_writeback(t.pixels, (unsigned long) t.stride * H);
}

// Raw bitmap that isn't a wall texture: in practice the sky panoramas. Row by
// row as Aleph One addresses them (a row is a horizontal line of the
// panorama), without transparency. At full size (512x270: halving them made
// the sky blurry): drawn straight from the shapes collection's copy when its
// rows suit the RDP (8-byte aligned), so there's only the one copy in memory.
#define N64_HALF_BIT 0x1000	// tools/prehalve_shapes.py: a landscape stored at half size
static void build_landscape(const bitmap_definition *b, N64Tex &t)
{
	const bool column = (b->flags & _COLUMN_ORDER_BIT) != 0;
	const int rows = column ? b->width : b->height;      // vertical lines of the panorama
	const int len = column ? b->height : b->width;       // texels along each line
	if (rows <= 0 || len <= 0 || b->bytes_per_row < len) return;
	const bool half = (b->flags & N64_HALF_BIT) != 0;   // halved at build time (older builds)
	t.hs = half ? 2 : 1;
	t.vs = half ? 2 : 1;
	t.w = len; t.h = rows;
	const uint8 *src = bitmap_pixels(b, rows);
	if (n64_low_ram && !half && len >= 16 && rows >= 16) {	// 4 MB: a half-size copy (the full one is let go)
		t.w = len / 2; t.h = rows / 2; t.hs = t.vs = 2;
		t.stride = (t.w + 7) & ~7;
		t.pixels = (uint8 *) n64_tex_alloc( (size_t) t.stride * t.h);
		if (!t.pixels) return;
		for (int y = 0; y < t.h; y++)
			for (int x = 0; x < t.w; x++)
				t.pixels[y * t.stride + x] = src[(2 * y) * b->bytes_per_row + 2 * x];
		t.ci4 = false; t.landscape = true;
		data_cache_hit_writeback(t.pixels, (unsigned long) t.stride * t.h);
		return;
	}
	if (((uintptr_t) src & 7) == 0 && (b->bytes_per_row & 7) == 0) {	// as it is
		t.pixels = (uint8 *) src; t.stride = b->bytes_per_row; t.borrowed = true;
		t.ci4 = false; t.landscape = true;
		data_cache_hit_writeback(t.pixels, (unsigned long) t.stride * t.h);
		return;
	}
	const int step_s = 1, step_t = 1;
	t.stride = (t.w + 7) & ~7;
	t.pixels = (uint8 *) n64_tex_alloc( (size_t) t.stride * t.h);
	if (!t.pixels) return;
	for (int y = 0; y < t.h; y++)
		for (int x = 0; x < t.w; x++)
			t.pixels[y * t.stride + x] = src[(y * step_t) * b->bytes_per_row + x * step_s];
	t.ci4 = false; t.landscape = true;
	data_cache_hit_writeback(t.pixels, (unsigned long) t.stride * t.h);
}

void n64_rdp_rekey(const bitmap_definition *from, const bitmap_definition *to)
{
	N64Tex *t = tex_lookup(from);
	if (!t) return;
	const uint32 id = tex_id_of(from);
	t->owner = to;
	tex_id_set(to, id);	// (the same record: no copy)
	if (from != to) tex_id_set(from, 0);
	g_tex_gen++;
}

// A control panel's full-colour texture made at build time: 65 rows of 136
// bytes (64x64 plus a repeated row and column), RGBA5551, alpha = glowing
bool n64_rdp_set_rgba_wall(const bitmap_definition *b, const uint8 *data)
{
	tex_erase(b);
	N64Tex t;
	t.rgba = true; t.w = t.h = 64; t.stride = 136;
	t.pixels = (uint8 *) n64_tex_alloc( 136 * 65);
	if (!t.pixels) return false;
	memcpy(t.pixels, data, 136 * 65);
	data_cache_hit_writeback(t.pixels, 136 * 65);
	tex_put(b, t);
	return true;
}

// A control panel at its original 128x128: 8-bit, 129 rows of 136 bytes (the
// first row and column repeated at the end), with its own 256 colours
bool n64_rdp_set_full_wall(const bitmap_definition *b, const uint8 *data, const uint16_t *tlut)
{
	tex_erase(b);
	N64Tex t;
	t.rgba = true; t.w = t.h = 128; t.stride = 136;
	t.pixels = (uint8 *) n64_tex_alloc( 136 * 129);
	t.tlut = (uint16_t *) n64_tex_alloc( 512);
	if (!t.pixels || !t.tlut) { n64_tex_free(t.pixels); n64_tex_free(t.tlut); return false; }
	memcpy(t.pixels, data, 136 * 129);
	memcpy(t.tlut, tlut, 512);
	data_cache_hit_writeback(t.pixels, 136 * 129);
	data_cache_hit_writeback(t.tlut, 512);
	tex_put(b, t);
	return true;
}

// A wall texture made at build time (tools/prehalve_shapes.py): S x S, CI4,
// its 16 colours already mapped to the level's palette
bool n64_rdp_set_prebuilt_wall(const bitmap_definition *b, int S, bool alpha, const uint8 idx[16], const uint8 *ci4)
{
	tex_erase(b);
	N64Tex t;
	t.ci4 = true; t.alpha = alpha; t.w = t.h = S; t.stride = S / 2;
	memcpy(t.idx, idx, 16);
	t.pixels = (uint8 *) n64_tex_alloc( (size_t) t.stride * S);
	if (!t.pixels) return false;
	memcpy(t.pixels, ci4, (size_t) t.stride * S);
	data_cache_hit_writeback(t.pixels, (unsigned long) t.stride * S);
	tex_put(b, t);
	return true;
}

// shapes.cpp: a sky's pixels, to be read over (rom:/Skies.n64's full-colour
// ones, or the 8-bit ones back: the same size). n64_rdp_sky_end takes the
// new pixels' own colours, or none (the level's palette, as loaded)
uint8 *n64_rdp_sky_begin(const bitmap_definition *b, int *bytes)
{
	N64Tex *t = tex_lookup(b);
	if (!t || !t->landscape || t->hs != 1 || t->stride != t->w) return nullptr;
	// (room for their colours first: without it the new pixels would show in the level's palette)
	if (!t->tlut && !(t->tlut = (uint16_t *) n64_tex_alloc(512))) return nullptr;
	rspq_wait();	// (the RDP may still be drawing from them)
	*bytes = t->w * t->h;
	return t->pixels;
}
void n64_rdp_sky_end(const bitmap_definition *b, const uint16_t *own)
{
	N64Tex *t = tex_lookup(b);
	if (!t) return;
	data_cache_hit_writeback(t->pixels, (unsigned long) t->stride * t->h);
	if (own) memcpy(t->tlut, own, 512);	// (sky_begin made the room)
	else { n64_tex_free(t->tlut); t->tlut = nullptr; }
	tlut_cache_reset();	// (the colour tables made from the old ones)
	g_fog_of_tex = nullptr;
}

// shapes.cpp: keep this bitmap's pixels (the RDP texture draws from them)
bool n64_rdp_texture_borrows(const bitmap_definition *b)
{
	const N64Tex *t = tex_lookup(b);
	return t && t->borrowed;
}

bool n64_rdp_build_texture(const bitmap_definition *b, const color_table *ct, bool hires)
{
	if (!b || !ct || b->bit_depth != 8) return false;
	tex_erase(b);
	N64Tex t;
	const bool wall = b->bytes_per_row != NONE && b->width == b->height &&
		(b->width == 64 || b->width == 128) && (b->flags & _COLUMN_ORDER_BIT);
	if (wall) build_wall(b, ct, t, hires ? WALL_TEX_HI : WALL_TEX);
	else if (b->bytes_per_row != NONE) build_landscape(b, t);
	else build_sprite(b, ct, t);
	if (!t.pixels) return false;
	tex_put(b, t);
	return true;
}

static const N64Tex *find_tex(const bitmap_definition *b)
{
	return tex_lookup(b);
}

/* --------------------------------------------------------------- palettes */

// TLUTs live in uncached memory until the RDP has read them: a small arena,
// reset each frame (End waits for the RDP).
#define TLUT_ARENA 16384   // uint16 entries (32 KB: two split-screen views in flight)
static uint16_t *g_arena;
extern uint16 current_gamma_r[256], current_gamma_g[256], current_gamma_b[256];	// screen.cpp
extern int n64_screen_clut_count;
static int g_arena_used;
// Colour tables are kept from frame to frame: one is good as long as the
// screen's palette is the one it was made from (sig: a fingerprint of the
// palette, taken as each view starts; a flash, a liquid's tint or gamma
// changes it). When the arena or the list fills, everything starts over.
struct TlutKey { const void *table; const N64Tex *tex; uint16_t *tlut; const void *dark; uint32_t sig; };
enum { TLUT_KEYS = 160 };
static TlutKey g_keys[TLUT_KEYS];
static int g_nkeys;
static uint32_t g_tlut_gen = 1;	// changes when the tables are thrown away or the palette changes
static uint32_t g_pal_sig;
static void tlut_cache_reset();
static const uint16_t *g_loaded_tlut;
static void tlut_cache_reset()
{
	rspq_wait();	// (the RDP may still be reading any of them)
	g_arena_used = 0; g_nkeys = 0; g_loaded_tlut = nullptr;
	g_tlut_gen++;	// (every texture's memo of them is stale)
}
static const N64Tex *g_loaded_tex;

static inline uint16_t rgba16(int r, int g, int b, int a)
{
	return (uint16_t) (((r >> 3) << 11) | ((g >> 3) << 6) | ((b >> 3) << 1) | (a ? 1 : 0));
}

// table: the brightest shading table for these pixels (collection colour -> world colour)
// dark: if given, the darkest table, and the result is the "glow" palette:
// only colours the shading tables keep bright in the dark (self-luminous
// colours: lights, screens, lava) are opaque. nullptr if there are none.
// a colour that stays as bright in the darkest shading table as in the
// brightest, and isn't (near) black: black also "stays black" in the dark
static bool glows(const uint8 *table, const uint8 *dark, int ci)
{
	int wi = table[ci];
	if (!wi || dark[ci] != wi) return false;
	// (by the level's own colours, not the screen's: a flash or tint lifts
	// black off black, and black texels then counted as lights, drawn bright)
	int r, g, b;
	if (world_color_table && wi < world_color_table->color_count) { r = world_color_table->colors[wi].red >> 8; g = world_color_table->colors[wi].green >> 8; b = world_color_table->colors[wi].blue >> 8; }
	else if (n64_screen_clut_count > 0 && wi < n64_screen_clut_count) { r = current_gamma_r[wi] >> 8; g = current_gamma_g[wi] >> 8; b = current_gamma_b[wi] >> 8; }
	else return false;
	return r + g + b >= 90;
}
// The screen's 256 colours, ready for the RDP, and which ones are bright enough
// to glow (by the level's own colours: see glows): worked out once a view, so
// a colour table is one lookup a colour. (Making each of the 256 colours from
// the palette, with a glow test, cost about 50 us a table: in a fight, with the
// flashes changing the colours every frame, 12 ms a frame.)
static uint16_t g_pal16[256];
static bool g_bright[256];
static uint32_t g_pal16_sig;
static const color_table *g_bright_of;
static int g_bright_count = -1;
static void tlut_colours_update()
{
	if (g_pal16_sig != g_pal_sig) {
		g_pal16_sig = g_pal_sig;
		const color_table *pal = visible_color_table ? visible_color_table : world_color_table;
		const bool screen_pal = n64_screen_clut_count > 0;
		for (int wi = 0; wi < 256; wi++) {
			int r = wi, g = wi, b = wi;
			if (screen_pal) {
				if (wi < n64_screen_clut_count) { r = current_gamma_r[wi] >> 8; g = current_gamma_g[wi] >> 8; b = current_gamma_b[wi] >> 8; }
			} else if (pal && wi < pal->color_count) { r = pal->colors[wi].red >> 8; g = pal->colors[wi].green >> 8; b = pal->colors[wi].blue >> 8; }
			g_pal16[wi] = rgba16(r, g, b, 1);
		}
	}
	const int count = world_color_table ? world_color_table->color_count : 0;
	if (g_bright_of != world_color_table || g_bright_count != count) {
		g_bright_of = world_color_table; g_bright_count = count;
		for (int wi = 0; wi < 256; wi++) {
			bool b = false;
			if (wi && world_color_table && wi < count)
				b = (world_color_table->colors[wi].red >> 8) + (world_color_table->colors[wi].green >> 8) + (world_color_table->colors[wi].blue >> 8) >= 90;
			else if (wi && !world_color_table && n64_screen_clut_count > 0 && wi < n64_screen_clut_count)
				b = (current_gamma_r[wi] >> 8) + (current_gamma_g[wi] >> 8) + (current_gamma_b[wi] >> 8) >= 90;
			g_bright[wi] = b;
		}
	}
}
// glows(), from the lookups
static inline bool glows_fast(const uint8 *table, const uint8 *dark, int ci)
{
	const int wi = table[ci];
	return wi && dark[ci] == wi && g_bright[wi];
}

// A full-colour sky has its own 256 colours, not the level's: what the palette
// has had done to it (gamma, infravision, fades) is done to them here
static void sky_colours(const uint16_t *own, const bool infra, uint16_t *tl, const int count = 256)
{
	static uint16 lift[32]; static short lift_of = -1;	// 5-bit level -> 16 bits, with the gamma
	const short gl = get_screen_mode()->gamma_level;
	if (gl != lift_of) {
		lift_of = gl;
		const float g = get_actual_gamma_adjust(gl);
		for (int l = 0; l < 32; l++) lift[l] = (uint16) (powf(l / 31.0f, g) * 65535.0f);
	}
	color_table ct; ct.color_count = count;
	for (int i = 0; i < count; i++) {
		uint16 r = lift[own[i] >> 11], g = lift[(own[i] >> 6) & 31], b = lift[(own[i] >> 1) & 31];
		// infravision: blue, by the brightest of the three. (The walls' tint goes by a colour's place
		// in its run, the brightest full blue: the average, the desktop's 16-bit way, was darker than them)
		if (infra) { b = std::max(r, std::max(g, b)); r = g = 0; }
		ct.colors[i].red = r; ct.colors[i].green = g; ct.colors[i].blue = b;
	}
	n64_fade_apply(&ct);
	// rounded: cutting off the low bits would drop levels and undo the dithering
	auto five = [](uint32 v) { return (v * 31 + 32767) / 65535; };
	for (int i = 0; i < count; i++)
		tl[i] = (uint16_t) (five(ct.colors[i].red) << 11 | five(ct.colors[i].green) << 6 | five(ct.colors[i].blue) << 1 | 1);
}

// An Infection zombie's own colours, made from the ordinary suit's (slate): the green a rotten green, the coloured
// parts dried blood, the visor (the greys) a sickly yellow, the shading kept. Nobody else has them: they aren't one of
// the game's suits. By what a colour looks like and not its number: the games number them differently
struct zombie_step { float light; uint8 r, g, b; };
static uint16_t zombie_colour(int r, int g, int b)
{
	static const zombie_step green[5] = { { 0, 6, 10, 4 }, { 0.12f, 44, 62, 24 }, { 0.3f, 112, 142, 58 }, { 0.5f, 164, 190, 96 }, { 1, 214, 226, 168 } };
	static const zombie_step blood[5] = { { 0, 16, 0, 0 }, { 0.14f, 92, 10, 8 }, { 0.36f, 172, 28, 20 }, { 0.6f, 200, 56, 44 }, { 1, 226, 84, 66 } };
	static const zombie_step visor[5] = { { 0, 4, 5, 3 }, { 0.18f, 44, 46, 24 }, { 0.32f, 150, 112, 0 }, { 0.55f, 244, 190, 0 }, { 1, 255, 250, 120 } };
	const int most = std::max(r, std::max(g, b)), least = std::min(r, std::min(g, b));
	const float light = (0.3f * r + 0.59f * g + 0.11f * b) / 255.0f;
	const zombie_step *k;
	if (most - least <= most / 10) k = visor;
	else if (b == most && (most - least) * 2 > most) k = blood;
	else if (r * 20 >= most * 19 && (most - least) * 20 > most * (g * 20 > r * 17 ? 7 : 16)) return rgba16(r, g, b, 1);	// (blood, and what burns: as it is. Yellows by less: a flame's are pale)
	else k = green;	// (and the skin)
	while (k[1].light < light && k[1].light < 1) k++;
	const float t = std::min(1.0f, (light - k[0].light) / (k[1].light - k[0].light));
	return rgba16((int) (k[0].r + (k[1].r - k[0].r) * t), (int) (k[0].g + (k[1].g - k[0].g) * t), (int) (k[0].b + (k[1].b - k[0].b) * t), 1);
}
const void *n64_zombie_colours;	// the colour table of the suit the zombies wear (RenderPlaceObjs.cpp, as one's drawn)
static const uint8 *g_zombie;	// ...its brightest, or null: not Infection
static const uint8 *bright_table(const void *shading_tables, bool single);
static void zombie_update()	// (once a view: palettes made before the change are the ordinary suit's)
{
	const uint8 *now = n64_infection ? bright_table(n64_zombie_colours, false) : nullptr;
	if (now != g_zombie) { g_zombie = now; tlut_cache_reset(); }
}

static uint16_t *get_tlut_search(const uint8 *table, const N64Tex *t, const uint8 *dark);
static uint16_t *get_tlut(const uint8 *table, const N64Tex *t, const uint8 *dark = nullptr)
{
	const int ms = dark ? 1 : 0;
	TexMemo &mm = tex_memo(t);
	if (mm.memo_gen[ms] == g_tlut_gen && mm.memo_table[ms] == table && mm.memo_dark[ms] == dark) return mm.memo_tl[ms];
	uint16_t *r = get_tlut_search(table, t, dark);
	TexMemo &m2 = tex_memo(t);	// (the search may have used the table: look again)
	m2.memo_gen[ms] = g_tlut_gen; m2.memo_table[ms] = table; m2.memo_dark[ms] = dark; m2.memo_tl[ms] = r;
	return r;
}
static uint16_t *get_tlut_search(const uint8 *table, const N64Tex *t, const uint8 *dark)
{
	const N64Tex *key = (t->ci4 || t->landscape) ? t : nullptr;
	for (int i = 0; i < g_nkeys; i++)
		if (g_keys[i].table == table && g_keys[i].tex == key && g_keys[i].dark == dark && g_keys[i].sig == g_pal_sig) return g_keys[i].tlut;
	int n = t->ci4 ? 16 : 256;
	if (g_nkeys >= TLUT_KEYS) tlut_cache_reset();
	if (dark) {   // any glowing colours at all? remember "none" without using the arena
		bool any = false;
		for (int i = 0; i < n && !any; i++) {
			int ci = t->ci4 ? t->idx[i] : i;
			bool clear = t->ci4 ? (t->alpha && i == 0) : (!t->landscape && i == 0);
			if (!clear && glows_fast(table, dark, ci)) any = true;
		}
		if (!any) { g_keys[g_nkeys++] = { table, key, nullptr, dark, g_pal_sig }; return nullptr; }
	}
	if (g_arena && g_arena_used + n > TLUT_ARENA) tlut_cache_reset();	// full: start over
	if (!g_arena || g_arena_used + n > TLUT_ARENA) return nullptr;
	const uint32_t n64_tt0 = n64_fine_us();
	uint16_t *tl = g_arena + g_arena_used;
	g_arena_used += n;
	// The palette the player sees (gamma, and fades for damage, teleports and
	// liquids: tlut_colours_update), through the shading table; see-through
	// colours black, so edges don't pick up a colour; the glow pass only the
	// glowing colours. Made in cached memory, then written back for the RDP.
	if (t->landscape && t->tlut) sky_colours(t->tlut, table[1] != 1, tl);	// (the tint table moves colour 1 (white); the bright one doesn't)
	else if (g_zombie && table == g_zombie) {
		uint16_t own[256];
		for (int i = 0; i < n; i++) {
			const int wi = table[t->ci4 ? t->idx[i] : i];
			const rgb_color c = world_color_table && wi < world_color_table->color_count ? world_color_table->colors[wi] : rgb_color();
			own[i] = zombie_colour(c.red >> 8, c.green >> 8, c.blue >> 8);
		}
		sky_colours(own, false, tl, n);
		for (int i = 0; i < n; i++) if ((t->ci4 ? (t->alpha && i == 0) : i == 0) || (dark && !glows_fast(table, dark, t->ci4 ? t->idx[i] : i))) tl[i] = 0;
	}
	else for (int i = 0; i < n; i++) {
		const int ci = t->ci4 ? t->idx[i] : i;
		bool clear = t->ci4 ? (t->alpha && i == 0) : (!t->landscape && i == 0);
		if (dark && !glows_fast(table, dark, ci)) clear = true;
		tl[i] = clear ? 0 : g_pal16[table[ci]];
	}
	data_cache_hit_writeback(tl, (unsigned long) n * sizeof(uint16_t));
	g_keys[g_nkeys++] = { table, key, tl, dark, g_pal_sig };
	n64_tlut_us += n64_fine_us() - n64_tt0; n64_tlut_n++;
	return tl;
}

static const uint8 *bright_table(const void *shading_tables, bool single)
{
	const uint8 *t = (const uint8 *) shading_tables;
	if (!t) return nullptr;
	return single ? t : t + MAXIMUM_SHADING_TABLE_INDEXES * (number_of_shading_tables - 1);
}

// A wall's or floor's texture to TMEM: what rdpq_tex_upload works out for a square CI4 one, sent as it is.
// It was a recorded block, replayed: libdragon puts the triangles after it into the block's own spare room, so
// the RDP was handed a small new buffer at nearly every surface, and it hung there twice (N64, four views:
// docs/crashes, 2026-12-25), three words into the first triangle after one.
extern "C" { int n64_tex_blocks = 0; }	// (1: the blocks again)
static void ci4_upload(const N64Tex *t)
{
	if (n64_tex_blocks) {
		if (!t->upload) {
			surface_t s = surface_make(t->pixels, FMT_CI4, t->w, t->h, t->stride);
			rdpq_texparms_t parms = {};
			parms.s.repeats = REPEAT_INFINITE;
			parms.t.repeats = REPEAT_INFINITE;
			rspq_block_begin();
			rdpq_tex_upload(TILE0, &s, &parms);
			t->upload = rspq_block_end();
		}
		rspq_block_run(t->upload);
		return;
	}
	rdpq_tileparms_t tile = {};
	tile.s.mask = tile.t.mask = (uint8_t) __builtin_ctz(t->w);
	rdpq_set_texture_image_raw(0, PhysicalAddr(t->pixels), FMT_RGBA16, t->stride / 2, t->h);	// (16 bits at a time: LOAD_BLOCK has no 4-bit)
	rdpq_set_tile(TILE1, FMT_RGBA16, 0, 0, nullptr);
	rdpq_set_tile(TILE0, FMT_CI4, 0, t->stride, &tile);
	rdpq_load_block(TILE1, 0, 0, t->stride * t->h / 2, t->stride);
	rdpq_set_tile_size(TILE0, 0, 0, t->w, t->h);
}

// upload palette and texture to TMEM unless they're already there
static bool bind(const N64Tex *t, const uint8 *table)
{
	uint16_t *tl = get_tlut(table, t);
	if (!tl) return false;
	if (tl != g_loaded_tlut) {
		rdpq_tex_upload_tlut(tl, 0, t->ci4 ? 16 : 256);
		g_loaded_tlut = tl;
	}
	if (t->ci4 && t != g_loaded_tex) {
		ci4_upload(t);
		g_loaded_tex = t;
	}
	return true;
}

/* --------------------------------------------------------------- lighting */

// Marathon's light level for a surface point at this depth (see
// calculate_shading_table in scottish_textures.cpp), as 0..1
static float light_at(const view_data *view, float depth, _fixed ambient)
{
	float combined;
	if (ambient < 0) combined = (float) -ambient;
	else {
		float shade = (float) view->maximum_depth_intensity - depth * 8.0f;   // DEPTH_TO_SHADE
		if (shade < 0) shade = 0;
		if (shade > FIXED_ONE) shade = FIXED_ONE;
		combined = ambient > shade ? ambient + shade * 0.5f : shade + ambient * 0.5f;
	}
	float l = combined / (float) FIXED_ONE;
	return l < 0 ? 0 : l > 1 ? 1 : l;
}

/* --------------------------------------------------------------- render modes */

enum { MODE_NONE, MODE_WORLD, MODE_WORLD_ALPHA, MODE_SPRITE, MODE_FLAT, MODE_SKY, MODE_GLOW, MODE_TINT, MODE_STATIC_FLAT, MODE_STATIC_SPRITE, MODE_RGBA, MODE_RGBA_GLOW, MODE_FULL8, MODE_FULL8_GLOW };
static int g_mode;

// Edge anti-aliasing (pause menu, C-up): the RDP blends each polygon's edge
// pixels with what's already drawn behind them, by how much of the pixel the
// polygon covers. The view is drawn back to front, so every edge is drawn over
// what's behind it and gets smoothed. Costs RDP time: it reads each pixel
// before writing it. Off for the glow pass (it would blend the same edges
// again), for sprites (drawn as rectangles: no partial edges) and for control
// panels (drawn in pieces: their seams showed).
extern "C" { int n64_aa = 1; }	// anti-aliasing: on by default (the user's choice; it was off for the RDP's pixel work on real hardware; debug menu C-up turns it off)
// Dithering: lighting and shading are worked out finer than the 16-bit
// screen keeps (32 levels a channel), so without it every gradient on a lit
// wall or floor shows steps (banding). Colour only: dithered alpha would
// make see-through edges noisy.
#define N64_DITHER DITHER_SQUARE_NONE
// Options > Rendering (sdl2-n64): Smooth (bilinear filtering) or Sharp
// (point sampling: crisp texels)
extern "C" int n64_render_sharp;
#define N64_FILTER (n64_render_sharp ? FILTER_POINT : FILTER_BILINEAR)
// The modes that change several dozen times a frame (walls, glow, sprites): their
// ten or so commands recorded once and replayed, as bind does with a texture's
// upload. A block for each setting a mode depends on (uses: 1 fog, 2
// anti-aliasing, 4 sharp), made when first needed and kept for good (under 1 KB
// each, a handful in use; not in the 4 MB level area, which is given back).
extern "C" { int n64_mode_blocks = 1; }	// (off: the draw tests OLD DRAW and NO BLOCKS, sdl_n64.c)
static rspq_block_t *g_mode_block[MODE_FULL8_GLOW + 1][8];
template <class F> static void mode_set(int want, int uses, F commands)
{
	if (!n64_mode_blocks) { commands(); return; }
	rspq_block_t *&b = g_mode_block[want][((g_fog ? 1 : 0) | (n64_aa ? 2 : 0) | (n64_render_sharp ? 4 : 0)) & uses];
	if (!b) {
		const int was = n64_level_arena_set(0);
		rspq_block_begin();
		commands();
		b = rspq_block_end();
		n64_level_arena_set(was);
	}
	rspq_block_run(b);
}
static void mode_world(bool see_through = false)
{
	int want = see_through ? MODE_WORLD_ALPHA : MODE_WORLD;
	if (g_mode == want) return;
	mode_set(want, 1 | 2 | 4, [see_through] {
	rdpq_mode_begin();	// one RSP update for the whole change
	rdpq_set_mode_standard();
	rdpq_mode_dithering(N64_DITHER);
	if (n64_aa) rdpq_mode_antialias(AA_STANDARD);
	// (alpha: the texture's alone; shade alpha is the fog's)
	rdpq_mode_combiner(g_fog ? RDPQ_COMBINER1((TEX0, 0, SHADE, 0), (0, 0, 0, TEX0)) : RDPQ_COMBINER_TEX_SHADE);
	if (g_fog) rdpq_mode_fog(RDPQ_FOG_STANDARD);
	rdpq_mode_tlut(TLUT_RGBA16);
	rdpq_mode_persp(true);
	rdpq_mode_filter(N64_FILTER);
	if (see_through) rdpq_mode_alphacompare(1);
	rdpq_mode_end();
	});
	g_mode = want;
}
// second pass over a lit wall/floor: its glowing texels, unlit, the rest skipped
static void mode_glow()
{
	if (g_mode == MODE_GLOW) return;
	mode_set(MODE_GLOW, 1, [] {
	rdpq_mode_begin();	// one RSP update for the whole change
	rdpq_set_mode_standard();
	rdpq_mode_dithering(N64_DITHER);
	rdpq_mode_combiner(RDPQ_COMBINER_TEX);
	rdpq_mode_tlut(TLUT_RGBA16);
	rdpq_mode_persp(true);
	// unfiltered: filtering would blend in the skipped (black) texels around
	// each glowing one and draw dark fringes over the lit surface
	rdpq_mode_filter(FILTER_POINT);
	rdpq_mode_alphacompare(1);
	if (g_fog) rdpq_mode_fog(RDPQ_FOG_STANDARD);
	rdpq_mode_end();
	});
	g_mode = MODE_GLOW;
}
static void mode_sky()
{
	if (g_mode == MODE_SKY) return;
	rdpq_mode_begin();	// one RSP update for the whole change
	rdpq_set_mode_standard();
	rdpq_mode_dithering(N64_DITHER);
	if (n64_aa) rdpq_mode_antialias(AA_STANDARD);
	rdpq_mode_combiner(RDPQ_COMBINER_TEX);
	rdpq_mode_tlut(TLUT_RGBA16);
	rdpq_mode_filter(N64_FILTER);
	rdpq_mode_end();
	g_mode = MODE_SKY;
	g_loaded_tex = nullptr;   // bands are loaded below
}
static void mode_sprite()
{
	if (g_mode == MODE_SPRITE) return;
	mode_set(MODE_SPRITE, 4, [] {
	rdpq_mode_begin();	// one RSP update for the whole change
	rdpq_set_mode_standard();
	rdpq_mode_dithering(N64_DITHER);
	// TEX*PRIM + ENV*(1-PRIM): the light in PRIM, the fog in ENV (sprite_fog)
	// in one cycle; with no fog ENV is black, as TEX*PRIM
	// (alpha: the texture's alone. It was TEX0*PRIM with PRIM's alpha 255: the
	// RDP's multiply makes that 254/255, and the blender let a sliver of what's
	// behind show through every solid pixel: sprites were slightly see-through)
	rdpq_mode_combiner(RDPQ_COMBINER1((TEX0, ENV, PRIM, ENV), (0, 0, 0, TEX0)));
	rdpq_mode_tlut(TLUT_RGBA16);
	// Smoothed, with soft edges: filtering gives edge pixels partial alpha,
	// which is blended with what's behind; fully see-through pixels are
	// skipped. See-through texels are black (get_tlut), so edges fade through
	// a thin dark outline rather than a colour.
	rdpq_mode_filter(N64_FILTER);
	rdpq_mode_blender(RDPQ_BLENDER_MULTIPLY);
	rdpq_mode_alphacompare(1);
	rdpq_mode_end();
	});
	g_mode = MODE_SPRITE;
	g_loaded_tex = nullptr;   // blits load their own texture data
}
// Invisible monsters (and the player's weapon while invisible): only the
// sprite's shape, as a dark see-through tint over what's behind it. Colour
// and strength come from the prim colour, the shape from the texture's alpha.
static void mode_tint()
{
	if (g_mode == MODE_TINT) return;
	rdpq_mode_begin();	// one RSP update for the whole change
	rdpq_set_mode_standard();
	rdpq_mode_dithering(N64_DITHER);
	rdpq_mode_combiner(RDPQ_COMBINER1((0, 0, 0, PRIM), (TEX0, 0, PRIM, 0)));
	rdpq_mode_tlut(TLUT_RGBA16);
	rdpq_mode_filter(N64_FILTER);
	rdpq_mode_blender(RDPQ_BLENDER_MULTIPLY);
	rdpq_mode_alphacompare(1);
	rdpq_mode_end();
	g_mode = MODE_TINT;
	g_loaded_tex = nullptr;
}
// Teleporter static: the RDP's per-pixel random noise, new every frame.
// Surfaces: noise scaled by the vertex colour.
static void mode_static_flat()
{
	if (g_mode == MODE_STATIC_FLAT) return;
	rdpq_mode_begin();	// one RSP update for the whole change
	rdpq_set_mode_standard();
	rdpq_mode_dithering(N64_DITHER);
	rdpq_mode_combiner(RDPQ_COMBINER1((NOISE, 0, SHADE, 0), (0, 0, 0, 1)));
	rdpq_mode_end();
	g_mode = MODE_STATIC_FLAT;
}
// Sprites (monsters and items teleporting): the sprite's shape, filled with noise.
static void mode_static_sprite()
{
	if (g_mode == MODE_STATIC_SPRITE) return;
	rdpq_mode_begin();	// one RSP update for the whole change
	rdpq_set_mode_standard();
	rdpq_mode_dithering(N64_DITHER);
	rdpq_mode_combiner(RDPQ_COMBINER1((NOISE, 0, PRIM, 0), (TEX0, 0, PRIM, 0)));
	rdpq_mode_tlut(TLUT_RGBA16);
	rdpq_mode_filter(N64_FILTER);
	rdpq_mode_blender(RDPQ_BLENDER_MULTIPLY);
	rdpq_mode_alphacompare(1);
	rdpq_mode_end();
	g_mode = MODE_STATIC_SPRITE;
	g_loaded_tex = nullptr;
}
static void mode_flat()
{
	if (g_mode == MODE_FLAT) return;
	rdpq_mode_begin();	// one RSP update for the whole change
	rdpq_set_mode_standard();
	rdpq_mode_dithering(N64_DITHER);
	if (n64_aa) rdpq_mode_antialias(AA_STANDARD);
	rdpq_mode_combiner(RDPQ_COMBINER_SHADE);
	rdpq_mode_end();
	g_mode = MODE_FLAT;
}

/* --------------------------------------------------------------- frame */

static surface_t g_target;
static int g_tw, g_th;

static void measure_tint();	// below: the screen's colour effect, for the control panels
// The sky, drawn once a view: on screen it's one flat picture (no
// perspective), so instead of each sky polygon loading its own bands of the
// panorama, the whole view gets the sky first and the sky polygons are
// skipped; everything else draws over it. (Marathon clips what it draws to
// what's visible, so nothing behind a sky polygon is drawn over the sky.)
// Which views have sky, and with which texture and light, is what the
// previous frame showed; a view that gains sky draws it polygon by polygon
// for that one frame.
static bool g_rdp_pending;	// views sent to the RDP that it may still be drawing
// A polygon up to its last corner in use: all of it there is in the draw queue
static inline size_t poly_bytes(const polygon_definition &p)
{
	const int n = p.vertex_count;
	return offsetof(polygon_definition, vertices) + (n < 0 ? 0 : n > MAXIMUM_VERTICES_PER_SCREEN_POLYGON ? MAXIMUM_VERTICES_PER_SCREEN_POLYGON : n) * sizeof p.vertices[0];
}
struct sky_memo { int vx = -1, vy = -1, vw = 0, vh = 0; bool valid = false; polygon_definition p; };
static sky_memo g_sky_memo[4];
static int g_sky_slot;
static bool g_sky_predrawn, g_sky_seen;
static void dq_old_update();	// below: the draw test OLD QUEUE's buffer
static const bitmap_definition *g_sky_predrawn_tex;
static void draw_sky(const view_data *view, const polygon_definition &p, const N64Tex *t);
static void sky_memo_clear() { for (auto &m : g_sky_memo) m = sky_memo(); g_fog_rgb[0] = g_fog_rgb[1] = g_fog_rgb[2] = 0; g_fog_of_tex = nullptr; }
extern "C" int n64_wireframe;
// Draw test WALK OLD (sdl_n64.c) turns these off, to compare: later sky surfaces dropped before clipping, the
// tighter long_floor, a view's textures looked up once, a ceiling's left and right clip kept for the floor
// (RenderRasterize.cpp), and no angle for a shape with one view (map.cpp)
extern "C" { int n64_walk_new = 1; }
// The sky surface last queued, if its drawing only remembers it for the next frame (sky_polygon): the
// view has the picture already, or fog shows instead. Others like it can be left out (RenderRasterize.cpp)
shape_descriptor n64_sky_sent = UNONE;
__attribute__((noinline)) void n64_sky_queued(shape_descriptor texture, const bitmap_definition *b)
{
	const bool thrown_away = n64_walk_new && g_sky_slot >= 0 && !n64_wireframe && (g_no_sky || (g_sky_predrawn && b == g_sky_predrawn_tex));
	n64_sky_sent = thrown_away ? texture : (shape_descriptor) UNONE;
}

// the fog colour: the sky's rows around the horizon (the panorama's middle
// band), averaged through the colours and light it's drawn with; worked out
// again only when the sky, its light or the palette change
static void fog_from_sky(const N64Tex *t, const polygon_definition &p)
{
	const uint8 *table = bright_table(p.shading_tables, (p.flags & _SHADELESS_BIT) != 0);
	if (!table || !t->pixels) return;
	if (g_fog_of_tex == t && g_fog_of_table == table && g_fog_of_sig == g_pal_sig) return;
	const uint16_t *tl = get_tlut(table, t);
	if (!tl) return;
	g_fog_of_tex = t; g_fog_of_table = table; g_fog_of_sig = g_pal_sig;
	uint32_t r = 0, g = 0, b = 0, n = 0;
	const int y0 = t->h * 3 / 8, y1 = t->h * 5 / 8 > y0 ? t->h * 5 / 8 : y0 + 1;
	for (int y = y0; y < y1 && y < t->h; y++) {
		const uint8 *row = t->pixels + y * t->stride;
		for (int x = 0; x < t->w; x += 2) {
			const uint16_t c = tl[row[x]];	// RGBA5551
			r += (c >> 11) & 31; g += (c >> 6) & 31; b += (c >> 1) & 31; n++;
		}
	}
	if (!n) return;
	g_fog_rgb[0] = r / (31.0f * n); g_fog_rgb[1] = g / (31.0f * n); g_fog_rgb[2] = b / (31.0f * n);
}

// The RSP WALLS compare (draw test 12, sdl_n64.c: A while paused): one frame is drawn
// again with every wall the overlay works out also worked out by the CPU's own code
// (fan_pack of the corners texture_vertical_polygon made), and the overlay copies its
// records to a buffer of ours (SET_DUMP); n64_rdp_sync, once the frame is done, sets the
// two against each other. The buffers exist only for that one frame.
extern "C" { extern int n64_wall_rsp; extern int n64_wall_cmp_req; n64_wallcmp_t n64_wallcmp; }	// (sdl_n64.c; the result: rsp_surface_n64.h)
struct CmpCorner { uint32_t c[5]; uint16_t wall, corner, tex32; };	// tex32: a texture's size in s10.5 (32 * its width)
#define CMP_MAX 512	// corners (about 28 KB in all)
static uint32_t *g_cmp_dump;	// uncached: the overlay's records, 8 words a corner
static CmpCorner *g_cmp_cpu;
static int g_cmp_n, g_cmp_walls;
static bool g_cmp_active;
static int g_cmp_kind;	// what this frame compares: 1 walls, 2 floors and ceilings, 0 nothing (one at a time: the buffer holds 512 corners)
static void wall_view(const view_data *view);
static void long_view(const view_data *view);
static void cmp_begin(int kind)
{
	memset(&n64_wallcmp, 0, sizeof n64_wallcmp);
	n64_wallcmp.kind = kind;
	n64_wallcmp.worst_wall = n64_wallcmp.worst_corner = -1;
	g_cmp_dump = (uint32_t *) malloc_uncached(CMP_MAX * 32);
	g_cmp_cpu = (CmpCorner *) malloc(CMP_MAX * sizeof(CmpCorner));
	if (!g_cmp_dump || !g_cmp_cpu) {
		if (g_cmp_dump) free_uncached(g_cmp_dump);
		free(g_cmp_cpu);
		g_cmp_dump = nullptr; g_cmp_cpu = nullptr;
		n64_wallcmp.state = 3;
		return;
	}
	g_cmp_n = g_cmp_walls = 0;
	g_cmp_active = true; g_cmp_kind = kind;
	n64_wallcmp.state = 1;
	rsp_set_dump(PhysicalAddr(g_cmp_dump));
}
static inline uint32_t cmp_abs(int64_t a, int64_t b) { return (uint32_t) (a > b ? a - b : b - a); }
static void cmp_finish()
{
	n64_wallcmp_t &r = n64_wallcmp;
	r.walls = g_cmp_walls; r.corners = g_cmp_n;
	uint32_t worst_rel = 0;
	int cur_wall = -1;
	bool shifted[2] = { false, false };	// this wall: s / t came out a whole texture away (the overlay's rebase picked another one)
	for (int i = 0; i < g_cmp_n; i++) {
		const uint32_t *c = g_cmp_cpu[i].c;
		if (g_cmp_cpu[i].wall != cur_wall) {
			r.shifts[0] += shifted[0]; r.shifts[1] += shifted[1];
			shifted[0] = shifted[1] = false; cur_wall = g_cmp_cpu[i].wall;
		}
		const uint32_t *s = g_cmp_dump + 8 * i;	// x/y, rdpq's flags, rgba, s/t, W, 1/W
		uint32_t d[8];
		d[0] = cmp_abs((int16_t) (c[0] >> 16), (int16_t) (s[0] >> 16));
		d[1] = cmp_abs((int16_t) c[0], (int16_t) s[0]);
		d[2] = 0;
		for (int k = 1; k < 4; k++) { const uint32_t x = cmp_abs((c[1] >> (8 * k)) & 255, (s[2] >> (8 * k)) & 255); if (x > d[2]) d[2] = x; }
		d[3] = cmp_abs(c[1] & 255, s[2] & 255);
		for (int k = 0; k < 2; k++) {	// s, t; a whole texture apart is not counted as a difference
			uint32_t dd = k ? cmp_abs((int16_t) c[2], (int16_t) s[3]) : cmp_abs((int16_t) (c[2] >> 16), (int16_t) (s[3] >> 16));
			const uint32_t sz = g_cmp_cpu[i].tex32;
			if (sz && dd >= sz / 2) { dd = cmp_abs(dd, (int64_t) ((dd + sz / 2) / sz) * sz); shifted[k] = true; }
			d[4 + k] = dd;
		}
		d[6] = cmp_abs((int32_t) c[3], (int32_t) s[4]);
		d[7] = cmp_abs((int32_t) c[4], (int32_t) s[5]);
		for (int f = 0; f < 8; f++) {
			if (d[f] > r.max_diff[f]) r.max_diff[f] = d[f];
			if (d[f] > 1) r.over1[f]++;
		}
		for (int k = 0; k < 2; k++) {	// W, 1/W: relative to the CPU's value
			const int32_t cv = (int32_t) c[3 + k];
			const uint64_t den = cv > 0 ? (uint64_t) cv : 1;
			const uint64_t rel = ((uint64_t) d[6 + k] << 20) / den;	// units of 2^-20
			const uint32_t rel32 = rel > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t) rel;
			if (rel32 > r.max_rel[k]) r.max_rel[k] = rel32;
			if (d[6 + k] > 1 && ((uint64_t) d[6 + k] << 16) > den) r.over_rel[k]++;	// (2^-16)
			if (d[6 + k] > 1 && (r.worst_wall < 0 || rel32 > worst_rel)) {
				worst_rel = rel32;
				r.worst_wall = g_cmp_cpu[i].wall; r.worst_corner = g_cmp_cpu[i].corner;
				r.worst_cpu[0] = c[3]; r.worst_cpu[1] = c[4]; r.worst_rsp[0] = s[4]; r.worst_rsp[1] = s[5];
			}
		}
	}
	r.shifts[0] += shifted[0]; r.shifts[1] += shifted[1];
	free_uncached(g_cmp_dump); free(g_cmp_cpu);
	g_cmp_dump = nullptr; g_cmp_cpu = nullptr;
	g_cmp_active = false; g_cmp_kind = 0;
	r.state = 2;
}
// a game has ended (after n64_rdp_textures_clear, which waits for the RDP): what's
// otherwise kept from level to level, made again when next needed
static uint16_t *g_snow;	// the static effect's 32x32 of random colours (2 KB), made when first seen
void n64_rdp_forget()
{
	free(g_snow); g_snow = nullptr;
	free(g_arena); g_arena = nullptr;
	for (auto &m : g_mode_block) for (auto &b : m) if (b) { rspq_block_free(b); b = nullptr; }
	g_sp_index.clear(); g_sp_index_read = false;
	std::unordered_map<uint32, SpriteEntry>().swap(g_sp);
	std::unordered_map<uint32, uint32>().swap(g_sp_used);
	std::vector<uint32>().swap(g_sp_want);
	std::vector<uint8 *>().swap(g_tex_chunks);
	std::vector<size_t>().swap(g_tex_chunk_size);
}
void Rasterizer_N64_Class::Begin()
{
	SDL_Surface *s = n64_main_surface();
	if (!s) return;
	if (n64_frame_open) n64_rdp_sync();	// (the frame before: its textures may change now)
	dq_old_update();
	if (!g_arena) g_arena = (uint16_t *) memalign(16, TLUT_ARENA * sizeof(uint16_t));	// (cached: get_tlut writes each table back)
	// (the view before may still be drawing: its colour tables stay put, and
	// this view's go after them; the arena starts over once the RDP is done)
	// the palette this view is drawn with: its fingerprint (the colour tables
	// made for it are kept: see TlutKey)
	{
		uint32_t h = 2166136261u;
		if (n64_screen_clut_count > 0) {
			h ^= (uint32_t) n64_screen_clut_count;
			for (int i = 0; i < n64_screen_clut_count && i < 256; i++)
				h = (h ^ ((uint32_t) current_gamma_r[i] << 16 ^ (uint32_t) current_gamma_g[i] << 8 ^ current_gamma_b[i])) * 16777619u;
		} else {
			const color_table *pal = visible_color_table ? visible_color_table : world_color_table;
			for (int i = 0; pal && i < pal->color_count; i++)
				h = (h ^ ((uint32_t) pal->colors[i].red << 16 ^ (uint32_t) pal->colors[i].green << 8 ^ pal->colors[i].blue)) * 16777619u;
		}
		if ((h | 1) != g_pal_sig) g_tlut_gen++;
		g_pal_sig = h | 1;
	}
	tlut_colours_update();	// (the colour tables' lookups, for this palette)
	zombie_update();
	g_loaded_tlut = nullptr; g_loaded_tex = nullptr; g_mode = MODE_NONE;
	measure_tint();	// the screen's colour effect, for the control panels
	// co-op split screen (screen.cpp): this view goes into rows
	// n64_view_yoff.. of the screen, n64_view_h of them (0: the whole screen)
	// versus quarters: n64_view_xoff.. too, n64_view_w columns (0: all)
	extern int n64_view_yoff, n64_view_h, n64_view_xoff, n64_view_w;
	const int vh = n64_view_h > 0 && n64_view_yoff + n64_view_h <= s->h ? n64_view_h : s->h;
	const int vy = vh == s->h ? 0 : n64_view_yoff;
	const int vw = n64_view_w > 0 && n64_view_xoff + n64_view_w <= s->w ? n64_view_w : s->w;
	const int vx = vw == s->w ? 0 : n64_view_xoff;	// (160 pixels: 320 bytes, a multiple of the RDP's 64)
	g_tw = vw; g_th = vh;
	// the CPU drew into this surface last frame: write it back and drop it from
	// the cache, so stale lines can't land on top of the RDP's output later
	// (all of the cache: it's 8 KB, the picture 150, and going through that line by line took longer)
	extern int n64_cache_all;
	if (n64_cache_all) data_cache_writeback_invalidate_all();
	else data_cache_hit_writeback_invalidate((uint8 *) s->pixels + vy * s->pitch, (unsigned long) s->pitch * vh);
	g_target = surface_make((uint8 *) s->pixels + vy * s->pitch + vx * 2, FMT_RGBA16, vw, vh, s->pitch);
	rdpq_attach(&g_target, NULL);
	// this view's sky memo (by where the view is on the screen)
	g_sky_slot = -1;
	for (int i = 0; i < 4; i++)
		if (g_sky_memo[i].vx == vx && g_sky_memo[i].vy == vy && g_sky_memo[i].vw == vw && g_sky_memo[i].vh == vh) { g_sky_slot = i; break; }
	if (g_sky_slot < 0) {
		for (int i = 0; i < 4 && g_sky_slot < 0; i++) if (g_sky_memo[i].vx < 0) g_sky_slot = i;
		if (g_sky_slot < 0) g_sky_slot = 0;
		g_sky_memo[g_sky_slot] = sky_memo();
		g_sky_memo[g_sky_slot].vx = vx; g_sky_memo[g_sky_slot].vy = vy; g_sky_memo[g_sky_slot].vw = vw; g_sky_memo[g_sky_slot].vh = vh;
	}
	g_sky_predrawn = g_sky_seen = false; g_sky_predrawn_tex = nullptr;
	sky_memo &m = g_sky_memo[g_sky_slot];
	const N64Tex *st = m.valid && view ? find_tex(m.p.texture) : nullptr;
	{	// fog: on for this view?, its distances, its colour
		const int reach = view ? n64_fog_reach() : 0;
		g_fog = reach > 0 && fog_fades();
		g_no_sky = reach > 0;
		if (g_fog) {
			const float end = reach * 0.92f;
			g_fog_start = reach * 0.30f;
			g_fog_inv = 1.0f / (end - g_fog_start);
			// the level's own colour, baked; the sky in view if the ROM has none
			if (n64_fog_black) { g_fog_rgb[0] = g_fog_rgb[1] = g_fog_rgb[2] = 0; g_fog_of_tex = nullptr; }	// (so fog_from_sky works its colour out again afterwards)
			else if (!fog_from_table(n64_current_level()) && st && st->landscape) fog_from_sky(st, m.p);
			rdpq_set_fog_color(RGBA32((int) (g_fog_rgb[0] * 255), (int) (g_fog_rgb[1] * 255), (int) (g_fog_rgb[2] * 255), 255));
		}
	}
	if (n64_rdp_test == 3 || n64_rdp_test == 6) { /* draw test EMPTY / NO SKY: nothing */ }
	else if (st && st->landscape && !n64_wireframe && !g_no_sky) {
		polygon_definition q = m.p;	// the whole view
		q.vertex_count = 4;
		q.vertices[0].x = 0;  q.vertices[0].y = 0;
		q.vertices[1].x = vw; q.vertices[1].y = 0;
		q.vertices[2].x = vw; q.vertices[2].y = vh;
		q.vertices[3].x = 0;  q.vertices[3].y = vh;
		{ N64RastTimer timer(2); draw_sky(view, q, st); }
		g_sky_predrawn = true; g_sky_predrawn_tex = m.p.texture;
	} else {	// (with fog: its colour, so what's past its reach blends in)
		rdpq_set_mode_fill(g_fog ? RGBA32((int) (g_fog_rgb[0] * 255), (int) (g_fog_rgb[1] * 255), (int) (g_fog_rgb[2] * 255), 255)
			: RGBA32(0, 0, 0, 255));
		rdpq_fill_rectangle(0, 0, vw, vh);
		g_mode = MODE_NONE;
	}
	if (view) long_view(view);
	if (n64_wall_rsp && view) {	// (RSP WALLS) the view's numbers for the overlay (steps 3b-3d use them), the compare's buffer
		// the fog's start in the overlay's unit (8192 from start to end), and 2^22/Wx for its 16-bit maths (which wants Wx over 128)
		const int vwx = view->world_to_screen_x > 0 ? view->world_to_screen_x : 1;
		wall_view(view);
		const int vwy = view->world_to_screen_y > 0 ? view->world_to_screen_y : 1;	// (the floors' distance is over Wy)
		uint32_t fog_zs = 0, fog_cq = 0, fog_cqf = 0;
		if (g_fog) {
			const float zs = g_fog_start * 8192.0f * g_fog_inv + 0.5f;
			fog_zs = zs > 32767.0f ? 32767 : (uint32_t) zs;
			if (vwx >= 129) fog_cq = (uint32_t) (4194304.0f / vwx + 0.5f);
			if (vwy >= 129) fog_cqf = (uint32_t) (4194304.0f / vwy + 0.5f);
		}
		rsp_set_view(g_fog ? 1 : 0,
			((uint32_t) (uint16_t) view->half_screen_width << 16) | (uint16_t) (view->half_screen_height + view->dtanpitch),
			(uint32_t) view->maximum_depth_intensity, fog_zs, fog_cq, fog_cqf);
		if (n64_wall_cmp_req) { const int kind = n64_wall_cmp_req; n64_wall_cmp_req = 0; if (!g_cmp_active) cmp_begin(kind); }
	}
}


/* ------------------------------------------------------- the overhead map */

// The overhead map (screen.cpp's render_overhead_map, OverheadMap_SDL.cpp):
// drawn by the RDP straight onto the screen, flat colours. The software
// drawing (every floor polygon filled, every wall line drawn pixel by pixel,
// then the whole map copied to the screen) made the map run at a few frames
// a second.
static surface_t g_map_target;
// the flash (fades.cpp: n64_post_fade), a see-through rectangle w x h over
// the surface the RDP is drawing into: the view's (End) or the map's
static void post_fade_draw(int w, int h)
{	// the flash: a see-through rectangle over the view
		extern uint8 n64_post_rgba[4];
		extern bool n64_post_static;
		rdpq_set_mode_standard();
		rdpq_mode_blender(RDPQ_BLENDER_MULTIPLY);
		rdpq_set_prim_color(RGBA32(n64_post_rgba[0], n64_post_rgba[1], n64_post_rgba[2], n64_post_rgba[3]));
		uint16_t *&snow = g_snow;
		if (n64_post_static && !snow) {
			snow = (uint16_t *) memalign(64, 32 * 32 * 2);
			if (snow) {
				uint32_t x = 0x9E3779B9u;
				for (int i = 0; i < 32 * 32; i++) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; snow[i] = (uint16_t) (x | 1); }
				data_cache_hit_writeback(snow, 32 * 32 * 2);
			}
		}
		if (n64_post_static && snow) {	// tiled over the view from a new random place each frame, so it crawls like TV snow
			static uint32_t seed = 12345;
			seed = seed * 1103515245u + 12345u;
			const int s0 = (seed >> 8) & 31, t0 = (seed >> 16) & 31;
			const bool flip = (seed >> 24) & 1;
			surface_t ts = surface_make(snow, FMT_RGBA16, 32, 32, 64);
			rdpq_mode_combiner(RDPQ_COMBINER1((0, 0, 0, TEX0), (0, 0, 0, PRIM)));
			rdpq_mode_filter(FILTER_POINT);
			rdpq_texparms_t tp = {};
			tp.s.repeats = REPEAT_INFINITE; tp.s.mirror = flip;
			tp.t.repeats = REPEAT_INFINITE; tp.t.mirror = !flip;
			rdpq_tex_upload(TILE0, &ts, &tp);
			rdpq_texture_rectangle(TILE0, 0, 0, w, h, s0, t0);
		} else {
			rdpq_mode_combiner(RDPQ_COMBINER_FLAT);
			rdpq_fill_rectangle(0, 0, w, h);
		}
		g_mode = MODE_NONE;
		g_loaded_tlut = nullptr; g_loaded_tex = nullptr;	// (TMEM: the snow's now)
	}
void n64_rdp_sync();
void n64_map_begin(int x, int y, int w, int h)
{
	n64_rdp_sync();
	SDL_Surface *s = n64_main_surface();
	if (!s) return;
	x &= ~3;	// (8-byte aligned rows)
	if (x < 0) x = 0;
	if (y < 0) y = 0;
	if (x + w > s->w) w = s->w - x;
	if (y + h > s->h) h = s->h - y;
	if (w <= 0 || h <= 0) return;
	data_cache_hit_writeback_invalidate((uint8 *) s->pixels + y * s->pitch, (unsigned long) s->pitch * h);
	g_map_target = surface_make((uint8 *) s->pixels + y * s->pitch + x * 2, FMT_RGBA16, w, h, s->pitch);
	rdpq_attach(&g_map_target, NULL);
	extern int n64_map_lines_only;	// OverheadMap_SDL.cpp: over the view, which stays
	if (!n64_map_lines_only) {
		rdpq_set_mode_fill(RGBA32(0, 0, 0, 255));
		rdpq_fill_rectangle(0, 0, w, h);
	}
	rdpq_set_mode_standard();
	rdpq_mode_combiner(RDPQ_COMBINER_FLAT);
	g_mode = MODE_NONE;
}
int n64_map_mirror_w;	// (OverheadMap_SDL.cpp: where the names go)
static void n64_map_mirror();
void n64_map_end()
{
	{	// a flash under way: over the map too (its names, drawn afterwards, stay on top)
		extern bool n64_post_fade, n64_post_here;
		extern int n64_map_lines_only;	// (over the view: the view has had it)
		if (n64_post_fade && n64_post_here && !n64_map_lines_only && rdpq_is_attached()) post_fade_draw(g_map_target.width, g_map_target.height);
	}
	rdpq_detach_wait();
	g_mode = MODE_NONE;
	n64_map_mirror();
}
// Mirror Mode: this part of the picture turned left to right where it is. Some rows at a
// time go into the RDP's texture memory and are drawn back over themselves the other way
// round, so it takes no memory (4 MB has none for a second picture). Before anything the
// CPU draws on it: names on the map, messages and the HUD stay readable
extern "C" int n64_mirror_on(void);	// sdl2-n64
__attribute__((noinline)) static void mirror_pic(surface_t pic)
{
	rdpq_blitparms_t how = {};
	how.flip_x = true;
	rdpq_attach(&pic, NULL);
	rdpq_set_mode_standard();	// (copy mode can't go backwards)
	rdpq_mode_combiner(RDPQ_COMBINER_TEX);
	rdpq_tex_blit(&pic, 0, 0, &how);
	rdpq_detach();
	g_loaded_tlut = nullptr; g_loaded_tex = nullptr; g_mode = MODE_NONE;
	g_rdp_pending = true;	// (n64_rdp_sync, before the CPU draws)
}
// (n64_view_xoff and the others: a w or h of 0 is the whole screen's)
__attribute__((noinline)) void n64_mirror_view(int x, int y, int w, int h)
{
	SDL_Surface *s = n64_main_surface();
	if (!s || !n64_mirror_on()) return;
	mirror_pic(surface_make((uint8 *) s->pixels + y * s->pitch + x * 2, FMT_RGBA16, w > 0 ? w : s->w, h > 0 ? h : s->h, s->pitch));
}
// the map just drawn (and the view, if it's under it)
__attribute__((noinline)) static void n64_map_mirror()
{
	n64_map_mirror_w = n64_mirror_on() ? g_map_target.width : 0;
	if (!n64_map_mirror_w) return;
	mirror_pic(g_map_target);
	n64_rdp_sync();
}
// a convex polygon (the map's polygons are Marathon's: convex), as a fan
void n64_map_polygon(const world_point2d *v, int n, uint8 r, uint8 g, uint8 b)
{
	if (n < 3) return;
	/* clipped to the map's view first (with a margin): the RDP only takes
	 * corners within about ±4096 pixels, and a polygon reaching further
	 * than that (zoomed in, walking around) lost triangles */
	enum { MAXV = 64 };
	float buf[2][MAXV + 8][2];
	int m = n > MAXV ? MAXV : n;
	for (int i = 0; i < m; i++) { buf[0][i][0] = v[i].x; buf[0][i][1] = v[i].y; }
	const float lo[2] = { -16.f, -16.f }, hi[2] = { g_map_target.width + 16.f, g_map_target.height + 16.f };
	int cur = 0;
	for (int edge = 0; edge < 4 && m >= 3; edge++) {
		const int ax = edge & 1, hiside = edge >> 1;
		const float lim = hiside ? hi[ax] : lo[ax];
		float (*in)[2] = buf[cur], (*out)[2] = buf[cur ^ 1];
		int k = 0;
		for (int i = 0; i < m && k < MAXV + 6; i++) {
			const float *P = in[i], *Q = in[(i + 1) % m];
			const bool pin = hiside ? P[ax] <= lim : P[ax] >= lim, qin = hiside ? Q[ax] <= lim : Q[ax] >= lim;
			if (pin) { out[k][0] = P[0]; out[k][1] = P[1]; k++; }
			if (pin != qin) {
				const float t = (lim - P[ax]) / (Q[ax] - P[ax]);
				out[k][0] = P[0] + (Q[0] - P[0]) * t; out[k][1] = P[1] + (Q[1] - P[1]) * t;
				out[k][ax] = lim; k++;
			}
		}
		m = k; cur ^= 1;
	}
	if (m < 3) return;
	rdpq_set_prim_color(RGBA32(r, g, b, 255));
	float (*c)[2] = buf[cur];
	for (int i = 1; i + 1 < m; i++) rdpq_triangle(&TRIFMT_FILL, c[0], c[i], c[i + 1]);
}
// a line pen pixels wide, with square ends (as screen_drawing's draw_line)
void n64_map_line(const world_point2d *v1, const world_point2d *v2, uint8 r, uint8 g, uint8 b, int pen)
{
	if (pen < 1) pen = 1;
	rdpq_set_prim_color(RGBA32(r, g, b, 255));
	float x0 = v1->x + 0.5f, y0 = v1->y + 0.5f, x1 = v2->x + 0.5f, y1 = v2->y + 0.5f;
	{	/* clipped to the view (with a margin), as the polygons */
		const float bx0 = -16.f, by0 = -16.f, bx1 = g_map_target.width + 16.f, by1 = g_map_target.height + 16.f;
		float t0 = 0.f, t1 = 1.f;
		const float ddx = x1 - x0, ddy = y1 - y0;
		const float pp[4] = { -ddx, ddx, -ddy, ddy }, qq[4] = { x0 - bx0, bx1 - x0, y0 - by0, by1 - y0 };
		for (int i = 0; i < 4; i++) {
			if (pp[i] == 0.f) { if (qq[i] < 0.f) return; continue; }
			const float t = qq[i] / pp[i];
			if (pp[i] < 0.f) { if (t > t1) return; if (t > t0) t0 = t; }
			else { if (t < t0) return; if (t < t1) t1 = t; }
		}
		const float nx0 = x0 + ddx * t0, ny0 = y0 + ddy * t0;
		x1 = x0 + ddx * t1; y1 = y0 + ddy * t1; x0 = nx0; y0 = ny0;
	}
	float dx = x1 - x0, dy = y1 - y0;
	const float len = sqrtf(dx * dx + dy * dy), h = pen * 0.5f;
	if (len < 0.01f) { rdpq_fill_rectangle(x0 - h, y0 - h, x0 + h, y0 + h); return; }
	dx /= len; dy /= len;
	const float nx = -dy * h, ny = dx * h, ex = dx * h, ey = dy * h;
	const float a[2] = { x0 - ex + nx, y0 - ey + ny }, b2[2] = { x0 - ex - nx, y0 - ey - ny };
	const float c[2] = { x1 + ex - nx, y1 + ey - ny }, d[2] = { x1 + ex + nx, y1 + ey + ny };
	rdpq_triangle(&TRIFMT_FILL, a, b2, c);
	rdpq_triangle(&TRIFMT_FILL, a, c, d);
}
void n64_map_rect(int x, int y, int w, int h, uint8 r, uint8 g, uint8 b)
{
	if (w <= 0 || h <= 0) return;
	rdpq_set_prim_color(RGBA32(r, g, b, 255));
	rdpq_fill_rectangle(x, y, x + w, y + h);
}

// The end of a view: handed to the RDP without waiting for it, so the CPU
// can work out the next view (split screen) while this one is drawn.
// n64_rdp_sync (screen.cpp, once all the views are sent) waits for it.
void Rasterizer_N64_Class::End()
{
	flush_queue();	// (the draw queue's last few)
	if (!n64_main_surface()) return;
	if (g_sky_slot >= 0 && !g_sky_seen) g_sky_memo[g_sky_slot].valid = false;	// no sky this frame: none drawn first next frame
	extern bool n64_post_fade, n64_post_here;	// fades.cpp: a flash, drawn over the view
	if (n64_post_fade && n64_post_here) post_fade_draw(g_target.width, g_target.height);
	rdpq_detach();
	g_rdp_pending = true;
}
extern "C" { extern int n64_view_crc_req; extern uint32_t n64_view_crc; }	// (sdl_n64.c)
void n64_rdp_sync();
extern "C" void n64_rdp_sync_c(void) { n64_rdp_sync(); }
// A frame left open: the RDP goes on drawing it, and shows it by itself, while the CPU does the
// next one's game steps and what's in view (console, laggy Survival spot: the CPU stood still
// 5-8 ms a frame waiting for it). Finished by n64_rdp_sync at the next Begin, or before that by
// whatever is about to draw on the picture or replace a texture (sdl_n64.c's surface functions,
// sprite_stream_flush). n64_overlap 0: waited for, as before
extern "C" { int n64_overlap = 1, n64_frame_open; extern int sdl_n64_in_game, sdl_n64_paused, sdl_n64_terminal_open; }
void n64_view_sent()
{
	if (!g_rdp_pending) return;
	if (!n64_overlap || g_cmp_active || n64_view_crc_req || !sdl_n64_in_game || sdl_n64_paused || sdl_n64_terminal_open) { n64_rdp_sync(); return; }
	n64_frame_open = 1;
}
void n64_rdp_sync()
{
	n64_frame_open = 0;
	if (!g_rdp_pending) return;
	if (g_cmp_active) rsp_set_dump(0);	// (the compare's buffer is done with once the frame is)
	const uint32_t t0 = get_ticks_us();
	rspq_wait();
	n64_rdp_wait_us += get_ticks_us() - t0;
	g_rdp_pending = false;
	if (g_cmp_active) cmp_finish();
	sprite_stream_update();	// the RDP is done with this frame's textures
	{	// the RDP's own counters (cycles at 62.5 MHz since last cleared): how
		// long it was busy this frame, and in its pipeline / loading textures
		volatile uint32_t *dpc = (volatile uint32_t *) 0xA4100000;
		n64_rdp_cyc[0] += dpc[4] & 0xFFFFFF;   // clock
		n64_rdp_cyc[1] += dpc[5] & 0xFFFFFF;   // command buffer busy
		n64_rdp_cyc[2] += dpc[6] & 0xFFFFFF;   // pipeline busy
		n64_rdp_cyc[3] += dpc[7] & 0xFFFFFF;   // TMEM loads
		dpc[3] = 0x40 | 0x80 | 0x100 | 0x200;  // clear the counters
	}
	if (n64_view_crc_req) {	// (debug menu) a checksum of the finished picture, to compare two ways of drawing it
		n64_view_crc_req = 0;
		uint32_t crc = 0xFFFFFFFF;
		for (int y = 0; y < g_target.height; y++) {
			const uint8_t *row = (const uint8_t *) UncachedAddr((uint8_t *) g_target.buffer + (size_t) y * g_target.stride);
			for (int x = 0; x < g_target.width * 2; x++) {
				crc ^= row[x];
				for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320 & (0 - (crc & 1)));
			}
		}
		n64_view_crc = ~crc;
	}
}

/* --------------------------------------------------------------- drawing */

// draws a convex polygon as a triangle fan; v: 9 floats per vertex
// (x, y, r, g, b, a, s, t, inv_w)
// The RSP assembles each triangle from three corner slots: rdpq_triangle
// fills all three for every triangle, but in a fan the first corner and the
// previous triangle's last one are already there, so after the first triangle
// only the new corner is sent (into the slot of the corner it replaces), and
// each corner is converted once instead of up to three times. (libdragon's
// conversion also goes through double-precision floor: the CPU's slow path.)
// The first triangle still goes through rdpq_triangle, which marks what the
// triangles use for the automatic syncs; the rest use the same.
static inline int32_t fan_s16_16(float f)
{
	if (f >= 32767.f) return 0x7FFFFFFF;
	if (f < -32768.f) return (int32_t) 0x80000000;
	return (int32_t) (f * 65536.f);
}
static inline int fan_floor(float f)	// (floorf is a library call: the profiler found it at 1%)
{
	const int i = (int) f;
	return (float) i > f ? i - 1 : i;
}
static inline void fan_pack(const rdpq_trifmt_t *fmt, const float *v, uint32_t out[5])
{
	const int16_t x = (int16_t) fan_floor(v[fmt->pos_offset + 0] * 4.0f);
	const int16_t y = (int16_t) fan_floor(v[fmt->pos_offset + 1] * 4.0f);
	uint32_t rgba = 0;
	if (fmt->shade_offset >= 0) {
		const float *c = v + fmt->shade_offset;
		rgba = ((uint32_t) (c[0] * 255.0f) << 24) | ((uint32_t) (c[1] * 255.0f) << 16) | ((uint32_t) (c[2] * 255.0f) << 8) | (uint32_t) (c[3] * 255.0f);
	}
	int16_t ss = 0, tt = 0;
	int32_t w = 0, inv_w = 0;
	if (fmt->tex_offset >= 0) {
		const float *t = v + fmt->tex_offset;
		ss = (int16_t) (t[0] * 32.0f);
		tt = (int16_t) (t[1] * 32.0f);
		w = fan_s16_16(1.0f / t[2]);
		inv_w = fan_s16_16(t[2]);
	}
	out[0] = ((uint32_t) (uint16_t) x << 16) | (uint16_t) y;
	out[1] = rgba;
	out[2] = ((uint32_t) (uint16_t) ss << 16) | (uint16_t) tt;
	out[3] = (uint32_t) w;
	out[4] = (uint32_t) inv_w;
}
static void fan_corner(const rdpq_trifmt_t *fmt, int slot, const float *v)
{
	uint32_t c[5];
	fan_pack(fmt, v, c);
	rspq_write(RDPQ_OVL_ID, RDPQ_CMD_TRIANGLE_DATA, 32 * slot, c[0], 0, c[1], c[2], c[3], c[4]);
}
// (debug menu, sdl_n64.c) 1: the fan's corners go to our RSP overlay, which sends
// the triangles (src/rsp_marathon.S); 0: the CPU sends them, as before
extern "C" { extern int n64_fan_rsp; }
extern "C" { int n64_fan_fast = 1; }	// (off: every triangle through rdpq_triangle, as before)
// libdragon's record of what the RDP is using, for its automatic syncs
// (rdpq_internal.h's rdpq_tracking_t, not in the public headers): a triangle
// marks the pipe and, textured, its tile and the texture memory, as
// rdpq_triangle_rsp does
extern "C" {
typedef struct { uint32_t autosync : 17; bool mode_freeze : 1; uint8_t cycle_type_known : 2; uint8_t cycle_type_frozen : 2; } n64_rdpq_tracking_t;
extern n64_rdpq_tracking_t rdpq_tracking;
}
static void draw_fan(const float *v, int n, const rdpq_trifmt_t *fmt)
{
	if (n < 3 || n64_rdp_test >= 2) return;
	if (!n64_fan_fast || fmt->z_offset >= 0 || fmt->shade_flat) {
		for (int i = 1; i + 1 < n; i++) rdpq_triangle(fmt, v, v + 9 * i, v + 9 * (i + 1));
		return;
	}
	uint32_t res = AUTOSYNC_PIPE;
	if (fmt->tex_offset >= 0) res |= AUTOSYNC_TILE(fmt->tex_tile) | AUTOSYNC_TMEM(0);
	rdpq_tracking.autosync |= res;
	uint32_t cmd_id = RDPQ_CMD_TRI, rdp_words = 4;
	if (fmt->shade_offset >= 0) { cmd_id |= 0x4; rdp_words += 8; }
	if (fmt->tex_offset >= 0) { cmd_id |= 0x2; rdp_words += 8; }
	const uint32_t arg = 0xC000 | (cmd_id << 8) | (fmt->tex_mipmaps ? (fmt->tex_mipmaps - 1) << 3 : 0) | (fmt->tex_tile & 7);
	if (n64_fan_rsp && n <= 12) {
		const int cap = n <= 4 ? 4 : n <= 8 ? 8 : 12;
		rspq_write_t w = rdpq_write_begin((n - 2) * rdp_words, rsp_marathon_ovl,
			cap == 4 ? RSP_MARATHON_CMD_FAN4 : cap == 8 ? RSP_MARATHON_CMD_FAN8 : RSP_MARATHON_CMD_FAN12, 1 + 5 * cap);
		rspq_write_arg(&w, arg | ((uint32_t) n << 16));
		for (int i = 0; i < n; i++) {
			uint32_t c[5];
			fan_pack(fmt, v + 9 * i, c);
			for (int j = 0; j < 5; j++) rspq_write_arg(&w, c[j]);
		}
		rspq_write_end(&w);
		return;
	}
	fan_corner(fmt, 0, v); fan_corner(fmt, 1, v + 9); fan_corner(fmt, 2, v + 18);
	rdpq_write(rdp_words, RDPQ_OVL_ID, RDPQ_CMD_TRIANGLE, arg);
	for (int i = 3; i < n; i++) {	// triangle (0, i-1, i): corner i into the slot of corner i-2
		fan_corner(fmt, (i & 1) ? 1 : 2, v + 9 * i);
		rdpq_write(rdp_words, RDPQ_OVL_ID, RDPQ_CMD_TRIANGLE, arg);
	}
}

// (RSP walls) A wall's corners worked out by our RSP overlay: the CPU sends
// the corners' screen x/y and, per wall, the whole numbers the overlay needs (see the
// comment above CmdWall4 in src/rsp_marathon.S). The depth of a corner is Wx*|C|/den
// with den = vi*x + D0 (exact), so the nearest-corner-is-1.0 1/W the CPU path ends up
// with is den/dmax and W is dmax/den. s and t are, with the same den, a whole number over
// den as well (t = (Ta*x + Tc)/den; s = sy*Ks/den + Bs), scaled to the overlay's fixed point
// here. A whole number of textures, taken from the nearest corner's s and t, is taken out of
// Tc and Bs, so the overlay's numbers stay small; it still does the exact rebase itself
// (the compare counts the whole textures that may differ from the CPU's apart).
// den is scaled by a power of two when dmax is small (the overlay's reciprocal wants it
// 2^15 or more): x * 2^k in the overlay, D0, Ta, Tc and Ks scaled here.
// Walls the overlay can't do exactly are drawn by the CPU path as before (the reason is
// counted for the compare screen, WF_*): a corner at or past the view plane (den zero or
// changing sign), depth clamped at 16, more than 1024 between nearest and farthest, den
// too small or too big for the overlay's fixed point, a screen x below 0, s or t too big
// for its fixed point or for s10.5, fog the overlay's maths can't do (Wx under 129, a
// corner more than 255 pixels from the middle or past 45 degrees).
enum { WF_DEPTH, WF_DEN, WF_RATIO, WF_RANGE, WF_XNEG, WF_VERTS, WF_ST, WF_OTHER };
// The view's numbers for wall_header, made once in Begin.
static struct {
	bool ok;	// (false: this view's numbers don't suit the overlay, the CPU draws the walls)
	int32_t Wx, hw, ysy;
	float fWx, fWy;
	float maxdf;	// maximum_depth_intensity / 8: a wall that far is dark but for the ambient
	uint32_t maxd4;	// the same / 4, in the high half of its word
	float fogk;	// depth to the fog's unit (8192 from its start to its end)
	int32_t fog;	// 0 off, else how far from the middle (in pixels) a corner must stay below
	// floors: the plane's world x and y at a corner are (As*x + Cs) * oz/sy and (At*x + Ct) * oz/sy,
	// plus the origin; reach: more than any of those lines comes to on the screen
	bool fok;
	int32_t xmax, ffog;	// ffog: as fog (their distance is over Wy, not Wx)
	float As, Cs, At, Ct, reach;
} g_wv;
static void wall_view(const view_data *view)
{
	const int32_t Wx = view->world_to_screen_x, maxd = view->maximum_depth_intensity;
	g_wv.ok = Wx > 0 && view->world_to_screen_y > 0 && maxd >= 0 && maxd <= 131000;
	g_wv.Wx = Wx; g_wv.hw = view->half_screen_width;
	g_wv.ysy = view->half_screen_height + view->dtanpitch;
	if (g_wv.ysy > 32767 || g_wv.ysy < -32768) g_wv.ok = false;
	g_wv.fWx = (float) Wx; g_wv.fWy = (float) view->world_to_screen_y;
	g_wv.maxdf = (float) maxd * 0.125f;
	g_wv.maxd4 = (uint32_t) ((maxd + 2) / 4) << 16;
	g_wv.fogk = g_fog ? 8192.0f * g_fog_inv : 0;
	g_wv.fog = !g_fog ? 0 : Wx < 255 ? Wx + 1 : 256;
	const int32_t Wy = view->world_to_screen_y;
	const bool fine = view->yaw == n64_yaw_i;	// (the finer angle: n64_fine_yaw.h)
	const float cf = fine ? n64_yaw_c : cosine_table[view->yaw] / (float) TRIG_MAGNITUDE;
	const float sf = fine ? n64_yaw_s : sine_table[view->yaw] / (float) TRIG_MAGNITUDE;
	const float fhw = (float) g_wv.hw;
	g_wv.As = -sf; g_wv.Cs = g_wv.fWy * cf + fhw * sf;
	g_wv.At = cf;  g_wv.Ct = g_wv.fWy * sf - fhw * cf;
	g_wv.reach = g_wv.fWy + fhw; g_wv.xmax = 2 * g_wv.hw;
	g_wv.ffog = !g_fog ? 0 : Wy < 255 ? Wy + 1 : 256;
	g_wv.fok = g_wv.ok && g_wv.hw > 0 && !(g_fog && Wy < 129);
	if (g_fog && Wx < 129) g_wv.ok = false;	// (too narrow a view for the overlay's fog maths)
}
static inline int32_t wh_bits(float f) { union { float f; int32_t i; } u; u.f = f; return u.i; }
static inline float wh_float(int32_t i) { union { float f; int32_t i; } u; u.i = i; return u.f; }
static inline int32_t wh_round(float f) { float t; asm("cvt.w.s %0, %1" : "=f"(t) : "f"(f)); return wh_bits(t); }	// (to nearest)
static inline int32_t wh_log2(float f) { return ((wh_bits(f) >> 23) & 255) - 127; }	// (whole; f > 0)
static inline float wh_pow2(int32_t e) { return wh_float((127 + e) << 23); }
static inline float wh_abs(float f) { return __builtin_fabsf(f); }
// A 32-bit number for the overlay's two 16-bit lanes with the low one signed (the high one makes up for it)
static inline uint32_t wh_split(int32_t a) { return ((((uint32_t) a + 0x8000) >> 16) << 16) | (a & 0xFFFF); }
// The light's and the fog's words (12-14) of a wall or a floor: see the comment above CmdWall4 for what the
// overlay does with them. dn: the nearest corner's depth; fog: g_wv.fog or ffog; xa, xb: the ends on
// the screen. Returns -1, or why the overlay can't do it.
__attribute__((noinline)) static int surface_light(const polygon_definition &p, bool shadeless, float dn, int32_t fog, int32_t xa, int32_t xb, uint32_t h[16])
{
	const int32_t amb = p.ambient_shade;
	uint32_t l = 16384u << 16;
	int32_t Mx = 0;
	if (!shadeless) {
		if (amb < 0) { int32_t a = (2 - amb) >> 2; if (a > 16384) a = 16384; l = (uint32_t) a << 16; }
		else {
			l = (uint32_t) (amb + 2) >> 2; if (l > 16384) l = 16384;
			if (dn < g_wv.maxdf) { l |= g_wv.maxd4; Mx = wh_round(dn * 131072.0f); }	// (else even the nearest corner is dark: only the ambient is left)
		}
	}
	h[12] = (uint32_t) Mx;
	h[13] = l;
	// fog (3d): the nearest corner's depth in the fog's unit; the overlay's maths there is in 16
	// bits, so it wants the corners within 255 pixels of the middle, and within 45 degrees
	int32_t mf = 0;
	if (fog) {
		const int32_t a = xa - g_wv.hw, b = xb - g_wv.hw;
		int32_t m = a < 0 ? -a : a; if (b > m) m = b;
		if (m >= fog) return WF_OTHER;
		float f = dn * g_wv.fogk; if (f > 32767.0f) f = 32767.0f;	// (everything of the surface is past the fog's end then)
		mf = (int32_t) (f * 65536.0f);
	}
	h[14] = (uint32_t) mf;
	return -1;
}
// w: the texture's width. Returns -1 (h filled), or why not.
// Small on purpose: it's reached with cold caches, and most of what the first version (4 KB of
// 64-bit and double maths) cost was fetching its instructions. So: 32-bit whole numbers (vectors
// are at most ~4100 long, den stays under 2^23, t's numerator under 2^27), floats, one division,
// and only the wall's ends are looked at: den and t's numerator are straight lines in x.
// Every float is checked before it becomes a whole number: past 2^31 that's a CPU exception.
__attribute__((noinline)) static int wall_header(const polygon_definition &p, int w, bool shadeless, uint32_t h[16])
{
	int n = p.vertex_count;
	if ((unsigned) (n - 3) > 13) return WF_VERTS;
	if (!g_wv.ok || w < 8 || w > 256 || (w & (w - 1))) return WF_OTHER;
	const point2d *q = p.vertices;
	int32_t xa = q->x, xb = xa, ya = q->y, yb = ya;
	do {
		const int32_t x = q->x, y = q->y; q++;
		if (x < xa) xa = x;
		if (x > xb) xb = x;
		if (y < ya) ya = y;
		if (y > yb) yb = y;
	} while (--n);
	if (xa < 0) return WF_XNEG;
	int32_t vi = p.vector.i;
	const int32_t vj = p.vector.j, ox = p.origin.x, oy = p.origin.y;
	const float fC = wh_abs(g_wv.fWx * (float) (vi * oy - vj * ox));	// (depth = fC / den)
	int32_t D0 = -vi * g_wv.hw - g_wv.Wx * vj, Ta = -ox, Tc = g_wv.Wx * oy + g_wv.hw * ox;	// den = vi*x + D0, t = (Ta*x + Tc) / den
	if (vi * xa + D0 < 0) { vi = -vi; D0 = -D0; Ta = -Ta; Tc = -Tc; }
	const int32_t dA = vi * xa + D0, dB = vi * xb + D0;
	int32_t dmin = dA, dmax = dB, xm = xb;	// (xm: the nearest corner's x)
	if (dA > dB) { dmin = dB; dmax = dA; xm = xa; }
	if (dmin <= 0) return WF_DEN;
	if ((dmax >> 10) >= dmin) return WF_RATIO;
	const float fmx = (float) dmax, fmn = (float) dmin;
	if (fC < 16.001f * fmx) return WF_DEPTH;	// (the CPU path's depth < 16 would apply)
	const int32_t lm = wh_log2(fmx), k = lm < 15 ? 15 - lm : 0;	// k: den's scale, so that dmax is 2^15 or more
	if (k > 6 || lm > 27) return WF_RANGE;
	const float kw = (float) (p.vector.k ? p.vector.k : 1) * g_wv.fWy, mm = fmx * fmn;
	const float R = 1.0f / (mm * kw);	// (one division: each reciprocal is R times the other two)
	const float Rk = R * kw, rx = Rk * fmn, rn = Rk * fmx;	// 1/dmax, 1/dmin
	const float rk = R * mm;	// 1/(Wy*vk)
	const int32_t sh = 29 - lm - k;	// P = 2^sh, at most 2^14: DM = dmax * 2^k * P is in [2^29, 2^30)
	h[0] = ((uint32_t) vi << 16) | (1u << sh);
	h[1] = (uint32_t) D0 << k;
	h[2] = (uint32_t) dmax << (29 - lm);
	const uint32_t M = (uint32_t) (int32_t) (rx * wh_pow2(29 + lm)) * 2;	// 2^60 / DM = 2^(31 + lm) / dmax, halved here to fit
	h[3] = (M << 1) - (M >> 19);	// (a hair less, so that W * 1/W never passes 1)
	// t, whole textures taken off at the nearest corner (the overlay's rebase does the exact ones)
	const float fw = (float) w;
	const int32_t kt = (int32_t) ((float) (Ta * xm + Tc) * rx);
	Ta -= kt * vi; Tc -= kt * D0;
	const float tA = (float) (Ta * xa + Tc), tB = (float) (Ta * xb + Tc);
	const float fA = xm == xa ? rx : rn, fB = xm == xa ? rn : rx;
	const float lim = 999.0f - 3.0f * fw;	// (texels across the wall that s10.5 holds, the rebase's textures left free)
	if (!(wh_abs(tA * fA - tB * fB) * fw < lim)) return WF_ST;
	const int32_t lw = wh_log2(fw), ld = wh_log2(fmn) + k;
	int32_t snt = 15 - ld + lw; if (snt < 0) snt = 0;
	if (snt > 14) return WF_ST;
	const int32_t st = snt + k;
	const int32_t a32 = (int32_t) ((uint32_t) Ta << st), c32 = (int32_t) ((uint32_t) Tc << st);
	if ((a32 >> st) != Ta || (c32 >> st) != Tc || a32 >= 0x7FFF0000) return WF_ST;
	const float na = wh_abs(tA), nb = wh_abs(tB);	// (the overlay's numerator at the ends has to fit 32 bits too)
	if (!((na > nb ? na : nb) * wh_pow2(st) < 2147483000.0f)) return WF_ST;
	h[8] = wh_split(a32);
	h[9] = (uint32_t) c32;
	h[10] = 1u << (13 + lw + sh - snt);
	// s: its spread is within that of the box of the wall's x and y ends
	const float Ku = fC * rk * fw, Kv = wh_abs(Ku);	// texels * den, a row
	const int32_t sl = g_wv.ysy - yb, su = g_wv.ysy - ya;
	const int32_t sm = su > -sl ? su : -sl;
	if (!((float) (su - sl) * Kv * rn + (float) sm * Kv * (rn - rx) < lim)) return WF_ST;
	int32_t es = ld - k + 29 - 13 - wh_log2(Kv); if (es > 16) es = 16;	// (Ks = Ku * 8192 * 2^k, and Ks * 2^es stays under 2^30 * dmin)
	if (es < 11) return WF_ST;
	const int32_t sns = 16 - es;
	if ((sm << sns) > 32767 || !((float) sm * Kv * rn < 200000.0f)) return WF_ST;	// (h[8] fits too)
	const float oz = (float) p.origin.z * g_wv.fWy * rk;
	const int32_t ks = (int32_t) ((float) sl * fC * rk * rx - oz);
	h[6] = (uint32_t) wh_round(Ku * wh_pow2(13 + k + sh + es - 32));
	h[7] = (uint32_t) wh_round((oz + (float) ks) * fw * -8192.0f);
	h[4] = 0u - (0x10000u << sns);	// s runs along y: sy = ysy - y
	h[5] = ((uint32_t) g_wv.ysy << sns) << 16;
	h[11] = 0;
	h[15] = (0x10000u << k) | (uint16_t) -w;
	return surface_light(p, shadeless, fC * rx, g_wv.fog, xa, xb, h);
}
// (RSP floors) The same for a floor or ceiling. sy = ysy - y is how many rows a corner is from the
// horizon, its depth is Wy*|oz|/|sy|, and its place on the plane (a line across the screen) * oz/sy +
// the origin: so den is |sy|, along y, s and t both run along x, and the overlay's wall code does the
// rest (bit 21 of the command says which axis is which). The lines' numbers are the view's
// (wall_view) times oz. No check here on how far s and t spread: past what s10.5 holds they would
// wrap, so longer surfaces arrive already cut in strips (long_cut_places). To the CPU: a corner on
// the horizon's row or past it, closer than 16, or so far that the 32-bit numbers wouldn't do.
__attribute__((noinline)) static int floor_header(const polygon_definition &p, int w, bool shadeless, uint32_t h[16])
{
	int n = p.vertex_count;
	if ((unsigned) (n - 3) > 13) return WF_VERTS;
	if (!g_wv.fok || w < 8 || w > 256 || (w & (w - 1))) return WF_OTHER;
	const point2d *q = p.vertices;
	int32_t xa = q->x, xb = xa, ya = q->y, yb = ya;
	do {
		const int32_t x = q->x, y = q->y; q++;
		if (x < xa) xa = x;
		if (x > xb) xb = x;
		if (y < ya) ya = y;
		if (y > yb) yb = y;
	} while (--n);
	if ((xa | ya) < 0) return WF_XNEG;
	if (xb > g_wv.xmax) return WF_RANGE;	// (g_wv.reach is for x on the screen)
	float oz = (float) p.origin.z;
	int32_t vi = -1, D0 = g_wv.ysy, dmin = D0 - yb, dmax = D0 - ya;	// den = vi*y + D0 = |sy|
	if (dmin < 0) { vi = 1; D0 = -D0; dmin = ya + D0; dmax = yb + D0; oz = -oz; }	// (above the horizon; oz/sy keeps its sign)
	if (dmin <= 0) return WF_DEN;
	if (dmax < 2 || dmax > 1023) return WF_RANGE;	// (so never more than 1024 between nearest and farthest)
	const float fmx = (float) dmax, aoz = wh_abs(oz), fC = g_wv.fWy * aoz;	// (depth = fC / den)
	if (!(fC >= 16.001f * fmx)) return WF_DEPTH;	// (the CPU path's depth < 16 would apply; oz = 0 too)
	const float rx = 1.0f / fmx;	// (the only division)
	const int32_t lm = wh_log2(fmx), m = 15 - lm;	// den's scale, in vi and D0: dmax * 2^m is in [2^15, 2^16)
	h[0] = ((uint32_t) vi << (16 + m)) | 0x4000;	// P = 2^14: DM = dmax * 2^m * P is in [2^29, 2^30)
	h[1] = (uint32_t) D0 << m;
	h[2] = (uint32_t) dmax << (29 - lm);
	const uint32_t M = (uint32_t) (int32_t) (rx * wh_pow2(29 + lm)) * 2;	// 2^60 / DM, as wall_header
	h[3] = (M << 1) - (M >> 19);
	// s and t in 24.8 of s10.5: (A*x + C) * oz * 8w / den + 8w * origin. The line is scaled by 2^a, to
	// below 2^30, and the 8w goes into F, a power of two of at least 2^16 (so r1 * F >> 16 loses nothing)
	const int32_t lw = wh_log2((float) w), ld = wh_log2((float) dmin);
	int32_t a = 29 - wh_log2(aoz * g_wv.reach);
	if (a > 16 + lw - lm) a = 16 + lw - lm;
	if (a + ld < 5 + lw) return WF_ST;	// (K / den past 2^31 at the farthest corner)
	const float k = oz * wh_pow2(a);
	h[4] = wh_split(wh_round(g_wv.As * k)); h[5] = (uint32_t) wh_round(g_wv.Cs * k);
	h[8] = wh_split(wh_round(g_wv.At * k)); h[9] = (uint32_t) wh_round(g_wv.Ct * k);
	h[6] = h[10] = 1u << (32 + lw - a - lm);
	h[7] = (uint32_t) p.origin.x << (3 + lw);
	h[11] = (uint32_t) p.origin.y << (3 + lw);
	h[15] = 0x10000u | (uint16_t) -w;	// (no 2^k: the scale is in vi)
	return surface_light(p, shadeless, fC * rx, g_wv.ffog, xa, xb, h);
}
// Sends a wall to the overlay, its words straight into the queue (the glow pass sends the same ones
// again). h: wall_header's or floor_header's numbers; flags: 1 << 22 for the compare's record, 1 << 21 for a floor
__attribute__((noinline)) static void wall_send(const polygon_definition &p, const uint32_t h[16], uint32_t flags)
{
	// (as draw_fan's RSP branch, for TRIFMT_SHADE_TEX: what the triangles use, for the automatic syncs; the triangle command)
	const int n = p.vertex_count, cap = n <= 4 ? 4 : n <= 8 ? 8 : 16;
	rdpq_tracking.autosync |= AUTOSYNC_PIPE | AUTOSYNC_TILE(0) | AUTOSYNC_TMEM(0);
	rspq_write_t wr = rdpq_write_begin((n - 2) * 20, rsp_marathon_ovl,
		cap == 4 ? RSP_MARATHON_CMD_WALL4 : cap == 8 ? RSP_MARATHON_CMD_WALL8 : RSP_MARATHON_CMD_WALL16, 1 + 16 + cap);
	rspq_write_arg(&wr, 0xC000 | ((RDPQ_CMD_TRI | 0x6) << 8) | ((uint32_t) n << 16) | flags);
	for (int i = 0; i < 16; i++) rspq_write_arg(&wr, h[i]);
	for (int i = 0; i < n; i++) rspq_write_arg(&wr, ((uint32_t) (uint16_t) p.vertices[i].x << 16) | (uint16_t) p.vertices[i].y);
	rspq_write_end(&wr);
}
// The compare's record of a wall the overlay is about to draw: the CPU's corners v, packed. Returns
// the dump flag for the command (0: past the buffer, not compared).
__attribute__((noinline)) static uint32_t cmp_record(const float *v, int n, const rdpq_trifmt_t *fmt, int w)
{
	if (!g_cmp_active) return 0;
	if (g_cmp_n + n > CMP_MAX) { n64_wallcmp.walls_skipped++; return 0; }
	for (int i = 0; i < n; i++) {
		CmpCorner &c = g_cmp_cpu[g_cmp_n + i];
		fan_pack(fmt, v + 9 * i, c.c);
		c.wall = (uint16_t) g_cmp_walls; c.corner = (uint16_t) i; c.tex32 = (uint16_t) (32 * w);
	}
	g_cmp_n += n; g_cmp_walls++;
	return 1u << 22;
}

// keeps texture coordinates small (the RDP's are limited to about +-1024 texels):
// shift by whole texture repeats. Also scales 1/depth so the nearest corner has
// 1.0: libdragon hands it to the RSP as 16.16 fixed point, and the true value
// (1/1000 to 1/20000 of a world unit) kept only a few bits there, so each
// corner's perspective was off by a different amount from frame to frame and
// textures leaned and slid as the view moved. Perspective only needs the
// ratios, so the scale changes nothing else.
static void rebase(float *v, int n, float size)
{
	float smin = v[6], tmin = v[7], wmax = v[8];
	for (int i = 1; i < n; i++) {
		smin = fminf(smin, v[9 * i + 6]); tmin = fminf(tmin, v[9 * i + 7]); wmax = fmaxf(wmax, v[9 * i + 8]);
	}
	float ds = (float) n64_floor_int(smin / size) * size, dt = (float) n64_floor_int(tmin / size) * size;	// (once a surface: n64_fine_yaw.h)
	const float wk = wmax > 0 ? 1.0f / wmax : 1.0f;
	for (int i = 0; i < n; i++) { v[9 * i + 6] -= ds; v[9 * i + 7] -= dt; v[9 * i + 8] *= wk; }
}

// surfaces the RDP version doesn't texture yet (sky, static, tinted): flat colour
static void draw_flat(const polygon_definition &p, float r, float g, float b, bool noise = false)
{
	if (noise) mode_static_flat(); else mode_flat();
	float v[9 * MAXIMUM_VERTICES_PER_SCREEN_POLYGON];
	for (int i = 0; i < p.vertex_count; i++) {
		float *o = v + 9 * i;
		o[0] = p.vertices[i].x; o[1] = p.vertices[i].y;
		o[2] = r; o[3] = g; o[4] = b; o[5] = 1;
		o[6] = o[7] = 0; o[8] = 1;
	}
	draw_fan(v, p.vertex_count, &TRIFMT_SHADE);
}

// The sky: a panorama anchored to the screen (see _prelandscape_horizontal_polygon_lines
// in scottish_textures.cpp). Across, the texture position follows the view
// direction and screen x; down, it follows screen y only. No perspective, so
// each coordinate is a straight line in screen space. The panorama is much
// bigger than the RDP's 2 KB of texture memory, so it's drawn in horizontal
// bands of rows, with the screen clipped to each band's rows.
static void draw_sky(const view_data *view, const polygon_definition &p, const N64Tex *t)
{
	if (n64_rdp_test == 3 || n64_rdp_test == 6) return;	// draw test EMPTY / NO SKY
	const bool shadeless = (p.flags & _SHADELESS_BIT) != 0;
	const uint8 *table = bright_table(p.shading_tables, shadeless);
	if (!table) return;
	LandscapeOptions *lo = View_GetLandscapeOptions(p.ShapeDesc);
	const int half = (p.texture->flags & N64_HALF_BIT) ? 2 : 1;   // stored halved: the original's size
	const int orig_len = half * ((p.texture->flags & _COLUMN_ORDER_BIT) ? p.texture->height : p.texture->width);
	const int orig_rows = half * ((p.texture->flags & _COLUMN_ORDER_BIT) ? p.texture->width : p.texture->height);
	int wbits = 0;
	while ((2 << wbits) <= orig_len) wbits++;
	const float kh = ldexpf(1.0f, wbits + (lo ? lo->HorizExp : 1) - ANGULAR_BITS);
	const float kv = ldexpf(1.0f, wbits + (lo ? lo->VertExp : 1) - ANGULAR_BITS);
	float per_px = 2.0f * view->half_cone / (float) view->standard_screen_width;
	float lcone = view->half_cone;	// from the view's middle to its left edge (landscape_yaw), as an angle
	{
		// Looking all the way up never got to the top of the picture, least of all in split screen's
		// half-height views. So it's shown smaller, both ways alike: as much as it takes for the
		// highest look (30 degrees: maximum_elevation) to end at its top row, the lowest at its bottom.
		// No smaller: at the original's size (the view's angle across its width) our view, taller
		// than the original's, went past the edge, whose row was repeated: streaks
		const float reach = view->half_screen_height + 0.57735f * view->real_world_to_screen_y;	// screen pixels from the horizon
		const float fit = (orig_rows / 2) / (reach * kv);
		if (fit > per_px) { per_px = fit; lcone = view->half_screen_width * per_px; }	// (still centred on where they face)
	}
	// (the sky turns with the finer angle too: landscape_yaw is yaw - half_cone)
	const float lyaw = view->yaw == n64_yaw_i ? view->landscape_yaw + (n64_yaw_a - view->yaw) : (float) view->landscape_yaw;
	const float s0 = (lyaw + (view->half_cone - lcone) + (lo ? lo->AzimuthAngle() : 0)) * kh / t->hs;
	const float sdx = per_px * kh / t->hs;
	const float vd = per_px * kv;                              // original rows per screen pixel
	const float yc = view->half_screen_height + view->dtanpitch;
	// row (in our texture) at screen y: t = c0 + c1 * y
	const float c1 = -vd / t->vs;
	const float c0 = (orig_rows - 1 - orig_rows / 2 + yc * vd) / t->vs;

	float v[5 * MAXIMUM_VERTICES_PER_SCREEN_POLYGON];
	float ymin = 1e9f, ymax = -1e9f;
	for (int i = 0; i < p.vertex_count; i++) {
		float x = p.vertices[i].x, y = p.vertices[i].y;
		float *o = v + 5 * i;
		o[0] = x; o[1] = y;
		o[2] = s0 + x * sdx;
		o[3] = c0 + c1 * y;
		o[4] = 1;
		ymin = fminf(ymin, y); ymax = fmaxf(ymax, y);
	}
	// keep s small: shift by whole repeats
	float smin = v[2];
	for (int i = 1; i < p.vertex_count; i++) smin = fminf(smin, v[5 * i + 2]);
	float ds = (float) n64_floor_int(smin / t->w) * t->w;
	float smax = -1e9f;
	for (int i = 0; i < p.vertex_count; i++) { v[5 * i + 2] -= ds; smax = fmaxf(smax, v[5 * i + 2]); }
	smin -= ds;
	// Only the columns this polygon shows are loaded (plus one each side, for
	// the smoothing): a narrow slice fits many rows in texture memory, so a
	// band covers far more of the screen than the full 512-wide rows (2 at a
	// time) did. A polygon across the seam where the panorama wraps (often
	// the whole view, drawn first) is split there: the columns up to the
	// panorama's right edge on one side of the seam's screen column, those
	// from its left edge on the other, each a slice. Only a polygon wider
	// than the whole panorama loads whole rows.
	mode_sky();
	uint16_t *tl = get_tlut(table, t);
	if (!tl) return;
	if (tl != g_loaded_tlut) { rdpq_tex_upload_tlut(tl, 0, 256); g_loaded_tlut = tl; }
	surface_t surf = surface_make(t->pixels, FMT_CI8, t->w, t->h, t->stride);
	// one piece: texture columns [ca, cb), s shifted by sshift, screen columns [xa, xb)
	auto piece = [&](int ca, int cb, bool slice, float sshift, int xa, int xb) {
		if (xa < 0) xa = 0;
		if (xb > g_tw) xb = g_tw;
		if (xb <= xa) return;
		float pv[5 * MAXIMUM_VERTICES_PER_SCREEN_POLYGON];
		for (int i = 0; i < 5 * p.vertex_count; i++) pv[i] = v[i];
		if (sshift != 0) for (int i = 0; i < p.vertex_count; i++) pv[5 * i + 2] += sshift;
		if (slice) { ca &= ~7; cb = (cb + 7) & ~7; if (ca < 0) ca = 0; if (cb > t->w) cb = t->w; }
		else { ca = 0; cb = t->w; }
		rdpq_texparms_t parms = {};
		parms.s.repeats = slice ? 1 : REPEAT_INFINITE;   // wraps around the circle (a slice: no need)
		parms.t.repeats = 1;                 // clamps at the top and bottom rows (Marathon 2 style)
		// Each band loads one extra row above and below what it shows, so the
		// smoothing at its edges blends with the real neighbouring rows (no seams);
		// neighbouring bands share their edge on screen exactly.
		int band = 2048 / ((cb - ca + 7) & ~7) - 2;
		if (band < 1) band = 1;
		for (int r0 = 0; r0 < t->h; r0 += band) {
			int r1 = r0 + band < t->h ? r0 + band : t->h;
			// screen rows showing texture rows [r0, r1); the first and last bands
			// also cover the clamped area beyond the texture
			float ya = (r0 == 0) ? 1e9f : (r0 - c0) / c1;
			float yb = (r1 == t->h) ? -1e9f : (r1 - c0) / c1;
			float y0 = fmaxf(fminf(ya, yb), ymin - 1), y1 = fminf(fmaxf(ya, yb), ymax + 1);
			int iy0 = (int) lroundf(y0), iy1 = (int) lroundf(y1);
			if (iy0 < 0) iy0 = 0;
			if (iy1 > g_th) iy1 = g_th;
			if (iy1 <= iy0) continue;
			int l0 = r0 > 0 ? r0 - 1 : 0, l1 = r1 < t->h ? r1 + 1 : t->h;
			rdpq_tex_upload_sub(TILE0, &surf, &parms, ca, l0, cb, l1);
			rdpq_set_scissor(xa, iy0, xb, iy1);
			for (int i = 1; i + 1 < p.vertex_count; i++)
				if (n64_rdp_test < 2) rdpq_triangle(&TRIFMT_TEX, pv, pv + 5 * i, pv + 5 * (i + 1));
		}
	};
	const int ca = (int) floorf(smin) - 1, cb = (int) ceilf(smax) + 2;
	if (ca >= 0 && cb <= t->w) piece(ca, cb, true, 0, 0, g_tw);	// within the panorama
	else if (smax - smin + 3 < t->w && sdx > 0 && smax > t->w) {
		// across the seam: s reaches t->w at screen column xs (s = v's s at x, linear in x)
		const float xs = (t->w - (v[2] - v[0] * sdx)) / sdx;
		const int ixs = (int) floorf(xs);
		piece(ca < 0 ? 0 : ca, t->w, true, 0, 0, ixs + 1);	// (one column of overlap: no gap)
		piece(0, cb - t->w, true, (float) -t->w, ixs, g_tw);
	}
	else if (sdx > 0 && t->w >= 64) {
		// wider than the whole panorama: in strips of the screen that each show
		// at most CH columns of it (aligned), so each loads tall bands instead of
		// two full-width rows at a time (many more uploads: the sky cost 5 ms
		// in open views)
		const int CH = t->w >= 128 ? 128 : 64;
		float xmin = 1e9f, xmax = -1e9f;
		for (int i = 0; i < p.vertex_count; i++) { xmin = fminf(xmin, v[5 * i]); xmax = fmaxf(xmax, v[5 * i]); }
		if (xmin < 0) xmin = 0;
		if (xmax > g_tw) xmax = (float) g_tw;
		const float sx0 = v[2] - v[0] * sdx;	// s at screen x 0 (s is linear in x)
		float x = xmin;
		for (int guard = 0; x < xmax && guard < 64; guard++) {
			const float sl = sx0 + x * sdx;
			const float k = floorf(sl / CH);	// the strip's chunk of columns, counting repeats
			const float x_end = ((k + 1) * CH - sx0) / sdx;
			const int first = (int) (k * CH);
			const int wraps = (int) floorf((float) first / t->w);
			const int c0 = first - wraps * t->w;	// its first column in the panorama
			piece(c0 - 1, c0 + CH + 2, true, (float) (-wraps * t->w), (int) floorf(x), (int) floorf(x_end) + 1);
			x = x_end > x + 0.01f ? x_end : x + 0.01f;
		}
	}
	else piece(0, t->w, false, 0, 0, g_tw);
	rdpq_set_scissor(0, 0, g_tw, g_th);
}

static const N64Tex *find_tex(const bitmap_definition *b);

static void sky_polygon(const view_data *view, const polygon_definition &p)
{
	g_cat = 2;
	if (g_sky_slot >= 0 && !n64_wireframe) {	// for the next frame
		memcpy(&g_sky_memo[g_sky_slot].p, &p, poly_bytes(p));	// (only what's there: p may be in the draw queue)
		g_sky_memo[g_sky_slot].valid = true;
		g_sky_seen = true;
		if (g_sky_predrawn && p.texture == g_sky_predrawn_tex) return;	// (the view has it already)
	}
	if (g_no_sky) return;	// fog: the background's fill shows instead
	const N64Tex *t = find_tex(p.texture);
	if (t && t->landscape) draw_sky(view, p, t);
	else draw_flat(p, 0.10f, 0.10f, 0.16f);
}

static bool special_polygon(const view_data *view, const polygon_definition &p)
{
	switch (p.transfer_mode) {
	case _big_landscaped_transfer: sky_polygon(view, p); return true;
	case _static_transfer:         draw_flat(p, 0.75f, 0.75f, 0.75f, true); return true;   // noise
	case _tinted_transfer:         return true;   // see-through tint: not drawn yet
	case _solid_transfer:          draw_flat(p, 0.2f, 0.2f, 0.2f); return true;
	}
	return false;
}

// Self-luminous colours keep full brightness whatever the light: draw the
// polygon again with only those texels, unlit. Costs a pass only on
// textures that have such colours (lights, screens, lava...).
// (everything but the triangles: false when there's no glow to draw. The RSP walls send
// their command again after it.)
static bool glow_bind(const N64Tex *t, const void *shading_tables, const uint8 *bright)
{
	if (n64_rdp_test) return false;
	const uint8 *dark = (const uint8 *) shading_tables;   // table 0: the darkest
	if (!dark || dark == bright || number_of_shading_tables < 2) return false;
	uint16_t *tl = get_tlut(bright, t, dark);
	if (!tl) return false;
	mode_glow();
	if (tl != g_loaded_tlut) { rdpq_tex_upload_tlut(tl, 0, 16); g_loaded_tlut = tl; }
	if (t != g_loaded_tex) {
		ci4_upload(t);
		g_loaded_tex = t;
	}
	return true;
}
static void draw_glow(const N64Tex *t, const void *shading_tables, const uint8 *bright, const float *v, int n)
{
	if (glow_bind(t, shading_tables, bright)) draw_fan(v, n, &TRIFMT_SHADE_TEX);
}

/* ---------------------------------------------- full-colour control panels */

// RGBA16 64x64 is 8 KB, twice the RDP's texture memory, so a panel is drawn
// in 32x32 quarters (loaded 33x33 so filtering matches across the seams).
// The polygon is cut along the quarters' edges in texture space: s and t are
// perspective-correct, so the cut is made where (s - c) * 1/w changes sign,
// which is linear on screen.
// Control panels keep their own exact colours (their palette is fixed), so the
// screen's colour effects (the underwater tint, damage and teleport fades, the
// brightness setting) are applied to them by the RDP instead, as a multiply per
// channel in their vertex colours: black stays black, as with Marathon's tints
// for liquids (each colour pulled toward the tint scaled by its own brightness).
// The multiply is measured each frame by comparing the screen's palette now
// with the level's own.
static bool g_tint;
static float g_tint_m[3];
static void measure_tint()
{
	extern bool using_default_gamma;	// screen.cpp
	g_tint = false;
	if (using_default_gamma || !world_color_table || n64_screen_clut_count <= 0) return;
	const int n = std::min((int) world_color_table->color_count, n64_screen_clut_count);
	if (n < 2) return;
	const uint16 *now[3] = { current_gamma_r, current_gamma_g, current_gamma_b };
	for (int c = 0; c < 3; c++) {	// least squares through black: now = m * level
		double sxx = 0, sxy = 0;
		for (int i = 0; i < n; i++) {
			const rgb_color &w = world_color_table->colors[i];
			const double x = (c == 0 ? w.red : c == 1 ? w.green : w.blue) / 65535.0, y = now[c][i] / 65535.0;
			sxx += x * x; sxy += x * y;
		}
		double m = sxx > 1e-9 ? sxy / sxx : 1;
		if (m < 0) m = 0;
		if (m > 2) m = 2;
		g_tint_m[c] = (float) m;
		if (fabs(m - 1) > 0.02) g_tint = true;
	}
}
static void mode_rgba(bool glow, bool full8)
{
	int want = (full8 ? (glow ? MODE_FULL8_GLOW : MODE_FULL8) : (glow ? MODE_RGBA_GLOW : MODE_RGBA)) + (g_tint ? 100 : 0);
	if (g_mode == want) return;
	rdpq_mode_begin();	// one RSP update for the whole change
	rdpq_set_mode_standard();
	rdpq_mode_dithering(N64_DITHER);
	// no anti-aliasing: a panel is drawn in pieces, and it blended the seams
	// between them with what's behind the panel (a crease down the middle)
	if (full8) rdpq_mode_tlut(TLUT_RGBA16);
	// texture * vertex colour (the light, times the tint); the glow pass, unless tinted, the texture alone
	rdpq_mode_combiner(glow && !g_tint ? RDPQ_COMBINER_TEX
		: g_fog ? RDPQ_COMBINER1((TEX0, 0, SHADE, 0), (0, 0, 0, TEX0)) : RDPQ_COMBINER_TEX_SHADE);
	if (g_fog) rdpq_mode_fog(RDPQ_FOG_STANDARD);
	rdpq_mode_persp(true);
	rdpq_mode_filter(N64_FILTER);
	if (glow) rdpq_mode_alphacompare(1);   // glowing texels, unlit, over the lit pass
	rdpq_mode_end();
	g_mode = want;
}

// keep the part of polygon `in` (n vertices of 9 floats) where component
// `comp` (6 = s, 7 = t) is >= c (ge) or <= c
static int clip_st(const float *in, int n, float *out, int comp, float c, bool ge)
{
	int m = 0;
	for (int i = 0; i < n; i++) {
		const float *A = in + 9 * i, *B = in + 9 * ((i + 1) % n);
		float fa = (A[comp] - c) * A[8], fb = (B[comp] - c) * B[8];
		if (!ge) { fa = -fa; fb = -fb; }
		if (fa >= 0) { memcpy(out + 9 * m, A, 9 * sizeof(float)); m++; }
		if ((fa >= 0) != (fb >= 0)) {
			float u = fa / (fa - fb), *o = out + 9 * m;
			for (int k = 0; k < 6; k++) o[k] = A[k] + (B[k] - A[k]) * u;
			o[8] = A[8] + (B[8] - A[8]) * u;
			o[6] = (A[6] * A[8] + (B[6] * B[8] - A[6] * A[8]) * u) / o[8];
			o[7] = (A[7] * A[8] + (B[7] * B[8] - A[7] * A[8]) * u) / o[8];
			m++;
		}
	}
	return m;
}

static void draw_rgba(const N64Tex *t, const float *v, int n, bool shadeless)
{
	float smin = v[6], smax = v[6], tmin = v[7], tmax = v[7];
	for (int i = 1; i < n; i++) {
		smin = fminf(smin, v[9 * i + 6]); smax = fmaxf(smax, v[9 * i + 6]);
		tmin = fminf(tmin, v[9 * i + 7]); tmax = fmaxf(tmax, v[9 * i + 7]);
	}
	const int a0 = (int) floorf(smin / 32), a1 = (int) ceilf(smax / 32) - 1;
	const int b0 = (int) floorf(tmin / 32), b1 = (int) ceilf(tmax / 32) - 1;
	if ((a1 - a0 + 1) * (b1 - b0 + 1) > 64) return;   // absurdly many repeats: skip
	const bool full8 = t->tlut != nullptr;   // 128x128 8-bit (else 64x64 RGBA16)
	const int Q = t->w / 32;                 // pieces across
	surface_t surf = surface_make(t->pixels, full8 ? FMT_CI8 : FMT_RGBA16, t->w + 1, t->h + 1, t->stride);
	if (full8) rdpq_tex_upload_tlut(t->tlut, 0, 256);
	static float A[9 * 40], Bv[9 * 40];
	for (int b = b0; b <= b1; b++)
		for (int a = a0; a <= a1; a++) {
			int m = clip_st(v, n, A, 6, 32.0f * a, true);
			m = clip_st(A, m, Bv, 6, 32.0f * (a + 1), false);
			m = clip_st(Bv, m, A, 7, 32.0f * b, true);
			m = clip_st(A, m, Bv, 7, 32.0f * (b + 1), false);
			if (m < 3) continue;
			const int qa = ((a % Q) + Q) % Q, qb = ((b % Q) + Q) % Q;
			const int sx0 = 32 * qa, ty0 = 32 * qb;
			for (int i = 0; i < m; i++) {
				Bv[9 * i + 6] += sx0 - 32.0f * a;
				Bv[9 * i + 7] += ty0 - 32.0f * b;
			}
			rdpq_texparms_t parms = {};
			mode_rgba(false, full8);
			if (g_tint) {	// the light times the tint
				for (int i = 0; i < m; i++)
					for (int c = 0; c < 3; c++) Bv[9 * i + 2 + c] = fminf(Bv[9 * i + 2 + c] * g_tint_m[c], 1.0f);
			}
			rdpq_tex_upload_sub(TILE0, &surf, &parms, sx0, ty0, sx0 + 33, ty0 + 33);
			draw_fan(Bv, m, &TRIFMT_SHADE_TEX);
			if (!shadeless) {
				mode_rgba(true, full8);
				if (g_tint)	// glowing texels: unlit, but tinted
					for (int i = 0; i < m; i++)
						for (int c = 0; c < 3; c++) Bv[9 * i + 2 + c] = fminf(g_tint_m[c], 1.0f);
				draw_fan(Bv, m, &TRIFMT_SHADE_TEX);
			}
		}
	g_loaded_tex = nullptr; g_loaded_tlut = nullptr;   // texture memory was overwritten
}

// Wireframe (debug, the pause menu's D-pad up): each polygon's outline
// only, in flat colours (walls green, floors and ceilings blue, sprites red),
// on black: to see how the level is cut into polygons and how much is drawn.
extern "C" int n64_wireframe;
static void wire_mode()
{
	if (g_mode == 99) return;
	rdpq_set_mode_standard();
	rdpq_mode_combiner(RDPQ_COMBINER_FLAT);
	g_mode = 99;
}
static void wire_outline(const polygon_definition &p, uint8 r, uint8 g, uint8 b)
{
	wire_mode();
	for (int i = 0; i < p.vertex_count; i++) {
		const world_point2d a = { (int16) p.vertices[i].x, (int16) p.vertices[i].y };
		const world_point2d c = { (int16) p.vertices[(i + 1) % p.vertex_count].x, (int16) p.vertices[(i + 1) % p.vertex_count].y };
		n64_map_line(&a, &c, r, g, b, 1);
	}
}

// A wall's corners worked out on the CPU (for walls the overlay can't do, the draw tests OLD DRAW and CPU WALLS, and the compare), kept
// out of texture_vertical_polygon so that the RSP path's code there stays small.
__attribute__((noinline)) static void wall_cpu_corners(const view_data *view, const polygon_definition &p, const N64Tex *t, bool shadeless, float *v)
{
	const float Wx = view->world_to_screen_x, Wy = view->world_to_screen_y;
	const float hw = view->half_screen_width, hh = view->half_screen_height, dtp = view->dtanpitch;
	const float ox = p.origin.x, oy = p.origin.y, oz = p.origin.z;
	const float vi = p.vector.i, vj = p.vector.j, vk = p.vector.k ? p.vector.k : 1;
	for (int i = 0; i < p.vertex_count; i++) {
		float x = p.vertices[i].x, y = p.vertices[i].y;
		float sx = x - hw;
		float den = sx * vi - Wx * vj;
		float tx = den != 0 ? (Wx * oy - sx * ox) / den : 0;        // along the wall, in texture widths
		float depth = fabsf(ox + tx * vi);
		if (depth < 16) depth = 16;
		float sy = hh - y + dtp;
		float ty = (depth * sy - Wy * oz) / (Wy * vk);              // down the wall, in texture heights
		float l = shadeless ? 1.0f : light_at(view, depth, p.ambient_shade);
		float *o = v + 9 * i;
		o[0] = x; o[1] = y;
		o[2] = o[3] = o[4] = l;
		o[5] = g_fog ? fog_keep(depth * sqrtf(1.0f + (sx / Wx) * (sx / Wx))) : 1;	// (across the floor)
		o[6] = ty * t->w;          // s: within a source column
		o[7] = tx * t->w;          // t: which column
		o[8] = 1.0f / depth;
	}
	rebase(v, p.vertex_count, t->w);
}

// The draw queue: walls, floors and sprites are copied
// here as the tree walk finds them and drawn 64 at a time (n64_draw_queue), in the same order. The walk and the drawing
// each fill the CPU's 16 KB instruction cache, so taking turns for every surface means fetching both
// from memory again each time. The picture is the same (the paused View CRC
// shows it), about 7 ms a frame quicker on the console.
extern "C" { int n64_draw_queue = 64; }	// how many at a time, at most 64 (0, no queue: the draw tests OLD DRAW and NO QUEUE, sdl_n64.c)
// The records sit end to end, each only as long as what the drawing reads, on whole lines of the CPU's
// data cache (8 KB, 16 bytes a line). Whole definitions, 132 bytes each, were 8.4 KB: filling the
// queue pushed everything else out of the cache.
enum { DQ_BYTES = 4096, DQ_RECT = 48, DQ_POLY = offsetof(polygon_definition, vertices),
	DQ_LONGEST = (DQ_POLY + MAXIMUM_VERTICES_PER_SCREEN_POLYGON * sizeof(point2d) + 15) & ~15 };
static_assert(DQ_POLY == 40 && offsetof(rectangle_definition, transfer_data) + sizeof(int16) == DQ_RECT, "the draw queue's records");
static uint8 g_dq[DQ_BYTES] __attribute__((aligned(16)));
static uint16 g_dq_at[64];	// where each one starts, / 16, and its kind << 14: 0 wall, 1 floor or ceiling, 2 sprite
static int g_dq_n, g_dq_used;
// Draw test OLD QUEUE (sdl_n64.c), to compare the speed: sprites' records of 128 bytes as they were, all 144 apart, in
// a buffer that's only there while the test is picked (no memory for it: the queue stays as it is)
extern "C" { int n64_dq_old; }	// (0 off, 1 on, 2 no memory for it)
enum { DQ_OLD_RECT = 128, DQ_OLD_STEP = 144 };
static uint8 *g_dq_old;
static void dq_old_update()
{
	static bool tried;	// (once each time it's picked: with no memory, asking again every frame would throw sounds out)
	if (!n64_dq_old) { free(g_dq_old); g_dq_old = nullptr; tried = false; return; }
	if (tried) return;
	tried = true;
	const int was = n64_level_arena_set(0);
	g_dq_old = (uint8 *) memalign(16, 64 * DQ_OLD_STEP);
	if (!g_dq_old) n64_dq_old = 2;	// (not on: the overlay shows no tag)
	n64_level_arena_set(was);
}
void Rasterizer_N64_Class::flush_queue()
{
	const int n = g_dq_n;
	g_dq_n = g_dq_used = 0;
	uint8 *const base = g_dq_old ? g_dq_old : g_dq;
	for (int i = 0; i < n; i++) {
		uint8 *d = base + (g_dq_at[i] & 0x3FFF) * 16;
		const int kind = g_dq_at[i] >> 14;
		if (kind == 0) draw_vertical(*(polygon_definition *) d);
		else if (kind == 1) draw_horizontal(*(polygon_definition *) d);
		else draw_rectangle(*(rectangle_definition *) d);
		if ((i & 7) == 7) rspq_flush();	// (the RSP woken now, not when half its queue is full)
	}
}
// The next record, len bytes from src, both whole words. The cache is told each line is about to be written whole
// (Create Dirty Exclusive), so it doesn't read it from memory first: only for lines all the record's own.
static inline void dq_add(int kind, const void *src, int len)
{
	uint8 *d = g_dq + g_dq_used;
	int size = (len + 15) & ~15;
	if (__builtin_expect(g_dq_old != nullptr, 0)) {
		d = g_dq_old + g_dq_used;
		if (kind == 2) memset(d + len, 0, DQ_OLD_RECT - len);
		size = DQ_OLD_STEP;
	} else
		for (int i = 0; i < size; i += 16) asm volatile("cache 0x0D, 0(%0)" : : "r"(d + i) : "memory");
	g_dq_at[g_dq_n++] = (uint16) (g_dq_used >> 4 | kind << 14);
	g_dq_used += size;
	typedef uint32 __attribute__((may_alias)) word;	// (other types' fields, copied as words)
	const word *s = (const word *) src;
	for (word *o = (word *) d, *e = (word *) (d + len); o < e; ) *o++ = *s++;
}
void Rasterizer_N64_Class::queue_polygon(int kind, const polygon_definition &p)
{
	dq_add(kind, &p, poly_bytes(p));
	if (g_dq_n >= n64_draw_queue || (!g_dq_old && g_dq_used > DQ_BYTES - DQ_LONGEST)) flush_queue();
}
void Rasterizer_N64_Class::texture_vertical_polygon(polygon_definition& p)
{
	if (n64_draw_queue) queue_polygon(0, p); else draw_vertical(p);
}
void Rasterizer_N64_Class::texture_horizontal_polygon(polygon_definition& p)
{
	if (n64_draw_queue) queue_polygon(1, p); else draw_horizontal(p);
}
void Rasterizer_N64_Class::texture_rectangle(rectangle_definition& r)
{
	if (!n64_draw_queue) { draw_rectangle(r); return; }
	dq_add(2, &r, DQ_RECT);	// (a copy: the tree walk changes its clip box for the next window)
	if (g_dq_n >= n64_draw_queue || (!g_dq_old && g_dq_used > DQ_BYTES - DQ_LONGEST)) flush_queue();
}

__attribute__((noinline)) static void floor_cpu_corners(const view_data *view, const polygon_definition &p, const N64Tex *t, bool shadeless, float *v);
// Fog on big surfaces. The RDP blends the fog evenly across the screen from the values at a
// surface's corners, but distance isn't even across the screen: a courtyard's floor, from the
// viewer's feet to the horizon, went half foggy two steps away, and changed with every turn (its
// corners are where the view cuts it). So with fog on, a surface that spans the fade is cut at
// the fade's start, about its middle and its end, and each strip has corners of its own (at most
// ~7% off along the depth). A floor's depth changes with y only, a wall's with x only, so the
// cuts are straight up and down the screen. Off: the draw test OLD DRAW (sdl_n64.c).
// n64_fog_strips: how many surfaces that added (long surfaces' strips too), for the overlay
extern "C" { int n64_fog_cut = 1; uint32_t n64_fog_strips; }
enum { FOG_CUTS = 3 };
// Where to cut, in screen rows (floors) or columns (walls), smallest first; how many
__attribute__((noinline)) static int fog_cut_places(const view_data *view, const polygon_definition &p, bool floor, int *cut)
{
	const int n = p.vertex_count;
	if (n > MAXIMUM_VERTICES_PER_SCREEN_POLYGON - 2) return 0;	// (a strip can have two corners more)
	int lo = 32767, hi = -32768;
	for (int i = 0; i < n; i++) {
		const int a = floor ? p.vertices[i].y : p.vertices[i].x;
		if (a < lo) lo = a;
		if (a > hi) hi = a;
	}
	if (hi - lo < 4) return 0;
	// the place of depth d is base + k / d (as floor_cpu_corners and wall_cpu_corners, turned round)
	float base, k;
	if (floor) {
		base = view->half_screen_height + view->dtanpitch;
		k = -(float) view->world_to_screen_y * p.origin.z;
	} else {
		if (!p.vector.i) return 0;	// (straight across the view: one depth)
		const float vi = p.vector.i, vj = p.vector.j, Wx = view->world_to_screen_x;
		base = view->half_screen_width + Wx * vj / vi;
		k = Wx * (vi * p.origin.y - vj * p.origin.x) / vi;
	}
	const float end = g_fog_start + 1.0f / g_fog_inv;
	const float mid = sqrtf(g_fog_start) + sqrtf(end);	// (the same error on both sides of it)
	const float at[FOG_CUTS] = { g_fog_start, mid * mid * 0.25f, end };
	int m = 0;
	for (int i = 0; i < FOG_CUTS; i++) {
		// only if the surface goes on well to both sides of it: near a corner a cut changes nothing
		const float q = k / at[i], a = base + q * 1.15f, b = base + q * 0.87f;
		const float l = a < b ? a : b, h = a < b ? b : a;
		if (!(l > lo && h < hi)) continue;	// (so what's converted below is on the screen)
		const int c = (int) (base + q + 0.5f);
		if (c - lo < 2 || hi - c < 2) continue;
		int j = m++;
		for (; j > 0 && cut[j - 1] > c; j--) cut[j] = cut[j - 1];
		cut[j] = c;
	}
	int u = 0;	// (a row or column once)
	for (int i = 0; i < m; i++) if (!u || cut[i] - cut[u - 1] >= 2) cut[u++] = cut[i];
	return u;
}
static inline int floor_div(int a, int b) { if (b < 0) { a = -a; b = -b; } return a >= 0 ? a / b : -((b - 1 - a) / b); }
// The part of the surface between rows (rows false: columns) c0 and c1. Always from the surface's own edges, not
// from what an earlier cut left: its rounded corners would bend the edge a little more at each cut
static int fog_strip_clip(const polygon_definition &p, bool rows, int c0, int c1, point2d *out)
{
	const int n = p.vertex_count;
	const point2d *v = p.vertices;
	int su = 0, sw = 0;	// (n times the middle: which side of an edge is inside)
	for (int i = 0; i < n; i++) { su += rows ? v[i].y : v[i].x; sw += rows ? v[i].x : v[i].y; }
	int m = 0;
	for (int i = 0; i < n; i++) {
		const point2d &a = v[i], &b = v[i + 1 < n ? i + 1 : 0];
		const int au = rows ? a.y : a.x, aw = rows ? a.x : a.y, bu = rows ? b.y : b.x, bw = rows ? b.x : b.y;
		if (au >= c0 && au <= c1 && m < MAXIMUM_VERTICES_PER_SCREEN_POLYGON) out[m++] = a;
		for (int k = 0; k < 2; k++) {	// (the cut this edge meets first, then the other)
			const int c = (k == 0) == (bu > au) ? c0 : c1;
			if (!((au < c && bu > c) || (au > c && bu < c)) || m >= MAXIMUM_VERTICES_PER_SCREEN_POLYGON) continue;
			// a new corner, in whole pixels like the others: rounded outwards, so no gap opens
			// against the surface next to it (drawn from the uncut edge)
			const int du = bu - au, dw = bw - aw;
			const int side = (sw - n * aw) * du - dw * (su - n * au);
			const bool more = (side > 0) == (du > 0);	// (the inside is towards greater w)
			const int num = dw * (c - au);
			const int w = aw + (more ? floor_div(num, du) : -floor_div(-num, du));
			point2d &o = out[m++];
			o.x = rows ? w : c; o.y = rows ? c : w;
		}
	}
	return m;
}
// Long surfaces. The RDP's texture coordinates are s10.5, and libdragon's triangle setup also needs
// any two corners' s (or t) less than 1024 texels apart: with 64-texel textures a floor or wall seen
// over about 15 units wraps at its far corners, and leans and shears as they move (each is a whole
// pixel, so a far one's depth jumps). Such a surface is cut in strips like the fog's, each rebased on
// its own. A wall too high for that (s runs down it) is cut by rows instead. Off: the draw tests LONG
// FLOORS and OLD DRAW (sdl_n64.c)
extern "C" { int n64_long_cut = 1; }
enum { LONG_EARLY = 1000 };	// (the quick test's limit in texels, less a texture: a little under the real one, for what it leaves out)
static float g_long_k;	// a floor's s and t each spread less than this * |origin.z| * texture width / rows from the horizon
static float g_long_c, g_long_s;	// the view's yaw
__attribute__((noinline)) static void long_view(const view_data *view)
{
	const float Wy = view->world_to_screen_y > 0 ? view->world_to_screen_y : 1;
	const bool fine = view->yaw == n64_yaw_i;
	const float cf = fine ? n64_yaw_c : cosine_table[view->yaw] / (float) TRIG_MAGNITUDE;
	const float sf = fine ? n64_yaw_s : sine_table[view->yaw] / (float) TRIG_MAGNITUDE;
	g_long_c = cf; g_long_s = sf;
	const float a = (view->half_screen_width + 2) / Wy;	// (the view's half width at depth 1, and a little)
	// how far the view reaches along the map's x and y, at depth 1
	const float x1 = cf - a * sf, x2 = cf + a * sf, y1 = sf + a * cf, y2 = sf - a * cf;
	const float ex = fmaxf(fmaxf(x1, x2), 0.0f) - fminf(fminf(x1, x2), 0.0f);
	const float ey = fmaxf(fmaxf(y1, y2), 0.0f) - fminf(fminf(y1, y2), 0.0f);
	g_long_k = Wy * fmaxf(ex, ey) * (1.0f / WORLD_ONE);
}
// Whether a surface could be too long. Cheap (no division), as every surface goes through it, and
// never no for one that is
static inline bool long_floor(const view_data *view, const polygon_definition &p, int w)
{
	int lo = 32767, hi = -32768, xa = 32767, xb = -32768;
	for (int i = 0; i < p.vertex_count; i++) {
		const int x = p.vertices[i].x, y = p.vertices[i].y;
		if (x < xa) xa = x;
		if (x > xb) xb = x;
		if (y < lo) lo = y;
		if (y > hi) hi = y;
	}
	const int base = view->half_screen_height + view->dtanpitch;
	const int rows = base >= hi ? base - hi : lo - base;	// (from the horizon to the farthest corner)
	if (n64_walk_new) {
		// floor_cpu_corners' s and t are a number linear in x, over the rows from the horizon: their spread
		// over the box of the surface's own corners, everything here times both its nearest and farthest rows
		if (rows <= 0) return true;	// (up to the horizon or across it)
		const float f = rows, n = base >= hi ? base - lo : hi - base;	// (farthest corner's rows, nearest's)
		const float a = xa - (float) view->half_screen_width, b = xb - (float) view->half_screen_width, Wy = view->world_to_screen_y;
		const float sa = Wy * g_long_c - a * g_long_s, sb = Wy * g_long_c - b * g_long_s;
		const float ta = a * g_long_c + Wy * g_long_s, tb = b * g_long_c + Wy * g_long_s;
		const float sl = sa < sb ? sa : sb, sh = sa < sb ? sb : sa, tl = ta < tb ? ta : tb, th = ta < tb ? tb : ta;
		const float s = (sh > 0 ? sh * n : sh * f) - (sl < 0 ? sl * n : sl * f);
		const float t = (th > 0 ? th * n : th * f) - (tl < 0 ? tl * n : tl * f);
		return (s > t ? s : t) * fabsf((float) p.origin.z) * w * (1.0f / WORLD_ONE) > (float) (LONG_EARLY - w) * f * n;
	}
	return g_long_k * fabsf((float) p.origin.z) * w > (float) ((LONG_EARLY - w) * rows);
}
static inline bool long_wall(const view_data *view, const polygon_definition &p, int w)
{
	int xa = 32767, xb = -32768, ya = 32767, yb = -32768;
	for (int i = 0; i < p.vertex_count; i++) {
		const int x = p.vertices[i].x, y = p.vertices[i].y;
		if (x < xa) xa = x;
		if (x > xb) xb = x;
		if (y < ya) ya = y;
		if (y > yb) yb = y;
	}
	const int Wx = view->world_to_screen_x, hw = view->half_screen_width, base = view->half_screen_height + view->dtanpitch;
	const int vi = p.vector.i, vj = p.vector.j;
	// (wall_cpu_corners' den at the two ends, depth = fC / |den|; everything here times both dens)
	const float dA = (float) (vi * (xa - hw) - Wx * vj), dB = (float) (vi * (xb - hw) - Wx * vj);
	const float dd = dA * dB;
	if (!(dd > 0)) return true;
	const float a = fabsf(dA), b = fabsf(dB), dmin = a < b ? a : b, dmax = a < b ? b : a;
	const float fC = fabsf((float) Wx * (float) (vi * p.origin.y - vj * p.origin.x)) * w;
	const float lim = (float) (LONG_EARLY - w) * dd;
	if (fC * (xb - xa) > lim) return true;	// along the wall
	const float su = base - ya, sl = base - yb;	// down it: depth * rows, over the box of the ends
	return fC * (fmaxf(su * dmin, su * dmax) - fminf(sl * dmin, sl * dmax)) > lim * view->world_to_screen_y * fabsf((float) (p.vector.k ? p.vector.k : 1));
}
// How far apart the corners' s or their t get, in texels (floor_cpu_corners' and wall_cpu_corners' maths)
__attribute__((noinline)) static float long_spread(const view_data *view, const polygon_definition &p, bool floor, int w,
	const point2d *q, int n)
{
	const float Wx = view->world_to_screen_x, Wy = view->world_to_screen_y;
	const float hw = view->half_screen_width, hh = view->half_screen_height, dtp = view->dtanpitch;
	const bool fine = view->yaw == n64_yaw_i;
	const float cf = fine ? n64_yaw_c : cosine_table[view->yaw] / (float) TRIG_MAGNITUDE;
	const float sf = fine ? n64_yaw_s : sine_table[view->yaw] / (float) TRIG_MAGNITUDE;
	const float ox = p.origin.x, oy = p.origin.y, oz = p.origin.z;
	const float vi = p.vector.i, vj = p.vector.j, vk = p.vector.k ? p.vector.k : 1;
	float smin = 0, smax = 0, tmin = 0, tmax = 0;
	for (int i = 0; i < n; i++) {
		const float sx = q[i].x - hw;
		float sy = hh - q[i].y + dtp, s, t;
		if (floor) {
			if (fabsf(sy) < 0.5f) sy = sy < 0 ? -0.5f : 0.5f;
			const float ozy = oz / sy * (w / (float) WORLD_ONE);	// (without the origin: only differences matter)
			s = (Wy * cf - sx * sf) * ozy;
			t = (sx * cf + Wy * sf) * ozy;
		} else {
			const float den = sx * vi - Wx * vj;
			const float tx = den != 0 ? (Wx * oy - sx * ox) / den : 0;
			float depth = fabsf(ox + tx * vi);
			if (depth < 16) depth = 16;
			s = (depth * sy - Wy * oz) / (Wy * vk) * w;
			t = tx * w;
		}
		if (!i) { smin = smax = s; tmin = tmax = t; continue; }
		smin = fminf(smin, s); smax = fmaxf(smax, s); tmin = fminf(tmin, t); tmax = fmaxf(tmax, t);
	}
	return fmaxf(smax - smin, tmax - tmin);
}
// The worst spread of the strips between these cuts, rows or columns (no cuts: the whole surface's)
__attribute__((noinline)) static float long_worst(const view_data *view, const polygon_definition &p, bool floor, bool rows, int w,
	const int *cut, int cuts)
{
	if (!cuts) return long_spread(view, p, floor, w, p.vertices, p.vertex_count);
	point2d out[MAXIMUM_VERTICES_PER_SCREEN_POLYGON];
	float worst = 0;
	for (int i = 0; i <= cuts; i++) {
		const int n = fog_strip_clip(p, rows, i ? cut[i - 1] : -32768, i < cuts ? cut[i] : 32767, out);
		if (n >= 3) worst = fmaxf(worst, long_spread(view, p, floor, w, out, n));
	}
	return worst;
}
// A cut put in its place among the others, unless it's within 2 pixels of one or of an end; how many now
static int long_add(int *cut, int m, int c, int lo, int hi)
{
	if (c - lo < 2 || hi - c < 2) return m;
	for (int i = 0; i < m; i++) if (c - cut[i] < 2 && cut[i] - c < 2) return m;
	int j = m;
	for (; j > 0 && cut[j - 1] > c; j--) cut[j] = cut[j - 1];
	cut[j] = c;
	return m + 1;
}
// A wall's rows for k strips, evenly on the screen; how many cuts
static int long_row_cuts(int *cut, int k, int lo, int hi)
{
	int m = 0;
	for (int i = 1; i < k; i++) m = long_add(cut, m, lo + (hi - lo) * i / k, lo, hi);
	return m;
}
// fog_cut_places' cuts (maybe none), and others if the strips those leave are still too long: evenly
// in depth, as few as will do, and then the fog's while there's room. A wall that columns can't fix
// (too high: s runs down it) or that fewer rows will, is cut by rows: *rows says which. Too long is
// 1023 less a texture: rebase leaves up to that much at the smallest corner. How many
__attribute__((noinline)) static int long_cut_places(const view_data *view, const polygon_definition &p, bool floor, int w,
	int *cut, int cuts, bool *rows)
{
	const int n = p.vertex_count;
	const float lim = (float) (1023 - w);
	*rows = floor;
	if (n > MAXIMUM_VERTICES_PER_SCREEN_POLYGON - 2 || long_worst(view, p, floor, floor, w, cut, cuts) <= lim) return cuts;
	int lo = 32767, hi = -32768, ya = 32767, yb = -32768;
	for (int i = 0; i < n; i++) {
		const int a = floor ? p.vertices[i].y : p.vertices[i].x, y = p.vertices[i].y;
		if (a < lo) lo = a;
		if (a > hi) hi = a;
		if (y < ya) ya = y;
		if (y > yb) yb = y;
	}
	bool across = hi - lo >= 4;	// (whether the floor's rows, the wall's columns, can be placed)
	if (floor && !across) return cuts;
	// u runs evenly with depth: a floor's depth itself (its row is base + K / u), a wall's place along
	// itself in texture widths (which also does for one seen straight on, all at one depth)
	const float hw = view->half_screen_width, Wx = view->world_to_screen_x;
	const float ox = p.origin.x, oy = p.origin.y, vi = p.vector.i, vj = p.vector.j;
	float ua = 0, ub = 0, base = 0, K = 0;
	if (floor) {
		base = view->half_screen_height + view->dtanpitch;
		K = -(float) view->world_to_screen_y * p.origin.z;
		const float side = K < 0 ? -1.0f : 1.0f, ra = side * (lo - base), rb = side * (hi - base);
		if (K == 0 || ra < 0 || rb < 0) return cuts;
		// (a corner rounded onto the horizon is no end of the map: 32 units is past any floor)
		ua = fminf(fabsf(K) / fmaxf(ra, 0.5f), 32.0f * WORLD_ONE);
		ub = fminf(fabsf(K) / fmaxf(rb, 0.5f), 32.0f * WORLD_ONE);
	} else {
		const float da = (lo - hw) * vi - Wx * vj, db = (hi - hw) * vi - Wx * vj;
		if (!(da * db > 0)) across = false;
		else {
			ua = (Wx * oy - (lo - hw) * ox) / da;
			ub = (Wx * oy - (hi - hw) * ox) / db;
		}
	}
	int k = 2;	// (strips; a wall tries from 2, as s down it says nothing about how many columns)
	if (floor) {
		const float len = long_spread(view, p, floor, w, p.vertices, n);
		while (k <= FOG_CUTS && len > k * lim) k++;
	}
	int best[FOG_CUTS], m = 0, up[FOG_CUTS], um = 0;
	bool fits = false;
	for (;; k++) {
		if (across) {
			m = 0;
			for (int i = 1; i < k; i++) {
				const float u = ua + (ub - ua) * i / k;
				float at;
				if (floor) at = base + K / u;
				else {
					const float d = ox + u * vi;	// (signed depth)
					if (d == 0) continue;
					at = hw + Wx * (oy + u * vj) / d;
				}
				if (!(at > lo && at < hi)) continue;	// (so what's converted is on the screen)
				m = long_add(best, m, (int) (at + 0.5f), lo, hi);
			}
			if (floor && k > FOG_CUTS) break;	// (a floor has nothing else to try)
			fits = long_worst(view, p, floor, floor, w, best, m) <= lim;
			if (fits) break;
		}
		// (with fog the columns go first, as they keep its cuts)
		if (!floor && !cuts) {
			um = long_row_cuts(up, k, ya, yb);
			if (long_worst(view, p, floor, true, w, up, um) <= lim) {
				*rows = true;
				memcpy(cut, up, um * sizeof *cut);
				return um;
			}
		}
		if (k > FOG_CUTS) break;
	}
	for (int i = 0; i < cuts && m < FOG_CUTS; i++) m = long_add(best, m, cut[i], lo, hi);
	if (!floor && !fits) {
		// no columns will do. Too high a wall with fog: the texture wins over the fog's cuts, as a
		// wrapped texture is plainly wrong and fog shaded from the corners only a little off. Neither
		// fits: the one that comes closer
		if (cuts) for (k = 2;; k++) {
			um = long_row_cuts(up, k, ya, yb);
			if (k > FOG_CUTS || long_worst(view, p, floor, true, w, up, um) <= lim) break;
		}
		if (long_worst(view, p, floor, true, w, up, um) < long_worst(view, p, floor, false, w, best, m)) {
			*rows = true;
			m = um;
			memcpy(best, up, um * sizeof *best);
		}
	}
	memcpy(cut, best, m * sizeof *cut);
	return m;
}
// A wall or floor in strips (fog_cut_places, long_cut_places): draw_vertical's and draw_horizontal's drawing with the
// texture and the modes set once for all of them. rows: which way the cuts run (a floor's always are rows).
// In a function of its own: a surface with no cuts fetches none of it
__attribute__((noinline)) static void draw_fog_strips(const view_data *view, const polygon_definition &p, bool floor, bool rows,
	const int *cut, int cuts, const N64Tex *t, const uint8 *table, bool shadeless)
{
	const uint32_t t0 = n64_fine_us();
	const int kind = floor ? 2 : 1;	// (the compare's)
	const uint32_t flag = floor ? 1u << 21 : 0;
	static polygon_definition q[FOG_CUTS + 1];	// (static: 4 of them with their corners are 3 KB)
	static float v[FOG_CUTS + 1][9 * MAXIMUM_VERTICES_PER_SCREEN_POLYGON];
	uint32_t hdr[FOG_CUTS + 1][16];
	bool rsp[FOG_CUTS + 1];
	int m = 0;
	for (int i = 0; i <= cuts; i++) {
		polygon_definition &s = q[m];
		memcpy(&s, &p, offsetof(polygon_definition, vertices));
		s.vertex_count = fog_strip_clip(p, rows, i ? cut[i - 1] : -32768, i < cuts ? cut[i] : 32767, s.vertices);
		if (s.vertex_count < 3) continue;
		rsp[m] = false;
		if (n64_wall_rsp && n64_fan_fast && n64_rdp_test < 2 && !t->rgba) {
			const int why = floor ? floor_header(s, t->w, shadeless, hdr[m]) : wall_header(s, t->w, shadeless, hdr[m]);
			rsp[m] = why < 0;
			if (!rsp[m] && g_cmp_kind == kind) { n64_wallcmp.fallbacks++; n64_wallcmp.fb[why]++; }
		}
		if (!rsp[m] || g_cmp_kind == kind) {
			if (floor) floor_cpu_corners(view, s, t, shadeless, v[m]); else wall_cpu_corners(view, s, t, shadeless, v[m]);
		}
		m++;
	}
	if (m > 1) n64_fog_strips += m - 1;
	if (t->rgba) { for (int i = 0; i < m; i++) draw_rgba(t, v[i], q[i].vertex_count, shadeless); return; }
	const uint32_t t1 = n64_fine_us(); n64_part_us[0] += t1 - t0;
	mode_world(t->alpha);
	if (!bind(t, table)) return;
	const uint32_t t2 = n64_fine_us(); n64_part_us[1] += t2 - t1;
	for (int i = 0; i < m; i++) {
		if (rsp[i]) wall_send(q[i], hdr[i], flag | (g_cmp_kind == kind ? cmp_record(v[i], q[i].vertex_count, &TRIFMT_SHADE_TEX, t->w) : 0));
		else draw_fan(v[i], q[i].vertex_count, &TRIFMT_SHADE_TEX);
	}
	const uint32_t t3 = n64_fine_us(); n64_part_us[2] += t3 - t2;
	if (!shadeless && glow_bind(t, p.shading_tables, table)) {
		for (int i = 0; i < m; i++) {
			if (rsp[i]) wall_send(q[i], hdr[i], flag);
			else draw_fan(v[i], q[i].vertex_count, &TRIFMT_SHADE_TEX);
		}
	}
	n64_part_us[3] += n64_fine_us() - t3;
}

void Rasterizer_N64_Class::draw_vertical(polygon_definition& p)
{
	if (n64_rdp_test == 3 || n64_rdp_test == 4) return;	// draw test EMPTY / NO SURF: no commands at all (no texture loads, modes, syncs)
	N64RastTimer n64_rt_(0);
	if (!view || p.vertex_count < 3) return;
	if (n64_wireframe) { wire_outline(p, 60, 230, 60); return; }
	if (special_polygon(view, p)) return;
	const N64Tex *t = find_tex(p.texture);
	const bool shadeless = (p.flags & _SHADELESS_BIT) || p.transfer_mode == _shadeless_transfer;
	const uint8 *table = bright_table(p.shading_tables, shadeless);
	// a sky picture on a surface the map doesn't mark as sky (ceilings on
	// Waterloo Waterpark and others, next to real sky): drawn as the sky. The
	// original read it as if it were a wall texture: scrambled dark pixels
	if (t && t->landscape) { sky_polygon(view, p); return; }
	if (!t || (!t->ci4 && !t->rgba) || !table) { draw_flat(p, 0.3f, 0.3f, 0.3f); return; }

	int cut[FOG_CUTS], cuts = 0;
	bool rows = false;
	if (g_fog && n64_fog_cut) cuts = fog_cut_places(view, p, false, cut);	// (cut where the fog fades, if it's big enough to need it)
	// (and if it's too long for the RDP's texture coordinates; draw_rgba cuts in the texture itself)
	if (n64_long_cut && !t->rgba && long_wall(view, p, t->w)) cuts = long_cut_places(view, p, false, t->w, cut, cuts, &rows);
	if (cuts) { draw_fog_strips(view, p, false, rows, cut, cuts, t, table, shadeless); return; }
	// (RSP WALLS: the overlay works the corners out from a header of whole numbers, so no corner
	// maths here, unless the compare wants the CPU's corners to set against)
	uint32_t hdr[16];
	bool rsp = false;
	if (n64_wall_rsp && n64_fan_fast && n64_rdp_test < 2 && !t->rgba) {
		const uint32_t hc0 = n64_prof_fine ? C0_COUNT() : 0;	// (the CPU's count register: n64_ticks_us costs more than the header's parts)
		const int why = wall_header(p, t->w, shadeless, hdr);
		if (n64_prof_fine) n64_hdr_ticks += C0_COUNT() - hc0;
		rsp = why < 0;
		if (!rsp && g_cmp_kind == 1) { n64_wallcmp.fallbacks++; n64_wallcmp.fb[why]++; }
	}
	float v[9 * MAXIMUM_VERTICES_PER_SCREEN_POLYGON];
	if (!rsp || g_cmp_kind == 1) wall_cpu_corners(view, p, t, shadeless, v);
	if (t->rgba) { draw_rgba(t, v, p.vertex_count, shadeless); return; }
	uint32_t n64_q0 = n64_fine_us();
	n64_part_us[0] += n64_q0 - n64_rt_.t0;	// setup (corner maths; the RSP walls' header)
	mode_world(t->alpha);
	if (!bind(t, table)) return;
	uint32_t n64_q1 = n64_fine_us(); n64_part_us[1] += n64_q1 - n64_q0;	// mode + texture/palette
	if (rsp) wall_send(p, hdr, g_cmp_kind == 1 ? cmp_record(v, p.vertex_count, &TRIFMT_SHADE_TEX, t->w) : 0);
	else draw_fan(v, p.vertex_count, &TRIFMT_SHADE_TEX);
	uint32_t n64_q2 = n64_fine_us(); n64_part_us[2] += n64_q2 - n64_q1;	// triangles
	if (!shadeless) {
		if (!rsp) draw_glow(t, p.shading_tables, table, v, p.vertex_count);
		else if (glow_bind(t, p.shading_tables, table)) wall_send(p, hdr, 0);	// (the same command again, with the glow's mode and texture set)
	}
	n64_part_us[3] += n64_fine_us() - n64_q2;	// glow pass
}

// A floor's or ceiling's corners on the CPU: what the overlay can't do (floor_header), and what the
// compare sets the overlay's corners against
__attribute__((noinline)) static void floor_cpu_corners(const view_data *view, const polygon_definition &p, const N64Tex *t, bool shadeless, float *v)
{
	const float Wy = view->world_to_screen_y;
	const float hw = view->half_screen_width, hh = view->half_screen_height, dtp = view->dtanpitch;
	const bool fine = view->yaw == n64_yaw_i;	// (the finer angle: n64_fine_yaw.h)
	const float cf = fine ? n64_yaw_c : cosine_table[view->yaw] / (float) TRIG_MAGNITUDE;
	const float sf = fine ? n64_yaw_s : sine_table[view->yaw] / (float) TRIG_MAGNITUDE;
	const float ox = p.origin.x, oy = p.origin.y, oz = p.origin.z;
	for (int i = 0; i < p.vertex_count; i++) {
		float x = p.vertices[i].x, y = p.vertices[i].y;
		float sx = x - hw;
		float sy = hh - y + dtp;
		if (fabsf(sy) < 0.5f) sy = sy < 0 ? -0.5f : 0.5f;
		const float ozy = oz / sy;	// (one division for the three)
		float wx = (Wy * cf - sx * sf) * ozy + ox;   // world position on the plane
		float wy = (sx * cf + Wy * sf) * ozy + oy;
		float depth = fabsf(Wy * ozy);
		if (depth < 16) depth = 16;
		float l = shadeless ? 1.0f : light_at(view, depth, p.ambient_shade);
		float *o = v + 9 * i;
		o[0] = x; o[1] = y;
		o[2] = o[3] = o[4] = l;
		o[5] = g_fog ? fog_keep(depth * sqrtf(1.0f + (sx / Wy) * (sx / Wy))) : 1;
		o[6] = wx * (t->w / (float) WORLD_ONE);   // s: within a source column
		o[7] = wy * (t->w / (float) WORLD_ONE);   // t: which column
		o[8] = 1.0f / depth;
	}
	rebase(v, p.vertex_count, t->w);
}

void Rasterizer_N64_Class::draw_horizontal(polygon_definition& p)
{
	if (n64_rdp_test == 3 || n64_rdp_test == 4) return;	// draw test EMPTY / NO SURF: no commands at all (no texture loads, modes, syncs)
	N64RastTimer n64_rt_(1);
	if (!view || p.vertex_count < 3) return;
	if (n64_wireframe) { wire_outline(p, 70, 120, 255); return; }
	if (special_polygon(view, p)) return;
	const N64Tex *t = find_tex(p.texture);
	const bool shadeless = (p.flags & _SHADELESS_BIT) || p.transfer_mode == _shadeless_transfer;
	const uint8 *table = bright_table(p.shading_tables, shadeless);
	if (t && t->landscape) { sky_polygon(view, p); return; }	// (as in texture_vertical_polygon)
	if (!t || (!t->ci4 && !t->rgba) || !table) { draw_flat(p, 0.3f, 0.3f, 0.3f); return; }

	int cut[FOG_CUTS], cuts = 0;
	bool rows = true;
	if (g_fog && n64_fog_cut) cuts = fog_cut_places(view, p, true, cut);	// (cut where the fog fades, if it's big enough to need it)
	// (and if it's too long for the RDP's texture coordinates; draw_rgba cuts in the texture itself)
	if (n64_long_cut && !t->rgba && long_floor(view, p, t->w)) cuts = long_cut_places(view, p, true, t->w, cut, cuts, &rows);
	if (cuts) { draw_fog_strips(view, p, true, rows, cut, cuts, t, table, shadeless); return; }
	// (RSP floors: as the walls. Bit 21 tells the overlay it's a floor)
	uint32_t hdr[16];
	bool rsp = false;
	if (n64_wall_rsp && n64_fan_fast && n64_rdp_test < 2 && !t->rgba) {
		const uint32_t hc0 = n64_prof_fine ? C0_COUNT() : 0;
		const int why = floor_header(p, t->w, shadeless, hdr);
		if (n64_prof_fine) n64_hdr_ticks += C0_COUNT() - hc0;
		rsp = why < 0;
		if (!rsp && g_cmp_kind == 2) { n64_wallcmp.fallbacks++; n64_wallcmp.fb[why]++; }
	}
	float v[9 * MAXIMUM_VERTICES_PER_SCREEN_POLYGON];
	if (!rsp || g_cmp_kind == 2) floor_cpu_corners(view, p, t, shadeless, v);
	if (t->rgba) { draw_rgba(t, v, p.vertex_count, shadeless); return; }
	uint32_t n64_q0 = n64_fine_us();
	n64_part_us[0] += n64_q0 - n64_rt_.t0;	// setup (corner maths)
	mode_world(t->alpha);
	if (!bind(t, table)) return;
	uint32_t n64_q1 = n64_fine_us(); n64_part_us[1] += n64_q1 - n64_q0;	// mode + texture/palette
	if (rsp) wall_send(p, hdr, 1u << 21 | (g_cmp_kind == 2 ? cmp_record(v, p.vertex_count, &TRIFMT_SHADE_TEX, t->w) : 0));
	else draw_fan(v, p.vertex_count, &TRIFMT_SHADE_TEX);
	uint32_t n64_q2 = n64_fine_us(); n64_part_us[2] += n64_q2 - n64_q1;	// triangles
	if (!shadeless) {
		if (!rsp) draw_glow(t, p.shading_tables, table, v, p.vertex_count);
		else if (glow_bind(t, p.shading_tables, table)) wall_send(p, hdr, 1u << 21);
	}
	n64_part_us[3] += n64_fine_us() - n64_q2;	// glow pass
}

// debug overlay: a sprite's parts, us a frame: 0 finding it (which copy, its
// texture), 1 its colour table, 2 its glow table, 3 its strips (loads and
// rectangles, the glow pass's included)
extern "C" { uint32_t n64_spr_us[4]; }
// A sprite is drawn once for every window its polygon is seen through, also
// those that don't reach it: skipped when the window misses it (off only in
// the draw tests OLD DRAW and NO CULL, sdl_n64.c). For the overlay: 0 those
// skipped, 1 those drawn that are the same picture at the same place as the
// sprite before (what drawing one through several windows at once would save)
extern "C" { int n64_spr_cull = 1; uint32_t n64_spr_win[2]; }
// A sprite's strips share one texture setup (off: libdragon sets everything up
// again for each strip; the draw tests OLD DRAW and OLD STRIPS, sdl_n64.c)
extern "C" { int n64_spr_strips = 1; }
void Rasterizer_N64_Class::draw_rectangle(rectangle_definition& r)
{
	if (n64_rdp_test == 3 || n64_rdp_test == 5) return;	// draw test EMPTY / NO SPR: no commands at all
	N64RastTimer n64_rt_(3);
	if (!view || r.x1 <= r.x0 || r.y1 <= r.y0) return;
	if (r.clip_right <= r.clip_left || r.clip_bottom <= r.clip_top) return;
	if (n64_wireframe) {	// the sprite's box, as far as it's visible
		wire_mode();
		rdpq_set_scissor(r.clip_left, r.clip_top, r.clip_right, r.clip_bottom);
		const world_point2d c[4] = { { (int16) r.x0, (int16) r.y0 }, { (int16) (r.x1 - 1), (int16) r.y0 },
			{ (int16) (r.x1 - 1), (int16) (r.y1 - 1) }, { (int16) r.x0, (int16) (r.y1 - 1) } };
		for (int i = 0; i < 4; i++) n64_map_line(&c[i], &c[(i + 1) % 4], 240, 60, 60, 1);
		rdpq_set_scissor(0, 0, g_tw, g_th);
		return;
	}
	const N64Tex *t = sprite_pick(find_tex(r.texture), (float) (r.y1 - r.y0));	// full or quarter size, if that copy is in
	const bool shadeless = (r.flags & _SHADELESS_BIT) || r.transfer_mode == _shadeless_transfer;
	const uint8 *table = bright_table(r.shading_tables, shadeless);
	if (!t || !t->pixels || t->ci4 || !table) return;	// (4 MB: a streamed sprite not in yet)
	// (after sprite_pick, which also asks for streamed copies and keeps them in: skipping it
	// could change which copy is drawn. The 2 pixels: fx0 and fx1 below may be 1.5 outside)
	if (r.x1 + 2 <= r.clip_left || r.x0 - 2 >= r.clip_right || r.y1 + 1 <= r.clip_top || r.y0 - 1 >= r.clip_bottom) {
		n64_spr_win[0]++;
		if (n64_spr_cull) return;
	} else {
		static const N64Tex *last_t;
		static int last_x0, last_y0, last_x1, last_y1;
		if (t == last_t && r.x0 == last_x0 && r.y0 == last_y0 && r.x1 == last_x1 && r.y1 == last_y1) n64_spr_win[1]++;
		last_t = t; last_x0 = r.x0; last_y0 = r.y0; last_x1 = r.x1; last_y1 = r.y1;
	}

	if (r.transfer_mode == _static_transfer) {   // teleporting: the shape filled with static
		mode_static_sprite();
		uint16_t *tl = get_tlut(table, t);
		if (!tl) return;
		if (tl != g_loaded_tlut) { rdpq_tex_upload_tlut(tl, 0, 256); g_loaded_tlut = tl; }
		rdpq_set_prim_color(RGBA32(255, 255, 255, 255));
		rdpq_set_scissor(r.clip_left, r.clip_top, r.clip_right, r.clip_bottom);
		surface_t s = surface_make(t->pixels, FMT_CI8, t->w, t->h, t->stride);
		rdpq_blitparms_t parms = {};
		parms.scale_x = (r.x1 - r.x0) / (float) t->w;
		parms.scale_y = (r.y1 - r.y0) / (float) t->h;
		parms.flip_x = r.flip_horizontal;
		parms.flip_y = r.flip_vertical;
		parms.filtering = true;
		if (n64_rdp_test < 2) rdpq_tex_blit(&s, r.x0, r.y0, &parms);
		rdpq_set_scissor(0, 0, g_tw, g_th);
		return;
	}
	if (r.transfer_mode == _tinted_transfer) {   // invisibility: a shimmering dark silhouette
		static uint32 seed = 12345;
		seed = seed * 1103515245u + 12345u;
		int a = 90 + (int) ((seed >> 16) % 50);   // 35-55% strength, changing every draw
		mode_tint();
		uint16_t *tl = get_tlut(table, t);
		if (!tl) return;
		if (tl != g_loaded_tlut) { rdpq_tex_upload_tlut(tl, 0, 256); g_loaded_tlut = tl; }
		rdpq_set_prim_color(RGBA32(8, 8, 16, a));
		rdpq_set_scissor(r.clip_left, r.clip_top, r.clip_right, r.clip_bottom);
		surface_t s = surface_make(t->pixels, FMT_CI8, t->w, t->h, t->stride);
		rdpq_blitparms_t parms = {};
		parms.scale_x = (r.x1 - r.x0) / (float) t->w;
		parms.scale_y = (r.y1 - r.y0) / (float) t->h;
		parms.flip_x = r.flip_horizontal;
		parms.flip_y = r.flip_vertical;
		parms.filtering = true;
		if (n64_rdp_test < 2) rdpq_tex_blit(&s, r.x0, r.y0, &parms);
		rdpq_set_scissor(0, 0, g_tw, g_th);
		return;
	}

	uint32_t n64_sq = n64_fine_us();
	n64_spr_us[0] += n64_sq - n64_rt_.t0;
	float l = shadeless ? 1.0f : light_at(view, (float) r.depth, r.ambient_shade);
	if (r.transfer_mode == _static_transfer) l = 0.6f;
	uint8 c = (uint8) (l * 255.0f);

	mode_sprite();
	uint16_t *tl = get_tlut(table, t);
	if (!tl) return;
	if (tl != g_loaded_tlut) { rdpq_tex_upload_tlut(tl, 0, 256); g_loaded_tlut = tl; }
	// fog: TEX*P + ENV*(1-P) with P = light*keep, ENV = fog*(1-keep)/(1-P)
	// (as TEX*light*keep + fog*(1-keep)); the glowing parts the same, light 1
	float keep = 1;
	if (g_fog && r.depth > 0) {
		const float xc = 0.5f * (r.x0 + r.x1) - view->half_screen_width, Wx = view->world_to_screen_x;
		keep = fog_keep(r.depth * sqrtf(1.0f + (xc / Wx) * (xc / Wx)));
	}
	auto sprite_fog = [&](float light) -> uint8 {
		const float P = light * keep;
		float e[3] = { 0, 0, 0 };
		if (keep < 1 && P < 0.999f)
			for (int k = 0; k < 3; k++) e[k] = fminf(g_fog_rgb[k] * (1 - keep) / (1 - P), 1.0f);
		rdpq_set_env_color(RGBA32((int) (e[0] * 255), (int) (e[1] * 255), (int) (e[2] * 255), 255));
		return (uint8) (P * 255.0f);
	};
	c = sprite_fog(l);
	const uint8 cg = keep < 1 ? (uint8) (keep * 255.0f) : 255;	// (the glow pass's light)
	rdpq_set_prim_color(RGBA32(c, c, c, 255));
	rdpq_set_scissor(r.clip_left, r.clip_top, r.clip_right, r.clip_bottom);

	// The sprite in strips of rows that fit the RDP's texture memory (2 KB
	// with a palette): each strip is loaded once and drawn with one scaled
	// rectangle, and the glowing parts (eyes, muzzle flashes) drawn again from
	// the same load with only those colours, unlit. Strips outside the
	// clipping window are skipped. (rdpq_tex_blit did the same in general
	// form, at several times the CPU cost.)
	{ const uint32_t now = n64_fine_us(); n64_spr_us[1] += now - n64_sq; n64_sq = now; }
	uint16_t *gl = nullptr;
	if (!shadeless && l * 255.0f < 245 && number_of_shading_tables > 1) {
		const uint8 *dark = (const uint8 *) r.shading_tables;
		const uint32_t gen = g_tlut_gen;
		gl = dark && dark != table ? get_tlut(table, t, dark) : nullptr;
		// making the glow table can throw all tables away (their memory was full):
		// tl's place is then the glow table's, and the strips below upload tl again
		if (g_tlut_gen != gen && !(tl = get_tlut(table, t))) { rdpq_set_scissor(0, 0, g_tw, g_th); return; }
	}
	{ const uint32_t now = n64_fine_us(); n64_spr_us[2] += now - n64_sq; n64_sq = now; }
	struct SprStripTimer { uint32_t t0; ~SprStripTimer() { n64_spr_us[3] += n64_fine_us() - t0; } } n64_sst_{n64_sq};
	const int pitch = (t->w + 7) & ~7;
	const int strip = 2048 / pitch - 1;   // rows a strip shows (one more is loaded, for smoothing)
	if (strip < 1 || n64_rdp_test >= 2) { rdpq_set_scissor(0, 0, g_tw, g_th); return; }
	surface_t s = surface_make(t->pixels, FMT_CI8, t->w, t->h, t->stride);
	const float sy = (r.y1 - r.y0) / (float) t->h;
	// across: where the sprite really is, to a fraction of a pixel (the whole
	// pixels made sprites wobble against the walls as the view turned)
	const bool fx_ok = r.fx1 > r.fx0 && fabsf(r.fx0 - r.x0) <= 1.5f && fabsf(r.fx1 - r.x1) <= 1.5f;
	const float fx0 = fx_ok ? r.fx0 : (float) r.x0, fx1 = fx_ok ? r.fx1 : (float) r.x1;
	const float sx0 = r.flip_horizontal ? (float) t->w : 0.0f, sx1 = r.flip_horizontal ? 0.0f : (float) t->w;
	rdpq_texparms_t tp = {};
	// which strips have glowing pixels (worked out once per sprite image and
	// lights; strips without any skip the glow pass)
	uint64_t glow_mask = 0;
	if (gl) {
		const uint8 *dark = (const uint8 *) r.shading_tables;
		TexMemo &gm = tex_memo(t);
		if (gm.glow_table != table || gm.glow_dark != dark || gm.glow_strip != strip) {
			bool glows[256];
			for (int c = 0; c < 256; c++) glows[c] = c != 0 && glows_fast(table, dark, c);
			uint64_t m = 0;
			for (int y = 0; y < t->h; y++) {
				const int k = y / strip;
				if (k >= 64) { m = ~0ull; break; }
				if (m >> k & 1) { y = (k + 1) * strip - 1; continue; }	// (this strip is known to glow)
				const uint8 *row = t->pixels + y * t->stride;
				for (int x = 0; x < t->w; x++) if (glows[row[x]]) { m |= 1ull << k; break; }
			}
			gm.glow_table = table; gm.glow_dark = dark; gm.glow_strip = strip; gm.glow_mask = m;
		}
		glow_mask = gm.glow_mask;
	}
	// Strip by strip: loaded once, drawn lit, and drawn again with only the
	// glowing colours, unlit, if that strip has any (two passes over the
	// strips loaded each strip twice, which cost more than the swaps saved)
	// The tile is set up once for the whole sprite, as rdpq_tex_upload_sub does it
	// (clamped, no repeats), and each strip is then one load command, which also
	// sets the tile's extents. Always LOAD_TILE: libdragon takes LOAD_BLOCK for
	// strips starting on an even row, and as strips are mostly an odd number of
	// rows it would switch, and set everything up again, at nearly every one.
	const bool once = n64_spr_strips;
	bool image_set = false;	// (the RDP's texture image is the sprite, not a colour table)
	if (once) {
		rdpq_tileparms_t tile = {};
		tile.s.clamp = tile.t.clamp = true;
		rdpq_set_tile(TILE0, FMT_CI8, 0, pitch, &tile);
	}
	for (int r0 = 0, k = 0; r0 < t->h; r0 += strip, k++) {
		const int r1 = std::min(r0 + strip, (int) t->h);
		float ya, yb;   // screen rows of texture rows r0..r1
		if (r.flip_vertical) { ya = r.y0 + (t->h - r1) * sy; yb = r.y0 + (t->h - r0) * sy; }
		else { ya = r.y0 + r0 * sy; yb = r.y0 + r1 * sy; }
		if (yb <= r.clip_top || ya >= r.clip_bottom) continue;
		const float ta = r.flip_vertical ? (float) r1 : (float) r0, tb = r.flip_vertical ? (float) r0 : (float) r1;
		const int rl = std::min(r1 + 1, (int) t->h);
		if (once) {
			if (!image_set) { rdpq_set_texture_image(&s); image_set = true; }
			rdpq_load_tile(TILE0, 0, r0, t->w, rl);
		} else rdpq_tex_upload_sub(TILE0, &s, &tp, 0, r0, t->w, rl);
		rdpq_texture_rectangle_scaled(TILE0, fx0, ya, fx1, yb, sx0, ta, sx1, tb);
		if (gl && (k < 64 ? glow_mask >> k & 1 : 1)) {
			rdpq_tex_upload_tlut(gl, 0, 256);
			image_set = false;	// (it goes through the texture image; its tile is another one)
			if (keep < 1) sprite_fog(1);
			rdpq_set_prim_color(RGBA32(cg, cg, cg, 255));
			rdpq_mode_filter(FILTER_POINT);   // no dark fringes (see mode_glow)
			rdpq_texture_rectangle_scaled(TILE0, fx0, ya, fx1, yb, sx0, ta, sx1, tb);
			rdpq_mode_filter(N64_FILTER);
			rdpq_tex_upload_tlut(tl, 0, 256);
			if (keep < 1) sprite_fog(l);
			rdpq_set_prim_color(RGBA32(c, c, c, 255));
		}
	}
	g_loaded_tlut = tl;
	g_loaded_tex = nullptr;   // texture memory was overwritten

	rdpq_set_scissor(0, 0, g_tw, g_th);
}

#endif
